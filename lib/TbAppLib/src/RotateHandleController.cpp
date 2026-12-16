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

#include "ui/RotateHandleController.h"

#include "base/Color.h"
#include "base/Macros.h"
#include "base/PreferenceManager.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/NodeHandles.h"
#include "prefs/Preferences.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "render/TextAnchor.h"
#include "ui/AngleIndicatorRenderer.h"
#include "ui/HandleDragTracker.h"
#include "ui/InputState.h"
#include "ui/MoveHandleDragTracker.h"
#include "ui/ToolController.h"

#include "kd/string_utils.h"

#include "vm/intersection.h"
#include "vm/line.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace tb::ui
{

RingDragTracker::~RingDragTracker() = default;

bool RingDragTracker::tryApply(
  const vm::vec3d& center, const vm::vec3d& axis, const double angle)
{
  apply(center, axis, angle);
  return true;
}

TranslateDragTracker::~TranslateDragTracker() = default;

RotateHandleDelegate::~RotateHandleDelegate() = default;

void RotateHandleDelegate::handleClicked(RotateHandle::HitArea) {}

std::unique_ptr<TranslateDragTracker> RotateHandleDelegate::beginTranslateDrag(
  RotateHandle::HitArea)
{
  return nullptr;
}

PointHandleDelegate::~PointHandleDelegate() = default;

DragHandleSnapper PointHandleDelegate::makeDragHandleSnapper(
  const SnapMode snapMode) const
{
  return makeDragHandleSnapperFromSnapMode(grid(), snapMode);
}

namespace
{

using RenderHighlight = std::function<void(
  const InputState&,
  render::RenderContext&,
  render::RenderBatch&,
  RotateHandle::HitArea)>;

class RingDragDelegate : public HandleDragTrackerDelegate
{
private:
  RotateHandleDelegate& m_delegate;
  RotateHandle::HitArea m_area;
  RenderHighlight m_renderHighlight;
  std::unique_ptr<RingDragTracker> m_session;
  double m_angle = 0.0;

public:
  RingDragDelegate(
    RotateHandleDelegate& delegate,
    const RotateHandle::HitArea area,
    RenderHighlight renderHighlight)
    : m_delegate{delegate}
    , m_area{area}
    , m_renderHighlight{std::move(renderHighlight)}
    , m_session{delegate.beginRingDrag()}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& /* initialHandlePosition */,
    const vm::vec3d& handleOffset) override
  {
    const auto center = m_delegate.handleCenter();
    const auto axis = m_delegate.handle().rotationAxis(m_area);
    const auto radius = m_delegate.handle().majorHandleRadius(inputState.camera());

    return makeHandlePositionProposer(
      makeCircleHandlePicker(center, axis, radius, handleOffset),
      makeCircleHandleSnapper(
        m_delegate.grid(), m_delegate.handleSnapAngle(), center, axis, radius));
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const auto center = m_delegate.handleCenter();
    const auto axis = m_delegate.handle().rotationAxis(m_area);
    const auto ref = vm::normalize(dragState.initialHandlePosition - center);
    const auto vec = vm::normalize(proposedHandlePosition - center);
    const auto angle = vm::measure_angle(vec, ref, axis);
    if (!m_session->tryApply(center, axis, angle))
    {
      return DragStatus::Deny;
    }

    m_angle = angle;
    return DragStatus::Continue;
  }

  void end(const InputState&, const DragState&) override { m_session->end(); }

  void cancel(const DragState&) override { m_session->cancel(); }

  bool needsPickResult() const override { return false; }

  void setRenderOptions(
    const InputState&, render::RenderContext& renderContext) const override
  {
    renderContext.setForceShowSelectionGuide();
  }

  void render(
    const InputState& inputState,
    const DragState& dragState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) const override
  {
    m_renderHighlight(inputState, renderContext, renderBatch, m_area);

    const auto center = m_delegate.handleCenter();

    // show the shortest equivalent angle, e.g. -5 instead of 355
    const auto normalizedAngle =
      m_angle > vm::Cd::pi() ? m_angle - vm::Cd::two_pi() : m_angle;

    renderAngleIndicator(
      renderBatch,
      m_delegate.handle().majorHandleRadius(renderContext.camera()),
      center,
      m_delegate.handle().rotationAxis(m_area),
      dragState.initialHandlePosition,
      normalizedAngle);

    const auto degrees = vm::to_degrees(normalizedAngle);
    renderAngleText(renderContext, renderBatch, center, degrees);
  }
};

class RingHandlePart : public ToolController
{
protected:
  RotateHandleDelegate& m_delegate;

protected:
  explicit RingHandlePart(RotateHandleDelegate& delegate)
    : m_delegate{delegate}
  {
  }

private:
  Tool& tool() override { return m_delegate.tool(); }

  const Tool& tool() const override { return m_delegate.tool(); }

  bool mouseClick(const InputState& inputState) override
  {
    using namespace mdl::HitFilters;

    if (!inputState.mouseButtonsPressed(MouseButtons::Left))
    {
      return false;
    }

    const auto& hit = inputState.pickResult().first(type(RotateHandle::HandleHitType));
    if (!hit.isMatch())
    {
      return false;
    }

    const auto area = hit.target<RotateHandle::HitArea>();
    if (!RotateHandle::isRotationArea(area))
    {
      return false;
    }

    m_delegate.handleClicked(area);
    return true;
  }

  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override
  {
    using namespace mdl::HitFilters;

    if (
      inputState.mouseButtons() != MouseButtons::Left
      || inputState.modifierKeys() != ModifierKeys::None)
    {
      return nullptr;
    }

    const auto& hit = inputState.pickResult().first(type(RotateHandle::HandleHitType));
    if (!hit.isMatch())
    {
      return nullptr;
    }

    const auto area = hit.target<RotateHandle::HitArea>();
    if (!RotateHandle::isRotationArea(area))
    {
      return nullptr;
    }

    // We cannot use the hit's hitpoint because it is on the surface of the handle torus,
    // whereas our drag snapper expects it to be on the plane defined by the handle
    // center and the rotation axis.
    const auto center = m_delegate.handleCenter();
    const auto axis = m_delegate.handle().rotationAxis(area);

    if (
      const auto distance =
        vm::intersect_ray_plane(inputState.pickRay(), vm::plane3d{center, axis}))
    {
      const auto initialHandlePosition =
        vm::point_at_distance(inputState.pickRay(), *distance);
      auto renderHighlight = [this](
                               const auto& inputState_,
                               auto& renderContext,
                               auto& renderBatch,
                               const auto area_) {
        doRenderHighlight(inputState_, renderContext, renderBatch, area_);
      };

      return createHandleDragTracker(
        RingDragDelegate{m_delegate, area, std::move(renderHighlight)},
        inputState,
        initialHandlePosition,
        initialHandlePosition);
    }

    return nullptr;
  }

  void render(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) override
  {
    using namespace mdl::HitFilters;

    if (!inputState.anyToolDragging())
    {
      const auto& hit = inputState.pickResult().first(type(RotateHandle::HandleHitType));
      if (hit.isMatch())
      {
        const auto area = hit.target<RotateHandle::HitArea>();
        if (RotateHandle::isRotationArea(area))
        {
          doRenderHighlight(inputState, renderContext, renderBatch, area);
        }
      }
    }
  }

  bool cancel() override { return false; }

private:
  virtual void doRenderHighlight(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    RotateHandle::HitArea area) = 0;
};

class RingHandlePart2D : public RingHandlePart
{
public:
  explicit RingHandlePart2D(RotateHandleDelegate& delegate)
    : RingHandlePart{delegate}
  {
  }

private:
  void doRenderHighlight(
    const InputState&,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    RotateHandle::HitArea area) override
  {
    m_delegate.handle().renderHighlight2D(renderContext, renderBatch, area);
  }
};

class RingHandlePart3D : public RingHandlePart
{
public:
  explicit RingHandlePart3D(RotateHandleDelegate& delegate)
    : RingHandlePart{delegate}
  {
  }

private:
  void doRenderHighlight(
    const InputState&,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    RotateHandle::HitArea area) override
  {
    m_delegate.handle().renderHighlight3D(renderContext, renderBatch, area);
  }
};

class PointHandleDragDelegate : public MoveHandleDragTrackerDelegate
{
private:
  PointHandleDelegate& m_delegate;

public:
  explicit PointHandleDragDelegate(PointHandleDelegate& delegate)
    : m_delegate{delegate}
  {
  }

  DragStatus move(
    const InputState&, const DragState&, const vm::vec3d& proposedHandlePosition) override
  {
    m_delegate.setHandlePosition(proposedHandlePosition);
    return DragStatus::Continue;
  }

  void end(const InputState&, const DragState&) override {}

  void cancel(const DragState& dragState) override
  {
    m_delegate.setHandlePosition(dragState.initialHandlePosition);
  }

  bool needsPickResult() const override { return false; }

  void render(
    const InputState&,
    const DragState&,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) const override
  {
    m_delegate.renderHighlight(renderContext, renderBatch);
  }

  DragHandleSnapper makeDragHandleSnapper(
    const InputState&, const SnapMode snapMode) const override
  {
    return m_delegate.makeDragHandleSnapper(snapMode);
  }
};

class PointHandlePart : public ToolController
{
private:
  PointHandleDelegate& m_delegate;
  mdl::HitFilter m_hitFilter;
  AcceptPointHandleDrag m_acceptDrag;

public:
  PointHandlePart(
    PointHandleDelegate& delegate,
    mdl::HitFilter hitFilter,
    AcceptPointHandleDrag acceptDrag)
    : m_delegate{delegate}
    , m_hitFilter{std::move(hitFilter)}
    , m_acceptDrag{std::move(acceptDrag)}
  {
  }

private:
  Tool& tool() override { return m_delegate.tool(); }

  const Tool& tool() const override { return m_delegate.tool(); }

  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override
  {
    if (!m_acceptDrag(inputState))
    {
      return nullptr;
    }

    const auto& hit = inputState.pickResult().first(m_hitFilter);
    if (!hit.isMatch())
    {
      return nullptr;
    }

    return createMoveHandleDragTracker(
      PointHandleDragDelegate{m_delegate},
      inputState,
      m_delegate.handlePosition(),
      hit.hitPoint());
  }

  void render(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) override
  {
    if (
      !inputState.anyToolDragging()
      && inputState.pickResult().first(m_hitFilter).isMatch())
    {
      m_delegate.renderHighlight(renderContext, renderBatch);
    }
  }

  bool cancel() override { return false; }
};

mdl::HitFilter centerHandleHitFilter()
{
  using namespace mdl::HitFilters;
  return type(RotateHandle::HandleHitType) && mdl::HitFilter{[](const mdl::Hit& hit) {
           return hit.target<RotateHandle::HitArea>() == RotateHandle::HitArea::Center;
         }};
}

bool acceptCenterHandleDrag(const InputState& inputState)
{
  using namespace mdl::HitFilters;
  if (
    !inputState.mouseButtonsPressed(MouseButtons::Left)
    || !inputState.checkModifierKeys(
      ModifierKeyPressed::No, ModifierKeyPressed::DontCare, ModifierKeyPressed::No))
  {
    return false;
  }

  if (inputState.checkModifierKey(ModifierKeyPressed::Yes, ModifierKeys::Alt))
  {
    return true;
  }

  return !inputState.pickResult()
            .first(type(
              mdl::VertexHandle::HandleHitType | mdl::EdgeHandle::HandleHitType
              | mdl::FaceHandle::HandleHitType))
            .isMatch();
}

class CenterHandlePointDelegate : public PointHandleDelegate
{
protected:
  RotateHandleDelegate& m_delegate;

public:
  explicit CenterHandlePointDelegate(RotateHandleDelegate& delegate)
    : m_delegate{delegate}
  {
  }

  Tool& tool() override { return m_delegate.tool(); }

  const Tool& tool() const override { return m_delegate.tool(); }

  const mdl::Grid& grid() const override { return m_delegate.grid(); }

  vm::vec3d handlePosition() const override { return m_delegate.handleCenter(); }

  void setHandlePosition(const vm::vec3d& position) override
  {
    m_delegate.setHandleCenter(position);
  }
};

class CenterHandlePointDelegate2D : public CenterHandlePointDelegate
{
public:
  using CenterHandlePointDelegate::CenterHandlePointDelegate;

  void renderHighlight(
    render::RenderContext& renderContext, render::RenderBatch& renderBatch) const override
  {
    m_delegate.handle().renderHighlight2D(
      renderContext, renderBatch, RotateHandle::HitArea::Center);
  }
};

class CenterHandlePointDelegate3D : public CenterHandlePointDelegate
{
public:
  using CenterHandlePointDelegate::CenterHandlePointDelegate;

  void renderHighlight(
    render::RenderContext& renderContext, render::RenderBatch& renderBatch) const override
  {
    m_delegate.handle().renderHighlight3D(
      renderContext, renderBatch, RotateHandle::HitArea::Center);
  }
};

// the point delegate base is constructed before the PointHandlePart base regardless of
// initializer list order, since base classes are constructed in declaration order -- so
// the reference PointHandlePart stores below always refers to a fully constructed object
class CenterHandlePart2D : private CenterHandlePointDelegate2D, public PointHandlePart
{
public:
  explicit CenterHandlePart2D(RotateHandleDelegate& delegate)
    : CenterHandlePointDelegate2D{delegate}
    , PointHandlePart{
        static_cast<CenterHandlePointDelegate2D&>(*this),
        centerHandleHitFilter(),
        acceptCenterHandleDrag}
  {
  }
};

class CenterHandlePart3D : private CenterHandlePointDelegate3D, public PointHandlePart
{
public:
  explicit CenterHandlePart3D(RotateHandleDelegate& delegate)
    : CenterHandlePointDelegate3D{delegate}
    , PointHandlePart{
        static_cast<CenterHandlePointDelegate3D&>(*this),
        centerHandleHitFilter(),
        acceptCenterHandleDrag}
  {
  }
};

size_t translateAxisIndex(const RotateHandle::HitArea area)
{
  switch (area)
  {
  case RotateHandle::HitArea::TranslateX:
    return 0u;
  case RotateHandle::HitArea::TranslateY:
    return 1u;
  case RotateHandle::HitArea::TranslateZ:
    return 2u;
  case RotateHandle::HitArea::None:
  case RotateHandle::HitArea::Center:
  case RotateHandle::HitArea::XAxis:
  case RotateHandle::HitArea::YAxis:
  case RotateHandle::HitArea::ZAxis:
    return 0u;
    switchDefault();
  }
}

class TranslateArrowDragDelegate : public HandleDragTrackerDelegate
{
private:
  RotateHandleDelegate& m_delegate;
  RotateHandle::HitArea m_area;
  RenderHighlight m_renderHighlight;
  std::unique_ptr<TranslateDragTracker> m_session;
  vm::line3d m_line = vm::line3d{vm::vec3d{0, 0, 0}, vm::vec3d{1, 0, 0}};
  SnapMode m_lastSnapMode = SnapMode::Relative;

public:
  TranslateArrowDragDelegate(
    RotateHandleDelegate& delegate,
    const RotateHandle::HitArea area,
    RenderHighlight renderHighlight,
    std::unique_ptr<TranslateDragTracker> session)
    : m_delegate{delegate}
    , m_area{area}
    , m_renderHighlight{std::move(renderHighlight)}
    , m_session{std::move(session)}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    const auto axis = m_delegate.handle().translationAxis(m_area);
    m_line = vm::line3d{initialHandlePosition, axis};
    m_lastSnapMode = snapMode(inputState);
    return makeProposer(handleOffset, m_lastSnapMode);
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const auto delta = proposedHandlePosition - dragState.currentHandlePosition;
    return m_session->apply(delta);
  }

  void end(const InputState&, const DragState&) override { m_session->end(); }

  void cancel(const DragState&) override { m_session->cancel(); }

  bool needsPickResult() const override { return false; }

  std::optional<UpdateDragConfig> modifierKeyChange(
    const InputState& inputState, const DragState& dragState) override
  {
    const auto nextSnapMode = snapMode(inputState);
    if (nextSnapMode != m_lastSnapMode)
    {
      m_lastSnapMode = nextSnapMode;
      return UpdateDragConfig{
        makeProposer(dragState.handleOffset, m_lastSnapMode),
        ResetInitialHandlePosition::Keep};
    }
    return std::nullopt;
  }

  void setRenderOptions(
    const InputState&, render::RenderContext& renderContext) const override
  {
    renderContext.setForceShowSelectionGuide();
  }

  void render(
    const InputState& inputState,
    const DragState& dragState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) const override
  {
    if (dragState.currentHandlePosition != dragState.initialHandlePosition)
    {
      const auto vec = dragState.currentHandlePosition - dragState.initialHandlePosition;
      const auto axisIndex = translateAxisIndex(m_area);
      const auto distance = vec[axisIndex];
      const auto midPoint =
        (dragState.initialHandlePosition + dragState.currentHandlePosition) / 2.0;

      static const auto axisLabels = std::array<std::string, 3>{"X: ", "Y: ", "Z: "};
      const auto colors = std::array<Color, 3>{
        pref(Preferences::XAxisColor),
        pref(Preferences::YAxisColor),
        pref(Preferences::ZAxisColor),
      };

      auto renderService = render::RenderService{renderContext, renderBatch};
      renderService.setShowOccludedObjects();
      renderService.setForegroundColor(colors[axisIndex]);
      renderService.setLineWidth(2.0f);
      renderService.renderLine(
        vm::vec3f{dragState.initialHandlePosition},
        vm::vec3f{dragState.currentHandlePosition});

      renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
      renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
      renderService.renderString(
        axisLabels[axisIndex] + kdl::str_to_string(distance),
        render::SimpleTextAnchor{vm::vec3f{midPoint}, render::TextAlignment::Bottom});
    }

    m_renderHighlight(inputState, renderContext, renderBatch, m_area);
  }

private:
  static SnapMode snapMode(const InputState& inputState)
  {
    return inputState.checkModifierKey(ModifierKeyPressed::Yes, ModifierKeys::CtrlCmd)
             ? SnapMode::Absolute
             : SnapMode::Relative;
  }

  HandlePositionProposer makeProposer(
    const vm::vec3d& handleOffset, const SnapMode mode) const
  {
    auto snapper = mode == SnapMode::Absolute
                     ? makeAbsoluteLineHandleSnapper(m_delegate.grid(), m_line)
                     : makeRelativeLineHandleSnapper(m_delegate.grid(), m_line);
    return makeHandlePositionProposer(
      makeLineHandlePicker(m_line, handleOffset), std::move(snapper));
  }
};

class TranslateArrowPart : public ToolController
{
protected:
  RotateHandleDelegate& m_delegate;

protected:
  explicit TranslateArrowPart(RotateHandleDelegate& delegate)
    : m_delegate{delegate}
  {
  }

private:
  Tool& tool() override { return m_delegate.tool(); }

  const Tool& tool() const override { return m_delegate.tool(); }

  bool mouseClick(const InputState& inputState) override
  {
    using namespace mdl::HitFilters;

    if (
      !inputState.mouseButtonsPressed(MouseButtons::Left)
      || !inputState.checkModifierKeys(
        ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::No))
    {
      return false;
    }

    const auto& hit = inputState.pickResult().first(type(RotateHandle::HandleHitType));
    if (!hit.isMatch())
    {
      return false;
    }

    return RotateHandle::isTranslateArea(hit.target<RotateHandle::HitArea>());
  }

  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override
  {
    using namespace mdl::HitFilters;

    if (
      !inputState.mouseButtonsPressed(MouseButtons::Left)
      || !inputState.checkModifierKeys(
        ModifierKeyPressed::DontCare, ModifierKeyPressed::No, ModifierKeyPressed::No))
    {
      return nullptr;
    }

    const auto& hit = inputState.pickResult().first(type(RotateHandle::HandleHitType));
    if (!hit.isMatch())
    {
      return nullptr;
    }

    const auto area = hit.target<RotateHandle::HitArea>();
    if (!RotateHandle::isTranslateArea(area))
    {
      return nullptr;
    }

    auto session = m_delegate.beginTranslateDrag(area);
    if (!session)
    {
      return nullptr;
    }

    auto renderHighlight = [this](
                             const auto& inputState_,
                             auto& renderContext,
                             auto& renderBatch,
                             const auto area_) {
      doRenderHighlight(inputState_, renderContext, renderBatch, area_);
    };

    return createHandleDragTracker(
      TranslateArrowDragDelegate{
        m_delegate, area, std::move(renderHighlight), std::move(session)},
      inputState,
      m_delegate.handleCenter(),
      hit.hitPoint());
  }

  void render(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) override
  {
    using namespace mdl::HitFilters;

    if (!inputState.anyToolDragging())
    {
      const auto& hit = inputState.pickResult().first(type(RotateHandle::HandleHitType));
      if (hit.isMatch())
      {
        const auto area = hit.target<RotateHandle::HitArea>();
        if (RotateHandle::isTranslateArea(area))
        {
          doRenderHighlight(inputState, renderContext, renderBatch, area);
        }
      }
    }
  }

  bool cancel() override { return false; }

private:
  virtual void doRenderHighlight(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    RotateHandle::HitArea area) = 0;
};

class TranslateArrowPart2D : public TranslateArrowPart
{
public:
  explicit TranslateArrowPart2D(RotateHandleDelegate& delegate)
    : TranslateArrowPart{delegate}
  {
  }

private:
  void doRenderHighlight(
    const InputState&,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const RotateHandle::HitArea area) override
  {
    m_delegate.handle().renderHighlight2D(renderContext, renderBatch, area);
  }
};

class TranslateArrowPart3D : public TranslateArrowPart
{
public:
  explicit TranslateArrowPart3D(RotateHandleDelegate& delegate)
    : TranslateArrowPart{delegate}
  {
  }

private:
  void doRenderHighlight(
    const InputState&,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const RotateHandle::HitArea area) override
  {
    m_delegate.handle().renderHighlight3D(renderContext, renderBatch, area);
  }
};

} // namespace

void setHandleRenderOptions(
  const InputState& inputState,
  render::RenderContext& renderContext,
  const mdl::HitType::Type handleHitType)
{
  using namespace mdl::HitFilters;
  if (inputState.pickResult().first(type(handleHitType)).isMatch())
  {
    renderContext.setForceShowSelectionGuide();
  }
}

std::unique_ptr<ToolController> createRingHandlePart2D(RotateHandleDelegate& delegate)
{
  return std::make_unique<RingHandlePart2D>(delegate);
}

std::unique_ptr<ToolController> createRingHandlePart3D(RotateHandleDelegate& delegate)
{
  return std::make_unique<RingHandlePart3D>(delegate);
}

std::unique_ptr<ToolController> createCenterHandlePart2D(RotateHandleDelegate& delegate)
{
  return std::make_unique<CenterHandlePart2D>(delegate);
}

std::unique_ptr<ToolController> createCenterHandlePart3D(RotateHandleDelegate& delegate)
{
  return std::make_unique<CenterHandlePart3D>(delegate);
}

std::unique_ptr<ToolController> createTranslateArrowPart2D(RotateHandleDelegate& delegate)
{
  return std::make_unique<TranslateArrowPart2D>(delegate);
}

std::unique_ptr<ToolController> createTranslateArrowPart3D(RotateHandleDelegate& delegate)
{
  return std::make_unique<TranslateArrowPart3D>(delegate);
}

std::unique_ptr<ToolController> createPointHandlePart(
  PointHandleDelegate& delegate,
  mdl::HitFilter hitFilter,
  AcceptPointHandleDrag acceptDrag)
{
  return std::make_unique<PointHandlePart>(
    delegate, std::move(hitFilter), std::move(acceptDrag));
}

} // namespace tb::ui
