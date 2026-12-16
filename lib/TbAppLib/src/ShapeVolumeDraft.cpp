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

#include "ui/ShapeVolumeDraft.h"

#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/Grid.h"
#include "prefs/Preferences.h"
#include "render/RenderService.h"
#include "ui/InputState.h"

#include "vm/distance.h"
#include "vm/line.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace tb::ui
{
namespace
{

std::pair<double, double> planarSpans(
  const vm::bbox3d& bounds, const vm::axis::type extrusionAxis)
{
  const auto sz = bounds.size();
  double a = 0.0;
  double b = 0.0;
  bool first = true;
  for (size_t i = 0; i < 3; ++i)
  {
    if (i == extrusionAxis)
    {
      continue;
    }
    if (first)
    {
      a = sz[i];
      first = false;
    }
    else
    {
      b = sz[i];
    }
  }
  return {a, b};
}

class ShapeVolumeExtrudeTracker : public GestureTracker
{
private:
  std::function<void(const InputState&)> m_onUpdate;
  std::function<void()> m_onCommit;
  std::function<void()> m_onCancel;
  std::function<void(const InputState&)> m_onScroll;
  std::chrono::steady_clock::time_point m_startedAt = std::chrono::steady_clock::now();

public:
  ShapeVolumeExtrudeTracker(
    std::function<void(const InputState&)> onUpdate,
    std::function<void()> onCommit,
    std::function<void()> onCancel,
    std::function<void(const InputState&)> onScroll = {})
    : m_onUpdate{std::move(onUpdate)}
    , m_onCommit{std::move(onCommit)}
    , m_onCancel{std::move(onCancel)}
    , m_onScroll{std::move(onScroll)}
  {
  }

  void mouseScroll(const InputState& inputState) override
  {
    if (m_onScroll)
    {
      m_onScroll(inputState);
    }
  }

  void modifierKeyChange(const InputState& inputState) override
  {
    if (m_onUpdate)
    {
      m_onUpdate(inputState);
    }
  }

  bool update(const InputState& inputState) override
  {
    if (m_onUpdate)
    {
      m_onUpdate(inputState);
    }
    return true;
  }

  void end(const InputState&) override
  {
    if (m_onCommit)
    {
      m_onCommit();
    }
  }

  void cancel() override
  {
    // InputEventRecorder turns a quick (<100ms) click with >=2px cursor drift into
    // DragStart + CancelEvent (suppressing Click). Do not destroy the pending shape
    // draft in that window so the immediately following Click/Up commits cleanly.
    if (std::chrono::steady_clock::now() - m_startedAt < std::chrono::milliseconds{110})
    {
      return;
    }
    if (m_onCancel)
    {
      m_onCancel();
    }
  }
};

} // namespace

vm::bbox3d makeInitial3DVolumeBounds(
  const vm::bbox3d& footprintBounds,
  const vm::axis::type extrusionAxis,
  const double baseCoord,
  const double preferredSign,
  const mdl::Grid& grid,
  const vm::bbox3d& worldBounds)
{
  const auto [spanA, spanB] = planarSpans(footprintBounds, extrusionAxis);
  const double minSpan = std::min(spanA, spanB);
  const double initialDepth = std::max(grid.actualSize(), grid.snap(minSpan));
  const double sign = preferredSign >= 0.0 ? 1.0 : -1.0;

  auto bounds = footprintBounds;
  const double targetCoord = baseCoord + sign * initialDepth;
  bounds.min[extrusionAxis] = std::min(baseCoord, targetCoord);
  bounds.max[extrusionAxis] = std::max(baseCoord, targetCoord);

  return vm::intersect(bounds, worldBounds);
}

ShapeVolumeDraft makeShapeVolumeDraft(
  const vm::bbox3d& footprintBounds,
  const vm::vec3d& extrusionAnchor,
  const vm::axis::type extrusionAxis,
  const double baseCoord,
  const double preferredSign,
  const float releaseMouseX,
  const float releaseMouseY,
  const mdl::Grid& grid,
  const vm::bbox3d& worldBounds,
  const std::optional<vm::axis::type> sheetAxis)
{
  auto base = footprintBounds;
  base.min[extrusionAxis] = baseCoord;
  base.max[extrusionAxis] = baseCoord;

  auto anchor = extrusionAnchor;
  anchor[extrusionAxis] = baseCoord;

  const double sign = preferredSign >= 0.0 ? 1.0 : -1.0;
  const auto initialBounds = makeInitial3DVolumeBounds(
    footprintBounds, extrusionAxis, baseCoord, sign, grid, worldBounds);

  return ShapeVolumeDraft{
    .baseBounds = base,
    .currentBounds = initialBounds,
    .extrusionAnchor = anchor,
    .extrusionAxis = extrusionAxis,
    .baseCoord = baseCoord,
    .initialSign = sign,
    .startMouseX = releaseMouseX,
    .startMouseY = releaseMouseY,
    .heightMoved = false,
    .sheetAxis = sheetAxis,
    .stage1Released = false,
    .confirmClickArmed = false,
    .createdAt = std::chrono::steady_clock::now(),
  };
}

bool isShapeVolumeConfirmGateOpen(const ShapeVolumeDraft& draft)
{
  return draft.stage1Released
         && (draft.confirmClickArmed || draft.heightMoved
             || (std::chrono::steady_clock::now() - draft.createdAt
                 >= ShapeVolumeConfirmBounceGuard));
}

void noteShapeVolumeMouseDown(ShapeVolumeDraft& draft, const InputState& inputState)
{
  if (
    inputState.mouseButtonsPressed(MouseButtons::Left) && draft.stage1Released
    && (draft.heightMoved
        || (std::chrono::steady_clock::now() - draft.createdAt
            >= ShapeVolumeConfirmBounceGuard)))
  {
    draft.confirmClickArmed = true;
  }
}

bool consumeShapeVolumeMouseUp(ShapeVolumeDraft& draft, const InputState& inputState)
{
  if (!inputState.mouseButtonsDown(MouseButtons::Left))
  {
    return false;
  }
  if (!draft.stage1Released)
  {
    draft.stage1Released = true;
    return false;
  }
  if (draft.confirmClickArmed)
  {
    draft.confirmClickArmed = false;
    return true;
  }
  return false;
}

bool canCommitShapeVolumeOnClick(ShapeVolumeDraft& draft, const InputState& inputState)
{
  if (!inputState.mouseButtonsDown(MouseButtons::Left))
  {
    return false;
  }
  if (!isShapeVolumeConfirmGateOpen(draft))
  {
    return false;
  }
  draft.confirmClickArmed = false;
  return true;
}

bool updateShapeVolumeDraftFromInput(
  ShapeVolumeDraft& draft,
  const InputState& inputState,
  const mdl::Grid& grid,
  const vm::bbox3d& worldBounds,
  const bool forceTrack)
{
  if (!inputState.mouseButtonsDown(MouseButtons::Left))
  {
    draft.stage1Released = true;
  }
  const float disp = std::hypot(
    inputState.mouseX() - draft.startMouseX, inputState.mouseY() - draft.startMouseY);
  const bool shiftDown = inputState.modifierKeysDown(ModifierKeys::Shift);

  if (!forceTrack && !draft.heightMoved && disp < 3.0f && !shiftDown)
  {
    return false;
  }

  draft.heightMoved = true;

  const auto axis = draft.extrusionAxis;
  const auto axisVec = vm::vec3d::axis(axis);
  const auto& camera = inputState.camera();
  const double viewDot = std::abs(vm::dot(vm::vec3d{camera.direction()}, axisVec));

  double targetCoord = draft.baseCoord + draft.initialSign * grid.actualSize();
  bool computed = false;

  if (viewDot < 0.95)
  {
    const auto line = vm::line3d{draft.extrusionAnchor, axisVec};
    const auto dist = vm::distance(inputState.pickRay(), line);
    if (
      !dist.parallel && dist.position1 > 1e-4
      && std::abs(vm::dot(inputState.pickRay().direction, axisVec)) < 0.995)
    {
      const auto hitPt = line.point + line.direction * dist.position2;
      targetCoord = grid.snap(hitPt[axis]);
      computed = true;
    }
  }

  if (!computed)
  {
    const double worldPerPixel =
      static_cast<double>(camera.perspectiveScalingFactor(vm::vec3f{draft.extrusionAnchor}));
    const double deltaWorld =
      static_cast<double>(draft.startMouseY - inputState.mouseY()) * worldPerPixel;
    targetCoord = grid.snap(draft.baseCoord + deltaWorld * draft.initialSign);
  }

  if (shiftDown)
  {
    const auto [spanA, spanB] = planarSpans(draft.baseBounds, axis);
    const double lockDepth = std::max(grid.actualSize(), grid.snap(std::max(spanA, spanB)));
    const double diff = targetCoord - draft.baseCoord;
    const double sign =
      std::abs(diff) > 1e-4 ? (diff > 0.0 ? 1.0 : -1.0) : draft.initialSign;
    targetCoord = draft.baseCoord + sign * lockDepth;
  }

  if (std::abs(targetCoord - draft.baseCoord) < grid.actualSize() * 0.5)
  {
    targetCoord = draft.baseCoord + draft.initialSign * grid.actualSize();
  }

  auto newBounds = draft.baseBounds;
  newBounds.min[axis] = std::min(draft.baseCoord, targetCoord);
  newBounds.max[axis] = std::max(draft.baseCoord, targetCoord);
  newBounds = vm::intersect(newBounds, worldBounds);

  if (newBounds.is_empty() || newBounds == draft.currentBounds)
  {
    return false;
  }

  draft.currentBounds = newBounds;
  return true;
}

void renderShapeVolumeOverlay(
  const ShapeVolumeDraft& draft,
  const std::string_view shapeName,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  auto renderService = render::RenderService{renderContext, renderBatch};
  const auto axis = draft.extrusionAxis;

  auto topCorner = draft.extrusionAnchor;
  const double distToMax = std::abs(draft.currentBounds.max[axis] - draft.baseCoord);
  const double distToMin = std::abs(draft.currentBounds.min[axis] - draft.baseCoord);
  topCorner[axis] = distToMax >= distToMin ? draft.currentBounds.max[axis]
                                           : draft.currentBounds.min[axis];

  renderService.setForegroundColor(pref(Preferences::HandleColor));
  renderService.setLineWidth(2.0f);
  renderService.renderLine(vm::vec3f{draft.extrusionAnchor}, vm::vec3f{topCorner});
  renderService.renderHandle(vm::vec3f{topCorner});

  const auto sz = draft.currentBounds.size();
  renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
  renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
  renderService.renderHeadsUp(fmt::format(
    "{} 3D Volume ({:.0f} x {:.0f} x {:.0f}) | Move: Height, Shift: 1:1, Left Click/Enter: Create, Esc/RMB: Cancel",
    shapeName,
    sz.x(),
    sz.y(),
    sz.z()));
}

std::unique_ptr<GestureTracker> makeShapeVolumeExtrudeTracker(
  std::function<void(const InputState&)> onUpdate,
  std::function<void()> onCommit,
  std::function<void()> onCancel,
  std::function<void(const InputState&)> onScroll)
{
  return std::make_unique<ShapeVolumeExtrudeTracker>(
    std::move(onUpdate), std::move(onCommit), std::move(onCancel), std::move(onScroll));
}

} // namespace tb::ui
