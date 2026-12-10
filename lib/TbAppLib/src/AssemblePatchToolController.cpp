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

#include "ui/AssemblePatchToolController.h"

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
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/Polyhedron3.h"
#include "prefs/Preferences.h"
#include "ui/AssemblePatchTool.h"
#include "ui/HandleDragTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "kd/ranges/concat_view.h"
#include "kd/ranges/to.h"
#include "kd/vector_utils.h"

#include "vm/bbox.h"
#include "vm/intersection.h"
#include "vm/line.h"
#include "vm/plane.h"
#include "vm/vec.h"
#include "vm/vec_ext.h"

#include <cmath>
#include <optional>
#include <vector>

namespace tb::ui
{
namespace
{

vm::plane3d workingPlane2D(const AssemblePatchTool& tool, const gl::Camera& camera)
{
  const vm::vec3d normal{vm::get_abs_max_component_axis(camera.direction())};
  if (!tool.polyhedron().empty())
  {
    return vm::plane3d{tool.polyhedron().vertices().front()->position(), normal};
  }
  const vm::vec3d anchor = tool.document().map().referenceBounds().center();
  return vm::plane3d{tool.grid().snap(anchor), normal};
}

vm::plane3d workingPlane3D(const AssemblePatchTool& tool)
{
  const auto& poly = tool.polyhedron();
  if (poly.polygon() && !poly.faces().empty())
  {
    const auto* face = poly.faces().front();
    return vm::plane3d{face->origin(), face->normal()};
  }
  if (!poly.empty())
  {
    return vm::horizontal_plane(poly.vertices().front()->position());
  }
  const vm::vec3d anchor = tool.document().map().selectionBounds()
                             ? tool.document().map().selectionBounds()->center()
                             : vm::vec3d{0, 0, 0};
  return vm::horizontal_plane(tool.grid().snap(anchor));
}

class DrawPatchShape2DDelegate : public HandleDragTrackerDelegate
{
private:
  AssemblePatchTool& m_tool;
  vm::bbox3d m_worldBounds;
  vm::bbox3d m_referenceBounds;

public:
  DrawPatchShape2DDelegate(
    AssemblePatchTool& tool,
    const vm::bbox3d& worldBounds,
    const vm::bbox3d& referenceBounds)
    : m_tool{tool}
    , m_worldBounds{worldBounds}
    , m_referenceBounds{referenceBounds}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    const auto currentBounds =
      makeBounds(inputState, initialHandlePosition, initialHandlePosition);
    const auto sheetAxis = vm::find_abs_max_component(inputState.camera().direction());
    m_tool.updateShapePreview(currentBounds, sheetAxis);

    const auto& camera = inputState.camera();
    const auto plane = vm::plane3d{
      initialHandlePosition,
      vm::vec3d{vm::get_abs_max_component_axis(camera.direction())}};
    return makeHandlePositionProposer(
      makePlaneHandlePicker(plane, handleOffset), makeIdentityHandleSnapper());
  }

  DragStatus update(
    const InputState& inputState,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const auto lastBounds = makeBounds(
      inputState, dragState.initialHandlePosition, dragState.currentHandlePosition);
    const auto currentBounds = makeBounds(
      inputState, dragState.initialHandlePosition, proposedHandlePosition);
    if (currentBounds.is_empty() || currentBounds == lastBounds)
    {
      return DragStatus::Deny;
    }

    const auto sheetAxis = vm::find_abs_max_component(inputState.camera().direction());
    m_tool.updateShapePreview(currentBounds, sheetAxis);
    return DragStatus::Continue;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.createPatches(m_tool.groupNameForCreatedPatches());
  }

  void cancel(const DragState&) override
  {
    m_tool.clearPreview();
    m_tool.refreshViews();
  }

  std::optional<UpdateDragConfig> modifierKeyChange(
    const InputState& inputState, const DragState& dragState) override
  {
    const auto currentBounds = makeBounds(
      inputState, dragState.initialHandlePosition, dragState.currentHandlePosition);
    if (!currentBounds.is_empty())
    {
      const auto sheetAxis = vm::find_abs_max_component(inputState.camera().direction());
      m_tool.updateShapePreview(currentBounds, sheetAxis);
    }
    return std::nullopt;
  }

private:
  vm::bbox3d makeBounds(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& currentHandlePosition) const
  {
    const auto& grid = m_tool.grid();
    const auto rawBounds = vm::merge(
      vm::bbox3d{initialHandlePosition, initialHandlePosition}, currentHandlePosition);
    const auto min = grid.snapDown(rawBounds.min);
    const auto max = grid.snapUp(rawBounds.max);

    const auto& camera = inputState.camera();
    const auto factors =
      vm::vec3d{vm::abs(vm::get_abs_max_component_axis(camera.direction()))};
    auto bounds = vm::bbox3d{
      vm::mix(min, m_referenceBounds.min, factors),
      vm::mix(max, m_referenceBounds.max, factors)};

    for (size_t i = 0; i < 3; ++i)
    {
      if (bounds.max[i] <= bounds.min[i])
      {
        bounds.max[i] = bounds.min[i] + grid.actualSize();
      }
    }

    if (inputState.modifierKeysDown(ModifierKeys::Shift))
    {
      const auto viewAxis = vm::abs(vm::vec3d{camera.direction()});
      const auto orthoAxes = vm::vec3d{1, 1, 1} - viewAxis;
      const auto maxLength = vm::get_abs_max_component(bounds.size() * orthoAxes);
      const auto lengthDiff = inputState.modifierKeysDown(ModifierKeys::Alt)
                                ? vm::vec3d{maxLength, maxLength, maxLength}
                                : viewAxis * bounds.size() + orthoAxes * maxLength;
      const auto dragDir = vm::step(initialHandlePosition, currentHandlePosition);
      bounds = vm::bbox3d{
        vm::mix(bounds.min, bounds.max - lengthDiff, vm::vec3d{1, 1, 1} - dragDir),
        vm::mix(bounds.max, bounds.min + lengthDiff, dragDir)};
    }

    return vm::intersect(bounds, m_worldBounds);
  }
};

class DrawPatchShape3DDelegate : public HandleDragTrackerDelegate
{
private:
  AssemblePatchTool& m_tool;
  vm::bbox3d m_worldBounds;
  vm::plane3d m_basePlane;
  bool m_hasSurfacePlane;

public:
  DrawPatchShape3DDelegate(
    AssemblePatchTool& tool,
    const vm::bbox3d& worldBounds,
    const vm::plane3d& basePlane,
    const bool hasSurfacePlane)
    : m_tool{tool}
    , m_worldBounds{worldBounds}
    , m_basePlane{basePlane}
    , m_hasSurfacePlane{hasSurfacePlane}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    const auto currentBounds =
      makeBounds(inputState, initialHandlePosition, initialHandlePosition);
    m_tool.updateShapePreview(currentBounds, sheetAxis());

    return makeHandlePositionProposer(
      makePlaneHandlePicker(vm::horizontal_plane(initialHandlePosition), handleOffset),
      makeIdentityHandleSnapper());
  }

  std::optional<UpdateDragConfig> modifierKeyChange(
    const InputState& inputState, const DragState& dragState) override
  {
    if (inputState.modifierKeys() == ModifierKeys::Shift)
    {
      const auto currentBounds = makeBounds(
        inputState, dragState.initialHandlePosition, dragState.currentHandlePosition);
      if (!currentBounds.is_empty())
      {
        m_tool.updateShapePreview(currentBounds, sheetAxis());
      }
    }

    if (inputState.modifierKeysDown(ModifierKeys::Alt))
    {
      return UpdateDragConfig{
        makeHandlePositionProposer(
          makeLineHandlePicker(
            vm::line3d{dragState.currentHandlePosition, vm::vec3d{0, 0, 1}},
            dragState.handleOffset),
          makeIdentityHandleSnapper()),
        ResetInitialHandlePosition::Keep};
    }

    return UpdateDragConfig{
      makeHandlePositionProposer(
        makePlaneHandlePicker(
          vm::horizontal_plane(dragState.currentHandlePosition), dragState.handleOffset),
        makeIdentityHandleSnapper()),
      ResetInitialHandlePosition::Keep};
  }

  DragStatus update(
    const InputState& inputState,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const auto lastBounds = makeBounds(
      inputState, dragState.initialHandlePosition, dragState.currentHandlePosition);
    const auto currentBounds = makeBounds(
      inputState, dragState.initialHandlePosition, proposedHandlePosition);
    if (currentBounds.is_empty() || currentBounds == lastBounds)
    {
      return DragStatus::Deny;
    }

    m_tool.updateShapePreview(currentBounds, sheetAxis());
    return DragStatus::Continue;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.createPatches(m_tool.groupNameForCreatedPatches());
  }

  void cancel(const DragState&) override
  {
    m_tool.clearPreview();
    m_tool.refreshViews();
  }

private:
  vm::axis::type sheetAxis() const
  {
    return m_hasSurfacePlane ? vm::find_abs_max_component(m_basePlane.normal)
                             : vm::axis::z;
  }

  vm::bbox3d makeBounds(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& currentHandlePosition) const
  {
    auto bounds = snapBounds(
      inputState,
      vm::bbox3d{
        vm::min(initialHandlePosition, currentHandlePosition),
        vm::max(initialHandlePosition, currentHandlePosition),
      });

    if (inputState.modifierKeysDown(ModifierKeys::Shift))
    {
      const auto includeZAxis = inputState.modifierKeysDown(ModifierKeys::Alt);
      const auto xyAxes = vm::vec3d{1, 1, 0};
      const auto zAxis = vm::vec3d{0, 0, 1};
      const auto allAxes = vm::vec3d{1, 1, 1};
      const auto noAxis = vm::vec3d{0, 0, 0};
      const auto maxLengthAxes = includeZAxis ? allAxes : xyAxes;
      const auto zLengthAxis = includeZAxis ? noAxis : zAxis;

      const auto maxLength = vm::get_abs_max_component(bounds.size() * maxLengthAxes);
      const auto lengthDiff = zLengthAxis * bounds.size() + maxLengthAxes * maxLength;

      const auto dragDir = vm::step(initialHandlePosition, currentHandlePosition);
      bounds = vm::bbox3d{
        vm::mix(bounds.min, bounds.max - lengthDiff, vm::vec3d{1, 1, 1} - dragDir),
        vm::mix(bounds.max, bounds.min + lengthDiff, dragDir),
      };
    }

    return vm::intersect(bounds, m_worldBounds);
  }

  vm::bbox3d snapBounds(const InputState& inputState, vm::bbox3d bounds) const
  {
    bounds.min = vm::correct(bounds.min);
    bounds.max = vm::correct(bounds.max);

    const auto& grid = m_tool.grid();
    bounds.min = grid.snapDown(bounds.min);
    bounds.max = grid.snapUp(bounds.max);

    const auto cameraPosition = vm::vec3d{inputState.camera().position()};
    for (size_t i = 0; i < 3; ++i)
    {
      if (bounds.max[i] <= bounds.min[i])
      {
        if (bounds.min[i] < cameraPosition[i])
        {
          bounds.max[i] = bounds.min[i] + grid.actualSize();
        }
        else
        {
          bounds.min[i] = bounds.max[i] - grid.actualSize();
        }
      }
    }
    return bounds;
  }
};

class DrawFreeformPatchFaceDelegate : public HandleDragTrackerDelegate
{
private:
  AssemblePatchTool& m_tool;
  vm::plane3d m_plane;
  bool m_pickBrushSurface;
  mdl::Polyhedron3 m_oldPolyhedron;

public:
  DrawFreeformPatchFaceDelegate(
    AssemblePatchTool& tool, const vm::plane3d& plane, const bool pickBrushSurface)
    : m_tool{tool}
    , m_plane{plane}
    , m_pickBrushSurface{pickBrushSurface}
    , m_oldPolyhedron{tool.polyhedron()}
  {
  }

  HandlePositionProposer start(
    const InputState&,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    using namespace mdl::HitFilters;

    updatePolyhedron(initialHandlePosition, initialHandlePosition);

    if (m_pickBrushSurface)
    {
      return makeHandlePositionProposer(
        makeSurfaceHandlePicker(type(mdl::BrushNode::BrushHitType), handleOffset),
        makeIdentityHandleSnapper());
    }

    return makeHandlePositionProposer(
      makePlaneHandlePicker(m_plane, handleOffset), makeIdentityHandleSnapper());
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    updatePolyhedron(dragState.initialHandlePosition, proposedHandlePosition);
    return DragStatus::Continue;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.commitPolyhedronChange(
      m_oldPolyhedron, m_tool.polyhedron(), "Draw Patch Face");
  }

  void cancel(const DragState&) override { m_tool.updatePolyhedron(m_oldPolyhedron); }

private:
  void updatePolyhedron(
    const vm::vec3d& initialHandlePosition, const vm::vec3d& currentHandlePosition)
  {
    const auto& grid = m_tool.grid();
    const auto axis = vm::find_abs_max_component(m_plane.normal);
    const auto swizzledPlane =
      vm::plane3d{vm::swizzle(m_plane.anchor(), axis), vm::swizzle(m_plane.normal, axis)};
    const auto theMin = vm::swizzle(
      grid.snapDown(vm::min(initialHandlePosition, currentHandlePosition)), axis);
    const auto theMax = vm::swizzle(
      grid.snapUp(vm::max(initialHandlePosition, currentHandlePosition)), axis);

    const auto topLeft2 = vm::vec2d{theMin.x(), theMin.y()};
    const auto topRight2 = vm::vec2d{theMax.x(), theMin.y()};
    const auto bottomLeft2 = vm::vec2d{theMin.x(), theMax.y()};
    const auto bottomRight2 = vm::vec2d{theMax.x(), theMax.y()};

    const auto newVertices = std::vector<vm::vec3d>{
      vm::unswizzle(vm::vec3d{topLeft2, swizzledPlane.zAt(topLeft2)}, axis),
      vm::unswizzle(vm::vec3d{topRight2, swizzledPlane.zAt(topRight2)}, axis),
      vm::unswizzle(vm::vec3d{bottomLeft2, swizzledPlane.zAt(bottomLeft2)}, axis),
      vm::unswizzle(vm::vec3d{bottomRight2, swizzledPlane.zAt(bottomRight2)}, axis)};

    m_tool.updatePolyhedron(mdl::Polyhedron3{
      kdl::views::concat(newVertices, m_oldPolyhedron.vertexPositions())
      | kdl::ranges::to<std::vector>()});
  }
};

class ExtrudeFreeformPatchDelegate : public HandleDragTrackerDelegate
{
private:
  AssemblePatchTool& m_tool;
  vm::vec3d m_dragDir;
  mdl::Polyhedron3 m_oldPolyhedron;

public:
  ExtrudeFreeformPatchDelegate(AssemblePatchTool& tool, const vm::vec3d& dragDir)
    : m_tool{tool}
    , m_dragDir{dragDir}
    , m_oldPolyhedron{tool.polyhedron()}
  {
  }

  HandlePositionProposer start(
    const InputState&,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    const auto line = vm::line3d{initialHandlePosition, m_dragDir};
    return makeHandlePositionProposer(
      makeLineHandlePicker(line, handleOffset),
      makeRelativeLineHandleSnapper(m_tool.grid(), line));
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const auto delta = proposedHandlePosition - dragState.initialHandlePosition;
    const auto* face = m_oldPolyhedron.faces().front();
    const auto points = face->vertexPositions() + delta;

    m_tool.updatePolyhedron(mdl::Polyhedron3{
      kdl::views::concat(points, m_oldPolyhedron.vertexPositions())
      | kdl::ranges::to<std::vector>()});
    return DragStatus::Continue;
  }

  void end(const InputState&, const DragState&) override
  {
    if (m_tool.polyhedron().closed() && m_tool.hasPreviewPatches())
    {
      m_tool.createPatches(std::nullopt);
    }
    else
    {
      m_tool.updatePolyhedron(m_oldPolyhedron);
    }
  }

  void cancel(const DragState&) override { m_tool.updatePolyhedron(m_oldPolyhedron); }
};

} // namespace

// === AssemblePatchToolController2D ===

AssemblePatchToolController2D::AssemblePatchToolController2D(AssemblePatchTool& tool)
  : m_tool{tool}
{
}

Tool& AssemblePatchToolController2D::tool()
{
  return m_tool;
}

const Tool& AssemblePatchToolController2D::tool() const
{
  return m_tool;
}

bool AssemblePatchToolController2D::mouseClick(const InputState& inputState)
{
  if (
    m_tool.shapeKind() != PatchShapeKind::Freeform
    || !inputState.mouseButtonsDown(MouseButtons::Left)
    || !inputState.checkModifierKeys(
      ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::No))
  {
    return false;
  }

  const auto plane = workingPlane2D(m_tool, inputState.camera());
  if (const auto t = vm::intersect_ray_plane(inputState.pickRay(), plane))
  {
    const auto snapped =
      m_tool.grid().snap(vm::point_at_distance(inputState.pickRay(), *t), plane);
    const auto oldPoly = m_tool.polyhedron();
    m_tool.commitPolyhedronChange(
      oldPoly,
      mdl::Polyhedron3{kdl::vec_push_back(oldPoly.vertexPositions(), snapped)},
      "Add Patch Vertex");
    return true;
  }
  return false;
}

std::unique_ptr<GestureTracker> AssemblePatchToolController2D::acceptMouseDrag(
  const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }

  if (m_tool.shapeKind() != PatchShapeKind::Freeform)
  {
    if (!inputState.checkModifierKeys(
          ModifierKeyPressed::No,
          ModifierKeyPressed::DontCare,
          ModifierKeyPressed::DontCare))
    {
      return nullptr;
    }

    const auto& map = m_tool.document().map();
    const auto& bounds = map.referenceBounds();
    const auto plane = vm::plane3d{
      bounds.min, vm::vec3d{vm::get_abs_max_component_axis(inputState.camera().direction())}};
    if (const auto distance = vm::intersect_ray_plane(inputState.pickRay(), plane))
    {
      const auto initialHandlePosition =
        vm::point_at_distance(inputState.pickRay(), *distance);
      return createHandleDragTracker(
        DrawPatchShape2DDelegate{m_tool, map.worldBounds(), bounds},
        inputState,
        initialHandlePosition,
        initialHandlePosition);
    }
    return nullptr;
  }

  if (
    inputState.modifierKeysPressed(ModifierKeys::Shift) && m_tool.polyhedron().polygon()
    && !m_tool.polyhedron().faces().empty())
  {
    const auto* face = m_tool.polyhedron().faces().front();
    const vm::vec3d normal = face->normal();
    if (std::abs(vm::dot(normal, vm::vec3d{inputState.camera().direction()})) < 0.05)
    {
      const double handleRadius = static_cast<double>(pref(Preferences::HandleRadius));
      for (const auto* edge : m_tool.polyhedron().edges())
      {
        if (
          const auto dist = inputState.camera().pickLineSegmentHandle(
            inputState.pickRay(),
            vm::segment3d{edge->firstVertex()->position(), edge->secondVertex()->position()},
            handleRadius * 1.5))
        {
          const vm::vec3d hitPt = vm::point_at_distance(inputState.pickRay(), *dist);
          return createHandleDragTracker(
            ExtrudeFreeformPatchDelegate{m_tool, normal}, inputState, hitPt, hitPt);
        }
      }
    }
  }

  if (!inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return nullptr;
  }

  const auto plane = workingPlane2D(m_tool, inputState.camera());
  const auto t = vm::intersect_ray_plane(inputState.pickRay(), plane);
  const auto startPt =
    t ? vm::point_at_distance(inputState.pickRay(), *t)
      : inputState.defaultPointUnderMouse();
  return createHandleDragTracker(
    DrawFreeformPatchFaceDelegate{m_tool, plane, false}, inputState, startPt, startPt);
}

void AssemblePatchToolController2D::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  m_tool.render(
    renderContext,
    renderBatch,
    inputState.pickRay(),
    inputState.modifierKeysDown(ModifierKeys::Shift));
}

bool AssemblePatchToolController2D::cancel()
{
  if (m_tool.polyhedron().empty() && !m_tool.hasPreviewPatches())
  {
    return false;
  }
  m_tool.clearHistory();
  m_tool.updatePolyhedron(mdl::Polyhedron3{});
  return true;
}

// === AssemblePatchToolController3D ===

AssemblePatchToolController3D::AssemblePatchToolController3D(AssemblePatchTool& tool)
  : m_tool{tool}
{
}

Tool& AssemblePatchToolController3D::tool()
{
  return m_tool;
}

const Tool& AssemblePatchToolController3D::tool() const
{
  return m_tool;
}

bool AssemblePatchToolController3D::mouseClick(const InputState& inputState)
{
  if (
    m_tool.shapeKind() != PatchShapeKind::Freeform
    || !inputState.mouseButtonsDown(MouseButtons::Left)
    || !inputState.checkModifierKeys(
      ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::No))
  {
    return false;
  }

  using namespace mdl::HitFilters;
  const auto& brushHit =
    inputState.pickResult().first(type(mdl::BrushNode::BrushHitType));
  if (const auto faceHandle = mdl::hitToFaceHandle(brushHit))
  {
    const auto& face = faceHandle->face();
    const auto snapped = m_tool.grid().snap(brushHit.hitPoint(), face.boundary());
    const auto oldPoly = m_tool.polyhedron();
    m_tool.commitPolyhedronChange(
      oldPoly,
      mdl::Polyhedron3{kdl::vec_push_back(oldPoly.vertexPositions(), snapped)},
      "Add Patch Vertex");
    return true;
  }

  const auto& patchHit =
    inputState.pickResult().first(type(mdl::PatchNode::PatchHitType));
  if (patchHit.isMatch())
  {
    const auto snapped = m_tool.grid().snap(patchHit.hitPoint());
    const auto oldPoly = m_tool.polyhedron();
    m_tool.commitPolyhedronChange(
      oldPoly,
      mdl::Polyhedron3{kdl::vec_push_back(oldPoly.vertexPositions(), snapped)},
      "Add Patch Vertex");
    return true;
  }

  const auto plane = workingPlane3D(m_tool);
  if (const auto t = vm::intersect_ray_plane(inputState.pickRay(), plane))
  {
    const auto snapped =
      m_tool.grid().snap(vm::point_at_distance(inputState.pickRay(), *t), plane);
    const auto oldPoly = m_tool.polyhedron();
    m_tool.commitPolyhedronChange(
      oldPoly,
      mdl::Polyhedron3{kdl::vec_push_back(oldPoly.vertexPositions(), snapped)},
      "Add Patch Vertex");
    return true;
  }

  return false;
}

bool AssemblePatchToolController3D::mouseDoubleClick(const InputState& inputState)
{
  if (
    m_tool.shapeKind() != PatchShapeKind::Freeform
    || !inputState.mouseButtonsDown(MouseButtons::Left)
    || !inputState.checkModifierKeys(
      ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::No))
  {
    return false;
  }

  using namespace mdl::HitFilters;
  const auto& hit = inputState.pickResult().first(
    type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType));
  if (const auto faceHandle = mdl::hitToFaceHandle(hit))
  {
    const auto& face = faceHandle->face();
    const auto oldPoly = m_tool.polyhedron();
    m_tool.commitPolyhedronChange(
      oldPoly,
      mdl::Polyhedron3{
        kdl::views::concat(face.vertexPositions(), oldPoly.vertexPositions())
        | kdl::ranges::to<std::vector>()},
      "Add Patch Face");
    return true;
  }
  if (hit.hasType(mdl::PatchNode::PatchHitType))
  {
    const auto* patchNode = hit.target<mdl::PatchNode*>();
    if (patchNode)
    {
      auto cornerPts = std::vector<vm::vec3d>{};
      const auto& p = patchNode->patch();
      cornerPts.push_back(p.controlPoint(0u, 0u).xyz());
      cornerPts.push_back(p.controlPoint(0u, p.pointColumnCount() - 1u).xyz());
      cornerPts.push_back(
        p.controlPoint(p.pointRowCount() - 1u, p.pointColumnCount() - 1u).xyz());
      cornerPts.push_back(p.controlPoint(p.pointRowCount() - 1u, 0u).xyz());
      const auto oldPoly = m_tool.polyhedron();
      m_tool.commitPolyhedronChange(
        oldPoly,
        mdl::Polyhedron3{
          kdl::views::concat(cornerPts, oldPoly.vertexPositions())
          | kdl::ranges::to<std::vector>()},
        "Add Patch Corners");
      return true;
    }
  }
  return false;
}

std::unique_ptr<GestureTracker> AssemblePatchToolController3D::acceptMouseDrag(
  const InputState& inputState)
{
  using namespace mdl::HitFilters;

  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }

  if (m_tool.shapeKind() != PatchShapeKind::Freeform)
  {
    if (!inputState.checkModifierKeys(
          ModifierKeyPressed::No,
          ModifierKeyPressed::DontCare,
          ModifierKeyPressed::DontCare))
    {
      return nullptr;
    }

    const auto& map = m_tool.document().map();
    const auto& brushHit =
      inputState.pickResult().first(type(mdl::BrushNode::BrushHitType));
    if (const auto faceHandle = mdl::hitToFaceHandle(brushHit))
    {
      const auto initialHandlePosition = brushHit.hitPoint();
      return createHandleDragTracker(
        DrawPatchShape3DDelegate{
          m_tool, map.worldBounds(), faceHandle->face().boundary(), true},
        inputState,
        initialHandlePosition,
        initialHandlePosition);
    }

    const auto& patchHit =
      inputState.pickResult().first(type(mdl::PatchNode::PatchHitType));
    const auto initialHandlePosition =
      patchHit.isMatch() ? patchHit.hitPoint() : inputState.defaultPointUnderMouse();
    return createHandleDragTracker(
      DrawPatchShape3DDelegate{
        m_tool, map.worldBounds(), vm::horizontal_plane(initialHandlePosition), false},
      inputState,
      initialHandlePosition,
      initialHandlePosition);
  }

  if (inputState.modifierKeysPressed(ModifierKeys::Shift))
  {
    if (!m_tool.polyhedron().polygon())
    {
      return nullptr;
    }
    const auto hit = m_tool.polyhedron().pickFace(inputState.pickRay());
    if (!hit)
    {
      return nullptr;
    }
    const vm::vec3d initialHandlePosition =
      vm::point_at_distance(inputState.pickRay(), hit->distance);
    return createHandleDragTracker(
      ExtrudeFreeformPatchDelegate{m_tool, hit->face.normal()},
      inputState,
      initialHandlePosition,
      initialHandlePosition);
  }

  if (!inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return nullptr;
  }

  const auto& surfaceHit = inputState.pickResult().first(
    type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType));
  if (const auto faceHandle = mdl::hitToFaceHandle(surfaceHit))
  {
    const auto initialHandlePosition = surfaceHit.hitPoint();
    return createHandleDragTracker(
      DrawFreeformPatchFaceDelegate{m_tool, faceHandle->face().boundary(), true},
      inputState,
      initialHandlePosition,
      initialHandlePosition);
  }
  if (surfaceHit.hasType(mdl::PatchNode::PatchHitType))
  {
    const auto initialHandlePosition = surfaceHit.hitPoint();
    return createHandleDragTracker(
      DrawFreeformPatchFaceDelegate{
        m_tool, vm::horizontal_plane(initialHandlePosition), false},
      inputState,
      initialHandlePosition,
      initialHandlePosition);
  }

  const auto plane = workingPlane3D(m_tool);
  const auto t = vm::intersect_ray_plane(inputState.pickRay(), plane);
  const auto startPt =
    t ? vm::point_at_distance(inputState.pickRay(), *t)
      : inputState.defaultPointUnderMouse();
  return createHandleDragTracker(
    DrawFreeformPatchFaceDelegate{m_tool, plane, false}, inputState, startPt, startPt);
}

void AssemblePatchToolController3D::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  m_tool.render(
    renderContext,
    renderBatch,
    inputState.pickRay(),
    inputState.modifierKeysDown(ModifierKeys::Shift));
}

bool AssemblePatchToolController3D::cancel()
{
  if (m_tool.polyhedron().empty() && !m_tool.hasPreviewPatches())
  {
    return false;
  }
  m_tool.clearHistory();
  m_tool.updatePolyhedron(mdl::Polyhedron3{});
  return true;
}

} // namespace tb::ui
