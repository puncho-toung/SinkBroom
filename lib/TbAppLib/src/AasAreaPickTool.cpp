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

#include "ui/AasAreaPickTool.h"

#include "gl/Camera.h"
#include "mdl/AasAreaEdit.h"
#include "mdl/AasOverlay.h"
#include "mdl/Map.h"
#include "mdl/Map_Picking.h"
#include "mdl/NodeTree.h"
#include "mdl/PickResult.h"
#include "mdl/WorldNode.h"
#include "render/AasOverlayRenderer.h"
#include "ui/AasEdgePickTool.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/Lasso.h"
#include "ui/MapDocument.h"

#include "vm/intersection.h"
#include "vm/plane.h"
#include "vm/ray.h"
#include "vm/vec.h"

#include <algorithm>
#include <chrono>
#include <limits>

namespace tb::ui
{
namespace
{

// the drawn rectangle lies on a plane this far in front of the camera (as the vertex
// tool's lasso)
constexpr auto RectangleDistance = 64.0;

/** An area hidden in the 3D view behind the first opaque face at this distance. */
float visibleUpTo(const float hit)
{
  // a floor lies on the brush top it is drawn over (a sloped one above it): as the edge
  // pick, the hit face and a little past it count
  return hit + 8.0f + hit * 0.02f;
}

/** A left drag in the area pick mode: a rectangle; at its end the areas in it. */
class AreaRectangleTracker : public GestureTracker
{
private:
  AasAreaPickTool& m_tool;
  vm::vec2f m_from;
  vm::vec2f m_to;
  vm::plane3d m_plane;
  Lasso m_lasso;

public:
  AreaRectangleTracker(
    AasAreaPickTool& tool,
    const InputState& inputState,
    const vm::plane3d& plane,
    const vm::vec3d& point)
    : m_tool{tool}
    , m_from{inputState.mouseX(), inputState.mouseY()}
    , m_to{m_from}
    , m_plane{plane}
    , m_lasso{inputState.camera(), RectangleDistance, point}
  {
  }

  bool update(const InputState& inputState) override
  {
    m_to = vm::vec2f{inputState.mouseX(), inputState.mouseY()};
    if (const auto distance = vm::intersect_ray_plane(inputState.pickRay(), m_plane))
    {
      m_lasso.update(vm::point_at_distance(inputState.pickRay(), *distance));
    }
    return true;
  }

  void end(const InputState& inputState) override
  {
    // where the mouse is let go
    m_to = vm::vec2f{inputState.mouseX(), inputState.mouseY()};
    m_tool.picked(m_tool.pickRectangle(inputState, m_from, m_to));
  }

  void cancel() override {}

  void render(
    const InputState&,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) const override
  {
    m_lasso.render(renderContext, renderBatch);
  }
};

} // namespace

AasAreaPickTool::AasAreaPickTool(MapDocument& document)
  : ToolController{}
  , Tool{true}
  , m_document{document}
{
}

AasAreaPickTool::~AasAreaPickTool() = default;

Tool& AasAreaPickTool::tool()
{
  return *this;
}

const Tool& AasAreaPickTool::tool() const
{
  return *this;
}

bool AasAreaPickTool::picking() const
{
  return m_document.aasAreaPickMode() && m_document.aasOverlayRenderer() != nullptr;
}

AasPickedAreas::Op AasAreaPickTool::pickOp(
  const InputState& inputState, const bool rectangle)
{
  if (!inputState.modifierKeysDown(ModifierKeys::CtrlCmd))
  {
    return AasPickedAreas::Op::Replace;
  }
  if (inputState.modifierKeysDown(ModifierKeys::Shift))
  {
    return AasPickedAreas::Op::Remove;
  }
  return rectangle ? AasPickedAreas::Op::Add : AasPickedAreas::Op::Toggle;
}

uint32_t AasAreaPickTool::pickArea(const InputState& inputState) const
{
  const auto* renderer = m_document.aasOverlayRenderer();
  if (!picking() || !renderer)
  {
    return 0;
  }
  const auto& overlay = renderer->overlay();
  const auto& camera = inputState.camera();
  const auto& ray = inputState.pickRay();
  // the edge pick's query: the same floors shown, the same wall in the way
  auto query = mdl::AasEdgePickQuery{};
  query.origin = vm::vec3f{ray.origin};
  query.direction = vm::vec3f{ray.direction};
  query.viewProjection = camera.projectionMatrix() * camera.viewMatrix();
  query.viewportWidth = float(camera.viewport().width);
  query.viewportHeight = float(camera.viewport().height);
  query.maxPixels = AasEdgePickTool::PickPixels;
  if (camera.perspectiveProjection())
  {
    if (const auto hit = AasEdgePickTool::firstOpaqueHit(inputState.pickResult());
        hit < std::numeric_limits<float>::max())
    {
      query.maxDistance = visibleUpTo(hit);
    }
  }
  query.shown = [renderer](const uint32_t floor) { return renderer->floorShown(floor); };
  if (const auto pick = mdl::pickAasArea(overlay, query))
  {
    return pick->area;
  }
  // no floor under the ray (a side view sees floors edge on): the nearest floor edge's
  // area
  const auto edge = overlay.pickFloorEdge(query);
  return edge ? edge->area : 0;
}

AasPickedAreas AasAreaPickTool::pickRectangle(
  const InputState& inputState, const vm::vec2f& from, const vm::vec2f& to) const
{
  const auto start = std::chrono::steady_clock::now();
  auto pick = AasPickedAreas{pickOp(inputState, true), {}, true, 0, 0.0};
  auto* renderer = m_document.aasOverlayRenderer();
  if (!picking() || !renderer)
  {
    return pick;
  }
  const auto& overlay = renderer->overlay();
  const auto& camera = inputState.camera();
  const auto& viewport = camera.viewport();

  // the rectangle in the overlay's screen space: pixels from the viewport's lower left
  auto query = mdl::AasAreaRectQuery{};
  query.viewProjection = camera.projectionMatrix() * camera.viewMatrix();
  query.viewportWidth = float(viewport.width);
  query.viewportHeight = float(viewport.height);
  query.corner0 = vm::vec2f{from.x(), float(viewport.height) - from.y()};
  query.corner1 = vm::vec2f{to.x(), float(viewport.height) - to.y()};
  query.shown = [renderer](const uint32_t floor) { return renderer->floorShown(floor); };
  auto areas = mdl::aasAreasInRect(overlay, query);

  if (camera.perspectiveProjection())
  {
    // the 3D view sees through no wall: an area stays when the centre of one of its shown
    // floors in the rectangle is in front of the first opaque brush on the way to it
    auto& map = m_document.map();
    const auto eye = vm::vec3d{camera.position()};
    const auto lo = vm::min(query.corner0, query.corner1);
    const auto hi = vm::max(query.corner0, query.corner1);
    const auto visible = [&](const vm::vec3f& point) {
      const auto screen = mdl::aasScreenPoint(
        query.viewProjection, query.viewportWidth, query.viewportHeight, point);
      if (
        !screen || screen->x() < lo.x() || screen->x() > hi.x() || screen->y() < lo.y()
        || screen->y() > hi.y())
      {
        return false;
      }
      const auto delta = vm::vec3d{point} + vm::vec3d{0, 0, 1} - eye;
      const auto length = vm::length(delta);
      if (length < 1.0)
      {
        return true;
      }
      // only a hit before the point can hide it: the nodes whose bounds the segment to it
      // enters, not every node along the whole ray
      const auto ray = vm::ray3d{eye, delta / length};
      auto result = mdl::PickResult::byDistance();
      for (auto* node : map.worldNode().nodeTree().find_intersectors(ray))
      {
        const auto& bounds = node->physicalBounds();
        if (
          bounds.contains(eye)
          || vm::intersect_ray_bbox(ray, bounds).value_or(length + 1.0) <= length)
        {
          node->pick(map.editorContext(), ray, result);
        }
      }
      const auto hit = AasEdgePickTool::firstOpaqueHit(result);
      return hit == std::numeric_limits<float>::max()
             || float(length) <= visibleUpTo(hit);
    };
    std::erase_if(areas, [&](const uint32_t a) {
      const auto& area = overlay.areas[a];
      for (auto f = area.firstFloor; f < area.firstFloor + area.floorCount; ++f)
      {
        const auto& floor = overlay.floors[f];
        if (floor.count < 3 || !renderer->floorShown(f))
        {
          continue;
        }
        auto centre = vm::vec3f{};
        for (uint32_t k = 0; k < floor.count; ++k)
        {
          centre = centre + overlay.vertices[overlay.floorVertexIndices[floor.first + k]];
        }
        if (visible(centre / float(floor.count)))
        {
          return false;
        }
      }
      ++pick.hidden;
      return true;
    });
  }
  pick.areas = std::move(areas);
  pick.milliseconds =
    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
      .count();
  return pick;
}

void AasAreaPickTool::picked(AasPickedAreas pick)
{
  std::ranges::sort(pick.areas);
  const auto [first, last] = std::ranges::unique(pick.areas);
  pick.areas.erase(first, last);
  m_document.aasAreasWerePicked(pick);
}

void AasAreaPickTool::mouseMove(const InputState& inputState)
{
  if (!picking())
  {
    return;
  }
  if (m_document.aasOverlayRenderer()->setHoverArea(pickArea(inputState)))
  {
    m_document.aasOverlayDidChangeNotifier();
  }
}

bool AasAreaPickTool::mouseClick(const InputState& inputState)
{
  if (!picking() || !inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return false;
  }
  const auto start = std::chrono::steady_clock::now();
  const auto area = pickArea(inputState);
  auto pick = AasPickedAreas{pickOp(inputState, false), {}, false, 0, 0.0};
  if (area != 0)
  {
    pick.areas.push_back(area);
  }
  pick.milliseconds =
    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
      .count();
  picked(std::move(pick));
  return true;
}

bool AasAreaPickTool::mouseDoubleClick(const InputState& inputState)
{
  // the click before it picked; a second Ctrl + click would turn the area back
  return picking() && inputState.mouseButtonsPressed(MouseButtons::Left);
}

std::unique_ptr<GestureTracker> AasAreaPickTool::acceptMouseDrag(
  const InputState& inputState)
{
  if (!picking() || !inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }
  const auto& camera = inputState.camera();
  const auto plane = vm::orthogonal_plane(
    vm::vec3d{camera.defaultPoint(float(RectangleDistance))},
    vm::vec3d{camera.direction()});
  const auto distance = vm::intersect_ray_plane(inputState.pickRay(), plane);
  if (!distance)
  {
    return nullptr;
  }
  return std::make_unique<AreaRectangleTracker>(
    *this, inputState, plane, vm::point_at_distance(inputState.pickRay(), *distance));
}

bool AasAreaPickTool::cancel()
{
  if (!m_document.aasAreaPickMode())
  {
    return false;
  }
  m_document.setAasAreaPickMode(false);
  return true;
}

} // namespace tb::ui
