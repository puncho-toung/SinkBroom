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

#include "ui/DrawShapeToolController3D.h"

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
#include "ui/DrawShapeTool.h"
#include "ui/HandleDragTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "vm/bbox.h"
#include "vm/line.h"
#include "vm/plane.h"

namespace tb::ui
{
namespace
{

class DrawShapeDragDelegate : public HandleDragTrackerDelegate
{
private:
  DrawShapeTool& m_tool;
  vm::bbox3d m_worldBounds;
  vm::plane3d m_basePlane;
  vm::axis::type m_extrusionAxis;
  double m_preferredSign;
  bool m_use3DVolume;
  bool m_draggedHeightWithAlt = false;
  mutable vm::bbox3d m_lastFootprint;
  mutable vm::vec3d m_lastCorner;
  vm::vec3d m_initialStairDragDirection;
  ScrollNotchAccumulator m_scrollAccumulator;

public:
  DrawShapeDragDelegate(
    DrawShapeTool& tool,
    const vm::bbox3d& worldBounds,
    const vm::plane3d& basePlane,
    const vm::axis::type extrusionAxis,
    const double preferredSign,
    const bool use3DVolume)
    : m_tool{tool}
    , m_worldBounds{worldBounds}
    , m_basePlane{basePlane}
    , m_extrusionAxis{extrusionAxis}
    , m_preferredSign{preferredSign}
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

    return makeHandlePositionProposer(
      makePlaneHandlePicker(m_basePlane, handleOffset),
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
        m_tool.extensionManager().parameters().setStairDragDirection(
          vm::step(dragState.initialHandlePosition, dragState.currentHandlePosition));
        m_tool.update(currentBounds);
        m_tool.refreshViews();
      }
    }

    if (inputState.modifierKeys() == ModifierKeys::Alt)
    {
      m_draggedHeightWithAlt = true;
      return UpdateDragConfig{
        makeHandlePositionProposer(
          makeLineHandlePicker(
            vm::line3d{dragState.currentHandlePosition, vm::vec3d::axis(m_extrusionAxis)},
            dragState.handleOffset),
          makeIdentityHandleSnapper()),
        ResetInitialHandlePosition::Keep};
    }

    return UpdateDragConfig{
      makeHandlePositionProposer(
        makePlaneHandlePicker(
          vm::plane3d{dragState.currentHandlePosition, vm::vec3d::axis(m_extrusionAxis)},
          dragState.handleOffset),
        makeIdentityHandleSnapper()),
      ResetInitialHandlePosition::Keep};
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

  void end(const InputState& inputState, const DragState& dragState) override
  {
    if (m_use3DVolume && !m_draggedHeightWithAlt)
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
    if (m_use3DVolume && !m_draggedHeightWithAlt)
    {
      const auto& grid = m_tool.grid();
      auto footprint = vm::bbox3d{
        grid.snapDown(vm::correct(vm::min(initialHandlePosition, currentHandlePosition))),
        grid.snapUp(vm::correct(vm::max(initialHandlePosition, currentHandlePosition))),
      };
      const double baseCoord = grid.snap(initialHandlePosition[m_extrusionAxis]);
      footprint.min[m_extrusionAxis] = baseCoord;
      footprint.max[m_extrusionAxis] = baseCoord;

      const auto cameraPosition = vm::vec3d{inputState.camera().position()};
      for (size_t i = 0; i < 3; ++i)
      {
        if (i == m_extrusionAxis)
        {
          continue;
        }
        if (footprint.max[i] <= footprint.min[i])
        {
          if (footprint.min[i] < cameraPosition[i])
          {
            footprint.max[i] = footprint.min[i] + grid.actualSize();
          }
          else
          {
            footprint.min[i] = footprint.max[i] - grid.actualSize();
          }
        }
      }

      if (inputState.modifierKeysDown(ModifierKeys::Shift))
      {
        const auto axisMask = vm::vec3d::axis(m_extrusionAxis);
        const auto planarMask = vm::vec3d{1, 1, 1} - axisMask;
        const auto maxLength = vm::get_abs_max_component(footprint.size() * planarMask);
        const auto lengthDiff = planarMask * maxLength;
        const auto dragDir = vm::step(initialHandlePosition, currentHandlePosition);
        footprint = vm::bbox3d{
          vm::mix(footprint.min, footprint.max - lengthDiff, vm::vec3d{1, 1, 1} - dragDir),
          vm::mix(footprint.max, footprint.min + lengthDiff, dragDir),
        };
        footprint.min[m_extrusionAxis] = baseCoord;
        footprint.max[m_extrusionAxis] = baseCoord;
      }

      m_lastFootprint = footprint;
      const auto dragDir = vm::step(initialHandlePosition, currentHandlePosition);
      m_lastCorner = vm::mix(footprint.min, footprint.max, dragDir);
      m_lastCorner[m_extrusionAxis] = baseCoord;

      return makeInitial3DVolumeBounds(
        footprint, m_extrusionAxis, baseCoord, m_preferredSign, grid, m_worldBounds);
    }

    auto bounds = snapBounds(
      inputState,
      vm::bbox3d{
        vm::min(initialHandlePosition, currentHandlePosition),
        vm::max(initialHandlePosition, currentHandlePosition),
      });

    if (inputState.modifierKeysDown(ModifierKeys::Shift))
    {
      const auto includeZAxis = inputState.modifierKeysDown(ModifierKeys::Alt);

      const auto xyAxes = vm::vec3d{1, 0, 0} + vm::vec3d{0, 1, 0};
      const auto zAxis = vm::vec3d{0, 0, 1};
      const auto allAxes = vm::vec3d{1, 1, 1};
      const auto noAxis = vm::vec3d{0, 0, 0};
      const auto maxLengthAxes = includeZAxis ? allAxes : xyAxes;
      const auto zLengthAxis = includeZAxis ? noAxis : zAxis;

      const auto maxLength = vm::get_abs_max_component(bounds.size() * maxLengthAxes);

      const auto lengthDiff = zLengthAxis * bounds.size() + maxLengthAxes * maxLength;

      // The direction in which the user is dragging per component:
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

    // prevent flickering due to very small rounding errors
    bounds.min = vm::correct(bounds.min);
    bounds.max = vm::correct(bounds.max);

    const auto& grid = m_tool.grid();
    bounds.min = grid.snapDown(bounds.min);
    bounds.max = grid.snapUp(bounds.max);

    const auto& camera = inputState.camera();
    const auto cameraPosition = vm::vec3d{camera.position()};

    for (size_t i = 0; i < 3; i++)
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

} // namespace

DrawShapeToolController3D::DrawShapeToolController3D(
  DrawShapeTool& tool, MapDocument& document)
  : m_tool{tool}
  , m_document{document}
{
}

Tool& DrawShapeToolController3D::tool()
{
  return m_tool;
}

const Tool& DrawShapeToolController3D::tool() const
{
  return m_tool;
}

void DrawShapeToolController3D::modifierKeyChange(const InputState& inputState)
{
  if (m_tool.hasPendingShapeVolume())
  {
    m_tool.updateShapeVolumeExtrusion(inputState, false);
  }
}

void DrawShapeToolController3D::mouseDown(const InputState& inputState)
{
  m_tool.handleShapeVolumeMouseDown(inputState);
}

void DrawShapeToolController3D::mouseUp(const InputState& inputState)
{
  m_tool.handleShapeVolumeMouseUp(inputState);
}

void DrawShapeToolController3D::mouseMove(const InputState& inputState)
{
  if (m_tool.hasPendingShapeVolume())
  {
    m_tool.updateShapeVolumeExtrusion(inputState, false);
  }
}

bool DrawShapeToolController3D::mouseClick(const InputState& inputState)
{
  return m_tool.handleShapeVolumeMouseClick(inputState);
}

bool DrawShapeToolController3D::mouseDoubleClick(const InputState& inputState)
{
  return m_tool.handleShapeVolumeMouseDoubleClick(inputState);
}

bool DrawShapeToolController3D::consumeMouseScroll(const InputState& inputState)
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
  if (delta != 0)
  {
    static_cast<void>(applyDrawShapeScroll(
      m_tool.extensionManager().parameters(), kind, m_tool.grid(), delta, shiftDown));
  }
  return true;
}

std::unique_ptr<GestureTracker> DrawShapeToolController3D::acceptMouseDrag(
  const InputState& inputState)
{
  using namespace mdl::HitFilters;

  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }

  if (!inputState.checkModifierKeys(
        ModifierKeyPressed::No, ModifierKeyPressed::DontCare, ModifierKeyPressed::DontCare))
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

  auto& map = m_document.map();
  if (map.selection().hasAny())
  {
    return nullptr;
  }

  const auto& hit = inputState.pickResult().first(
    type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType));
  const auto initialHandlePosition =
    hit.isMatch() ? hit.hitPoint() : inputState.defaultPointUnderMouse();

  const bool use3D = uses3DVolumeDraw(m_tool.currentExtensionKind());
  auto extrusionAxis = vm::axis::z;
  auto basePlane = vm::horizontal_plane(initialHandlePosition);
  double preferredSign =
    static_cast<double>(inputState.camera().position().z()) >= initialHandlePosition.z()
      ? 1.0
      : -1.0;

  if (use3D)
  {
    if (const auto faceHandle = mdl::hitToFaceHandle(hit))
    {
      const auto normal = faceHandle->face().normal();
      extrusionAxis = vm::find_abs_max_component(normal);
      basePlane = vm::plane3d{initialHandlePosition, vm::vec3d::axis(extrusionAxis)};
      preferredSign = normal[extrusionAxis] >= 0.0 ? 1.0 : -1.0;
    }
  }

  return createHandleDragTracker(
    DrawShapeDragDelegate{
      m_tool, map.worldBounds(), basePlane, extrusionAxis, preferredSign, use3D},
    inputState,
    initialHandlePosition,
    initialHandlePosition);
}

void DrawShapeToolController3D::render(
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

bool DrawShapeToolController3D::cancel()
{
  return m_tool.cancelPendingShapeVolume();
}

} // namespace tb::ui
