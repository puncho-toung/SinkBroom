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

#include "ui/ControlPointTool.h"

#include "base/PreferenceManager.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/Map_Patches.h"
#include "mdl/NodeHandles.h"
#include "mdl/PatchNode.h"
#include "prefs/Preferences.h"
#include "render/RenderBatch.h"
#include "render/RenderService.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "kd/contracts.h"
#include "kd/string_format.h"

namespace tb::ui
{

ControlPointTool::ControlPointTool(MapDocument& document)
  : NodeHandleToolBase{document}
{
}

void ControlPointTool::pick(
  const vm::ray3d& pickRay,
  const gl::Camera& camera,
  const double handleRadius,
  mdl::PickResult& pickResult) const
{
  m_document.map().nodeHandles().pick<mdl::ControlPointHandle>(
    pickResult, mdl::ControlPointHandle::HandleHitType, pickRay, camera, handleRadius);
}

std::vector<mdl::Hit> ControlPointTool::collectDraggableHandles(
  const InputState& inputState, const mdl::HitType::Type hitType) const
{
  using namespace mdl::HitFilters;
  const auto allHits = inputState.pickResult().all(type(hitType));
  if (allHits.size() <= 1u)
  {
    return allHits;
  }

  // Only drag the front-most handle (and any coincident handles at the same position)
  // rather than grabbing occluded rear handles along the pick ray.
  const auto frontPos = getHandlePosition(allHits.front());
  auto result = std::vector<mdl::Hit>{};
  for (const auto& hit : allHits)
  {
    if (vm::squared_distance(getHandlePosition(hit), frontPos) < 1e-4)
    {
      result.push_back(hit);
    }
  }
  return result;
}

std::tuple<vm::vec3d, vm::vec3d> ControlPointTool::handlePositionAndHitPoint(
  const std::vector<mdl::Hit>& hits) const
{
  contract_pre(!hits.empty());

  const auto& hit = hits.front();
  contract_assert(hit.hasType(mdl::ControlPointHandle::HandleHitType));

  return {hit.target<mdl::ControlPointHandle>().position, hit.hitPoint()};
}

ControlPointTool::MoveResult ControlPointTool::move(const vm::vec3d& delta)
{
  auto& map = m_document.map();

  const auto controlPointPositions = mdl::ControlPointHandle::getPositions(
    map.nodeHandles().selectedHandles<mdl::ControlPointHandle>());
  const auto transform = vm::translation_matrix(delta);
  if (transformControlPoints(map, controlPointPositions, transform))
  {
    m_dragHandlePosition = transform * m_dragHandlePosition;
    return MoveResult::Continue;
  }
  return MoveResult::Deny;
}

bool ControlPointTool::allowAbsoluteSnapping() const
{
  return true;
}

std::string ControlPointTool::actionName() const
{
  return kdl::str_plural(
    handleManager().selectedHandleCount<mdl::ControlPointHandle>(),
    "Move Control Point",
    "Move Control Points");
}

void ControlPointTool::renderLattice(
  render::RenderContext& renderContext, render::RenderBatch& renderBatch) const
{
  constexpr size_t MaxLatticeSegments = 16384u;
  const auto patches = m_document.map().selection().allPatches();
  if (patches.empty())
  {
    return;
  }

  size_t totalSegments = 0u;
  for (const auto* patchNode : patches)
  {
    const auto& patch = patchNode->patch();
    const size_t rows = patch.pointRowCount();
    const size_t cols = patch.pointColumnCount();
    totalSegments += rows * (cols - 1u) + (rows - 1u) * cols;
    if (totalSegments > MaxLatticeSegments)
    {
      return;
    }
  }

  auto renderService = render::RenderService{renderContext, renderBatch};
  renderService.setForegroundColor(RgbaF{pref(Preferences::HandleColor).to<RgbF>(), 0.35f});
  renderService.setLineWidth(1.0f);

  for (const auto* patchNode : patches)
  {
    const auto& patch = patchNode->patch();
    const size_t rows = patch.pointRowCount();
    const size_t cols = patch.pointColumnCount();
    for (size_t r = 0u; r < rows; ++r)
    {
      for (size_t c = 0u; c < cols; ++c)
      {
        const auto p = vm::vec3f{patch.controlPoint(r, c).xyz()};
        if (c + 1u < cols)
        {
          renderService.renderLine(p, vm::vec3f{patch.controlPoint(r, c + 1u).xyz()});
        }
        if (r + 1u < rows)
        {
          renderService.renderLine(p, vm::vec3f{patch.controlPoint(r + 1u, c).xyz()});
        }
      }
    }
  }
}

void ControlPointTool::renderGuide(
  render::RenderContext&,
  render::RenderBatch& renderBatch,
  const vm::vec3d& position) const
{
  m_guideRenderer.setPosition(position);
  m_guideRenderer.setColor(RgbaF{pref(Preferences::HandleColor).to<RgbF>(), 0.5f});
  renderBatch.add(&m_guideRenderer);
}

void ControlPointTool::addHandles(const std::vector<mdl::Node*>& nodes)
{
  m_document.map().nodeHandles().addHandles<mdl::ControlPointHandle>(nodes);
}

void ControlPointTool::removeHandles(const std::vector<mdl::Node*>& nodes)
{
  m_document.map().nodeHandles().removeHandles<mdl::ControlPointHandle>(nodes);
}

} // namespace tb::ui
