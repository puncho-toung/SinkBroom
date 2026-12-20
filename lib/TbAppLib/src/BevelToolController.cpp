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

#include "ui/BevelToolController.h"

#include "base/Color.h"
#include "base/PreferenceManager.h"
#include "gl/AttrString.h"
#include "gl/Camera.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/PatchGeometryOps.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "prefs/Preferences.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "render/TextAnchor.h"
#include "ui/BevelTool.h"
#include "ui/CursorOverlay.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "vm/constants.h"
#include "vm/distance.h"
#include "vm/ray.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>
#include <variant>

namespace tb::ui
{
namespace
{

constexpr double GrazingSin = 0.25881904510252074; // sin(15 deg)

struct BevelDragFrame
{
  bool isPatch = false;
  vm::vec3d grabPoint{0.0, 0.0, 0.0};
  vm::vec3d edgeDir{1.0, 0.0, 0.0};

  bool hasFaceNormals = false;
  vm::vec3d nA{0.0, 0.0, 1.0};
  vm::vec3d nB{1.0, 0.0, 0.0};
  vm::vec3d uBis{0.7071067811865476, 0.0, 0.7071067811865476};
  vm::vec3d tA{-1.0, 0.0, 0.0};
  vm::vec3d tB{0.0, 0.0, -1.0};
  double sinPhi = 0.7071067811865476;

  vm::vec3d patchNormal{0.0, 0.0, 1.0};
  vm::vec3d patchOutwardTangent{1.0, 0.0, 0.0};

  double arcPerUnitRadius = vm::Cd::half_pi();
};

const mdl::BrushEdge* findMatchingBrushEdge(
  const mdl::Brush& brush, const vm::segment3d& seg)
{
  constexpr double EdgeMatchEps = 0.25;
  for (const auto* edge : brush.edges())
  {
    const vm::vec3d a = edge->firstVertex()->position();
    const vm::vec3d b = edge->secondVertex()->position();
    const bool matchFwd = vm::distance(a, seg.start()) <= EdgeMatchEps
                          && vm::distance(b, seg.end()) <= EdgeMatchEps;
    const bool matchRev = vm::distance(a, seg.end()) <= EdgeMatchEps
                          && vm::distance(b, seg.start()) <= EdgeMatchEps;
    if (matchFwd || matchRev)
    {
      return edge;
    }
  }
  return nullptr;
}

BevelDragFrame makeBrushDragFrame(
  const BevelBrushEdge& edge, const vm::vec3d& hitPoint)
{
  BevelDragFrame frame;
  const vm::vec3d a = edge.segment.start();
  const vm::vec3d b = edge.segment.end();
  const double segLen = vm::distance(a, b);
  frame.edgeDir = segLen > 1e-6 ? vm::normalize(b - a) : vm::vec3d{1.0, 0.0, 0.0};
  const double t0 = std::clamp(vm::dot(hitPoint - a, frame.edgeDir), 0.0, segLen);
  frame.grabPoint = a + frame.edgeDir * t0;

  if (!edge.brushNode)
  {
    return frame;
  }

  const auto& brush = edge.brushNode->brush();
  const mdl::BrushEdge* matched = findMatchingBrushEdge(brush, edge.segment);
  if (!matched || !matched->firstFace() || !matched->secondFace())
  {
    return frame;
  }

  const auto fAIdx = matched->firstFace()->payload();
  const auto fBIdx = matched->secondFace()->payload();
  if (!fAIdx || !fBIdx)
  {
    return frame;
  }

  const vm::vec3d nA = vm::normalize(brush.face(*fAIdx).normal());
  const vm::vec3d nB = vm::normalize(brush.face(*fBIdx).normal());
  const vm::vec3d bisSum = nA + nB;
  if (vm::dot(nA, nB) > 0.999 || vm::is_zero(bisSum, 1e-6))
  {
    return frame;
  }

  frame.hasFaceNormals = true;
  frame.nA = nA;
  frame.nB = nB;
  frame.uBis = vm::normalize(bisSum);

  const double cosPhi =
    std::clamp(std::sqrt(std::max(1e-4, 0.5 * (1.0 + vm::dot(nA, nB)))), 0.05, 0.999);
  frame.sinPhi = std::sqrt(std::max(1e-4, 1.0 - cosPhi * cosPhi));
  const double phi = std::acos(cosPhi);
  frame.arcPerUnitRadius = 2.0 * phi * (cosPhi / frame.sinPhi);

  vm::vec3d tA = vm::cross(nA, frame.edgeDir);
  tA = vm::is_zero(tA, 1e-6) ? -frame.uBis : vm::normalize(tA);
  if (vm::dot(tA, frame.uBis) > 0.0)
  {
    tA = -tA;
  }

  vm::vec3d tB = vm::cross(nB, frame.edgeDir);
  tB = vm::is_zero(tB, 1e-6) ? -frame.uBis : vm::normalize(tB);
  if (vm::dot(tB, frame.uBis) > 0.0)
  {
    tB = -tB;
  }

  frame.tA = tA;
  frame.tB = tB;
  return frame;
}

BevelDragFrame makePatchDragFrame(
  const BevelPatchEdge& patchEdge, const vm::vec3d& hitPoint)
{
  BevelDragFrame frame;
  frame.isPatch = true;
  frame.grabPoint = hitPoint;
  frame.arcPerUnitRadius = vm::Cd::half_pi();

  if (!patchEdge.patchNode)
  {
    return frame;
  }

  frame.patchNormal = mdl::patchDominantNormal(patchEdge.patchNode->patch());

  for (const auto& edgeInfo : mdl::openPatchOuterEdges(*patchEdge.patchNode))
  {
    if (edgeInfo.side != patchEdge.side)
    {
      continue;
    }
    if (!vm::is_zero(edgeInfo.avgOutwardTangent, 1e-6))
    {
      frame.patchOutwardTangent = vm::normalize(edgeInfo.avgOutwardTangent);
    }

    double bestDistSq = std::numeric_limits<double>::max();
    for (size_t i = 0u; i + 1u < edgeInfo.polyline.size(); ++i)
    {
      const vm::vec3d a = edgeInfo.polyline[i];
      const vm::vec3d b = edgeInfo.polyline[i + 1u];
      const vm::vec3d segVec = b - a;
      const double segLen = vm::length(segVec);
      if (segLen <= 1e-6)
      {
        continue;
      }
      const vm::vec3d dir = segVec / segLen;
      const double proj = std::clamp(vm::dot(hitPoint - a, dir), 0.0, segLen);
      const vm::vec3d closest = a + dir * proj;
      const double dSq = vm::squared_distance(hitPoint, closest);
      if (dSq < bestDistSq)
      {
        bestDistSq = dSq;
        frame.grabPoint = closest;
        frame.edgeDir = dir;
      }
    }
    break;
  }

  return frame;
}

std::optional<std::pair<double, vm::vec3d>> intersectRayWithPlane(
  const vm::ray3d& ray,
  const vm::vec3d& planeAnchor,
  const vm::vec3d& planeNormal,
  const bool allowBehindOrigin)
{
  const double denom = vm::dot(ray.direction, planeNormal);
  if (std::abs(denom) < 1e-9)
  {
    return std::nullopt;
  }
  const double s = vm::dot(planeAnchor - ray.origin, planeNormal) / denom;
  if (!std::isfinite(s) || (!allowBehindOrigin && s < -vm::Cd::almost_zero()))
  {
    return std::nullopt;
  }
  return std::pair{s, vm::point_at_distance(ray, s)};
}

vm::vec3d pullPlaneNormal(const vm::vec3d& edgeDir, const vm::vec3d& rayDir)
{
  if (std::abs(vm::dot(edgeDir, rayDir)) <= 0.95)
  {
    const vm::vec3d side = vm::cross(rayDir, edgeDir);
    const vm::vec3d pull = vm::cross(edgeDir, side);
    if (!vm::is_zero(pull, 1e-6))
    {
      return vm::normalize(pull);
    }
  }
  return rayDir;
}

double computeRawRadius(
  const BevelDragFrame& frame, const vm::ray3d& ray, const bool orthographic)
{
  const vm::vec3d rayDir =
    vm::is_zero(ray.direction, 1e-9) ? vm::vec3d{0.0, 0.0, -1.0} : vm::normalize(ray.direction);

  if (frame.isPatch)
  {
    const vm::vec3d planeN = std::abs(vm::dot(frame.patchNormal, rayDir)) >= GrazingSin
                               ? frame.patchNormal
                               : pullPlaneNormal(frame.edgeDir, rayDir);
    if (
      const auto hit =
        intersectRayWithPlane(ray, frame.grabPoint, planeN, orthographic))
    {
      return std::max(0.0, vm::dot(hit->second - frame.grabPoint, frame.patchOutwardTangent));
    }
    return 0.0;
  }

  if (frame.hasFaceNormals)
  {
    bool testedAnyFace = false;
    double bestDist = 0.0;
    double bestRayT = std::numeric_limits<double>::max();

    const auto testFace = [&](const vm::vec3d& faceNormal, const vm::vec3d& inwardTan) {
      if (vm::dot(faceNormal, rayDir) < -GrazingSin)
      {
        testedAnyFace = true;
        if (
          const auto hit =
            intersectRayWithPlane(ray, frame.grabPoint, faceNormal, orthographic))
        {
          const double d = vm::dot(hit->second - frame.grabPoint, inwardTan);
          if (d > 0.0 && hit->first < bestRayT)
          {
            bestRayT = hit->first;
            bestDist = d;
          }
        }
      }
    };

    testFace(frame.nA, frame.tA);
    testFace(frame.nB, frame.tB);

    if (testedAnyFace)
    {
      return bestDist;
    }

    // Grazing or 2D end-on fallback
    if (std::abs(vm::dot(frame.edgeDir, rayDir)) > 0.95)
    {
      if (
        const auto hit =
          intersectRayWithPlane(ray, frame.grabPoint, rayDir, orthographic))
      {
        return std::max(
          0.0, vm::dot(frame.grabPoint - hit->second, frame.uBis) / frame.sinPhi);
      }
      return 0.0;
    }

    const vm::vec3d planeN = pullPlaneNormal(frame.edgeDir, rayDir);
    if (
      const auto hit =
        intersectRayWithPlane(ray, frame.grabPoint, planeN, orthographic))
    {
      const vm::vec3d delta = hit->second - frame.grabPoint;
      const vm::vec3d w = delta - frame.edgeDir * vm::dot(delta, frame.edgeDir);
      return std::max(
        {0.0,
         vm::dot(w, frame.tA),
         vm::dot(w, frame.tB),
         -vm::dot(w, frame.uBis) / frame.sinPhi});
    }
    return 0.0;
  }

  const vm::vec3d planeN = pullPlaneNormal(frame.edgeDir, rayDir);
  if (
    const auto hit =
      intersectRayWithPlane(ray, frame.grabPoint, planeN, orthographic))
  {
    const vm::vec3d delta = hit->second - frame.grabPoint;
    const vm::vec3d w = delta - frame.edgeDir * vm::dot(delta, frame.edgeDir);
    return vm::length(w);
  }
  return 0.0;
}

double quantizeDragRadius(
  const double rawRadius, const bool snapToGrid, const double gridStep)
{
  if (!std::isfinite(rawRadius) || rawRadius <= 0.0)
  {
    return 0.0;
  }
  if (snapToGrid)
  {
    const double g = std::max(0.125, gridStep);
    return std::clamp(std::round(rawRadius / g) * g, 0.0, 4096.0);
  }
  return rawRadius < 0.25 ? 0.0 : std::clamp(rawRadius, 0.5, 4096.0);
}

int computeAutoSteps(
  const double radius, const double arcPerUnitRadius, const double gridStep)
{
  const double g = std::max(0.125, gridStep);
  if (radius <= g + 1e-4)
  {
    return BevelTool::MinSegments;
  }
  const double arcLength = radius * arcPerUnitRadius;
  const double targetFacetArc = 2.0 * g;
  const int rawSteps = static_cast<int>(std::round(arcLength / targetFacetArc));
  return std::clamp(rawSteps, BevelTool::MinSegments, BevelTool::MaxSegments);
}

class BevelGestureTracker : public GestureTracker
{
private:
  BevelTool& m_tool;
  BevelDragFrame m_frame;
  const gl::Camera* m_dragCamera = nullptr;
  vm::vec2f m_cursorPos{0.0f, 0.0f};
  double m_currentRadius = 0.0;
  double m_wheelRadiusOffset = 0.0;
  int m_autoSteps = BevelTool::MinSegments;
  int m_wheelStepOffset = 0;
  ScrollNotchAccumulator m_scrollAccumulator;

public:
  BevelGestureTracker(
    BevelTool& tool, BevelDragFrame frame, const InputState& inputState)
    : m_tool{tool}
    , m_frame{std::move(frame)}
    , m_dragCamera{&inputState.camera()}
    , m_cursorPos{inputState.mouseX(), inputState.mouseY()}
  {
    m_tool.beginDrag(BevelTool::MinSegments, 0.0);
  }

  bool needsPickResult() const override { return false; }

  bool update(const InputState& inputState) override
  {
    if (!m_tool.dragging())
    {
      return false;
    }

    m_cursorPos = vm::vec2f{inputState.mouseX(), inputState.mouseY()};

    const double rawRadius = computeRawRadius(
      m_frame, inputState.pickRay(), inputState.camera().orthographicProjection());
    const double dragRadius =
      quantizeDragRadius(rawRadius, m_tool.snapToGrid(), m_tool.gridStep());
    m_currentRadius = std::clamp(dragRadius + m_wheelRadiusOffset, 0.0, 4096.0);
    m_autoSteps =
      computeAutoSteps(m_currentRadius, m_frame.arcPerUnitRadius, m_tool.gridStep());

    const int effectiveSteps = std::clamp(
      m_autoSteps + m_wheelStepOffset, BevelTool::MinSegments, BevelTool::MaxSegments);
    m_tool.updateDrag(effectiveSteps, m_currentRadius);
    return true;
  }

  void mouseScroll(const InputState& inputState) override
  {
    if (!m_tool.dragging())
    {
      return;
    }

    const int notchDelta = m_scrollAccumulator.consume(inputState);
    if (notchDelta == 0)
    {
      return;
    }

    if (inputState.modifierKeysDown(ModifierKeys::Shift))
    {
      const double step = std::max(1.0, m_tool.gridStep());
      const double nextRadius = std::clamp(
        m_currentRadius + static_cast<double>(notchDelta) * step, 0.0, 4096.0);
      m_wheelRadiusOffset += nextRadius - m_currentRadius;
      m_currentRadius = nextRadius;
      m_autoSteps =
        computeAutoSteps(m_currentRadius, m_frame.arcPerUnitRadius, m_tool.gridStep());
      const int effectiveSteps = std::clamp(
        m_autoSteps + m_wheelStepOffset, BevelTool::MinSegments, BevelTool::MaxSegments);
      m_tool.updateDrag(effectiveSteps, m_currentRadius);
      return;
    }

    const int curSteps = std::clamp(
      m_autoSteps + m_wheelStepOffset, BevelTool::MinSegments, BevelTool::MaxSegments);
    const int baseSteps =
      (notchDelta < 0 && m_tool.hasPreview())
        ? std::min(curSteps, m_tool.previewSegments())
        : curSteps;
    const int nextSteps =
      std::clamp(baseSteps + notchDelta, BevelTool::MinSegments, BevelTool::MaxSegments);
    m_wheelStepOffset = nextSteps - m_autoSteps;
    m_tool.updateDrag(nextSteps, m_currentRadius);
  }

  void end(const InputState&) override
  {
    if (m_tool.dragging())
    {
      m_tool.endDrag();
    }
  }

  void cancel() override { m_tool.cancelDrag(); }

  void render(
    const InputState&,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) const override
  {
    if (!m_tool.dragging())
    {
      return;
    }

    auto label = gl::AttrString{};
    if (m_tool.previewFailed())
    {
      label.appendLeftJustified("Bevel");
      label.appendLeftJustified("no bevel here");
    }
    else
    {
      const int shownSteps =
        m_tool.hasPreview() ? m_tool.previewSegments() : m_tool.dragSegments();
      const double shownRadius =
        m_tool.hasPreview() ? m_tool.previewRadius() : m_tool.dragRadius();
      label.appendLeftJustified(fmt::format("Steps: {}", shownSteps));
      label.appendLeftJustified(fmt::format(
        "Radius: {:.1f} u{}",
        shownRadius,
        m_tool.snapToGrid() ? " [Grid]" : ""));
    }

    renderCursorOverlay(renderContext, renderBatch, m_dragCamera, m_cursorPos, label);
  }
};

class ShiftQuickApplyTracker : public GestureTracker
{
public:
  using Target = std::variant<std::monostate, BevelBrushEdge, BevelPatchEdge>;

private:
  BevelTool& m_tool;
  Target m_target;
  float m_startMouseX = 0.0f;
  float m_startMouseY = 0.0f;
  float m_maxMovePx = 0.0f;

public:
  ShiftQuickApplyTracker(
    BevelTool& tool, Target target, const InputState& inputState)
    : m_tool{tool}
    , m_target{std::move(target)}
    , m_startMouseX{inputState.mouseX()}
    , m_startMouseY{inputState.mouseY()}
  {
  }

  bool needsPickResult() const override { return false; }

  bool update(const InputState& inputState) override
  {
    const float dist = std::hypot(
      inputState.mouseX() - m_startMouseX, inputState.mouseY() - m_startMouseY);
    m_maxMovePx = std::max(m_maxMovePx, dist);
    return true;
  }

  void end(const InputState&) override
  {
    if (m_maxMovePx > 12.0f)
    {
      return;
    }
    if (const auto* brushEdge = std::get_if<BevelBrushEdge>(&m_target))
    {
      m_tool.applyPreloadedBevelToEdge(*brushEdge);
    }
    else if (const auto* patchEdge = std::get_if<BevelPatchEdge>(&m_target))
    {
      m_tool.applyPreloadedBevelToPatchEdge(*patchEdge);
    }
  }

  void cancel() override {}
};

} // namespace

BevelToolController::BevelToolController(BevelTool& tool)
  : m_tool{tool}
{
}

BevelToolController::~BevelToolController() = default;

Tool& BevelToolController::tool()
{
  return m_tool;
}

const Tool& BevelToolController::tool() const
{
  return m_tool;
}

void BevelToolController::pick(const InputState& inputState, mdl::PickResult& pickResult)
{
  if (m_tool.dragging())
  {
    return;
  }
  if (const auto hit = m_tool.pickEdge(
        inputState.pickRay(),
        inputState.camera(),
        static_cast<double>(pref(Preferences::HandleRadius))))
  {
    pickResult.addHit(*hit);
  }
}

bool BevelToolController::mouseClick(const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return false;
  }

  const bool quickApply = inputState.modifierKeysPressed(ModifierKeys::Shift);
  const bool toggle = inputState.modifierKeysPressed(ModifierKeys::CtrlCmd);
  if (!quickApply && !toggle && !inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return false;
  }

  using namespace mdl::HitFilters;
  const auto& hit = inputState.pickResult().first(
    type(BevelTool::BrushEdgeHitType | BevelTool::PatchEdgeHitType));

  if (quickApply)
  {
    if (hit.isMatch())
    {
      if (hit.hasType(BevelTool::BrushEdgeHitType))
      {
        m_tool.applyPreloadedBevelToEdge(hit.target<BevelBrushEdge>());
      }
      else if (hit.hasType(BevelTool::PatchEdgeHitType))
      {
        m_tool.applyPreloadedBevelToPatchEdge(hit.target<BevelPatchEdge>());
      }
    }
    // Always consume Shift+click so SelectionTool never switches selection to faces.
    return true;
  }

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
        if (m_tool.hasSelectedEdges() || m_tool.hasPreview() || m_tool.previewFailed())
        {
          m_tool.clearSelection();
        }
        return false;
      }
      if (m_tool.hasSelectedEdges() || m_tool.hasPreview() || m_tool.previewFailed())
      {
        m_tool.clearSelection();
        return true;
      }
      return false;
    }
    return true;
  }

  if (hit.hasType(BevelTool::BrushEdgeHitType))
  {
    const auto& edge = hit.target<BevelBrushEdge>();
    m_tool.selectEdge(edge.brushNode, edge.segment, toggle);
    return true;
  }

  if (hit.hasType(BevelTool::PatchEdgeHitType))
  {
    const auto& patchEdge = hit.target<BevelPatchEdge>();
    m_tool.selectPatchEdge(patchEdge.patchNode, patchEdge.side, toggle);
    return true;
  }

  return false;
}

bool BevelToolController::mouseDoubleClick(const InputState& inputState)
{
  if (
    inputState.mouseButtonsPressed(MouseButtons::Left)
    && inputState.modifierKeysPressed(ModifierKeys::Shift))
  {
    return mouseClick(inputState);
  }
  return false;
}

bool BevelToolController::consumeMouseScroll(const InputState& inputState)
{
  if (!m_tool.active() || m_tool.dragging() || !hasScrollInput(inputState))
  {
    return false;
  }

  if (inputState.modifierKeysPressed(ModifierKeys::Shift))
  {
    const int delta = m_scrollAccumulator.consume(inputState);
    if (delta != 0)
    {
      const double step = std::max(1.0, m_tool.gridStep());
      m_tool.setRadius(
        std::clamp(m_tool.radius() + static_cast<double>(delta) * step, 0.0, 4096.0));
      if (
        m_tool.hasSelectedEdges() && !m_tool.hasPreview() && !m_tool.previewFailed()
        && m_tool.radius() > 1e-4)
      {
        m_tool.updatePreview();
      }
    }
    return true;
  }

  if (inputState.modifierKeysPressed(ModifierKeys::None) && m_tool.hasSelectedEdges())
  {
    const int delta = m_scrollAccumulator.consume(inputState);
    if (delta != 0)
    {
      m_tool.setSegments(m_tool.segments() + delta);
      if (!m_tool.hasPreview() && !m_tool.previewFailed() && m_tool.radius() > 1e-4)
      {
        m_tool.updatePreview();
      }
    }
    return true;
  }

  return false;
}

std::unique_ptr<GestureTracker> BevelToolController::acceptMouseDrag(
  const InputState& inputState)
{
  if (
    !inputState.mouseButtonsPressed(MouseButtons::Left)
    || inputState.modifierKeysDown(ModifierKeys::CtrlCmd)
    || inputState.modifierKeysDown(ModifierKeys::Alt))
  {
    return nullptr;
  }

  using namespace mdl::HitFilters;
  const auto& hit = inputState.pickResult().first(
    type(BevelTool::BrushEdgeHitType | BevelTool::PatchEdgeHitType));

  if (m_tool.applies() && inputState.modifierKeysPressed(ModifierKeys::Shift))
  {
    if (hit.isMatch())
    {
      if (hit.hasType(BevelTool::BrushEdgeHitType))
      {
        return std::make_unique<ShiftQuickApplyTracker>(
          m_tool, hit.target<BevelBrushEdge>(), inputState);
      }
      if (hit.hasType(BevelTool::PatchEdgeHitType))
      {
        return std::make_unique<ShiftQuickApplyTracker>(
          m_tool, hit.target<BevelPatchEdge>(), inputState);
      }
    }
    return std::make_unique<ShiftQuickApplyTracker>(
      m_tool, std::monostate{}, inputState);
  }

  if (!inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return nullptr;
  }

  if (!hit.isMatch())
  {
    return nullptr;
  }

  BevelDragFrame frame;
  if (hit.hasType(BevelTool::BrushEdgeHitType))
  {
    const auto& edge = hit.target<BevelBrushEdge>();
    if (!m_tool.isEdgeSelected(edge.brushNode, edge.segment))
    {
      m_tool.selectEdge(edge.brushNode, edge.segment, false);
    }
    frame = makeBrushDragFrame(edge, hit.hitPoint());
  }
  else if (hit.hasType(BevelTool::PatchEdgeHitType))
  {
    const auto& patchEdge = hit.target<BevelPatchEdge>();
    if (!m_tool.isPatchEdgeSelected(patchEdge.patchNode, patchEdge.side))
    {
      m_tool.selectPatchEdge(patchEdge.patchNode, patchEdge.side, false);
    }
    frame = makePatchDragFrame(patchEdge, hit.hitPoint());
  }

  if (!m_tool.hasSelectedEdges())
  {
    return nullptr;
  }

  return std::make_unique<BevelGestureTracker>(m_tool, std::move(frame), inputState);
}

void BevelToolController::setRenderOptions(
  const InputState&, render::RenderContext& renderContext) const
{
  if (m_tool.hideOriginalSelectionForPreview())
  {
    renderContext.setHideSelection();
  }
}

void BevelToolController::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  m_tool.render(renderContext, renderBatch, inputState.pickResult());
}

bool BevelToolController::cancel()
{
  return m_tool.cancel();
}

} // namespace tb::ui
