/*
 Copyright (C) 2010 Kristian Duske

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

#include "ui/DrawShapeToolController2D.h"

#include "gl/Camera.h"
#include "mdl/Grid.h"
#include "mdl/Map.h"
#include "ui/DrawShapeTool.h"
#include "ui/HandleDragTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "vm/intersection.h"

namespace tb::ui
{
namespace
{

class DrawShapeDragDelegate : public HandleDragTrackerDelegate
{
private:
  DrawShapeTool& m_tool;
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
  DrawShapeDragDelegate(
    DrawShapeTool& tool,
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
    m_tool.update(currentBounds);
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
    if (updateBounds(
          inputState,
          dragState.initialHandlePosition,
          dragState.currentHandlePosition,
          proposedHandlePosition))
    {
      m_tool.refreshViews();
      return DragStatus::Continue;
    }
    return DragStatus::Deny;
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
      m_tool.update(currentBounds);
      m_tool.refreshViews();
    }

    return std::nullopt;
  }

  void mouseScroll(const InputState& inputState, const DragState& dragState) override
  {
    const auto kind = m_tool.currentExtensionKind();
    if (!hasScrollInput(inputState))
    {
      return;
    }
    const bool shiftDown = inputState.modifierKeysDown(ModifierKeys::Shift);
    if (
      inputState.modifierKeysDown(ModifierKeys::CtrlCmd)
      || inputState.modifierKeysDown(ModifierKeys::Alt)
      || !drawShapeAcceptsScroll(kind, shiftDown))
    {
      return;
    }
    const int delta = m_scrollAccumulator.consume(inputState);
    if (
      delta != 0
      && applyDrawShapeScroll(
        m_tool.extensionManager().parameters(), kind, m_tool.grid(), delta, shiftDown))
    {
      const auto currentBounds = makeBounds(
        inputState, dragState.initialHandlePosition, dragState.currentHandlePosition);
      if (!currentBounds.is_empty())
      {
        m_tool.extensionManager().parameters().setStairDragDirection(
          vm::step(dragState.initialHandlePosition, dragState.currentHandlePosition));
        m_tool.update(currentBounds);
        m_tool.refreshViews();
      }
    }
  }

  void render(
    const InputState&,
    const DragState&,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) const override
  {
    m_tool.render(renderContext, renderBatch);
  }

private:
  bool updateBounds(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& lastHandlePosition,
    const vm::vec3d& currentHandlePosition)
  {
    const auto lastBounds =
      makeBounds(inputState, initialHandlePosition, lastHandlePosition);
    const auto currentBounds =
      makeBounds(inputState, initialHandlePosition, currentHandlePosition);
    const auto lastDragDir = vm::step(initialHandlePosition, lastHandlePosition);
    const auto currentDragDir = vm::step(initialHandlePosition, currentHandlePosition);

    if (
      currentBounds.is_empty()
      || (currentBounds == lastBounds && currentDragDir == lastDragDir))
    {
      return false;
    }

    // the alien stairs follow the drag: which way it went from where it started
    m_tool.extensionManager().parameters().setStairDragDirection(currentDragDir);
    m_tool.update(currentBounds);
    return true;
  }

  vm::bbox3d makeBounds(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& currentHandlePosition) const
  {
    if (m_use3DVolume)
    {
      const auto& grid = m_tool.grid();
      const auto rawBounds = vm::merge(
        vm::bbox3d{initialHandlePosition, initialHandlePosition}, currentHandlePosition);
      const auto min = grid.snapDown(rawBounds.min);
      const auto max = grid.snapUp(rawBounds.max);

      const auto& camera = inputState.camera();
      const auto viewAxisType = vm::find_abs_max_component(camera.direction());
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

    auto bounds = snapBounds(
      inputState,
      vm::merge(
        vm::bbox3d{initialHandlePosition, initialHandlePosition}, currentHandlePosition));

    if (inputState.modifierKeysDown(ModifierKeys::Shift))
    {
      const auto viewAxis = vm::abs(vm::vec3d{inputState.camera().direction()});
      const auto orthoAxes = vm::vec3d{1, 1, 1} - viewAxis;

      // The max length of the bounds along any of the ortho axes:
      const auto maxLength = vm::get_abs_max_component(bounds.size() * orthoAxes);

      if (inputState.modifierKeysDown(ModifierKeys::Alt))
      {
        const auto lengthDiff = vm::vec3d{maxLength, maxLength, maxLength};

        // The direction in which the user is dragging per component:
        const auto dragDir = vm::step(initialHandlePosition, currentHandlePosition);
        bounds = vm::bbox3d{
          vm::mix(bounds.min, bounds.max - lengthDiff, vm::vec3d{1, 1, 1} - dragDir),
          vm::mix(bounds.max, bounds.min + lengthDiff, dragDir)};
      }
      else
      {
        // A vector where the ortho axes have maxLength and the view axis has the size of
        // the bounds in that direction
        const auto lengthDiff = viewAxis * bounds.size() + orthoAxes * maxLength;

        // The direction in which the user is dragging per component:
        const auto dragDir = vm::step(initialHandlePosition, currentHandlePosition);
        bounds = vm::bbox3d{
          vm::mix(bounds.min, bounds.max - lengthDiff, vm::vec3d{1, 1, 1} - dragDir),
          vm::mix(bounds.max, bounds.min + lengthDiff, dragDir)};
      }
    }

    return vm::intersect(bounds, m_worldBounds);
  }

  vm::bbox3d snapBounds(const InputState& inputState, const vm::bbox3d& bounds) const
  {
    const auto& grid = m_tool.grid();
    const auto min = grid.snapDown(bounds.min);
    const auto max = grid.snapUp(bounds.max);

    const auto& camera = inputState.camera();
    const auto& refBounds = m_referenceBounds;
    const auto factors =
      vm::vec3d{vm::abs(vm::get_abs_max_component_axis(camera.direction()))};
    return vm::bbox3d{
      vm::mix(min, refBounds.min, factors), vm::mix(max, refBounds.max, factors)};
  }
};

} // namespace

DrawShapeToolController2D::DrawShapeToolController2D(
  DrawShapeTool& tool, MapDocument& document)
  : m_tool{tool}
  , m_document{document}
{
}

Tool& DrawShapeToolController2D::tool()
{
  return m_tool;
}

const Tool& DrawShapeToolController2D::tool() const
{
  return m_tool;
}

void DrawShapeToolController2D::modifierKeyChange(const InputState& inputState)
{
  if (m_tool.hasPendingShapeVolume())
  {
    m_tool.updateShapeVolumeExtrusion(inputState, false);
  }
}

void DrawShapeToolController2D::mouseDown(const InputState& inputState)
{
  m_tool.handleShapeVolumeMouseDown(inputState);
}

void DrawShapeToolController2D::mouseUp(const InputState& inputState)
{
  m_tool.handleShapeVolumeMouseUp(inputState);
}

void DrawShapeToolController2D::mouseMove(const InputState& inputState)
{
  if (m_tool.hasPendingShapeVolume())
  {
    m_tool.updateShapeVolumeExtrusion(inputState, false);
  }
}

bool DrawShapeToolController2D::mouseClick(const InputState& inputState)
{
  return m_tool.handleShapeVolumeMouseClick(inputState);
}

bool DrawShapeToolController2D::mouseDoubleClick(const InputState& inputState)
{
  return m_tool.handleShapeVolumeMouseDoubleClick(inputState);
}

bool DrawShapeToolController2D::consumeMouseScroll(const InputState& inputState)
{
  if (!m_tool.active() || !m_tool.hasPendingShapeVolume() || !hasScrollInput(inputState))
  {
    return false;
  }

  const auto kind = m_tool.currentExtensionKind();
  const bool shiftDown = inputState.modifierKeysPressed(ModifierKeys::Shift);
  const bool noMod = inputState.modifierKeysPressed(ModifierKeys::None);
  if ((!shiftDown && !noMod) || !drawShapeAcceptsScroll(kind, shiftDown))
  {
    return false;
  }

  const int delta = m_scrollAccumulator.consume(inputState);
  if (
    delta != 0
    && applyDrawShapeScroll(
      m_tool.extensionManager().parameters(), kind, m_tool.grid(), delta, shiftDown))
  {
    if (const auto& pending = m_tool.pendingShapeVolume())
    {
      m_tool.update(pending->currentBounds);
      refreshViews();
    }
  }
  return true;
}

std::unique_ptr<GestureTracker> DrawShapeToolController2D::acceptMouseDrag(
  const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }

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
      [this]() { m_tool.cancelPendingShapeVolume(); });
  }

  auto& map = m_document.map();
  if (map.selection().hasAny())
  {
    return nullptr;
  }

  const auto& bounds = map.referenceBounds();
  const auto& camera = inputState.camera();
  const auto plane = vm::plane3d{
    bounds.min, vm::vec3d{vm::get_abs_max_component_axis(camera.direction())}};

  if (const auto distance = vm::intersect_ray_plane(inputState.pickRay(), plane))
  {
    const auto initialHandlePosition =
      vm::point_at_distance(inputState.pickRay(), *distance);
    return createHandleDragTracker(
      DrawShapeDragDelegate{
        m_tool,
        map.worldBounds(),
        map.referenceBounds(),
        uses3DVolumeDraw(m_tool.currentExtensionKind())},
      inputState,
      initialHandlePosition,
      initialHandlePosition);
  }

  return nullptr;
}

void DrawShapeToolController2D::render(
  const InputState&,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  if (m_tool.pendingShapeVolume())
  {
    m_tool.render(renderContext, renderBatch);
    renderShapeVolumeOverlay(
      *m_tool.pendingShapeVolume(),
      m_tool.extensionManager().currentExtension().name(),
      renderContext,
      renderBatch);
  }
}

bool DrawShapeToolController2D::cancel()
{
  return m_tool.cancelPendingShapeVolume();
}

} // namespace tb::ui
