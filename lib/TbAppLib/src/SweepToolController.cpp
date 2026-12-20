/*
 Copyright (C) 2026 Kristian Duske

 This file is part of TrenchBroom.

 TrenchBroom is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 TrenchBroom is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with TrenchBroom. If not, see <http://www.gnu.org/licenses/>.
 */

#include "ui/SweepToolController.h"

#include "base/PreferenceManager.h"
#include "gl/AttrString.h"
#include "gl/Camera.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EdgeSweep.h"
#include "mdl/EditorContext.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/PickResult.h"
#include "prefs/Preferences.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "ui/CursorOverlay.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"
#include "ui/ScrollUtils.h"
#include "ui/SweepTool.h"

#include "vm/bbox.h"
#include "vm/constants.h"
#include "vm/distance.h"
#include "vm/mat.h"
#include "vm/ray.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace tb::ui
{
namespace
{

constexpr double EdgeMatchEps = 0.05;
constexpr float FaceDisambigPx = 4.0f;
constexpr float AltLiftThresholdPx = 3.0f;
constexpr double GrazingSin = 0.25881904510252074; // sin(15 deg)
constexpr double RelaxedMinDenom = 0.05;
constexpr double MinFaceDisambigDot = 0.2;
constexpr double ParallelCos = 0.70710678118654752440; // cos(45 deg)

std::optional<vm::vec3d> intersectGrabPlane(
  const InputState& inputState,
  const vm::vec3d& grabPoint,
  const vm::vec3d& planeNormal,
  const double minDenom)
{
  const vm::ray3d& ray = inputState.pickRay();
  const double denom = vm::dot(ray.direction, planeNormal);
  if (std::abs(denom) < minDenom)
  {
    return std::nullopt;
  }

  const double s = vm::dot(grabPoint - ray.origin, planeNormal) / denom;
  const bool allowBehindOrigin = inputState.camera().orthographicProjection();
  if (!std::isfinite(s) || (!allowBehindOrigin && s < -vm::Cd::almost_zero()))
  {
    return std::nullopt;
  }

  return vm::point_at_distance(ray, s);
}

vm::vec3d verticalPlaneNormalForLiftDir(
  const InputState& inputState, const vm::vec3d& faceNormal, const vm::vec3d& fallbackDir)
{
  const vm::vec3d camDir = vm::vec3d{inputState.camera().direction()};
  const vm::vec3d horiz = camDir - faceNormal * vm::dot(camDir, faceNormal);
  if (vm::squared_length(horiz) > 1e-6)
  {
    return vm::normalize(horiz);
  }
  return fallbackDir;
}

double facePlaneMinDenomForNormal(
  const vm::vec3d& pressRayDir, const vm::vec3d& faceNormal)
{
  if (vm::is_zero(pressRayDir, 1e-9))
  {
    return GrazingSin;
  }
  const double pressDotN = std::abs(vm::dot(vm::normalize(pressRayDir), faceNormal));
  return pressDotN >= GrazingSin ? GrazingSin : std::max(RelaxedMinDenom, pressDotN * 0.5);
}

bool handleSweepMouseScroll(
  SweepTool& tool, const InputState& inputState, ScrollNotchAccumulator& scrollAccumulator)
{
  if (!tool.dragging())
  {
    return false;
  }

  const bool ctrlDown = inputState.modifierKeysDown(ModifierKeys::CtrlCmd);
  const bool altDown = inputState.modifierKeysDown(ModifierKeys::Alt);
  const bool shiftDown = inputState.modifierKeysDown(ModifierKeys::Shift);

  const int notchDelta = scrollAccumulator.consume(inputState);
  if (notchDelta == 0)
  {
    return false;
  }

  const auto stepOnLattice = [](const double cur, const int delta, const double step) {
    constexpr double LatticeEps = 1e-6;
    const double base = delta > 0 ? std::floor(cur / step + LatticeEps) * step
                                  : std::ceil(cur / step - LatticeEps) * step;
    return base + static_cast<double>(delta) * step;
  };

  if (ctrlDown && !altDown && !shiftDown)
  {
    tool.setElbowSegments(tool.elbowSegments() + notchDelta);
    return false;
  }
  if (altDown && !shiftDown && !ctrlDown)
  {
    tool.setArcTurnAngle(
      stepOnLattice(tool.arcTurnAngle(), notchDelta, SweepTool::ArcTurnScrollStep));
    return true;
  }
  if (shiftDown && !altDown && !ctrlDown)
  {
    tool.setPitchAngle(
      stepOnLattice(tool.pitchAngle(), notchDelta, SweepTool::PitchScrollStep));
  }
  else if (!ctrlDown && !altDown && !shiftDown)
  {
    tool.setSteps(tool.steps() + notchDelta);
  }
  return false;
}

void renderSweepCursorOverlay(
  const SweepTool& tool,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const gl::Camera* dragCamera,
  const vm::vec2f& cursorPos)
{
  const auto statusLine = tool.dragStatusText();
  if (statusLine.empty())
  {
    return;
  }

  auto label = gl::AttrString{};
  label.appendLeftJustified(statusLine);
  label.appendLeftJustified(tool.dragParamsText());

  renderCursorOverlay(renderContext, renderBatch, dragCamera, cursorPos, label);
}

bool segmentsMatch(const vm::segment3d& lhs, const vm::segment3d& rhs)
{
  return (vm::is_equal(lhs.start(), rhs.start(), EdgeMatchEps)
          && vm::is_equal(lhs.end(), rhs.end(), EdgeMatchEps))
         || (vm::is_equal(lhs.start(), rhs.end(), EdgeMatchEps)
             && vm::is_equal(lhs.end(), rhs.start(), EdgeMatchEps));
}

bool faceContainsSegment(const mdl::BrushFace& face, const vm::segment3d& seg)
{
  const auto verts = face.vertexPositions();
  const size_t m = verts.size();
  for (size_t i = 0u; i < m; ++i)
  {
    if (segmentsMatch(vm::segment3d{verts[i], verts[(i + 1u) % m]}, seg))
    {
      return true;
    }
  }
  return false;
}

vm::vec3d computeGrabPoint(const vm::ray3d& pickRay, const vm::segment3d& segment)
{
  const vm::vec3d edgeVec = segment.end() - segment.start();
  const double edgeLen = vm::length(edgeVec);
  if (edgeLen <= 1e-9)
  {
    return segment.start();
  }

  const auto dist = vm::distance(pickRay, segment);
  if (dist.parallel)
  {
    const double dStart = vm::dot(segment.start() - pickRay.origin, pickRay.direction);
    const double dEnd = vm::dot(segment.end() - pickRay.origin, pickRay.direction);
    return dStart <= dEnd ? segment.start() : segment.end();
  }

  const vm::vec3d dir = edgeVec / edgeLen;
  const double clamped = std::clamp(dist.position2, 0.0, edgeLen);
  return segment.start() + dir * clamped;
}

enum class MeasureMode
{
  CrossSection,
  FacePlane,
  VerticalPlane,
};

struct SweepFaceFrame
{
  size_t faceIndex = 0u;
  vm::vec3d e{1.0, 0.0, 0.0};
  vm::vec3d a{0.0, 1.0, 0.0};
  vm::vec3d n{0.0, 0.0, 1.0};
  MeasureMode mode = MeasureMode::CrossSection;
  mdl::EdgeSweepKind kind = mdl::EdgeSweepKind::Bend;
  double reach = 0.0;
};

struct CandidateFace
{
  size_t faceIndex = 0u;
  vm::vec3d inward{0.0, 1.0, 0.0};
};

std::optional<vm::vec3d> computeInwardDirection(
  const mdl::BrushFace& face, const vm::segment3d& segment)
{
  const vm::vec3d edgeVec = segment.end() - segment.start();
  if (vm::is_zero(edgeVec, 1e-6))
  {
    return std::nullopt;
  }

  const vm::vec3d e = vm::normalize(edgeVec);
  const vm::vec3d n = vm::normalize(face.normal());
  const vm::vec3d aRaw = vm::cross(n, e);
  if (vm::is_zero(aRaw, 1e-6))
  {
    return std::nullopt;
  }

  vm::vec3d a = vm::normalize(aRaw);
  const auto verts = face.vertexPositions();
  if (!verts.empty())
  {
    vm::vec3d avg{0.0, 0.0, 0.0};
    for (const auto& p : verts)
    {
      avg = avg + p;
    }
    avg = avg / static_cast<double>(verts.size());
    if (vm::dot(a, avg - segment.start()) < 0.0)
    {
      a = -a;
    }
  }
  return a;
}

std::optional<SweepFaceFrame> makeFaceFrame(
  const SweepTool& tool,
  const SweepBrushEdge& grabbedEdge,
  const size_t faceIndex,
  const vm::vec3d& pressRayDir)
{
  if (!grabbedEdge.brushNode || faceIndex >= grabbedEdge.brushNode->brush().faceCount())
  {
    return std::nullopt;
  }

  const auto& face = grabbedEdge.brushNode->brush().face(faceIndex);
  const auto inward = computeInwardDirection(face, grabbedEdge.segment);
  if (!inward)
  {
    return std::nullopt;
  }

  SweepFaceFrame frame;
  frame.faceIndex = faceIndex;
  frame.e = vm::normalize(grabbedEdge.segment.end() - grabbedEdge.segment.start());
  frame.n = vm::normalize(face.normal());
  frame.a = *inward;

  const vm::vec3d d = vm::is_zero(pressRayDir, 1e-9)
                        ? vm::vec3d{0.0, 0.0, -1.0}
                        : vm::normalize(pressRayDir);

  if (std::abs(vm::dot(d, frame.e)) >= GrazingSin)
  {
    frame.mode = MeasureMode::CrossSection;
  }
  else if (std::abs(vm::dot(d, frame.n)) >= 0.1)
  {
    // Seen along the across direction, "across the face" and "off the face" are the same
    // movement on the screen. Across is what makes the sweep at all, so it is measured on
    // the face plane as long as that plane is not seen edge on.
    frame.mode = MeasureMode::FacePlane;
  }
  else
  {
    frame.mode = MeasureMode::VerticalPlane;
  }

  if (const auto input = tool.buildSweepInput(grabbedEdge.brushNode, faceIndex, grabbedEdge))
  {
    frame.kind = mdl::edgeSweepKind(*input);
    frame.reach = mdl::edgeSweepReach(*input);
  }
  return frame;
}

std::vector<CandidateFace> collectSingleEdgeCandidates(
  const SweepBrushEdge& grabbedEdge, const vm::vec3d& pressRayDir)
{
  std::vector<CandidateFace> frontFacing;
  std::vector<CandidateFace> allIncident;
  if (!grabbedEdge.brushNode)
  {
    return allIncident;
  }

  const auto& brush = grabbedEdge.brushNode->brush();
  for (size_t fi = 0u; fi < brush.faceCount(); ++fi)
  {
    const auto& face = brush.face(fi);
    if (!faceContainsSegment(face, grabbedEdge.segment))
    {
      continue;
    }
    const auto inward = computeInwardDirection(face, grabbedEdge.segment);
    if (!inward)
    {
      continue;
    }

    const CandidateFace cand{fi, *inward};
    allIncident.push_back(cand);
    if (vm::dot(face.normal(), pressRayDir) < -1e-6)
    {
      frontFacing.push_back(cand);
    }
  }

  return !frontFacing.empty() ? frontFacing : allIncident;
}

class SweepGestureTracker : public GestureTracker
{
private:
  SweepTool& m_tool;
  SweepBrushEdge m_grabbedEdge;
  vm::vec3d m_grabPoint;
  vm::vec3d m_pressRayDir;
  const gl::Camera* m_dragCamera = nullptr;
  float m_pressMouseX = 0.0f;
  float m_pressMouseY = 0.0f;
  vm::vec2f m_cursorPos{0.0f, 0.0f};

  std::vector<CandidateFace> m_candidates;
  std::optional<SweepFaceFrame> m_frame;

  double m_across = 0.0;
  double m_lift = 0.0;
  ScrollNotchAccumulator m_scrollAccumulator;

  bool m_altHeld = false;
  bool m_inAltLift = false;
  vm::vec2f m_altAnchorPos{0.0f, 0.0f};
  double m_altLiftOffset = 0.0;
  double m_faceAcrossOffset = 0.0;

public:
  SweepGestureTracker(
    SweepTool& tool,
    SweepBrushEdge grabbedEdge,
    const vm::vec3d& grabPoint,
    std::optional<SweepFaceFrame> initialFrame,
    std::vector<CandidateFace> candidates,
    const InputState& inputState)
    : m_tool{tool}
    , m_grabbedEdge{std::move(grabbedEdge)}
    , m_grabPoint{grabPoint}
    , m_pressRayDir{inputState.pickRay().direction}
    , m_dragCamera{&inputState.camera()}
    , m_pressMouseX{inputState.mouseX()}
    , m_pressMouseY{inputState.mouseY()}
    , m_cursorPos{inputState.mouseX(), inputState.mouseY()}
    , m_candidates{std::move(candidates)}
    , m_frame{std::move(initialFrame)}
    , m_altHeld{inputState.checkModifierKey(ModifierKeyPressed::Yes, ModifierKeys::Alt)}
    , m_inAltLift{false}
    , m_altAnchorPos{inputState.mouseX(), inputState.mouseY()}
  {
    const std::optional<size_t> initialFace =
      m_frame ? std::optional<size_t>{m_frame->faceIndex} : std::nullopt;
    m_tool.beginDrag(m_grabbedEdge, initialFace);
    if (m_altHeld && m_frame && m_frame->mode == MeasureMode::FacePlane)
    {
      anchorAltLiftOffset(inputState);
    }
  }

  bool needsPickResult() const override { return false; }

  void modifierKeyChange(const InputState& inputState) override
  {
    syncAltLiftMode(inputState);
  }

  bool update(const InputState& inputState) override
  {
    if (!m_tool.dragging())
    {
      return false;
    }

    m_cursorPos = vm::vec2f{inputState.mouseX(), inputState.mouseY()};

    if (!m_frame)
    {
      if (!tryResolveFaceFromMovement(inputState))
      {
        return true;
      }
    }

    measureCursor(inputState);
    m_tool.updateDrag(m_across, m_lift, 0, 0.0);
    return true;
  }

  void mouseScroll(const InputState& inputState) override
  {
    if (handleSweepMouseScroll(m_tool, inputState, m_scrollAccumulator))
    {
      m_inAltLift = false;
      m_altAnchorPos = vm::vec2f{inputState.mouseX(), inputState.mouseY()};
      if (m_frame && m_frame->mode == MeasureMode::FacePlane)
      {
        anchorAltLiftOffset(inputState);
      }
    }
  }

  void end(const InputState&) override
  {
    if (m_tool.dragging())
    {
      m_tool.endDrag();
    }
  }

  void cancel() override
  {
    if (m_tool.dragging())
    {
      m_tool.cancelDrag();
    }
  }

  void render(
    const InputState&,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) const override
  {
    if (!m_frame)
    {
      return;
    }

    renderSweepCursorOverlay(m_tool, renderContext, renderBatch, m_dragCamera, m_cursorPos);
  }

private:
  vm::vec3d verticalPlaneNormalForLift(const InputState& inputState) const
  {
    return verticalPlaneNormalForLiftDir(inputState, m_frame->n, m_frame->a);
  }

  void anchorAltLiftOffset(const InputState& inputState)
  {
    const double baseLift = (m_frame && m_frame->kind == mdl::EdgeSweepKind::Bend)
                              ? std::max(m_lift, std::min(m_across, m_frame->reach))
                              : m_lift;
    const auto planeN = verticalPlaneNormalForLift(inputState);
    if (const auto hit = intersectPlane(inputState, planeN, RelaxedMinDenom))
    {
      m_altLiftOffset = baseLift - vm::dot(*hit - m_grabPoint, m_frame->n);
    }
    else
    {
      m_altLiftOffset = baseLift;
    }
  }

  bool tryResolveFaceFromMovement(const InputState& inputState)
  {
    if (m_candidates.empty())
    {
      return false;
    }

    const float dx = inputState.mouseX() - m_pressMouseX;
    const float dy = inputState.mouseY() - m_pressMouseY;
    if (std::hypot(dx, dy) < FaceDisambigPx)
    {
      return false;
    }

    // Camera::project uses bottom-up Y whereas InputState mouseY is top-down.
    const vm::vec2d moveDir =
      vm::normalize(vm::vec2d{static_cast<double>(dx), -static_cast<double>(dy)});

    const auto& cam = inputState.camera();
    const vm::mat4x4d vpMat =
      vm::mat4x4d{cam.projectionMatrix()} * vm::mat4x4d{cam.viewMatrix()};
    const auto& vp = cam.viewport();
    const double halfW = 0.5 * static_cast<double>(vp.width);
    const double halfH = 0.5 * static_cast<double>(vp.height);
    const vm::vec4d c0 = vpMat * vm::vec4d{m_grabPoint, 1.0};
    const bool useDoubleDeriv = std::abs(c0.w()) > 1e-9;
    const vm::vec3f gProj = useDoubleDeriv ? vm::vec3f{0.0f, 0.0f, 0.0f}
                                           : cam.project(vm::vec3f{m_grabPoint});

    size_t bestFace = m_candidates.front().faceIndex;
    double bestScore = -std::numeric_limits<double>::infinity();

    for (const auto& cand : m_candidates)
    {
      vm::vec2d screenA{0.0, 0.0};
      if (useDoubleDeriv)
      {
        const vm::vec4d dc = vpMat * vm::vec4d{cand.inward, 0.0};
        const double invW2 = 1.0 / (c0.w() * c0.w());
        screenA = vm::vec2d{
          halfW * (dc.x() * c0.w() - c0.x() * dc.w()) * invW2,
          halfH * (dc.y() * c0.w() - c0.y() * dc.w()) * invW2,
        };
      }
      else
      {
        const vm::vec3f tipProj =
          cam.project(vm::vec3f{m_grabPoint + cand.inward * 16.0});
        screenA = vm::vec2d{
          static_cast<double>(tipProj.x() - gProj.x()),
          static_cast<double>(tipProj.y() - gProj.y()),
        };
      }

      const double len = vm::length(screenA);
      const double score = len > 1e-6 ? vm::dot(screenA / len, moveDir) : -2.0;
      if (score > bestScore)
      {
        bestScore = score;
        bestFace = cand.faceIndex;
      }
    }

    if (bestScore <= MinFaceDisambigDot)
    {
      return false;
    }

    m_frame = makeFaceFrame(m_tool, m_grabbedEdge, bestFace, m_pressRayDir);
    if (!m_frame)
    {
      return false;
    }

    if (m_altHeld && m_frame->mode == MeasureMode::FacePlane)
    {
      m_inAltLift = false;
      m_altAnchorPos = m_cursorPos;
      anchorAltLiftOffset(inputState);
    }

    m_tool.setDragFaceIndex(m_frame->faceIndex);
    return true;
  }

  double facePlaneMinDenom() const
  {
    if (!m_frame)
    {
      return GrazingSin;
    }
    return facePlaneMinDenomForNormal(m_pressRayDir, m_frame->n);
  }

  std::optional<vm::vec3d> intersectPlane(
    const InputState& inputState,
    const vm::vec3d& planeNormal,
    const double minDenom) const
  {
    return intersectGrabPlane(inputState, m_grabPoint, planeNormal, minDenom);
  }

  void syncAltLiftMode(const InputState& inputState)
  {
    const bool altDown =
      inputState.checkModifierKey(ModifierKeyPressed::Yes, ModifierKeys::Alt);
    if (altDown == m_altHeld)
    {
      return;
    }
    m_altHeld = altDown;
    m_inAltLift = false;
    m_altAnchorPos = vm::vec2f{inputState.mouseX(), inputState.mouseY()};

    if (!m_tool.dragging() || !m_frame || m_frame->mode != MeasureMode::FacePlane)
    {
      return;
    }

    if (altDown)
    {
      anchorAltLiftOffset(inputState);
    }
    else
    {
      if (const auto hit = intersectPlane(inputState, m_frame->n, facePlaneMinDenom()))
      {
        m_faceAcrossOffset = m_across - vm::dot(*hit - m_grabPoint, m_frame->a);
      }
      else
      {
        m_faceAcrossOffset = 0.0;
      }
    }
  }

  void measureCursor(const InputState& inputState)
  {
    if (!m_frame)
    {
      return;
    }

    const double maxDist = vm::length(m_tool.worldBounds().size());
    const auto clampAndSnap = [&](double value) {
      value = std::clamp(value, 0.0, maxDist);
      if (m_tool.snapToGrid())
      {
        const double g = m_tool.gridStep();
        if (g > 0.0)
        {
          value = std::round(value / g) * g;
        }
      }
      return std::clamp(value, 0.0, maxDist);
    };

    switch (m_frame->mode)
    {
    case MeasureMode::CrossSection: {
      const auto hit = intersectPlane(inputState, m_frame->e, RelaxedMinDenom);
      if (!hit)
      {
        return;
      }
      const vm::vec3d delta = *hit - m_grabPoint;
      m_across = clampAndSnap(vm::dot(delta, m_frame->a));
      m_lift = clampAndSnap(vm::dot(delta, m_frame->n));
      break;
    }
    case MeasureMode::FacePlane: {
      syncAltLiftMode(inputState);
      if (m_altHeld)
      {
        if (!m_inAltLift)
        {
          const float moved = std::hypot(
            inputState.mouseX() - m_altAnchorPos.x(),
            inputState.mouseY() - m_altAnchorPos.y());
          if (moved < AltLiftThresholdPx)
          {
            return;
          }
          m_inAltLift = true;
        }
        const auto planeN = verticalPlaneNormalForLift(inputState);
        const auto hit = intersectPlane(inputState, planeN, RelaxedMinDenom);
        if (!hit)
        {
          return;
        }
        const double rawLift =
          m_altLiftOffset + vm::dot(*hit - m_grabPoint, m_frame->n);
        m_lift = clampAndSnap(rawLift);
      }
      else
      {
        const auto hit = intersectPlane(inputState, m_frame->n, facePlaneMinDenom());
        if (!hit)
        {
          return;
        }
        const double rawAcross =
          m_faceAcrossOffset + vm::dot(*hit - m_grabPoint, m_frame->a);
        m_across = clampAndSnap(rawAcross);
      }
      break;
    }
    case MeasureMode::VerticalPlane: {
      const auto planeN = verticalPlaneNormalForLift(inputState);
      const auto hit = intersectPlane(inputState, planeN, RelaxedMinDenom);
      if (!hit)
      {
        return;
      }
      m_lift = clampAndSnap(vm::dot(*hit - m_grabPoint, m_frame->n));
      m_across = (m_frame->kind == mdl::EdgeSweepKind::Bend)
                   ? std::min(m_lift, m_frame->reach)
                   : ((m_lift > 0.0) ? m_frame->reach : 0.0);
      break;
    }
    }
  }
};

class MultiSweepGestureTracker : public GestureTracker
{
private:
  SweepTool& m_tool;
  SweepBrushEdge m_grabbedEdge;
  vm::vec3d m_grabPoint;
  vm::vec3d m_pressRayDir;
  const gl::Camera* m_dragCamera = nullptr;
  float m_pressMouseX = 0.0f;
  float m_pressMouseY = 0.0f;
  vm::vec2f m_cursorPos{0.0f, 0.0f};

  std::vector<mdl::BrushNode*> m_orderedBrushes;
  std::vector<SweepBrushEdge> m_anchorEdges;
  std::vector<mdl::MultiSweepBrushCandidate> m_candidates;

  std::optional<mdl::MultiSweepPlan> m_plan;
  MeasureMode m_measureMode = MeasureMode::CrossSection;
  std::vector<SweepBrushTarget> m_targets;

  ScrollNotchAccumulator m_scrollAccumulator;

  bool m_altHeld = false;
  bool m_inAltLift = false;
  vm::vec2f m_altAnchorPos{0.0f, 0.0f};
  double m_altLiftOffset = 0.0;
  double m_faceLift = 0.0;
  vm::vec3d m_facePlaneDelta{0.0, 0.0, 0.0};
  vm::vec3d m_faceDeltaOffset{0.0, 0.0, 0.0};

public:
  MultiSweepGestureTracker(
    SweepTool& tool,
    SweepBrushEdge grabbedEdge,
    const vm::vec3d& grabPoint,
    std::vector<mdl::BrushNode*> orderedBrushes,
    std::vector<SweepBrushEdge> anchorEdges,
    std::vector<mdl::MultiSweepBrushCandidate> candidates,
    const InputState& inputState)
    : m_tool{tool}
    , m_grabbedEdge{std::move(grabbedEdge)}
    , m_grabPoint{grabPoint}
    , m_pressRayDir{inputState.pickRay().direction}
    , m_dragCamera{&inputState.camera()}
    , m_pressMouseX{inputState.mouseX()}
    , m_pressMouseY{inputState.mouseY()}
    , m_cursorPos{inputState.mouseX(), inputState.mouseY()}
    , m_orderedBrushes{std::move(orderedBrushes)}
    , m_anchorEdges{std::move(anchorEdges)}
    , m_candidates{std::move(candidates)}
    , m_altHeld{inputState.checkModifierKey(ModifierKeyPressed::Yes, ModifierKeys::Alt)}
    , m_altAnchorPos{inputState.mouseX(), inputState.mouseY()}
  {
    m_tool.beginMultiDrag(m_grabbedEdge, {});
  }

  bool needsPickResult() const override { return false; }

  void modifierKeyChange(const InputState& inputState) override
  {
    syncAltLiftMode(inputState);
  }

  bool update(const InputState& inputState) override
  {
    if (!m_tool.dragging())
    {
      return false;
    }

    m_cursorPos = vm::vec2f{inputState.mouseX(), inputState.mouseY()};

    if (!m_plan)
    {
      if (!tryResolvePlan(inputState))
      {
        return true;
      }
    }

    measureCursor(inputState);
    m_tool.updateMultiDrag(m_targets, 0, 0.0);
    return true;
  }

  void mouseScroll(const InputState& inputState) override
  {
    if (handleSweepMouseScroll(m_tool, inputState, m_scrollAccumulator))
    {
      m_inAltLift = false;
      m_altAnchorPos = vm::vec2f{inputState.mouseX(), inputState.mouseY()};
      if (m_plan && m_measureMode == MeasureMode::FacePlane)
      {
        anchorAltLiftOffset(inputState);
      }
    }
  }

  void end(const InputState&) override
  {
    if (m_tool.dragging())
    {
      m_tool.endDrag();
    }
  }

  void cancel() override
  {
    if (m_tool.dragging())
    {
      m_tool.cancelDrag();
    }
  }

  void render(
    const InputState&,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) const override
  {
    if (!m_plan)
    {
      return;
    }

    renderSweepCursorOverlay(m_tool, renderContext, renderBatch, m_dragCamera, m_cursorPos);
  }

private:
  vm::vec3d normalizedPressDir() const
  {
    return vm::is_zero(m_pressRayDir, 1e-9) ? vm::vec3d{0.0, 0.0, -1.0}
                                            : vm::normalize(m_pressRayDir);
  }

  void anchorAltLiftOffset(const InputState& inputState)
  {
    if (!m_plan || m_plan->brushes.empty())
    {
      return;
    }
    const auto& b0 = m_plan->brushes.front();
    const double currentAcross = !m_targets.empty() ? m_targets.front().across : 0.0;
    const double baseLift = (!b0.straightOnly && b0.kind == mdl::EdgeSweepKind::Bend)
                              ? std::max(m_faceLift, std::min(currentAcross, b0.reach))
                              : m_faceLift;
    const auto planeN = verticalPlaneNormalForLiftDir(inputState, b0.normal, b0.inward);
    if (const auto hit = intersectGrabPlane(inputState, m_grabPoint, planeN, RelaxedMinDenom))
    {
      m_altLiftOffset = baseLift - vm::dot(*hit - m_grabPoint, b0.normal);
    }
    else
    {
      m_altLiftOffset = baseLift;
    }
  }

  void syncAltLiftMode(const InputState& inputState)
  {
    const bool altDown =
      inputState.checkModifierKey(ModifierKeyPressed::Yes, ModifierKeys::Alt);
    if (altDown == m_altHeld)
    {
      return;
    }
    m_altHeld = altDown;
    m_inAltLift = false;
    m_altAnchorPos = vm::vec2f{inputState.mouseX(), inputState.mouseY()};

    if (
      !m_tool.dragging() || !m_plan || m_plan->brushes.empty()
      || m_measureMode != MeasureMode::FacePlane)
    {
      return;
    }

    const auto& b0 = m_plan->brushes.front();
    if (altDown)
    {
      anchorAltLiftOffset(inputState);
    }
    else
    {
      const double minDenom = facePlaneMinDenomForNormal(m_pressRayDir, b0.normal);
      if (const auto hit = intersectGrabPlane(inputState, m_grabPoint, b0.normal, minDenom))
      {
        m_faceDeltaOffset = m_facePlaneDelta - (*hit - m_grabPoint);
      }
      else
      {
        m_faceDeltaOffset = vm::vec3d{0.0, 0.0, 0.0};
      }
    }
  }

  vm::vec3d chooseDisambigPlaneNormal() const
  {
    const vm::vec3d d = normalizedPressDir();
    if (m_candidates.empty() || m_candidates.front().candidates.empty())
    {
      return d;
    }

    const vm::vec3d e0 = m_candidates.front().candidates.front().edgeDir;
    bool allEdgesParallel = true;
    for (size_t i = 1u; i < m_candidates.size(); ++i)
    {
      if (
        m_candidates[i].candidates.empty()
        || std::abs(vm::dot(m_candidates[i].candidates.front().edgeDir, e0)) < ParallelCos)
      {
        allEdgesParallel = false;
        break;
      }
    }
    if (allEdgesParallel && std::abs(vm::dot(d, e0)) >= GrazingSin)
    {
      return e0;
    }

    // Check if all brushes share a parallelish candidate face normal that is not grazing
    // the camera view (at least 30 deg elevation so front/side 3D drags stay on the camera
    // plane without grazing amplification while overhead/2D views use the shared face plane).
    constexpr double DisambigFaceMinSin = 0.5;
    std::vector<size_t> primaryOrder(m_candidates.front().candidates.size());
    for (size_t ci = 0u; ci < primaryOrder.size(); ++ci)
    {
      primaryOrder[ci] = ci;
    }
    std::ranges::sort(primaryOrder, [&](const size_t lhs, const size_t rhs) {
      return vm::dot(m_candidates.front().candidates[lhs].normal, d)
             < vm::dot(m_candidates.front().candidates[rhs].normal, d);
    });

    for (const size_t ci : primaryOrder)
    {
      const vm::vec3d nCand = m_candidates.front().candidates[ci].normal;
      if (std::abs(vm::dot(d, nCand)) < DisambigFaceMinSin)
      {
        continue;
      }
      bool allShareNormal = true;
      for (size_t i = 1u; i < m_candidates.size(); ++i)
      {
        const bool hasMatch = std::ranges::any_of(
          m_candidates[i].candidates, [&](const auto& cand) {
            return vm::dot(cand.normal, nCand) >= ParallelCos;
          });
        if (!hasMatch)
        {
          allShareNormal = false;
          break;
        }
      }
      if (allShareNormal)
      {
        return nCand;
      }
    }

    return d;
  }

  bool tryResolvePlan(const InputState& inputState)
  {
    const float dx = inputState.mouseX() - m_pressMouseX;
    const float dy = inputState.mouseY() - m_pressMouseY;
    if (std::hypot(dx, dy) < FaceDisambigPx)
    {
      return false;
    }

    const vm::vec3d planeN = chooseDisambigPlaneNormal();
    auto hit = intersectGrabPlane(inputState, m_grabPoint, planeN, RelaxedMinDenom);
    if (!hit)
    {
      hit = intersectGrabPlane(inputState, m_grabPoint, normalizedPressDir(), RelaxedMinDenom);
    }
    if (!hit)
    {
      return false;
    }

    const vm::vec3d delta = *hit - m_grabPoint;
    if (vm::is_zero(delta, 1e-4))
    {
      return false;
    }

    const auto plan = mdl::resolveMultiBrushSweep(m_candidates, vm::normalize(delta));
    if (!plan)
    {
      return false;
    }

    m_plan = *plan;
    const auto& b0 = m_plan->brushes.front();
    const vm::vec3d e0 = b0.edgeDir;
    const vm::vec3d n0 = b0.normal;
    const vm::vec3d d = normalizedPressDir();

    bool allResolvedEdgesParallel = true;
    bool allResolvedNormalsParallel = true;
    for (size_t i = 1u; i < m_plan->brushes.size(); ++i)
    {
      if (std::abs(vm::dot(m_plan->brushes[i].edgeDir, e0)) < ParallelCos)
      {
        allResolvedEdgesParallel = false;
      }
      if (vm::dot(m_plan->brushes[i].normal, n0) < ParallelCos)
      {
        allResolvedNormalsParallel = false;
      }
    }

    const bool anyParallelStraight = std::ranges::any_of(
      m_plan->brushes, [&](const auto& rb) {
        return rb.straightOnly && vm::dot(rb.normal, n0) >= ParallelCos;
      });

    if (allResolvedEdgesParallel && std::abs(vm::dot(d, e0)) >= GrazingSin)
    {
      m_measureMode = MeasureMode::CrossSection;
    }
    else if (
      !anyParallelStraight && (m_plan->symmetricLockstep || allResolvedNormalsParallel)
      && std::abs(vm::dot(d, n0)) >= 0.1)
    {
      m_measureMode = MeasureMode::FacePlane;
    }
    else
    {
      m_measureMode = MeasureMode::VerticalPlane;
    }

    m_targets.clear();
    m_targets.reserve(m_plan->brushes.size());
    for (const auto& rb : m_plan->brushes)
    {
      m_targets.push_back(SweepBrushTarget{
        m_orderedBrushes[rb.brushIndex],
        rb.faceIndex,
        m_anchorEdges[rb.brushIndex],
        rb.straightOnly,
        0.0,
        0.0,
      });
    }

    if (m_altHeld && m_measureMode == MeasureMode::FacePlane)
    {
      m_inAltLift = false;
      m_altAnchorPos = m_cursorPos;
      anchorAltLiftOffset(inputState);
    }

    m_tool.setMultiDragTargets(m_targets, m_plan->mode);
    return true;
  }

  void measureCursor(const InputState& inputState)
  {
    if (!m_plan || m_plan->brushes.empty())
    {
      return;
    }

    const auto& b0 = m_plan->brushes.front();
    const double maxDist = vm::length(m_tool.worldBounds().size());
    const double gridStep = m_tool.snapToGrid() ? m_tool.gridStep() : 0.0;

    vm::vec3d worldDelta{0.0, 0.0, 0.0};
    switch (m_measureMode)
    {
    case MeasureMode::CrossSection: {
      const auto hit = intersectGrabPlane(inputState, m_grabPoint, b0.edgeDir, RelaxedMinDenom);
      if (!hit)
      {
        return;
      }
      worldDelta = *hit - m_grabPoint;
      break;
    }
    case MeasureMode::FacePlane: {
      syncAltLiftMode(inputState);
      if (m_altHeld)
      {
        if (!m_inAltLift)
        {
          const float moved = std::hypot(
            inputState.mouseX() - m_altAnchorPos.x(),
            inputState.mouseY() - m_altAnchorPos.y());
          if (moved < AltLiftThresholdPx)
          {
            return;
          }
          m_inAltLift = true;
        }
        const auto planeN = verticalPlaneNormalForLiftDir(inputState, b0.normal, b0.inward);
        const auto hit = intersectGrabPlane(inputState, m_grabPoint, planeN, RelaxedMinDenom);
        if (!hit)
        {
          return;
        }
        m_faceLift =
          std::clamp(m_altLiftOffset + vm::dot(*hit - m_grabPoint, b0.normal), 0.0, maxDist);
      }
      else
      {
        const double minDenom = facePlaneMinDenomForNormal(m_pressRayDir, b0.normal);
        const auto hit = intersectGrabPlane(inputState, m_grabPoint, b0.normal, minDenom);
        if (!hit)
        {
          return;
        }
        m_facePlaneDelta = (*hit - m_grabPoint) + m_faceDeltaOffset;
      }
      worldDelta = m_facePlaneDelta + b0.normal * m_faceLift;
      break;
    }
    case MeasureMode::VerticalPlane: {
      const auto hit =
        intersectGrabPlane(inputState, m_grabPoint, normalizedPressDir(), RelaxedMinDenom);
      if (!hit)
      {
        return;
      }
      worldDelta = *hit - m_grabPoint;
      break;
    }
    }

    const auto drives =
      mdl::evaluateMultiBrushSweep(*m_plan, worldDelta, maxDist, gridStep);
    if (drives.size() == m_targets.size())
    {
      for (size_t i = 0u; i < m_targets.size(); ++i)
      {
        m_targets[i].across = drives[i].across;
        m_targets[i].lift = drives[i].lift;
        m_targets[i].straightOnly = drives[i].straightOnly;
      }
    }
  }
};

} // namespace

SweepToolController::SweepToolController(SweepTool& tool)
  : m_tool{tool}
{
}

SweepToolController::~SweepToolController() = default;

Tool& SweepToolController::tool()
{
  return m_tool;
}

const Tool& SweepToolController::tool() const
{
  return m_tool;
}

void SweepToolController::pick(const InputState& inputState, mdl::PickResult& pickResult)
{
  if (m_tool.dragging())
  {
    return;
  }

  if (
    const auto hit = m_tool.pickEdge(
      inputState.pickRay(),
      inputState.camera(),
      static_cast<double>(pref(Preferences::HandleRadius))))
  {
    pickResult.addHit(*hit);
  }
}

bool SweepToolController::mouseClick(const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return false;
  }

  const bool toggle = inputState.modifierKeysPressed(ModifierKeys::CtrlCmd);
  if (!toggle && !inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return false;
  }

  using namespace mdl::HitFilters;
  const auto& hit = inputState.pickResult().first(type(SweepTool::BrushEdgeHitType));
  if (!hit.isMatch())
  {
    if (toggle)
    {
      return false;
    }
    const auto& editorContext = m_tool.document().map().editorContext();
    const mdl::HitFilter isSelectableNode = [&](const mdl::Hit& h) {
      if (const auto faceHandle = mdl::hitToFaceHandle(h);
          faceHandle && !editorContext.selectable(*faceHandle->node(), faceHandle->face()))
      {
        return false;
      }
      if (const auto* n = mdl::hitToNode(h))
      {
        return editorContext.selectable(*mdl::findOutermostClosedGroupOrNode(n));
      }
      return false;
    };
    if (const auto& nodeHit =
          inputState.pickResult().first(type(mdl::nodeHitType()) && isSelectableNode);
        nodeHit.isMatch())
    {
      const auto* node = mdl::hitToNode(nodeHit);
      const auto* target = node ? mdl::findOutermostClosedGroupOrNode(node) : nullptr;
      if (target && !target->selected())
      {
        if (m_tool.hasSelectedEdges())
        {
          m_tool.clearSelection();
        }
        return false;
      }
      if (m_tool.hasSelectedEdges())
      {
        m_tool.clearSelection();
        return true;
      }
      return false;
    }
    return true;
  }

  const auto& edge = hit.target<SweepBrushEdge>();
  m_tool.selectEdge(edge.brushNode, edge.segment, toggle);
  return true;
}

std::unique_ptr<GestureTracker> SweepToolController::acceptMouseDrag(
  const InputState& inputState)
{
  if (
    !inputState.mouseButtonsPressed(MouseButtons::Left)
    || (!inputState.modifierKeysPressed(ModifierKeys::None)
        && !inputState.modifierKeysPressed(ModifierKeys::Alt)))
  {
    return nullptr;
  }

  using namespace mdl::HitFilters;
  const auto& hit = inputState.pickResult().first(type(SweepTool::BrushEdgeHitType));
  if (!hit.isMatch())
  {
    return nullptr;
  }

  const auto grabbedEdge = hit.target<SweepBrushEdge>();
  if (!m_tool.isEdgeSelected(grabbedEdge.brushNode, grabbedEdge.segment))
  {
    m_tool.selectEdge(grabbedEdge.brushNode, grabbedEdge.segment, false);
  }

  if (!m_tool.hasSelectedEdges())
  {
    return nullptr;
  }

  const vm::ray3d& pressRay = inputState.pickRay();
  const vm::vec3d grabPoint = computeGrabPoint(pressRay, grabbedEdge.segment);

  const auto allBrushes = m_tool.selectedEdgeBrushes();
  if (allBrushes.size() >= 2u)
  {
    std::vector<mdl::BrushNode*> orderedBrushes;
    orderedBrushes.reserve(allBrushes.size());
    orderedBrushes.push_back(grabbedEdge.brushNode);
    for (auto* brush : allBrushes)
    {
      if (brush && brush != grabbedEdge.brushNode)
      {
        orderedBrushes.push_back(brush);
      }
    }

    std::vector<SweepBrushEdge> anchorEdges;
    std::vector<mdl::MultiSweepBrushCandidate> candidates;
    anchorEdges.reserve(orderedBrushes.size());
    candidates.reserve(orderedBrushes.size());

    for (size_t i = 0u; i < orderedBrushes.size(); ++i)
    {
      auto* brush = orderedBrushes[i];
      const auto brushEdges = m_tool.selectedEdgesForBrush(brush);
      if (!brush || brushEdges.empty())
      {
        return nullptr;
      }

      const SweepBrushEdge anchorEdge = (i == 0u) ? grabbedEdge : brushEdges.front();
      const vm::vec3d edgeVec = anchorEdge.segment.end() - anchorEdge.segment.start();
      if (vm::is_zero(edgeVec, 1e-6))
      {
        return nullptr;
      }
      const vm::vec3d edgeDir = vm::normalize(edgeVec);

      mdl::MultiSweepBrushCandidate brushCand;
      brushCand.anchorPoint = anchorEdge.segment.center();

      const auto addFaceCandidate = [&](const size_t fi) {
        const auto& face = brush->brush().face(fi);
        const auto inward = computeInwardDirection(face, anchorEdge.segment);
        if (!inward)
        {
          return;
        }
        const auto input = m_tool.buildSweepInput(brush, fi, anchorEdge);
        if (!input)
        {
          return;
        }
        const double reach = mdl::edgeSweepReach(*input);
        const double faceExtent = mdl::edgeSweepFaceExtent(*input);
        const auto kind = mdl::edgeSweepKind(*input);
        const bool frontFacing = vm::dot(face.normal(), pressRay.direction) < -1e-6;
        brushCand.candidates.push_back(mdl::MultiSweepFaceCandidate{
          fi,
          vm::normalize(face.normal()),
          *inward,
          edgeDir,
          reach,
          frontFacing,
          faceExtent,
          kind,
        });
      };

      if (const auto sharedFi = m_tool.sharedFaceForBrush(brush))
      {
        brushCand.fixedFace = true;
        addFaceCandidate(*sharedFi);
      }
      else
      {
        brushCand.fixedFace = false;
        for (size_t fi = 0u; fi < brush->brush().faceCount(); ++fi)
        {
          if (faceContainsSegment(brush->brush().face(fi), anchorEdge.segment))
          {
            addFaceCandidate(fi);
          }
        }
      }

      if (brushCand.candidates.empty())
      {
        return nullptr;
      }

      anchorEdges.push_back(anchorEdge);
      candidates.push_back(std::move(brushCand));
    }

    return std::make_unique<MultiSweepGestureTracker>(
      m_tool,
      grabbedEdge,
      grabPoint,
      std::move(orderedBrushes),
      std::move(anchorEdges),
      std::move(candidates),
      inputState);
  }

  std::optional<SweepFaceFrame> initialFrame;
  std::vector<CandidateFace> candidates;

  if (m_tool.selectedEdgeCount() >= 2u)
  {
    const auto& shared = m_tool.sharedFace();
    if (!shared || shared->brushNode != grabbedEdge.brushNode)
    {
      return nullptr;
    }
    initialFrame = makeFaceFrame(m_tool, grabbedEdge, shared->faceIndex, pressRay.direction);
    if (!initialFrame)
    {
      return nullptr;
    }
  }
  else
  {
    candidates = collectSingleEdgeCandidates(grabbedEdge, pressRay.direction);
    if (candidates.empty())
    {
      return nullptr;
    }
    if (candidates.size() == 1u)
    {
      initialFrame =
        makeFaceFrame(m_tool, grabbedEdge, candidates.front().faceIndex, pressRay.direction);
      if (!initialFrame)
      {
        return nullptr;
      }
      candidates.clear();
    }
  }

  return std::make_unique<SweepGestureTracker>(
    m_tool,
    grabbedEdge,
    grabPoint,
    std::move(initialFrame),
    std::move(candidates),
    inputState);
}

void SweepToolController::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  m_tool.render(renderContext, renderBatch, inputState.pickResult());
}

bool SweepToolController::cancel()
{
  return m_tool.cancel();
}

} // namespace tb::ui
