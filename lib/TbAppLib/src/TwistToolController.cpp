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

#include "ui/TwistToolController.h"

#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/PickResult.h"
#include "prefs/Preferences.h"
#include "render/RenderContext.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/TwistTool.h"

#include "vm/intersection.h"
#include "vm/plane.h"
#include "vm/vec.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace tb::ui
{
namespace
{

std::optional<vm::vec3d> radialDirectionOnRingPlane(
  const InputState& inputState, const vm::vec3d& center, const vm::vec3d& axisDir)
{
  const vm::ray3d& ray = inputState.pickRay();
  if (const auto t = vm::intersect_ray_plane(ray, vm::plane3d{center, axisDir}))
  {
    const vm::vec3d delta = vm::point_at_distance(ray, *t) - center;
    if (!vm::is_zero(delta, 1e-5))
    {
      return vm::normalize(delta);
    }
  }

  // Fallback for near-grazing views: intersect view plane through center and project
  const vm::vec3d camDir = vm::vec3d{inputState.camera().direction()};
  if (const auto t = vm::intersect_ray_plane(ray, vm::plane3d{center, camDir}))
  {
    const vm::vec3d delta = vm::point_at_distance(ray, *t) - center;
    const vm::vec3d proj = delta - axisDir * vm::dot(delta, axisDir);
    if (!vm::is_zero(proj, 1e-5))
    {
      return vm::normalize(proj);
    }
  }
  return std::nullopt;
}

class TwistAnchorDragTracker : public GestureTracker
{
private:
  TwistTool& m_tool;
  float m_startMouseX = 0.0f;
  float m_startMouseY = 0.0f;
  vm::vec2d m_dragDirScreen{1.0, 0.0};
  ScrollNotchAccumulator m_scrollAccumulator;

public:
  TwistAnchorDragTracker(
    TwistTool& tool, const TwistAnchor& anchor, const InputState& inputState)
    : m_tool{tool}
    , m_startMouseX{inputState.mouseX()}
    , m_startMouseY{inputState.mouseY()}
  {
    m_tool.selectAnchor(anchor);
    m_tool.beginTwistDrag();

    // Project the positive right-hand-rule front tangent cross(axisDir, -camDir) onto
    // top-down screen pixel space so dragging across the axis naturally matches the
    // visible twist direction from any camera angle.
    const auto& camera = inputState.camera();
    const vm::vec3d camRight = vm::vec3d{camera.right()};
    const vm::vec3d camUp = vm::vec3d{camera.up()};
    const vm::vec3d camDir = vm::vec3d{camera.direction()};
    const vm::vec3d frontTangent = vm::cross(m_tool.axisDir(), -camDir);
    const double sx = vm::dot(frontTangent, camRight);
    const double sy = -vm::dot(frontTangent, camUp);
    if (std::hypot(sx, sy) > 0.15)
    {
      m_dragDirScreen = vm::normalize(vm::vec2d{sx, sy});
    }
    else
    {
      m_dragDirScreen = vm::vec2d{1.0, 0.0};
    }
  }

  bool update(const InputState& inputState) override
  {
    const double dx = static_cast<double>(inputState.mouseX() - m_startMouseX);
    const double dy = static_cast<double>(inputState.mouseY() - m_startMouseY);
    const double signedPixels = dx * m_dragDirScreen.x() + dy * m_dragDirScreen.y();

    constexpr double RadiansPerPixel = vm::Cd::pi() / 240.0; // 0.75 deg/px
    double targetAngle = signedPixels * RadiansPerPixel;

    if (m_tool.snapToGrid())
    {
      const double step = std::max(1e-4, m_tool.grid().angle());
      targetAngle = std::round(targetAngle / step) * step;
    }
    targetAngle = std::clamp(targetAngle, -4.0 * vm::Cd::pi(), 4.0 * vm::Cd::pi());

    m_tool.applyTwistDrag(targetAngle);
    return true;
  }

  void mouseScroll(const InputState& inputState) override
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

  void end(const InputState&) override
  {
    if (!m_tool.commitTwist())
    {
      m_tool.clearSelectedAnchor();
    }
  }

  void cancel() override
  {
    m_tool.cancelTwistDrag();
    m_tool.clearSelectedAnchor();
  }

  void setRenderOptions(
    const InputState&, render::RenderContext& renderContext) const override
  {
    renderContext.setForceShowSelectionGuide();
  }
};

class TwistSingleRingDragTracker : public GestureTracker
{
private:
  TwistTool& m_tool;
  vm::vec3d m_center;
  vm::vec3d m_axisDir;
  vm::vec3d m_prevDir;
  double m_baseAngle = 0.0;
  double m_rawAccumulated = 0.0;
  ScrollNotchAccumulator m_scrollAccumulator;

public:
  TwistSingleRingDragTracker(
    TwistTool& tool, const InputState& inputState, const vm::vec3d& initialHitPt)
    : m_tool{tool}
    , m_center{tool.widgetCenter()}
    , m_axisDir{tool.axisDir()}
    , m_baseAngle{tool.angle()}
  {
    const vm::vec3d raw = initialHitPt - m_center;
    const vm::vec3d proj = raw - m_axisDir * vm::dot(raw, m_axisDir);
    if (!vm::is_zero(proj, 1e-5))
    {
      m_prevDir = vm::normalize(proj);
    }
    else if (const auto dir = radialDirectionOnRingPlane(inputState, m_center, m_axisDir))
    {
      m_prevDir = *dir;
    }
    else
    {
      m_prevDir = std::abs(m_axisDir.z()) < 0.9 ? vm::vec3d{0, 0, 1} : vm::vec3d{1, 0, 0};
      m_prevDir = vm::normalize(vm::cross(m_prevDir, m_axisDir));
    }
    m_tool.beginTwistDrag();
  }

  bool update(const InputState& inputState) override
  {
    const auto currOpt = radialDirectionOnRingPlane(inputState, m_center, m_axisDir);
    if (!currOpt)
    {
      return true;
    }
    const vm::vec3d currDir = *currOpt;
    const double sinTerm = vm::dot(m_axisDir, vm::cross(m_prevDir, currDir));
    const double cosTerm = vm::dot(m_prevDir, currDir);
    const double stepDelta = std::atan2(sinTerm, cosTerm);
    m_rawAccumulated += stepDelta;
    m_prevDir = currDir;

    double targetAngle = m_baseAngle + m_rawAccumulated;
    if (m_tool.snapToGrid())
    {
      const double step = std::max(1e-4, m_tool.grid().angle());
      targetAngle = std::round(targetAngle / step) * step;
    }
    targetAngle = std::clamp(targetAngle, -4.0 * vm::Cd::pi(), 4.0 * vm::Cd::pi());

    m_tool.applyTwistDrag(targetAngle);
    return true;
  }

  void mouseScroll(const InputState& inputState) override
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

  void end(const InputState&) override { m_tool.commitTwist(); }

  void cancel() override { m_tool.cancelTwistDrag(); }

  void setRenderOptions(
    const InputState&, render::RenderContext& renderContext) const override
  {
    renderContext.setForceShowSelectionGuide();
  }
};

} // namespace

TwistToolController::TwistToolController(TwistTool& tool)
  : m_tool{tool}
{
}

TwistToolController::~TwistToolController() = default;

Tool& TwistToolController::tool()
{
  return m_tool;
}

const Tool& TwistToolController::tool() const
{
  return m_tool;
}

void TwistToolController::pick(const InputState& inputState, mdl::PickResult& pickResult)
{
  if (const auto hit = m_tool.pick(
        inputState.pickRay(),
        inputState.camera(),
        static_cast<double>(pref(Preferences::HandleRadius))))
  {
    pickResult.addHit(*hit);
  }
}

bool TwistToolController::mouseClick(const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left)
      || !inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return false;
  }

  using namespace mdl::HitFilters;
  if (const auto& anchorHit =
        inputState.pickResult().first(type(TwistTool::AnchorHitType));
      anchorHit.isMatch())
  {
    m_tool.selectAnchor(anchorHit.target<TwistAnchor>());
    return true;
  }

  return false;
}

bool TwistToolController::consumeMouseScroll(const InputState& inputState)
{
  if (
    !m_tool.active() || m_tool.dragging()
    || (!m_tool.hasPreview() && !m_tool.hasExplicitlySelectedAnchor())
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

std::unique_ptr<GestureTracker> TwistToolController::acceptMouseDrag(
  const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left)
      || !inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return nullptr;
  }

  using namespace mdl::HitFilters;
  if (const auto& anchorHit =
        inputState.pickResult().first(type(TwistTool::AnchorHitType));
      anchorHit.isMatch())
  {
    return std::make_unique<TwistAnchorDragTracker>(
      m_tool, anchorHit.target<TwistAnchor>(), inputState);
  }

  const auto& ringHit = inputState.pickResult().first(type(TwistTool::RingHitType));
  if (!ringHit.isMatch())
  {
    return nullptr;
  }

  return std::make_unique<TwistSingleRingDragTracker>(
    m_tool, inputState, ringHit.hitPoint());
}

void TwistToolController::setRenderOptions(
  const InputState&, render::RenderContext& renderContext) const
{
  if (m_tool.hasPreview())
  {
    renderContext.setHideSelection();
  }
}

void TwistToolController::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  m_tool.render(renderContext, renderBatch, inputState.pickResult());
}

bool TwistToolController::cancel()
{
  return m_tool.cancel();
}

TwistToolController2D::TwistToolController2D(TwistTool& tool)
  : TwistToolController{tool}
{
}

TwistToolController3D::TwistToolController3D(TwistTool& tool)
  : TwistToolController{tool}
{
}

} // namespace tb::ui
