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

#include "ui/AssembleBrushToolController2D.h"

#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/Grid.h"
#include "mdl/Map.h"
#include "mdl/Polyhedron3.h"
#include "prefs/Preferences.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "ui/AssembleBrushTool.h"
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
#include <vector>

namespace tb::ui
{
namespace
{

vm::plane3d workingPlane2D(
  const AssembleBrushTool& tool, const gl::Camera& camera)
{
  const vm::vec3d normal{vm::get_abs_max_component_axis(camera.direction())};
  if (!tool.polyhedron().empty())
  {
    return vm::plane3d{tool.polyhedron().vertices().front()->position(), normal};
  }
  const auto& map = tool.document().map();
  const vm::vec3d anchor = map.referenceBounds().center();
  return vm::plane3d{tool.grid().snap(anchor), normal};
}

class DrawBrushShape2DDelegate : public HandleDragTrackerDelegate
{
private:
  AssembleBrushTool& m_tool;
  vm::bbox3d m_worldBounds;
  vm::bbox3d m_referenceBounds;
  bool m_use3DVolume;
  mutable vm::bbox3d m_lastFootprint;
  mutable vm::vec3d m_lastCorner;
  mutable vm::axis::type m_extrusionAxis = vm::axis::z;
  mutable double m_preferredSign = 1.0;
  vm::vec3d m_initialStairDragDirection;
  ScrollNotchAccumulator m_scrollAccumulator;

public:
  DrawBrushShape2DDelegate(
    AssembleBrushTool& tool,
    const vm::bbox3d& worldBounds,
    const vm::bbox3d& referenceBounds,
    const bool use3DVolume)
    : m_tool{tool}
    , m_worldBounds{worldBounds}
    , m_referenceBounds{referenceBounds}
    , m_use3DVolume{use3DVolume}
    , m_initialStairDragDirection{
        tool.extensionManager().parameters().stairDragDirection()}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    const auto currentBounds =
      makeBounds(inputState, initialHandlePosition, initialHandlePosition);
    m_tool.extensionManager().parameters().setStairDragDirection(
      vm::step(initialHandlePosition, initialHandlePosition));
    m_tool.updateShapePreview(currentBounds);
    m_tool.refreshViews();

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
    const auto lastDragDir =
      vm::step(dragState.initialHandlePosition, dragState.currentHandlePosition);
    const auto currentDragDir =
      vm::step(dragState.initialHandlePosition, proposedHandlePosition);
    if (
      currentBounds.is_empty()
      || (currentBounds == lastBounds && currentDragDir == lastDragDir))
    {
      return DragStatus::Deny;
    }

    // the alien stairs follow the drag: which way it went from where it started
    m_tool.extensionManager().parameters().setStairDragDirection(currentDragDir);
    m_tool.updateShapePreview(currentBounds);
    m_tool.refreshViews();
    return DragStatus::Continue;
  }

  void end(const InputState& inputState, const DragState& dragState) override
  {
    if (m_use3DVolume)
    {
      static_cast<void>(
        makeBounds(inputState, dragState.initialHandlePosition, dragState.currentHandlePosition));
      const double baseCoord = m_lastFootprint.min[m_extrusionAxis];
      auto draft = makeShapeVolumeDraft(
        m_lastFootprint,
        m_lastCorner,
        m_extrusionAxis,
        baseCoord,
        m_preferredSign,
        inputState.mouseX(),
        inputState.mouseY(),
        m_tool.grid(),
        m_worldBounds);
      m_tool.beginShapeVolumeExtrusion(std::move(draft));
      return;
    }
    m_tool.createBrushes(m_tool.groupNameForCreatedBrushes());
    m_tool.logPendingExtensionWarning();
  }

  void cancel(const DragState&) override
  {
    m_tool.extensionManager().parameters().setStairDragDirection(
      m_initialStairDragDirection);
    static_cast<void>(m_tool.extensionManager().takeLastWarning());
    m_tool.clearBrushes();
    m_tool.refreshViews();
  }

  std::optional<UpdateDragConfig> modifierKeyChange(
    const InputState& inputState, const DragState& dragState) override
  {
    const auto currentBounds = makeBounds(
      inputState, dragState.initialHandlePosition, dragState.currentHandlePosition);
    if (!currentBounds.is_empty())
    {
      m_tool.extensionManager().parameters().setStairDragDirection(
        vm::step(dragState.initialHandlePosition, dragState.currentHandlePosition));
      m_tool.updateShapePreview(currentBounds);
      m_tool.refreshViews();
    }
    return std::nullopt;
  }

  void mouseScroll(const InputState& inputState, const DragState& dragState) override
  {
    const auto kind = m_tool.shapeKind();
    if (!kind || !hasScrollInput(inputState))
    {
      return;
    }
    const bool shiftDown = inputState.modifierKeysDown(ModifierKeys::Shift);
    if (
      inputState.modifierKeysDown(ModifierKeys::CtrlCmd)
      || inputState.modifierKeysDown(ModifierKeys::Alt)
      || !drawShapeAcceptsScroll(*kind, shiftDown))
    {
      return;
    }
    const int delta = m_scrollAccumulator.consume(inputState);
    if (
      delta != 0
      && applyDrawShapeScroll(
        m_tool.extensionManager().parameters(), *kind, m_tool.grid(), delta, shiftDown))
    {
      const auto currentBounds = makeBounds(
        inputState, dragState.initialHandlePosition, dragState.currentHandlePosition);
      if (!currentBounds.is_empty())
      {
        m_tool.extensionManager().parameters().setStairDragDirection(
          vm::step(dragState.initialHandlePosition, dragState.currentHandlePosition));
        m_tool.updateShapePreview(currentBounds);
        m_tool.refreshViews();
      }
    }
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
    const auto viewAxisType = vm::find_abs_max_component(camera.direction());

    if (m_use3DVolume)
    {
      m_extrusionAxis = viewAxisType;
      const double dirComp = static_cast<double>(camera.direction()[viewAxisType]);
      m_preferredSign = (viewAxisType == vm::axis::z) ? 1.0 : (dirComp <= 0.0 ? 1.0 : -1.0);
      const double baseCoord = grid.snap(m_referenceBounds.min[viewAxisType]);

      auto footprint = vm::bbox3d{min, max};
      footprint.min[viewAxisType] = baseCoord;
      footprint.max[viewAxisType] = baseCoord;
      for (size_t i = 0; i < 3; ++i)
      {
        if (i != viewAxisType && footprint.max[i] <= footprint.min[i])
        {
          footprint.max[i] = footprint.min[i] + grid.actualSize();
        }
      }

      if (inputState.modifierKeysDown(ModifierKeys::Shift))
      {
        const auto viewAxis = vm::vec3d::axis(viewAxisType);
        const auto orthoAxes = vm::vec3d{1, 1, 1} - viewAxis;
        const auto maxLength = vm::get_abs_max_component(footprint.size() * orthoAxes);
        const auto lengthDiff = orthoAxes * maxLength;
        const auto dragDir = vm::step(initialHandlePosition, currentHandlePosition);
        footprint = vm::bbox3d{
          vm::mix(footprint.min, footprint.max - lengthDiff, vm::vec3d{1, 1, 1} - dragDir),
          vm::mix(footprint.max, footprint.min + lengthDiff, dragDir)};
        footprint.min[viewAxisType] = baseCoord;
        footprint.max[viewAxisType] = baseCoord;
      }

      m_lastFootprint = footprint;
      const auto dragDir = vm::step(initialHandlePosition, currentHandlePosition);
      m_lastCorner = vm::mix(footprint.min, footprint.max, dragDir);
      m_lastCorner[viewAxisType] = baseCoord;

      return makeInitial3DVolumeBounds(
        footprint, viewAxisType, baseCoord, m_preferredSign, grid, m_worldBounds);
    }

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

class DrawBrushFace2DDelegate : public HandleDragTrackerDelegate
{
private:
  AssembleBrushTool& m_tool;
  vm::plane3d m_plane;
  mdl::Polyhedron3 m_oldPolyhedron;

public:
  DrawBrushFace2DDelegate(AssembleBrushTool& tool, const vm::plane3d& plane)
    : m_tool{tool}
    , m_plane{plane}
    , m_oldPolyhedron{tool.polyhedron()}
  {
  }

  HandlePositionProposer start(
    const InputState&,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    updatePolyhedron(initialHandlePosition, initialHandlePosition);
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
      m_oldPolyhedron, m_tool.polyhedron(), "Draw Brush Face");
  }

  void cancel(const DragState&) override { m_tool.update(m_oldPolyhedron); }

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

    m_tool.update(mdl::Polyhedron3{
      kdl::views::concat(newVertices, m_oldPolyhedron.vertexPositions())
      | kdl::ranges::to<std::vector>()});
  }
};

class ExtrudeBrushFace2DDelegate : public HandleDragTrackerDelegate
{
private:
  AssembleBrushTool& m_tool;
  vm::vec3d m_dragDir;
  mdl::Polyhedron3 m_oldPolyhedron;

public:
  ExtrudeBrushFace2DDelegate(AssembleBrushTool& tool, const vm::vec3d& dragDir)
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

    m_tool.update(mdl::Polyhedron3{
      kdl::views::concat(points, m_oldPolyhedron.vertexPositions())
      | kdl::ranges::to<std::vector>()});
    return DragStatus::Continue;
  }

  void end(const InputState&, const DragState&) override
  {
    if (m_tool.polyhedron().closed() && m_tool.hasBrushes())
    {
      m_tool.createBrushes(std::nullopt);
    }
    else
    {
      m_tool.update(m_oldPolyhedron);
    }
  }

  void cancel(const DragState&) override { m_tool.update(m_oldPolyhedron); }
};

} // namespace

AssembleBrushToolController2D::AssembleBrushToolController2D(AssembleBrushTool& tool)
  : m_tool{tool}
{
}

Tool& AssembleBrushToolController2D::tool()
{
  return m_tool;
}

const Tool& AssembleBrushToolController2D::tool() const
{
  return m_tool;
}

void AssembleBrushToolController2D::modifierKeyChange(const InputState& inputState)
{
  if (m_tool.hasPendingShapeVolume())
  {
    m_tool.updateShapeVolumeExtrusion(inputState, false);
  }
  else if (!m_tool.shapeKind().has_value() && m_tool.polyhedron().polygon())
  {
    m_shiftHoverExtrudeEdge = false;
    m_tool.refreshViews();
  }
}

void AssembleBrushToolController2D::mouseDown(const InputState& inputState)
{
  m_tool.handleShapeVolumeMouseDown(inputState);
}

void AssembleBrushToolController2D::mouseUp(const InputState& inputState)
{
  m_tool.handleShapeVolumeMouseUp(inputState);
}

void AssembleBrushToolController2D::mouseMove(const InputState& inputState)
{
  if (m_tool.hasPendingShapeVolume())
  {
    m_tool.updateShapeVolumeExtrusion(inputState, false);
  }
  else if (!m_tool.shapeKind().has_value() && m_tool.polyhedron().polygon())
  {
    bool nextHover = false;
    const auto& polyhedron = m_tool.polyhedron();
    if (
      !polyhedron.faces().empty() && inputState.modifierKeysDown(ModifierKeys::Shift))
    {
      const vm::vec3d normal = polyhedron.faces().front()->normal();
      const bool edgeOn =
        std::abs(vm::dot(normal, vm::vec3d{inputState.camera().direction()})) < 0.05;
      if (edgeOn)
      {
        const double handleRadius =
          static_cast<double>(pref(Preferences::HandleRadius));
        for (const auto* edge : polyhedron.edges())
        {
          if (inputState.camera().pickLineSegmentHandle(
                inputState.pickRay(),
                vm::segment3d{
                  edge->firstVertex()->position(), edge->secondVertex()->position()},
                handleRadius * 1.5))
          {
            nextHover = true;
            break;
          }
        }
      }
    }
    if (nextHover != m_shiftHoverExtrudeEdge)
    {
      m_shiftHoverExtrudeEdge = nextHover;
      m_tool.refreshViews();
    }
  }
}

bool AssembleBrushToolController2D::mouseClick(const InputState& inputState)
{
  if (m_tool.handleShapeVolumeMouseClick(inputState))
  {
    return true;
  }

  if (
    m_tool.shapeKind().has_value() || !inputState.mouseButtonsPressed(MouseButtons::Left)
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
      "Add Brush Vertex");
    return true;
  }
  return false;
}

bool AssembleBrushToolController2D::mouseDoubleClick(const InputState& inputState)
{
  return m_tool.handleShapeVolumeMouseDoubleClick(inputState);
}

bool AssembleBrushToolController2D::consumeMouseScroll(const InputState& inputState)
{
  const auto kind = m_tool.shapeKind();
  if (
    !m_tool.active() || !m_tool.hasPendingShapeVolume() || !kind
    || !hasScrollInput(inputState))
  {
    return false;
  }

  const bool shiftDown = inputState.modifierKeysPressed(ModifierKeys::Shift);
  const bool noMod = inputState.modifierKeysPressed(ModifierKeys::None);
  if ((!shiftDown && !noMod) || !drawShapeAcceptsScroll(*kind, shiftDown))
  {
    return false;
  }

  const int delta = m_scrollAccumulator.consume(inputState);
  if (delta != 0)
  {
    static_cast<void>(applyDrawShapeScroll(
      m_tool.extensionManager().parameters(), *kind, m_tool.grid(), delta, shiftDown));
  }
  return true;
}

std::unique_ptr<GestureTracker> AssembleBrushToolController2D::acceptMouseDrag(
  const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }

  if (m_tool.shapeKind().has_value())
  {
    if (!inputState.checkModifierKeys(
          ModifierKeyPressed::No,
          ModifierKeyPressed::DontCare,
          ModifierKeyPressed::DontCare))
    {
      return nullptr;
    }

    if (m_tool.hasPendingShapeVolume())
    {
      if (!m_tool.canStartShapeVolumeDrag())
      {
        return nullptr;
      }
      return makeShapeVolumeExtrudeTracker(
        [this](const InputState& st) { m_tool.updateShapeVolumeExtrusion(st, true); },
        [this]() { m_tool.commitPendingShapeVolume(); },
        [this]() { m_tool.cancelPendingShapeVolume(); },
        [this](const InputState& st) { consumeMouseScroll(st); });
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
        DrawBrushShape2DDelegate{
          m_tool, map.worldBounds(), bounds, uses3DVolumeDraw(*m_tool.shapeKind())},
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
            ExtrudeBrushFace2DDelegate{m_tool, normal}, inputState, hitPt, hitPt);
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
    DrawBrushFace2DDelegate{m_tool, plane}, inputState, startPt, startPt);
}

void AssembleBrushToolController2D::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  m_tool.render(renderContext, renderBatch);

  if (m_tool.pendingShapeVolume())
  {
    renderShapeVolumeOverlay(
      *m_tool.pendingShapeVolume(), m_tool.currentShapeName(), renderContext, renderBatch);
  }

  const auto& polyhedron = m_tool.polyhedron();
  if (!polyhedron.empty())
  {
    auto renderService = render::RenderService{renderContext, renderBatch};
    renderService.setForegroundColor(pref(Preferences::HandleColor));
    renderService.setLineWidth(2.0f);

    for (const auto* edge : polyhedron.edges())
    {
      renderService.renderLine(
        vm::vec3f{edge->firstVertex()->position()},
        vm::vec3f{edge->secondVertex()->position()});
    }
    for (const auto* vertex : polyhedron.vertices())
    {
      renderService.renderHandle(vm::vec3f{vertex->position()});
    }

    if (polyhedron.polygon() && !polyhedron.faces().empty())
    {
      const auto* face = polyhedron.faces().front();
      const vm::vec3d normal = face->normal();
      const bool edgeOn =
        std::abs(vm::dot(normal, vm::vec3d{renderContext.camera().direction()})) < 0.05;
      if (edgeOn && inputState.modifierKeysDown(ModifierKeys::Shift))
      {
        const double handleRadius = static_cast<double>(pref(Preferences::HandleRadius));
        for (const auto* edge : polyhedron.edges())
        {
          if (inputState.camera().pickLineSegmentHandle(
                inputState.pickRay(),
                vm::segment3d{
                  edge->firstVertex()->position(), edge->secondVertex()->position()},
                handleRadius * 1.5))
          {
            renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
            renderService.setLineWidth(3.5f);
            for (const auto* hlEdge : polyhedron.edges())
            {
              renderService.renderLine(
                vm::vec3f{hlEdge->firstVertex()->position()},
                vm::vec3f{hlEdge->secondVertex()->position()});
            }
            break;
          }
        }
      }

      renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
      renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
      renderService.renderHeadsUp(
        edgeOn
          ? "Freeform Brush: Shift+Drag polygon edge to extrude, Enter = Create, Esc = Clear"
          : "Freeform Brush: Switch to side 2D view or 3D view and Shift+Drag to extrude, Esc = Clear");
    }
  }
}

bool AssembleBrushToolController2D::cancel()
{
  if (m_tool.cancelPendingShapeVolume())
  {
    return true;
  }

  if (m_tool.polyhedron().empty() && !m_tool.hasBrushes())
  {
    return false;
  }
  m_tool.clearHistory();
  m_tool.update(mdl::Polyhedron3{});
  return true;
}

} // namespace tb::ui
