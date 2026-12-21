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

#include "ClipTool_local.h"

#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/PickResult.h"
#include "prefs/Preferences.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"

#include "kd/contracts.h"
#include "kd/ranges/to.h"
#include "kd/vector_utils.h"

#include "vm/plane.h"
#include "vm/ray.h"
#include "vm/scalar.h"

#include <fmt/format.h>

#include <algorithm>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <tuple>
#include <utility>
#include <vector>

namespace tb::ui
{
using namespace clip_tool_detail;

namespace clip_tool_detail
{

std::optional<vm::plane3d> computeOrientedPlaneFromPoints(
  const vm::vec3d& p0,
  const vm::vec3d& p1,
  const vm::vec3d& p2,
  const std::vector<std::vector<vm::vec3d>>& helpVectorsList)
{
  const auto crossVec = vm::cross(p1 - p0, p2 - p0);
  if (vm::is_zero(crossVec, 1e-6))
  {
    return std::nullopt;
  }
  auto n = vm::normalize(crossVec);

  vm::vec3d avgHelp{0, 0, 0};
  for (const auto& vecs : helpVectorsList)
  {
    for (const auto& hv : vecs)
    {
      avgHelp = avgHelp + hv;
    }
  }
  if (!vm::is_zero(avgHelp, 1e-6) && vm::dot(n, avgHelp) < 0.0)
  {
    n = -n;
  }

  return vm::plane3d{p0, n};
}

void renderClosingRingIndicator(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const vm::vec3d& point,
  const std::optional<vm::plane3d>& plane)
{
  auto renderService = render::RenderService{renderContext, renderBatch};
  renderService.setShowOccludedObjects();
  renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
  renderService.renderHandleHighlight(vm::vec3f{point});

  const vm::vec3d normal = plane ? vm::normalize(plane->normal) : vm::vec3d{0, 0, 1};
  const auto axis = vm::find_abs_max_component(normal);
  const float radius = std::max(4.0f, pref(Preferences::HandleRadius) * 2.0f);
  renderService.setLineWidth(2.5f);
  renderService.renderCircle(vm::vec3f{point}, axis, 24u, radius);
}

void renderPointClipFeedback(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const vm::vec3d& point)
{
  auto renderService = render::RenderService{renderContext, renderBatch};
  renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
  renderService.renderHandle(vm::vec3f{point});
}

} // namespace clip_tool_detail

namespace
{

class PointClipStrategy : public ClipStrategy
{
private:
  struct ClipPoint
  {
    vm::vec3d point;
    std::vector<vm::vec3d> helpVectors;
  };

  struct DragState
  {
    size_t index;
    ClipPoint originalPoint;
  };

  std::vector<ClipPoint> m_points;
  std::optional<DragState> m_dragState;

public:
  void pick(
    const vm::ray3d& pickRay,
    const gl::Camera& camera,
    mdl::PickResult& pickResult) const override
  {
    for (size_t i = 0; i < m_points.size(); ++i)
    {
      const auto& point = m_points[i].point;
      if (
        const auto distance = camera.pickPointHandle(
          pickRay, point, static_cast<double>(pref(Preferences::HandleRadius))))
      {
        const auto hitPoint = vm::point_at_distance(pickRay, *distance);
        pickResult.addHit(mdl::Hit{ClipTool::PointHitType, *distance, hitPoint, i});
      }
    }
  }

  void render(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const mdl::PickResult& pickResult) override
  {
    renderPoints(renderContext, renderBatch);
    renderHighlight(renderContext, renderBatch, pickResult);
  }

  void renderFeedback(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const vm::vec3d& point) const override
  {
    clip_tool_detail::renderPointClipFeedback(renderContext, renderBatch, point);
  }

  std::optional<vm::vec3d> computeThirdPoint() const override
  {
    if (m_points.size() == 2)
    {
      const auto point = m_points[1].point + 128.0 * computeHelpVector();
      if (!vm::is_colinear(m_points[0].point, m_points[1].point, point))
      {
        return point;
      }
    }
    return std::nullopt;
  }

  vm::vec3d computeHelpVector() const
  {
    size_t counts[6];
    counts[0] = counts[1] = counts[2] = counts[3] = counts[4] = counts[5] = 0;

    const auto helpVectors = combineHelpVectors();
    for (size_t i = 0; i < helpVectors.size(); ++i)
    {
      const auto axis = vm::find_abs_max_component(helpVectors[i]);
      const auto index = helpVectors[i][axis] > 0.0 ? axis : axis + 3;
      counts[index]++;
    }

    const auto first = std::ranges::max_element(counts);
    const auto firstIndex = std::distance(std::begin(counts), first);

    const auto next = std::ranges::max_element(std::next(first), std::end(counts));
    if (next == std::end(counts) || *first > *next)
    {
      return vm::vec3d::axis(size_t(firstIndex % 3));
    }

    const auto nextIndex = std::distance(std::begin(counts), next);

    if (firstIndex % 3 == 2 || nextIndex % 3 == 2)
    {
      return vm::vec3d{0, 0, 1};
    }

    return vm::vec3d{1, 0, 0};
  }

  std::vector<vm::vec3d> combineHelpVectors() const
  {
    return m_points
           | std::views::transform([](const auto& point) { return point.helpVectors; })
           | std::views::join | kdl::ranges::to<std::vector>();
  }

  bool canClip() const override { return m_points.size() == 3 || computeThirdPoint(); }

  bool hasPoints() const override { return !m_points.empty(); }

  bool canAddPoint(const vm::vec3d& point) const override
  {
    if (std::ranges::any_of(m_points, [&](const auto& p) {
          return vm::is_equal(p.point, point, vm::Cd::almost_zero());
        }))
    {
      return false;
    }
    if (m_points.size() < 2)
    {
      return true;
    }
    if (m_points.size() == 2)
    {
      return !vm::is_colinear(m_points[0].point, m_points[1].point, point);
    }
    // At 3 points, adding a 4th distinct point transitions to Polygon2D
    return m_points.size() == 3;
  }

  void addPoint(const vm::vec3d& point, std::vector<vm::vec3d> helpVectors) override
  {
    m_points.push_back(ClipPoint{point, std::move(helpVectors)});
  }

  bool canRemoveLastPoint() const override { return hasPoints(); }

  void removeLastPoint() override
  {
    contract_pre(canRemoveLastPoint());

    m_points.pop_back();
  }

  std::optional<std::tuple<vm::vec3d, vm::vec3d>> canDragPoint(
    const mdl::PickResult& pickResult) const override
  {
    using namespace mdl::HitFilters;

    const auto& hit = pickResult.first(type(ClipTool::PointHitType));
    if (!hit.isMatch())
    {
      return std::nullopt;
    }

    const auto index = hit.target<size_t>();
    if (index >= m_points.size())
    {
      return std::nullopt;
    }
    const auto position = m_points[index].point;
    return {{position, hit.hitPoint()}};
  }

  void beginDragPoint(const mdl::PickResult& pickResult) override
  {
    using namespace mdl::HitFilters;

    const auto& hit = pickResult.first(type(ClipTool::PointHitType));
    contract_assert(hit.isMatch());

    const auto dragIndex = hit.target<size_t>();
    m_dragState = DragState{dragIndex, m_points[dragIndex]};
  }

  void beginDragLastPoint() override
  {
    contract_pre(hasPoints());

    m_dragState = DragState{m_points.size() - 1, m_points.back()};
  }

  bool dragPoint(
    const vm::vec3d& newPosition, const std::vector<vm::vec3d>& helpVectors) override
  {
    contract_pre(m_dragState != std::nullopt);

    for (size_t i = 0; i < m_points.size(); ++i)
    {
      if (
        m_dragState->index != i
        && vm::is_equal(m_points[i].point, newPosition, vm::Cd::almost_zero()))
      {
        return false;
      }
    }

    if (m_points.size() == 3)
    {
      const auto index0 = (m_dragState->index + 1) % 3;
      const auto index1 = (m_dragState->index + 2) % 3;
      if (vm::is_colinear(m_points[index0].point, m_points[index1].point, newPosition))
      {
        return false;
      }
    }

    if (helpVectors.empty())
    {
      m_points[m_dragState->index] =
        ClipPoint{newPosition, m_points[m_dragState->index].helpVectors};
    }
    else
    {
      m_points[m_dragState->index] = ClipPoint{newPosition, helpVectors};
    }
    return true;
  }

  void endDragPoint() override { m_dragState = std::nullopt; }

  void cancelDragPoint() override
  {
    contract_pre(m_dragState != std::nullopt);

    m_points[m_dragState->index] = m_dragState->originalPoint;
    m_dragState = std::nullopt;
  }

  bool setFace(const mdl::BrushFaceHandle& /* faceHandle */) override { return false; }

  void reset() override { m_points.clear(); }

  std::vector<vm::vec3d> getPoints() const override
  {
    auto result = m_points | std::views::transform([](const auto& p) { return p.point; })
                  | kdl::ranges::to<std::vector>();
    if (const auto thirdPoint = computeThirdPoint())
    {
      result = kdl::vec_push_back(std::move(result), *thirdPoint);
    }
    return result;
  }

  bool isFaceStrategy() const override { return false; }
  size_t explicitPointCount() const override { return m_points.size(); }

  std::vector<vm::vec3d> explicitPoints() const override
  {
    return m_points | std::views::transform([](const auto& p) { return p.point; })
           | kdl::ranges::to<std::vector>();
  }

  std::vector<std::vector<vm::vec3d>> explicitHelpVectors() const override
  {
    return m_points | std::views::transform([](const auto& p) { return p.helpVectors; })
           | kdl::ranges::to<std::vector>();
  }

private:
  void renderPoints(
    render::RenderContext& renderContext, render::RenderBatch& renderBatch)
  {
    auto renderService = render::RenderService{renderContext, renderBatch};
    renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
    renderService.setShowOccludedObjects();

    if (m_points.size() > 1)
    {
      renderService.renderLine(
        vm::vec3f{m_points[0].point}, vm::vec3f{m_points[1].point});

      if (m_points.size() > 2)
      {
        renderService.renderLine(
          vm::vec3f{m_points[1].point}, vm::vec3f{m_points[2].point});
        renderService.renderLine(
          vm::vec3f{m_points[2].point}, vm::vec3f{m_points[0].point});
      }
    }

    renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
    renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));

    for (size_t i = 0; i < m_points.size(); ++i)
    {
      const auto& point = m_points[i].point;
      renderService.renderHandle(vm::vec3f{point});
      renderService.renderString(
        fmt::format("{} {} {}", point.x(), point.y(), point.z()), vm::vec3f{point});
    }
  }

  void renderHighlight(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const mdl::PickResult& pickResult)
  {
    if (m_dragState)
    {
      renderHighlight(renderContext, renderBatch, m_dragState->index);
    }
    else
    {
      using namespace mdl::HitFilters;

      const auto& hit = pickResult.first(type(ClipTool::PointHitType));
      if (hit.isMatch())
      {
        const auto index = hit.target<size_t>();
        if (index == 0u && m_points.size() == 3u)
        {
          const auto plane = computeOrientedPlaneFromPoints(
            m_points[0].point,
            m_points[1].point,
            m_points[2].point,
            explicitHelpVectors());
          renderClosingRingIndicator(renderContext, renderBatch, m_points[0].point, plane);
        }
        else
        {
          renderHighlight(renderContext, renderBatch, index);
        }
      }
    }
  }

  void renderHighlight(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const size_t index)
  {
    if (index < m_points.size())
    {
      auto renderService = render::RenderService{renderContext, renderBatch};
      renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
      renderService.renderHandleHighlight(vm::vec3f(m_points[index].point));
    }
  }
};

class FaceClipStrategy : public ClipStrategy
{
private:
  std::optional<mdl::BrushFaceHandle> m_faceHandle;

public:
  void pick(const vm::ray3d&, const gl::Camera&, mdl::PickResult&) const override {}

  void render(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const mdl::PickResult&) override
  {
    if (m_faceHandle)
    {
      auto renderService = render::RenderService{renderContext, renderBatch};

      const auto positions = m_faceHandle->face().vertices()
                             | std::views::transform([](const auto& vertex) {
                                 return vm::vec3f{vertex->position()};
                               })
                             | kdl::ranges::to<std::vector>();

      renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
      renderService.renderPolygonOutline(positions);

      renderService.setForegroundColor(pref(Preferences::ClipFaceColor));
      renderService.renderFilledPolygon(positions);
    }
  }

  void renderFeedback(
    render::RenderContext&, render::RenderBatch&, const vm::vec3d&) const override
  {
  }

  std::optional<vm::vec3d> computeThirdPoint() const override { return std::nullopt; }

  bool canClip() const override { return m_faceHandle.has_value(); }
  bool hasPoints() const override { return false; }
  bool canAddPoint(const vm::vec3d&) const override { return false; }
  void addPoint(const vm::vec3d&, std::vector<vm::vec3d>) override {}
  bool canRemoveLastPoint() const override { return false; }
  void removeLastPoint() override {}

  std::optional<std::tuple<vm::vec3d, vm::vec3d>> canDragPoint(
    const mdl::PickResult&) const override
  {
    return std::nullopt;
  }
  void beginDragPoint(const mdl::PickResult&) override {}
  void beginDragLastPoint() override {}
  bool dragPoint(
    const vm::vec3d& /* newPosition */,
    const std::vector<vm::vec3d>& /* helpVectors */) override
  {
    return false;
  }
  void endDragPoint() override {}
  void cancelDragPoint() override {}

  bool setFace(const mdl::BrushFaceHandle& faceHandle) override
  {
    m_faceHandle = faceHandle;
    return true;
  }

  void reset() override { m_faceHandle = std::nullopt; }

  std::vector<vm::vec3d> getPoints() const override
  {
    if (m_faceHandle)
    {
      const auto& points = m_faceHandle->face().points();
      return {points.begin(), points.end()};
    }

    return {};
  }

  bool isFaceStrategy() const override { return true; }
  std::optional<mdl::BrushFaceHandle> faceHandle() const override { return m_faceHandle; }
  size_t explicitPointCount() const override { return 0u; }
  std::vector<vm::vec3d> explicitPoints() const override { return {}; }
  std::vector<std::vector<vm::vec3d>> explicitHelpVectors() const override { return {}; }
};

} // namespace

namespace clip_tool_detail
{

std::unique_ptr<ClipStrategy> makePointClipStrategy()
{
  return std::make_unique<PointClipStrategy>();
}

std::unique_ptr<ClipStrategy> makeFaceClipStrategy()
{
  return std::make_unique<FaceClipStrategy>();
}

} // namespace clip_tool_detail

} // namespace tb::ui
