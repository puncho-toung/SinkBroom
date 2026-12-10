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
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/PickResult.h"
#include "prefs/Preferences.h"
#include "render/RenderContext.h"
#include "ui/BendTool.h"
#include "ui/HandleDragTracker.h"
#include "ui/InputState.h"

#include "vm/plane.h"

namespace tb::ui
{
namespace
{

class BendDragDelegate : public HandleDragTrackerDelegate
{
private:
  BendTool& m_tool;
  BendHandleData m_handleData;

public:
  BendDragDelegate(BendTool& tool, BendHandleData handleData)
    : m_tool{tool}
    , m_handleData{std::move(handleData)}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    const vm::plane3d dragPlane{
      initialHandlePosition, vm::vec3d{inputState.camera().direction()}};
    return makeHandlePositionProposer(
      makePlaneHandlePicker(dragPlane, handleOffset),
      m_tool.snapToGrid()
        ? DragHandleSnapper{makeRelativeHandleSnapper(m_tool.grid())}
        : DragHandleSnapper{makeIdentityHandleSnapper()});
  }

  DragStatus update(
    const InputState&,
    const DragState&,
    const vm::vec3d& proposedHandlePosition) override
  {
    m_tool.updateBend(proposedHandlePosition);
    return DragStatus::Continue;
  }

  void end(const InputState&, const DragState&) override { m_tool.commitBend(); }

  void cancel(const DragState&) override { m_tool.cancelBend(); }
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
  if (const auto hit = m_tool.pickFaceHandle(
        inputState.pickRay(),
        inputState.camera(),
        static_cast<double>(pref(Preferences::HandleRadius))))
  {
    pickResult.addHit(*hit);
  }
}

std::unique_ptr<GestureTracker> BendToolController::acceptMouseDrag(
  const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }
  if (!inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return nullptr;
  }

  using namespace mdl::HitFilters;
  const auto& hit = inputState.pickResult().first(type(BendTool::FaceHandleHitType));
  if (!hit.isMatch())
  {
    return nullptr;
  }

  const auto& data = hit.target<BendHandleData>();
  if (!m_tool.beginBend(data.center, data.normal))
  {
    return nullptr;
  }

  return createHandleDragTracker(
    BendDragDelegate{m_tool, data},
    inputState,
    data.center,
    hit.hitPoint());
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
