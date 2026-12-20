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

#include "ui/BendToolController.h"

#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/PickResult.h"
#include "prefs/Preferences.h"
#include "render/RenderContext.h"
#include "ui/BendTool.h"
#include "ui/HandleDragTracker.h"
#include "ui/InputState.h"
#include "ui/Lasso.h"
#include "ui/MapDocument.h"

#include "vm/intersection.h"
#include "vm/plane.h"

#include <algorithm>

namespace tb::ui
{
namespace
{

vm::plane3d makeBendDragPlane(
  const InputState& inputState, const vm::vec3d& anchorPoint)
{
  const auto& camera = inputState.camera();
  if (
    camera.perspectiveProjection()
    && inputState.modifierKeysDown(ModifierKeys::Alt))
  {
    const auto camDir = vm::vec3d{camera.direction()};
    const auto horizDir = vm::vec3d{camDir.x(), camDir.y(), 0.0};
    if (!vm::is_zero(horizDir, 1e-4))
    {
      return vm::plane3d{anchorPoint, vm::normalize(horizDir)};
    }
  }
  return vm::plane3d{anchorPoint, vm::vec3d{camera.direction()}};
}

class BendDragDelegate : public HandleDragTrackerDelegate
{
private:
  BendTool& m_tool;
  ScrollNotchAccumulator m_scrollAccumulator;

public:
  explicit BendDragDelegate(BendTool& tool)
    : m_tool{tool}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    return makeHandlePositionProposer(
      makePlaneHandlePicker(
        makeBendDragPlane(inputState, initialHandlePosition), handleOffset),
      m_tool.snapToGrid()
        ? DragHandleSnapper{makeRelativeHandleSnapper(m_tool.grid())}
        : DragHandleSnapper{makeIdentityHandleSnapper()});
  }

  std::optional<UpdateDragConfig> modifierKeyChange(
    const InputState& inputState, const DragState& dragState) override
  {
    if (!inputState.camera().perspectiveProjection())
    {
      return std::nullopt;
    }
    return UpdateDragConfig{
      makeHandlePositionProposer(
        makePlaneHandlePicker(
          makeBendDragPlane(inputState, dragState.currentHandlePosition),
          dragState.handleOffset),
        m_tool.snapToGrid()
          ? DragHandleSnapper{makeRelativeHandleSnapper(m_tool.grid())}
          : DragHandleSnapper{makeIdentityHandleSnapper()}),
      ResetInitialHandlePosition::Keep};
  }

  DragStatus update(
    const InputState&,
    const DragState&,
    const vm::vec3d& proposedHandlePosition) override
  {
    m_tool.updateBend(proposedHandlePosition);
    return DragStatus::Continue;
  }

  void mouseScroll(const InputState& inputState, const DragState&) override
  {
    if (!inputState.modifierKeysPressed(ModifierKeys::None))
    {
      return;
    }
    const int delta = m_scrollAccumulator.consume(inputState);
    if (delta != 0)
    {
      m_tool.setSlices(m_tool.slices() + delta);
    }
  }

  void end(const InputState&, const DragState&) override { m_tool.commitBend(); }

  void cancel(const DragState&) override { m_tool.cancelBend(); }
};

class BendLassoDragDelegate : public HandleDragTrackerDelegate
{
public:
  static constexpr double LassoDistance = 64.0;

private:
  BendTool& m_tool;
  std::unique_ptr<Lasso> m_lasso;

public:
  explicit BendLassoDragDelegate(BendTool& tool)
    : m_tool{tool}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    const auto& camera = inputState.camera();
    m_lasso = std::make_unique<Lasso>(camera, LassoDistance, initialHandlePosition);

    const auto plane =
      vm::orthogonal_plane(initialHandlePosition, vm::vec3d{camera.direction()});
    return makeHandlePositionProposer(
      makePlaneHandlePicker(plane, handleOffset), makeIdentityHandleSnapper());
  }

  DragStatus update(
    const InputState&,
    const DragState&,
    const vm::vec3d& proposedHandlePosition) override
  {
    m_lasso->update(proposedHandlePosition);
    return DragStatus::Continue;
  }

  void end(const InputState& inputState, const DragState&) override
  {
    m_tool.selectVerticesInLasso(
      *m_lasso,
      inputState.modifierKeysDown(ModifierKeys::Shift)
        || inputState.modifierKeysDown(ModifierKeys::CtrlCmd));
  }

  void cancel(const DragState&) override {}

  void render(
    const InputState&,
    const DragState&,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) const override
  {
    m_lasso->render(renderContext, renderBatch);
  }
};

} // namespace

BendToolController::BendToolController(BendTool& tool)
  : m_tool{tool}
{
}

BendToolController::~BendToolController() = default;

Tool& BendToolController::tool()
{
  return m_tool;
}

const Tool& BendToolController::tool() const
{
  return m_tool;
}

void BendToolController::pick(const InputState& inputState, mdl::PickResult& pickResult)
{
  m_tool.pickHandles(
    inputState.pickRay(),
    inputState.camera(),
    static_cast<double>(pref(Preferences::HandleRadius)),
    pickResult);
}

bool BendToolController::mouseClick(const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return false;
  }
  const bool noMod = inputState.modifierKeysPressed(ModifierKeys::None);
  const bool ctrlMod = inputState.modifierKeysPressed(ModifierKeys::CtrlCmd);
  if (!noMod && !ctrlMod)
  {
    return false;
  }

  using namespace mdl::HitFilters;
  if (const auto& vHit = inputState.pickResult().first(type(BendTool::VertexHandleHitType));
      vHit.isMatch())
  {
    m_tool.selectVertexHandle(vHit.target<vm::vec3d>(), ctrlMod);
    return true;
  }
  if (const auto& fHit = inputState.pickResult().first(type(BendTool::FaceHandleHitType));
      fHit.isMatch())
  {
    m_tool.selectFaceHandle(fHit.target<BendHandleData>());
    return true;
  }
  if (ctrlMod)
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
      m_tool.deselectAllHandles();
      return false;
    }
    if (m_tool.hasSelectedHandle())
    {
      m_tool.deselectAllHandles();
      return true;
    }
    return false;
  }
  return true;
}

bool BendToolController::consumeMouseScroll(const InputState& inputState)
{
  if (
    !m_tool.active() || m_tool.dragging()
    || (!m_tool.hasSelectedHandle() && !m_tool.hasPreview())
    || !inputState.modifierKeysPressed(ModifierKeys::None) || !hasScrollInput(inputState))
  {
    return false;
  }

  const int delta = m_scrollAccumulator.consume(inputState);
  if (delta != 0)
  {
    m_tool.setSlices(m_tool.slices() + delta);
  }
  return true;
}

std::unique_ptr<GestureTracker> BendToolController::acceptMouseDrag(
  const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }

  const bool noMod = inputState.modifierKeysPressed(ModifierKeys::None);
  const bool altMod = inputState.modifierKeysPressed(ModifierKeys::Alt);
  const bool shiftMod = inputState.modifierKeysPressed(ModifierKeys::Shift);

  using namespace mdl::HitFilters;
  if (noMod || altMod)
  {
    if (
      const auto& vHit =
        inputState.pickResult().first(type(BendTool::VertexHandleHitType));
      vHit.isMatch())
    {
      const auto& pos = vHit.target<vm::vec3d>();
      const bool alreadySelected =
        std::ranges::any_of(m_tool.selectedVertices(), [&](const auto& p) {
          return vm::squared_distance(p, pos) <= 1e-6;
        });
      if (!alreadySelected)
      {
        m_tool.selectVertexHandle(pos, false);
      }
      if (!m_tool.beginBendFromSelectedVertices())
      {
        return nullptr;
      }
      vm::vec3d centroid{0, 0, 0};
      for (const auto& p : m_tool.selectedVertices())
      {
        centroid = centroid + p;
      }
      centroid = centroid / static_cast<double>(m_tool.selectedVertices().size());
      return createHandleDragTracker(
        BendDragDelegate{m_tool}, inputState, centroid, vHit.hitPoint());
    }

    if (
      const auto& fHit = inputState.pickResult().first(type(BendTool::FaceHandleHitType));
      fHit.isMatch())
    {
      const auto& data = fHit.target<BendHandleData>();
      m_tool.selectFaceHandle(data);
      if (!m_tool.beginBend(data.center, data.normal))
      {
        return nullptr;
      }
      return createHandleDragTracker(
        BendDragDelegate{m_tool}, inputState, data.center, fHit.hitPoint());
    }
  }

  // Empty-space drag starts vertex-selection lasso only when geometry is selected.
  // Ctrl+empty drag or dragging with nothing selected falls through to brush marquee.
  if (m_tool.applies() && (noMod || shiftMod))
  {
    const auto& camera = inputState.camera();
    const auto plane = vm::orthogonal_plane(
      vm::vec3d{camera.defaultPoint(
        static_cast<float>(BendLassoDragDelegate::LassoDistance))},
      vm::vec3d{camera.direction()});
    if (const auto distance = vm::intersect_ray_plane(inputState.pickRay(), plane))
    {
      const auto initialPoint = vm::point_at_distance(inputState.pickRay(), *distance);
      return createHandleDragTracker(
        BendLassoDragDelegate{m_tool}, inputState, initialPoint, initialPoint);
    }
  }

  return nullptr;
}

void BendToolController::setRenderOptions(
  const InputState&, render::RenderContext& renderContext) const
{
  if (m_tool.hasPreview())
  {
    renderContext.setHideSelection();
  }
}

void BendToolController::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  m_tool.render(renderContext, renderBatch, inputState.pickResult());
}

bool BendToolController::cancel()
{
  return m_tool.cancel();
}

} // namespace tb::ui
