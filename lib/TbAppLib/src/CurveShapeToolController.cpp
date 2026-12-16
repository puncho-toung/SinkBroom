/*
 Copyright (C) 2026 TrenchBroom contributors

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

#include "ui/CurveShapeToolController.h"

#include "base/Color.h"
#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/PickResult.h"
#include "prefs/Preferences.h"
#include "render/RenderService.h"
#include "ui/CurveShapeTool.h"
#include "ui/GestureTracker.h"
#include "ui/HandleDragTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "vm/bbox.h"
#include "vm/intersection.h"
#include "vm/line.h"
#include "vm/plane.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace tb::ui
{
namespace
{

constexpr double EdgePickRadiusScale2D = 1.5;
constexpr double EdgePickRadiusScale3D = 2.0;
constexpr double MaxEmptySpaceClickDistance = 8192.0;

struct ResolvedPoint
{
  vm::vec3d point;
  vm::plane3d plane;
};

struct Resolve3DResult
{
  std::optional<ResolvedPoint> resolved;
  bool tooFarEmptySpace = false;
};

vm::plane3d workingPlane2D(const CurveShapeTool& tool, const gl::Camera& camera)
{
  if (const auto& lockedPlane = tool.plane())
  {
    return *lockedPlane;
  }

  // Flip camera direction so normal points toward the 2D camera (+Z in XY, -Y in XZ, +X in YZ)
  const auto normal = -vm::vec3d{vm::get_abs_max_component_axis(camera.direction())};
  const auto anchor = tool.document().map().referenceBounds().center();
  return vm::plane3d{tool.grid().snap(anchor), normal};
}

std::optional<ResolvedPoint> resolvePoint2D(
  const CurveShapeTool& tool, const InputState& inputState)
{
  const auto plane = workingPlane2D(tool, inputState.camera());
  if (const auto t = vm::intersect_ray_plane(inputState.pickRay(), plane))
  {
    const auto hitPt = vm::point_at_distance(inputState.pickRay(), *t);
    const auto snapped = tool.grid().snap(hitPt, plane);
    return ResolvedPoint{snapped, plane};
  }
  return std::nullopt;
}

Resolve3DResult resolvePoint3D(const CurveShapeTool& tool, const InputState& inputState)
{
  if (const auto& lockedPlane = tool.plane())
  {
    if (const auto t = vm::intersect_ray_plane(inputState.pickRay(), *lockedPlane))
    {
      const auto hitPt = vm::point_at_distance(inputState.pickRay(), *t);
      const auto snapped = tool.grid().snap(hitPt, *lockedPlane);
      return Resolve3DResult{ResolvedPoint{snapped, *lockedPlane}, false};
    }
    return Resolve3DResult{std::nullopt, false};
  }

  using namespace mdl::HitFilters;
  const auto& hit = inputState.pickResult().first(type(mdl::BrushNode::BrushHitType));
  if (const auto faceHandle = mdl::hitToFaceHandle(hit))
  {
    const auto plane = faceHandle->face().boundary();
    const auto snapped = tool.grid().snap(hit.hitPoint(), plane);
    return Resolve3DResult{ResolvedPoint{snapped, plane}, false};
  }

  // Fallback horizontal plane when clicking empty space in 3D
  const auto& map = tool.document().map();
  const auto anchor = map.selectionBounds() ? map.selectionBounds()->center()
                                            : map.referenceBounds().center();
  const auto plane = vm::horizontal_plane(tool.grid().snap(anchor));
  if (const auto t = vm::intersect_ray_plane(inputState.pickRay(), plane))
  {
    const auto hitPt = vm::point_at_distance(inputState.pickRay(), *t);
    const auto cameraPos = vm::vec3d{inputState.camera().position()};
    if (vm::distance(cameraPos, hitPt) > MaxEmptySpaceClickDistance)
    {
      return Resolve3DResult{std::nullopt, true};
    }
    const auto snapped = tool.grid().snap(hitPt, plane);
    return Resolve3DResult{ResolvedPoint{snapped, plane}, false};
  }
  return Resolve3DResult{std::nullopt, true};
}

bool isClosingHit(
  const CurveShapeTool& tool, const InputState& inputState, const vm::vec3d& snapped)
{
  if (tool.closed() || tool.points().size() < 3u)
  {
    return false;
  }

  const auto& p0 = tool.points().front();
  if (vm::squared_distance(snapped, p0) < 1e-12)
  {
    return true;
  }

  const double handleRadius = static_cast<double>(pref(Preferences::HandleRadius));
  return inputState.camera()
    .pickPointHandle(inputState.pickRay(), p0, handleRadius * 1.5)
    .has_value();
}

std::optional<vm::vec3d> pickCurveEdge(
  const CurveShapeTool& tool, const InputState& inputState, const double radiusScale)
{
  const auto& pts = tool.points();
  if (pts.size() < 2u)
  {
    return std::nullopt;
  }

  const double handleRadius = static_cast<double>(pref(Preferences::HandleRadius));
  const double pickRadius = handleRadius * radiusScale;
  const size_t segCount = tool.closed() ? pts.size() : (pts.size() - 1u);

  double bestDist = std::numeric_limits<double>::max();
  std::optional<vm::vec3d> bestHit;

  const auto testSegments = [&](const vm::vec3d& offset) {
    for (size_t i = 0u; i < segCount; ++i)
    {
      const auto a = pts[i] + offset;
      const auto b = pts[(i + 1u) % pts.size()] + offset;
      if (
        const auto dist = inputState.camera().pickLineSegmentHandle(
          inputState.pickRay(), vm::segment3d{a, b}, pickRadius))
      {
        if (*dist < bestDist)
        {
          bestDist = *dist;
          bestHit = vm::point_at_distance(inputState.pickRay(), *dist);
        }
      }
    }
  };

  testSegments(vm::vec3d::zero());
  if (tool.isExtruded() && tool.plane().has_value())
  {
    const auto normal = vm::normalize(tool.plane()->normal);
    testSegments(tool.extrudeHeight() * normal);
  }

  return bestHit;
}

bool computeShiftHoverBand(
  const CurveShapeTool& tool, const InputState& inputState, const double radiusScale)
{
  return inputState.modifierKeysDown(ModifierKeys::Shift) && tool.points().size() >= 2u
         && (tool.pickFlatBand(inputState.pickRay()).has_value()
             || pickCurveEdge(tool, inputState, radiusScale).has_value());
}

class ExtrudeCurveDelegate : public HandleDragTrackerDelegate
{
private:
  CurveShapeTool& m_tool;
  vm::vec3d m_normal;
  double m_initialHeight;
  double m_lastHeight;

public:
  ExtrudeCurveDelegate(CurveShapeTool& tool, const vm::vec3d& normal)
    : m_tool{tool}
    , m_normal{vm::normalize(normal)}
    , m_initialHeight{tool.extrudeHeight()}
    , m_lastHeight{tool.extrudeHeight()}
  {
  }

  bool needsPickResult() const override { return false; }

  HandlePositionProposer start(
    const InputState&,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    const auto line = vm::line3d{initialHandlePosition, m_normal};
    return makeHandlePositionProposer(
      makeLineHandlePicker(line, handleOffset),
      makeRelativeLineHandleSnapper(m_tool.grid(), line));
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const double delta =
      vm::dot(proposedHandlePosition - dragState.initialHandlePosition, m_normal);
    const auto& grid = m_tool.grid();
    const double rawHeight = m_initialHeight + delta;
    const double nextHeight = grid.snap() ? grid.snap(rawHeight) : rawHeight;
    if (std::abs(nextHeight - m_lastHeight) > 1e-6)
    {
      m_lastHeight = nextHeight;
      m_tool.setExtrudeHeightPreview(nextHeight);
    }
    return DragStatus::Continue;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.commitExtrudeHeight(m_initialHeight, m_tool.extrudeHeight());
  }

  void cancel(const DragState&) override
  {
    m_tool.setExtrudeHeightPreview(m_initialHeight);
  }
};

class FaceOnExtrudeCurveTracker : public GestureTracker
{
private:
  CurveShapeTool& m_tool;
  double m_initialHeight;
  double m_lastHeight;
  float m_startMouseY;
  vm::vec3d m_anchor;

public:
  FaceOnExtrudeCurveTracker(
    CurveShapeTool& tool, const float startMouseY, const vm::vec3d& anchor)
    : m_tool{tool}
    , m_initialHeight{tool.extrudeHeight()}
    , m_lastHeight{tool.extrudeHeight()}
    , m_startMouseY{startMouseY}
    , m_anchor{anchor}
  {
  }

  bool update(const InputState& inputState) override
  {
    const double worldPerPixel = static_cast<double>(
      inputState.camera().perspectiveScalingFactor(vm::vec3f{m_anchor}));
    const double deltaWorld =
      static_cast<double>(m_startMouseY - inputState.mouseY()) * worldPerPixel;
    const auto& grid = m_tool.grid();
    const double rawHeight = m_initialHeight + deltaWorld;
    const double nextHeight = grid.snap() ? grid.snap(rawHeight) : rawHeight;
    if (std::abs(nextHeight - m_lastHeight) > 1e-6)
    {
      m_lastHeight = nextHeight;
      m_tool.setExtrudeHeightPreview(nextHeight);
    }
    return true;
  }

  void end(const InputState&) override
  {
    m_tool.commitExtrudeHeight(m_initialHeight, m_tool.extrudeHeight());
  }

  void cancel() override { m_tool.setExtrudeHeightPreview(m_initialHeight); }

  bool needsPickResult() const override { return false; }
};

bool cancelCurveTool(CurveShapeTool& tool, const bool isActive)
{
  if (!isActive)
  {
    return false;
  }

  if (tool.resetExtrudeHeight())
  {
    return true;
  }

  if (tool.removeLastPoint())
  {
    return true;
  }

  return false;
}

void renderCurveTool(
  CurveShapeTool& tool,
  const InputState& inputState,
  const std::optional<vm::vec3d>& hoverPoint,
  const bool hoveringStartPoint,
  const bool shiftHoverBand,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  tool.render(renderContext, renderBatch);

  auto renderService = render::RenderService{renderContext, renderBatch};

  const auto& points = tool.points();
  const auto& band = tool.bandGeometry();
  const double extrudeHeight = tool.extrudeHeight();
  const bool isExtruded = tool.isExtruded();
  const bool shiftHover =
    shiftHoverBand && inputState.modifierKeysDown(ModifierKeys::Shift)
    && points.size() >= 2u;

  // Draw the flat band polygons around the line before (and subtly during) extrusion
  if (!band.polygons3D.empty())
  {
    const float fillAlpha =
      isExtruded ? (shiftHover ? 0.35f : 0.10f) : (shiftHover ? 0.45f : 0.22f);
    const auto fillColor = RgbaF{pref(Preferences::HandleColor).to<RgbF>(), fillAlpha};
    const auto outlineColor = pref(Preferences::SelectedEdgeColor);

    for (const auto& poly3D : band.polygons3D)
    {
      if (poly3D.size() < 3u)
      {
        continue;
      }

      auto pos3f = std::vector<vm::vec3f>{};
      pos3f.reserve(poly3D.size());
      for (const auto& p : poly3D)
      {
        pos3f.push_back(vm::vec3f{p});
      }

      renderService.setForegroundColor(fillColor);
      renderService.renderFilledPolygon(pos3f);
      std::reverse(pos3f.begin(), pos3f.end());
      renderService.renderFilledPolygon(pos3f);

      renderService.setForegroundColor(outlineColor);
      renderService.setLineWidth(1.5f);
      renderService.renderPolygonOutline(pos3f);
    }
  }

  // Draw centerline and vertex handles
  if (!points.empty())
  {
    auto strip = std::vector<vm::vec3f>{};
    strip.reserve(points.size() + (tool.closed() ? 1u : 0u));
    for (const auto& p : points)
    {
      strip.push_back(vm::vec3f{p});
    }
    if (tool.closed() && points.size() >= 3u)
    {
      strip.push_back(vm::vec3f{points.front()});
    }

    renderService.setForegroundColor(pref(Preferences::HandleColor));
    renderService.setLineWidth(2.0f);
    if (strip.size() >= 2u)
    {
      renderService.renderLineStrip(strip);
    }

    if (!tool.closed() && hoverPoint)
    {
      renderService.setForegroundColor(
        RgbaF{pref(Preferences::HandleColor).to<RgbF>(), 0.65f});
      renderService.setLineWidth(1.0f);
      renderService.renderLine(vm::vec3f{points.back()}, vm::vec3f{*hoverPoint});
    }

    renderService.setForegroundColor(pref(Preferences::HandleColor));
    for (size_t i = 0u; i < points.size(); ++i)
    {
      if (i == 0u && hoveringStartPoint && !tool.closed() && points.size() >= 3u)
      {
        renderService.renderHandleHighlight(vm::vec3f{points[i]});
      }
      else
      {
        renderService.renderHandle(vm::vec3f{points[i]});
      }
    }
  }

  // Heads-up text
  const auto& params = tool.parameters();
  const auto styleText =
    params.cornerStyle == CurveCornerStyle::Square
      ? std::string{"Square"}
      : fmt::format("Rounded ({}/90 deg)", params.facesPer90);

  std::string headsUp;
  if (points.size() < 2u)
  {
    if (points.empty() && tool.farClickHint())
    {
      headsUp = fmt::format(
        "Curve Shape: click nearer or on a brush (W {:.1f}, {})",
        params.width,
        styleText);
    }
    else
    {
      headsUp = fmt::format(
        "Curve Shape (W {:.1f}, {}) | Click to place points", params.width, styleText);
    }
  }
  else if (!isExtruded)
  {
    if (tool.needsExtrudeHint())
    {
      headsUp = fmt::format(
        "Curve Shape: Shift+Drag to extrude height before Enter ({} pieces, W {:.1f})",
        band.polygons2D.size(),
        params.width);
    }
    else
    {
      headsUp = fmt::format(
        "Curve Shape ({} pts, {} pieces, W {:.1f}, {}) | Shift+Drag: Extrude, Esc: Undo point",
        points.size(),
        band.polygons2D.size(),
        params.width,
        styleText);
    }
  }
  else
  {
    const size_t skipped = tool.skippedBrushCount();
    if (skipped > 0u)
    {
      headsUp = fmt::format(
        "Curve Shape (H {:.1f}, {} brushes, {} invalid piece{} skipped) | Enter: Create, "
        "Shift+Drag: Height, Esc: Flat",
        extrudeHeight,
        tool.builtBrushCount(),
        skipped,
        skipped == 1u ? "" : "s");
    }
    else
    {
      headsUp = fmt::format(
        "Curve Shape (H {:.1f}, {} brushes, W {:.1f}) | Enter: Create, Shift+Drag: Height, "
        "Esc: Flat",
        extrudeHeight,
        tool.builtBrushCount(),
        params.width);
    }
  }

  renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
  renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
  renderService.renderHeadsUp(headsUp);
}

} // namespace

CurveShapeToolController2D::CurveShapeToolController2D(CurveShapeTool& tool)
  : m_tool{tool}
{
  m_notifierConnection +=
    m_tool.toolActivatedNotifier.connect([this](Tool&) { resetHoverState(); });
  m_notifierConnection +=
    m_tool.toolDeactivatedNotifier.connect([this](Tool&) { resetHoverState(); });
  m_notifierConnection +=
    m_tool.undoStateDidChangeNotifier.connect([this]() { syncHoverStateFromTool(); });
}

Tool& CurveShapeToolController2D::tool()
{
  return m_tool;
}

const Tool& CurveShapeToolController2D::tool() const
{
  return m_tool;
}

const std::optional<vm::vec3d>& CurveShapeToolController2D::hoverPoint() const
{
  return m_hoverPoint;
}

bool CurveShapeToolController2D::hoveringStartPoint() const
{
  return m_hoveringStartPoint;
}

bool CurveShapeToolController2D::shiftHoverBand() const
{
  return m_shiftHoverBand;
}

void CurveShapeToolController2D::modifierKeyChange(const InputState& inputState)
{
  const bool nextShiftHover =
    computeShiftHoverBand(m_tool, inputState, EdgePickRadiusScale2D);
  if (nextShiftHover != m_shiftHoverBand)
  {
    m_shiftHoverBand = nextShiftHover;
    refreshViews();
  }
}

void CurveShapeToolController2D::mouseMove(const InputState& inputState)
{
  std::optional<vm::vec3d> nextHover;
  bool nextHoverStart = false;
  if (!m_tool.closed())
  {
    if (const auto resolved = resolvePoint2D(m_tool, inputState))
    {
      nextHover = resolved->point;
      nextHoverStart = isClosingHit(m_tool, inputState, resolved->point);
    }
  }

  const bool nextShiftHover =
    computeShiftHoverBand(m_tool, inputState, EdgePickRadiusScale2D);

  if (
    nextHover != m_hoverPoint || nextHoverStart != m_hoveringStartPoint
    || nextShiftHover != m_shiftHoverBand)
  {
    m_hoverPoint = nextHover;
    m_hoveringStartPoint = nextHoverStart;
    m_shiftHoverBand = nextShiftHover;
    refreshViews();
  }
}

bool CurveShapeToolController2D::mouseClick(const InputState& inputState)
{
  if (
    !inputState.mouseButtonsPressed(MouseButtons::Left)
    || !inputState.checkModifierKeys(
      ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::No))
  {
    return false;
  }

  if (m_tool.closed())
  {
    return false;
  }

  if (const auto resolved = resolvePoint2D(m_tool, inputState))
  {
    if (isClosingHit(m_tool, inputState, resolved->point))
    {
      return m_tool.closeCurve();
    }
    return m_tool.addPoint(resolved->point, resolved->plane);
  }
  return false;
}

std::unique_ptr<GestureTracker> CurveShapeToolController2D::acceptMouseDrag(
  const InputState& inputState)
{
  if (
    !inputState.mouseButtonsPressed(MouseButtons::Left)
    || !inputState.modifierKeysPressed(ModifierKeys::Shift))
  {
    return nullptr;
  }

  if (m_tool.points().size() < 2u || !m_tool.plane().has_value())
  {
    return nullptr;
  }

  const auto normal = vm::normalize(m_tool.plane()->normal);
  const double viewDot =
    std::abs(vm::dot(normal, vm::vec3d{inputState.camera().direction()}));

  auto hitPt = m_tool.pickFlatBand(inputState.pickRay());
  if (!hitPt)
  {
    hitPt = pickCurveEdge(m_tool, inputState, EdgePickRadiusScale2D);
  }
  if (!hitPt)
  {
    return nullptr;
  }

  if (viewDot < 0.95)
  {
    return createHandleDragTracker(
      ExtrudeCurveDelegate{m_tool, normal}, inputState, *hitPt, *hitPt);
  }

  return std::make_unique<FaceOnExtrudeCurveTracker>(
    m_tool, inputState.mouseY(), *hitPt);
}

void CurveShapeToolController2D::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  renderCurveTool(
    m_tool,
    inputState,
    m_hoverPoint,
    m_hoveringStartPoint,
    m_shiftHoverBand,
    renderContext,
    renderBatch);
}

bool CurveShapeToolController2D::cancel()
{
  return cancelCurveTool(m_tool, toolActive());
}

void CurveShapeToolController2D::resetHoverState()
{
  m_hoverPoint.reset();
  m_hoveringStartPoint = false;
  m_shiftHoverBand = false;
}

void CurveShapeToolController2D::syncHoverStateFromTool()
{
  if (m_tool.points().empty())
  {
    resetHoverState();
    return;
  }
  if (m_tool.closed())
  {
    m_hoverPoint.reset();
    m_hoveringStartPoint = false;
  }
  else if (m_tool.points().size() < 3u)
  {
    m_hoveringStartPoint = false;
  }
  if (m_tool.points().size() < 2u)
  {
    m_shiftHoverBand = false;
  }
}

CurveShapeToolController3D::CurveShapeToolController3D(CurveShapeTool& tool)
  : m_tool{tool}
{
  m_notifierConnection +=
    m_tool.toolActivatedNotifier.connect([this](Tool&) { resetHoverState(); });
  m_notifierConnection +=
    m_tool.toolDeactivatedNotifier.connect([this](Tool&) { resetHoverState(); });
  m_notifierConnection +=
    m_tool.undoStateDidChangeNotifier.connect([this]() { syncHoverStateFromTool(); });
}

Tool& CurveShapeToolController3D::tool()
{
  return m_tool;
}

const Tool& CurveShapeToolController3D::tool() const
{
  return m_tool;
}

const std::optional<vm::vec3d>& CurveShapeToolController3D::hoverPoint() const
{
  return m_hoverPoint;
}

bool CurveShapeToolController3D::hoveringStartPoint() const
{
  return m_hoveringStartPoint;
}

bool CurveShapeToolController3D::shiftHoverBand() const
{
  return m_shiftHoverBand;
}

void CurveShapeToolController3D::modifierKeyChange(const InputState& inputState)
{
  const bool nextShiftHover =
    computeShiftHoverBand(m_tool, inputState, EdgePickRadiusScale3D);
  if (nextShiftHover != m_shiftHoverBand)
  {
    m_shiftHoverBand = nextShiftHover;
    refreshViews();
  }
}

void CurveShapeToolController3D::mouseMove(const InputState& inputState)
{
  std::optional<vm::vec3d> nextHover;
  bool nextHoverStart = false;
  if (!m_tool.closed())
  {
    if (const auto res = resolvePoint3D(m_tool, inputState); res.resolved)
    {
      nextHover = res.resolved->point;
      nextHoverStart = isClosingHit(m_tool, inputState, res.resolved->point);
    }
  }

  const bool nextShiftHover =
    computeShiftHoverBand(m_tool, inputState, EdgePickRadiusScale3D);

  if (
    nextHover != m_hoverPoint || nextHoverStart != m_hoveringStartPoint
    || nextShiftHover != m_shiftHoverBand)
  {
    m_hoverPoint = nextHover;
    m_hoveringStartPoint = nextHoverStart;
    m_shiftHoverBand = nextShiftHover;
    refreshViews();
  }
}

bool CurveShapeToolController3D::mouseClick(const InputState& inputState)
{
  if (
    !inputState.mouseButtonsPressed(MouseButtons::Left)
    || !inputState.checkModifierKeys(
      ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::No))
  {
    return false;
  }

  if (m_tool.closed())
  {
    return false;
  }

  const auto res = resolvePoint3D(m_tool, inputState);
  if (res.resolved)
  {
    m_tool.setFarClickHint(false);
    if (isClosingHit(m_tool, inputState, res.resolved->point))
    {
      return m_tool.closeCurve();
    }
    return m_tool.addPoint(res.resolved->point, res.resolved->plane);
  }
  if (res.tooFarEmptySpace)
  {
    m_tool.setFarClickHint(true);
  }
  return false;
}

std::unique_ptr<GestureTracker> CurveShapeToolController3D::acceptMouseDrag(
  const InputState& inputState)
{
  if (
    !inputState.mouseButtonsPressed(MouseButtons::Left)
    || !inputState.modifierKeysPressed(ModifierKeys::Shift))
  {
    return nullptr;
  }

  if (m_tool.points().size() < 2u || !m_tool.plane().has_value())
  {
    return nullptr;
  }

  auto hitPt = m_tool.pickFlatBand(inputState.pickRay());
  if (!hitPt)
  {
    hitPt = pickCurveEdge(m_tool, inputState, EdgePickRadiusScale3D);
  }
  if (!hitPt)
  {
    return nullptr;
  }

  const auto normal = vm::normalize(m_tool.plane()->normal);
  const double viewDot =
    std::abs(vm::dot(normal, vm::vec3d{inputState.camera().direction()}));

  if (viewDot < 0.95)
  {
    return createHandleDragTracker(
      ExtrudeCurveDelegate{m_tool, normal}, inputState, *hitPt, *hitPt);
  }

  return std::make_unique<FaceOnExtrudeCurveTracker>(
    m_tool, inputState.mouseY(), *hitPt);
}

void CurveShapeToolController3D::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  renderCurveTool(
    m_tool,
    inputState,
    m_hoverPoint,
    m_hoveringStartPoint,
    m_shiftHoverBand,
    renderContext,
    renderBatch);
}

bool CurveShapeToolController3D::cancel()
{
  return cancelCurveTool(m_tool, toolActive());
}

void CurveShapeToolController3D::resetHoverState()
{
  m_hoverPoint.reset();
  m_hoveringStartPoint = false;
  m_shiftHoverBand = false;
}

void CurveShapeToolController3D::syncHoverStateFromTool()
{
  if (m_tool.points().empty())
  {
    resetHoverState();
    return;
  }
  if (m_tool.closed())
  {
    m_hoverPoint.reset();
    m_hoveringStartPoint = false;
  }
  else if (m_tool.points().size() < 3u)
  {
    m_hoveringStartPoint = false;
  }
  if (m_tool.points().size() < 2u)
  {
    m_shiftHoverBand = false;
  }
}

} // namespace tb::ui
