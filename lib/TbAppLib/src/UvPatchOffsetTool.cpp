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

#include "ui/UvPatchOffsetTool.h"

#include "gl/OrthographicCamera.h"
#include "mdl/BezierPatch.h"
#include "mdl/Map.h"
#include "mdl/Map_Patches.h"
#include "mdl/PatchNode.h"
#include "mdl/PatchUv.h"
#include "mdl/TransactionScope.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "vm/intersection.h"
#include "vm/plane.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace tb::ui
{
namespace
{

std::optional<vm::vec2f> pickTexelPoint(const vm::ray3d& ray)
{
  const auto plane = vm::plane3d{0.0, vm::vec3d{0.0, 0.0, 1.0}};
  const auto dist = vm::intersect_ray_plane(ray, plane);
  if (!dist)
  {
    return std::nullopt;
  }
  const auto hit = vm::point_at_distance(ray, *dist);
  // RenderPatchMaterial maps world (x, y) to UV (x / texW, -y / texH),
  // so texel coordinates are (x, -y).
  return vm::vec2f{static_cast<float>(hit.x()), static_cast<float>(-hit.y())};
}

vm::vec2f snapPatchDelta(
  const mdl::BezierPatch& patch,
  const gl::OrthographicCamera& camera,
  const vm::vec2i& subDivisions,
  const vm::vec2f& delta)
{
  const auto texSize = mdl::patchTextureSize(patch);
  const auto subX = std::max(subDivisions.x(), 1);
  const auto subY = std::max(subDivisions.y(), 1);
  const auto stripe =
    vm::vec2f{texSize.x() / static_cast<float>(subX), texSize.y() / static_cast<float>(subY)};

  // Measure closest distance of patch control points (after applying +delta) to UV grid lines.
  auto bestDist = vm::vec2f{
    std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
  for (const auto& cp : patch.controlPoints())
  {
    const auto uTex = static_cast<float>(cp[3]) * texSize.x() + delta.x();
    const auto vTex = static_cast<float>(cp[4]) * texSize.y() + delta.y();
    const auto snapU = std::round(uTex / stripe.x()) * stripe.x();
    const auto snapV = std::round(vTex / stripe.y()) * stripe.y();
    const auto dist = vm::vec2f{snapU - uTex, snapV - vTex};
    if (std::abs(dist.x()) < std::abs(bestDist.x()))
    {
      bestDist[0] = dist.x();
    }
    if (std::abs(dist.y()) < std::abs(bestDist.y()))
    {
      bestDist[1] = dist.y();
    }
  }

  const auto threshold = 8.0f / std::max(camera.zoom(), 1e-4f);
  auto result = vm::vec2f{};
  for (size_t i = 0; i < 2; ++i)
  {
    result[i] = std::abs(bestDist[i]) < threshold ? (delta[i] + bestDist[i])
                                                  : std::round(delta[i]);
  }
  return result;
}

class UvPatchOffsetDragTracker : public GestureTracker
{
private:
  mdl::Map& m_map;
  const gl::OrthographicCamera& m_camera;
  std::function<const mdl::PatchNode*()> m_activePatchGetter;
  std::function<vm::vec2i()> m_subDivisionsGetter;
  vm::vec2f m_lastPoint;

public:
  UvPatchOffsetDragTracker(
    mdl::Map& map,
    const gl::OrthographicCamera& camera,
    std::function<const mdl::PatchNode*()> activePatchGetter,
    std::function<vm::vec2i()> subDivisionsGetter,
    const vm::vec2f& initialPoint)
    : m_map{map}
    , m_camera{camera}
    , m_activePatchGetter{std::move(activePatchGetter)}
    , m_subDivisionsGetter{std::move(subDivisionsGetter)}
    , m_lastPoint{initialPoint}
  {
    m_map.startTransaction("Move Patch UV", mdl::TransactionScope::LongRunning);
  }

  bool update(const InputState& inputState) override
  {
    const auto* patchNode = m_activePatchGetter ? m_activePatchGetter() : nullptr;
    if (!patchNode)
    {
      return false;
    }

    const auto curPoint = pickTexelPoint(inputState.pickRay());
    if (!curPoint)
    {
      return true;
    }

    const auto delta = *curPoint - m_lastPoint;
    const auto subDivs = m_subDivisionsGetter ? m_subDivisionsGetter() : vm::vec2i{1, 1};
    const auto snapped = !inputState.modifierKeysDown(ModifierKeys::CtrlCmd)
                           ? snapPatchDelta(patchNode->patch(), m_camera, subDivs, delta)
                           : delta;

    if (std::abs(snapped.x()) < 1e-4f && std::abs(snapped.y()) < 1e-4f)
    {
      return true;
    }

    // RenderPatchMaterial draws the texture fixed in world space while the patch wireframe
    // moves at (u * texW, -v * texH), so applying +snapped moves the wireframe directly
    // with the cursor.
    mdl::translatePatchUvInUvSpace(m_map, snapped);
    m_lastPoint = m_lastPoint + snapped;
    return true;
  }

  void end(const InputState&) override { m_map.commitTransaction(); }

  void cancel() override { m_map.cancelTransaction(); }
};

} // namespace

UvPatchOffsetTool::UvPatchOffsetTool(
  MapDocument& document,
  const gl::OrthographicCamera& camera,
  std::function<const mdl::PatchNode*()> activePatchGetter,
  std::function<vm::vec2i()> subDivisionsGetter)
  : ToolController{}
  , Tool{true}
  , m_document{document}
  , m_camera{camera}
  , m_activePatchGetter{std::move(activePatchGetter)}
  , m_subDivisionsGetter{std::move(subDivisionsGetter)}
{
}

Tool& UvPatchOffsetTool::tool()
{
  return *this;
}

const Tool& UvPatchOffsetTool::tool() const
{
  return *this;
}

std::unique_ptr<GestureTracker> UvPatchOffsetTool::acceptMouseDrag(
  const InputState& inputState)
{
  if (!m_activePatchGetter || m_activePatchGetter() == nullptr)
  {
    return nullptr;
  }

  const bool validMods = inputState.modifierKeysPressed(ModifierKeys::None)
                         || inputState.modifierKeysPressed(ModifierKeys::CtrlCmd);
  if (!validMods || !inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }

  const auto initialPoint = pickTexelPoint(inputState.pickRay());
  if (!initialPoint)
  {
    return nullptr;
  }

  return std::make_unique<UvPatchOffsetDragTracker>(
    m_document.map(), m_camera, m_activePatchGetter, m_subDivisionsGetter, *initialPoint);
}

bool UvPatchOffsetTool::cancel()
{
  return false;
}

} // namespace tb::ui
