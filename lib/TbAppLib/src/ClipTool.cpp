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

#include "ui/ClipTool.h"

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "gl/PrimType.h"
#include "gl/VertexArray.h"
#include "gl/VertexType.h"
#include "mdl/BrushBooleanOps.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/Map_Hotspots.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/NodeContents.h"
#include "mdl/NodeTree.h"
#include "mdl/PatchGeometryOps.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/Selection.h"
#include "mdl/SelectionChange.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/BrushRenderer.h"
#include "render/EdgeRenderer.h"
#include "render/PatchRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "render/SelectionBoundsRenderer.h"
#include "ui/MapDocument.h"

#include "kd/contracts.h"
#include "kd/flat_map.h"
#include "kd/map_utils.h"
#include "kd/optional_utils.h"
#include "kd/overload.h"
#include "kd/ranges/to.h"
#include "kd/result.h"
#include "kd/set_temp.h"
#include "kd/vector_utils.h"

#include "vm/distance.h"
#include "vm/intersection.h"
#include "vm/mat_ext.h"
#include "vm/plane.h"
#include "vm/ray.h"
#include "vm/scalar.h"
#include "vm/vec_io.h" // IWYU pragma: keep

#include <fmt/format.h>
#include <fmt/ostream.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <ranges>
#include <unordered_set>
#include <variant>

namespace tb::ui
{

const mdl::HitType::Type ClipTool::PointHitType = mdl::HitType::freeType();
const mdl::HitType::Type ClipTool::VolumeVertexHitType = mdl::HitType::freeType();
const mdl::HitType::Type ClipTool::VolumeEdgeHitType = mdl::HitType::freeType();
const mdl::HitType::Type ClipTool::VolumeFaceHitType = mdl::HitType::freeType();

class ClipStrategy
{
public:
  virtual ~ClipStrategy() = default;

  virtual void pick(
    const vm::ray3d& pickRay,
    const gl::Camera& camera,
    mdl::PickResult& pickResult) const = 0;
  virtual void render(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const mdl::PickResult& pickResult) = 0;
  virtual void renderFeedback(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const vm::vec3d& point) const = 0;

  virtual std::optional<vm::vec3d> computeThirdPoint() const = 0;

  virtual bool canClip() const = 0;
  virtual bool hasPoints() const = 0;
  virtual bool canAddPoint(const vm::vec3d& point) const = 0;
  virtual void addPoint(const vm::vec3d& point, std::vector<vm::vec3d> helpVectors) = 0;
  virtual bool canRemoveLastPoint() const = 0;
  virtual void removeLastPoint() = 0;

  virtual std::optional<std::tuple<vm::vec3d, vm::vec3d>> canDragPoint(
    const mdl::PickResult& pickResult) const = 0;
  virtual void beginDragPoint(const mdl::PickResult& pickResult) = 0;
  virtual void beginDragLastPoint() = 0;
  virtual bool dragPoint(
    const vm::vec3d& newPosition, const std::vector<vm::vec3d>& helpVectors) = 0;
  virtual void endDragPoint() = 0;
  virtual void cancelDragPoint() = 0;

  virtual bool setFace(const mdl::BrushFaceHandle& faceHandle) = 0;
  virtual void reset() = 0;
  virtual std::vector<vm::vec3d> getPoints() const = 0;

  virtual bool isFaceStrategy() const = 0;
  virtual std::optional<mdl::BrushFaceHandle> faceHandle() const { return std::nullopt; }
  virtual size_t explicitPointCount() const = 0;
  virtual std::vector<vm::vec3d> explicitPoints() const = 0;
  virtual std::vector<std::vector<vm::vec3d>> explicitHelpVectors() const = 0;
};

namespace
{

struct AutoTrimGeometry
{
  vm::vec3d normal;
  vm::vec3d origin;
  vm::vec3d uAxis;
  vm::vec3d vAxis;
  std::vector<vm::vec2d> outer2D;
  std::vector<vm::vec3d> outer3D;
  std::vector<vm::vec2d> inner2D;
  std::vector<vm::vec3d> inner3D;
  std::vector<vm::vec3d> innerEdgeInwardNormals;
  double innerArea = 0.0;

  bool valid() const { return inner2D.size() >= 3u && innerArea >= 0.25; }
};

double signedArea2D(const std::vector<vm::vec2d>& poly)
{
  if (poly.size() < 3u)
  {
    return 0.0;
  }
  double sum = 0.0;
  const size_t n = poly.size();
  for (size_t i = 0u; i < n; ++i)
  {
    const auto& a = poly[i];
    const auto& b = poly[(i + 1u) % n];
    sum += a.x() * b.y() - b.x() * a.y();
  }
  return sum * 0.5;
}

std::vector<vm::vec2d> clipPolygonByHalfPlane2D(
  const std::vector<vm::vec2d>& poly,
  const vm::vec2d& linePt,
  const vm::vec2d& inwardNormal)
{
  if (poly.size() < 3u)
  {
    return {};
  }

  constexpr double Eps = 1e-6;
  std::vector<vm::vec2d> out;
  out.reserve(poly.size() + 2u);

  const size_t n = poly.size();
  for (size_t i = 0u; i < n; ++i)
  {
    const auto& s = poly[i];
    const auto& e = poly[(i + 1u) % n];
    const double ds = vm::dot(s - linePt, inwardNormal);
    const double de = vm::dot(e - linePt, inwardNormal);
    const bool sIn = ds >= -Eps;
    const bool eIn = de >= -Eps;

    if (sIn && eIn)
    {
      out.push_back(e);
    }
    else if (sIn && !eIn)
    {
      const double denom = ds - de;
      if (std::abs(denom) > 1e-12)
      {
        const double t = std::clamp(ds / denom, 0.0, 1.0);
        out.push_back(s + (e - s) * t);
      }
    }
    else if (!sIn && eIn)
    {
      const double denom = ds - de;
      if (std::abs(denom) > 1e-12)
      {
        const double t = std::clamp(ds / denom, 0.0, 1.0);
        out.push_back(s + (e - s) * t);
      }
      out.push_back(e);
    }
  }

  std::vector<vm::vec2d> cleaned;
  cleaned.reserve(out.size());
  for (const auto& p : out)
  {
    if (cleaned.empty() || vm::distance(cleaned.back(), p) > 1e-4)
    {
      cleaned.push_back(p);
    }
  }
  while (cleaned.size() > 1u && vm::distance(cleaned.front(), cleaned.back()) <= 1e-4)
  {
    cleaned.pop_back();
  }
  return cleaned;
}

AutoTrimGeometry computeAutoTrimGeometry(const mdl::BrushFace& face, const double trimWidth)
{
  AutoTrimGeometry geom;
  if (trimWidth <= 0.0)
  {
    return geom;
  }

  geom.normal = vm::normalize(face.boundary().normal);
  const vm::vec3d ref =
    std::abs(geom.normal.z()) < 0.9 ? vm::vec3d{0, 0, 1} : vm::vec3d{1, 0, 0};
  geom.uAxis = vm::normalize(vm::cross(ref, geom.normal));
  geom.vAxis = vm::normalize(vm::cross(geom.normal, geom.uAxis));
  geom.origin = face.center();

  const auto positions = face.vertexPositions();
  geom.outer3D.assign(positions.begin(), positions.end());
  if (geom.outer3D.size() < 3u)
  {
    return geom;
  }

  geom.outer2D.reserve(geom.outer3D.size());
  for (const auto& p : geom.outer3D)
  {
    const auto rel = p - geom.origin;
    geom.outer2D.emplace_back(vm::dot(rel, geom.uAxis), vm::dot(rel, geom.vAxis));
  }

  if (signedArea2D(geom.outer2D) < 0.0)
  {
    std::ranges::reverse(geom.outer2D);
    std::ranges::reverse(geom.outer3D);
  }

  auto inner = geom.outer2D;
  const size_t k = geom.outer2D.size();
  for (size_t i = 0u; i < k; ++i)
  {
    const auto& a = geom.outer2D[i];
    const auto& b = geom.outer2D[(i + 1u) % k];
    const auto edge = b - a;
    if (vm::length(edge) < 1e-6)
    {
      continue;
    }
    const auto in2D = vm::normalize(vm::vec2d{-edge.y(), edge.x()});
    const auto shiftedPt = a + in2D * trimWidth;
    inner = clipPolygonByHalfPlane2D(inner, shiftedPt, in2D);
    if (inner.size() < 3u)
    {
      inner.clear();
      break;
    }
  }

  geom.inner2D = std::move(inner);
  geom.innerArea = std::abs(signedArea2D(geom.inner2D));
  if (!geom.valid())
  {
    return geom;
  }

  geom.inner3D.reserve(geom.inner2D.size());
  for (const auto& q : geom.inner2D)
  {
    geom.inner3D.push_back(geom.origin + geom.uAxis * q.x() + geom.vAxis * q.y());
  }

  const size_t m = geom.inner3D.size();
  geom.innerEdgeInwardNormals.reserve(m);
  for (size_t s = 0u; s < m; ++s)
  {
    const auto edgeVec = geom.inner3D[(s + 1u) % m] - geom.inner3D[s];
    const auto crossVec = vm::cross(geom.normal, edgeVec);
    geom.innerEdgeInwardNormals.push_back(
      vm::length(crossVec) > 1e-9 ? vm::normalize(crossVec) : geom.uAxis);
  }

  return geom;
}

std::optional<vm::vec2d> intersectRayWithConvexPolygon2D(
  const vm::vec2d& origin, const vm::vec2d& dir, const std::vector<vm::vec2d>& poly)
{
  const auto cross2 = [](const vm::vec2d& a, const vm::vec2d& b) {
    return a.x() * b.y() - a.y() * b.x();
  };

  double bestT = std::numeric_limits<double>::max();
  const size_t n = poly.size();
  for (size_t i = 0u; i < n; ++i)
  {
    const auto& a = poly[i];
    const auto& b = poly[(i + 1u) % n];
    const auto e = b - a;
    const double denom = cross2(dir, e);
    if (std::abs(denom) <= 1e-9)
    {
      continue;
    }
    const auto diff = a - origin;
    const double t = cross2(diff, e) / denom;
    const double u = cross2(diff, dir) / denom;
    if (t > 1e-6 && u >= -1e-4 && u <= 1.0 + 1e-4)
    {
      bestT = std::min(bestT, t);
    }
  }

  if (bestT < std::numeric_limits<double>::max())
  {
    return origin + dir * bestT;
  }
  return std::nullopt;
}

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

vm::vec3d projectPointOntoPlane(const vm::vec3d& pt, const vm::plane3d& plane)
{
  return pt - plane.normal * plane.point_distance(pt);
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
    auto renderService = render::RenderService{renderContext, renderBatch};
    renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
    renderService.renderHandle(vm::vec3f{point});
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

ClipTool::ClipTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
  , m_remainingBrushRenderer{std::make_unique<render::BrushRenderer>()}
  , m_clippedBrushRenderer{std::make_unique<render::BrushRenderer>()}
  , m_remainingPatchRenderer{std::make_unique<render::PatchRenderer>(
      document.map().editorContext())}
  , m_clippedPatchRenderer{std::make_unique<render::PatchRenderer>(
      document.map().editorContext())}
  , m_volumeBrushRenderer{std::make_unique<render::BrushRenderer>()}
{
}

ClipTool::~ClipTool()
{
  *m_alive = false;
  cancelPendingSelectionSwap();
  clearAllState(false);
}

void ClipTool::setDeferredCallbackScheduler(DeferredCallbackScheduler scheduler)
{
  m_deferredScheduler = std::move(scheduler);
}

void ClipTool::scheduleDeferredCallback(
  const int delayMs, std::function<void()> callback) const
{
  if (m_deferredScheduler && callback)
  {
    m_deferredScheduler(delayMs, std::move(callback));
  }
}

bool ClipTool::hasDeferredCallbackScheduler() const
{
  return static_cast<bool>(m_deferredScheduler);
}

bool ClipTool::selectSingleNode(mdl::Node& node)
{
  auto& map = m_document.map();
  if (!node.isDescendantOf(map.worldNode()) || node.locked())
  {
    return false;
  }
  const auto& editorContext = map.editorContext();
  if (
    !editorContext.canChangeSelection() || !editorContext.selectable(node)
    || mdl::findOutermostClosedGroup(&node) != nullptr)
  {
    return false;
  }

  bool stateCleared = false;
  if (m_trimFaceHandle || m_hoveredTrimFace)
  {
    m_trimFaceHandle = std::nullopt;
    m_hoveredTrimFace = std::nullopt;
    stateCleared = true;
  }
  if (m_strategy && m_strategy->isFaceStrategy())
  {
    m_strategy.reset();
    clearRenderers();
    clearBrushes();
    stateCleared = true;
  }

  auto transaction = mdl::Transaction{map, "Select Object"};
  mdl::deselectAll(map);
  mdl::selectNodes(map, {&node});
  transaction.commit();

  if (stateCleared)
  {
    parametersDidChangeNotifier();
    volumeDidChangeNotifier();
  }
  refreshViews();
  return true;
}

bool ClipTool::hasActiveSubOperation() const
{
  return hasPoints() || hasPolygon() || hasVolume() || hasTrimFace() || canClip();
}

bool ClipTool::hasPendingSelectionSwap() const
{
  return m_pendingSwapNode != nullptr;
}

void ClipTool::cancelPendingSelectionSwap()
{
  m_pendingSwapNode = nullptr;
  m_pendingSwapCommitsSelection = true;
  ++m_pendingSwapGeneration;
}

bool ClipTool::flushPendingSelectionSwap()
{
  if (m_pendingSwapNode == nullptr)
  {
    return false;
  }
  return commitPendingSelectionSwap(m_pendingSwapGeneration);
}

void ClipTool::schedulePendingSelectionSwap(
  mdl::Node& node,
  const float mouseX,
  const float mouseY,
  const int delayMs,
  const bool commitSelectionSwap)
{
  m_pendingSwapNode = &node;
  m_pendingSwapCommitsSelection = commitSelectionSwap;
  m_pendingSwapTime = std::chrono::steady_clock::now();
  m_pendingSwapMouseX = mouseX;
  m_pendingSwapMouseY = mouseY;
  const uint64_t gen = ++m_pendingSwapGeneration;

  scheduleDeferredCallback(delayMs, [alive = m_alive, this, gen]() {
    if (*alive)
    {
      commitPendingSelectionSwap(gen);
    }
  });
}

bool ClipTool::isSecondClickOnPendingSwap(
  const mdl::Node& node,
  const float mouseX,
  const float mouseY,
  const int maxWindowMs,
  const float maxDistPx) const
{
  if (m_pendingSwapNode != &node)
  {
    return false;
  }
  const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - m_pendingSwapTime)
                           .count();
  const float dx = mouseX - m_pendingSwapMouseX;
  const float dy = mouseY - m_pendingSwapMouseY;
  return elapsedMs <= maxWindowMs && (dx * dx + dy * dy) <= (maxDistPx * maxDistPx);
}

bool ClipTool::commitPendingSelectionSwap(const uint64_t generation)
{
  if (
    generation != m_pendingSwapGeneration || m_pendingSwapNode == nullptr || !active()
    || m_dragging || hasPoints() || hasPolygon() || hasVolume())
  {
    return false;
  }

  auto* target = m_pendingSwapNode;
  const bool shouldSelect = m_pendingSwapCommitsSelection;
  cancelPendingSelectionSwap();
  if (!shouldSelect)
  {
    return false;
  }
  return selectSingleNode(*target);
}

bool ClipTool::justEnteredPolygonFromThreePtsWithin(const int windowMs) const
{
  if (!m_justEnteredPolygonFromThreePts || !hasPolygon() || m_polygonPoints.size() != 4u)
  {
    return false;
  }
  const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now()
                           - m_enteredPolygonFromThreePtsTime)
                           .count();
  return elapsedMs <= windowMs;
}

MapDocument& ClipTool::document() const
{
  return m_document;
}

const mdl::Grid& ClipTool::grid() const
{
  return m_document.map().grid();
}

double ClipTool::gridStep() const
{
  return mdl::Grid::actualSize(m_document.map().grid().size());
}

const vm::bbox3d& ClipTool::worldBounds() const
{
  return m_document.map().worldBounds();
}

bool ClipTool::snapToGrid() const
{
  return m_snapToGrid;
}

void ClipTool::setSnapToGrid(const bool snapToGrid)
{
  if (m_snapToGrid != snapToGrid)
  {
    m_snapToGrid = snapToGrid;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool ClipTool::dragging() const
{
  return m_dragging;
}

void ClipTool::setDragging(const bool dragging)
{
  m_dragging = dragging;
}

ClipTool::ClipSide ClipTool::clipSide() const
{
  return m_clipSide;
}

void ClipTool::setClipSide(const ClipSide side)
{
  if (m_clipSide != side)
  {
    m_clipSide = side;
    if (canClip())
    {
      update();
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

void ClipTool::toggleSide()
{
  if (canClip())
  {
    switch (m_clipSide)
    {
    case ClipSide::Front:
      m_clipSide = ClipSide::Both;
      break;
    case ClipSide::Both:
      m_clipSide = ClipSide::Back;
      break;
    case ClipSide::Back:
      m_clipSide = ClipSide::Front;
      break;
    }
    update();
    parametersDidChangeNotifier();
  }
}

void ClipTool::pick(
  const vm::ray3d& pickRay, const gl::Camera& camera, mdl::PickResult& pickResult)
{
  if (hasVolume())
  {
    if (
      const auto hit = pickVolume(
        pickRay, camera, static_cast<double>(pref(Preferences::HandleRadius))))
    {
      pickResult.addHit(*hit);
    }
    return;
  }

  if (hasPolygon())
  {
    const double handleRadius = static_cast<double>(pref(Preferences::HandleRadius));
    for (size_t i = 0u; i < m_polygonPoints.size(); ++i)
    {
      if (const auto distance = camera.pickPointHandle(pickRay, m_polygonPoints[i], handleRadius))
      {
        const auto hitPoint = vm::point_at_distance(pickRay, *distance);
        pickResult.addHit(mdl::Hit{PointHitType, *distance, hitPoint, i});
      }
    }
    return;
  }

  if (m_strategy)
  {
    m_strategy->pick(pickRay, camera, pickResult);
  }
}

void ClipTool::render(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const mdl::PickResult& pickResult,
  const std::optional<vm::ray3d>& pickRay,
  const bool shiftDown)
{
  if (hasVolume())
  {
    renderVolume3D(renderContext, renderBatch, pickResult);
    return;
  }

  if (hasPolygon())
  {
    renderPolygon2D(renderContext, renderBatch, pickResult, pickRay, shiftDown);
    return;
  }

  // Shift+hover Auto-Trim face highlight (ONLY when idle: no clip points/face/polygon/volume)
  const bool isIdleForAutoTrim = !hasPoints() && !canClip();
  const bool hoveredTrimValid = isIdleForAutoTrim && isHoveredTrimFaceValid();
  if (hoveredTrimValid)
  {
    const auto& hoveredFace = m_hoveredTrimFace->face();
    using EdgeVertex = gl::VertexTypes::P3::Vertex;
    std::vector<EdgeVertex> edgeVertices;
    for (const auto* edge : hoveredFace.edges())
    {
      edgeVertices.emplace_back(vm::vec3f{edge->firstVertex()->position()});
      edgeVertices.emplace_back(vm::vec3f{edge->secondVertex()->position()});
    }
    if (!edgeVertices.empty())
    {
      // Stack-local DirectEdgeRenderer ONLY (never cached on tool — avoids Vbo.cpp:45 exit crash)
      auto edgeRenderer = render::DirectEdgeRenderer{
        gl::VertexArray::move(std::move(edgeVertices)), gl::PrimType::Lines};
      edgeRenderer.renderOnTop(renderBatch, pref(Preferences::ExtrudeHandleColor));
    }

    const auto facePositions = hoveredFace.vertexPositions();
    if (facePositions.size() >= 3u)
    {
      const vm::vec3d tintLift = vm::normalize(hoveredFace.boundary().normal) * 0.2;
      std::vector<vm::vec3f> tintVerts;
      tintVerts.reserve(facePositions.size());
      for (const auto& p : facePositions)
      {
        tintVerts.emplace_back(p + tintLift);
      }
      auto hoverRenderService = render::RenderService{renderContext, renderBatch};
      hoverRenderService.setForegroundColor(
        RgbaF{pref(Preferences::ExtrudeHandleColor).to<RgbF>(), 0.18f});
      hoverRenderService.renderFilledPolygon(tintVerts);
    }
  }

  if (isTrimFaceValid())
  {
    renderAutoTrim(renderContext, renderBatch);
    return;
  }

  if (canClip())
  {
    renderBrushes(renderContext, renderBatch);
  }
  renderStrategy(renderContext, renderBatch, pickResult);

  if (hoveredTrimValid)
  {
    auto hud = render::RenderService{renderContext, renderBatch};
    hud.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
    hud.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
    hud.renderHeadsUp(
      "Clip / Inset: Shift+Click highlighted face for Auto-Trim | Click brush to place clip/polygon points");
  }
}

void ClipTool::renderBrushes(
  render::RenderContext& renderContext, render::RenderBatch& renderBatch)
{
  m_remainingBrushRenderer->setFaceColor(pref(Preferences::FaceColor));
  m_remainingBrushRenderer->setEdgeColor(pref(Preferences::SelectedEdgeColor));
  m_remainingBrushRenderer->setShowEdges(true);
  m_remainingBrushRenderer->setShowOccludedEdges(true);
  m_remainingBrushRenderer->setOccludedEdgeColor(RgbaF{
    pref(Preferences::SelectedEdgeColor).to<RgbF>(),
    pref(Preferences::OccludedSelectedEdgeAlpha)});
  m_remainingBrushRenderer->setTint(true);
  m_remainingBrushRenderer->setTintColor(pref(Preferences::SelectedFaceColor));
  m_remainingBrushRenderer->render(renderContext, renderBatch);

  m_clippedBrushRenderer->setFaceColor(pref(Preferences::FaceColor));
  m_clippedBrushRenderer->setEdgeColor(
    RgbaF{pref(Preferences::EdgeColor).to<RgbF>(), 0.5f});
  m_clippedBrushRenderer->setShowEdges(true);
  m_clippedBrushRenderer->setTint(false);
  m_clippedBrushRenderer->setForceTransparent(true);
  m_clippedBrushRenderer->setTransparencyAlpha(0.5f);
  m_clippedBrushRenderer->render(renderContext, renderBatch);

  m_remainingPatchRenderer->setDefaultColor(pref(Preferences::FaceColor));
  m_remainingPatchRenderer->setEdgeColor(pref(Preferences::SelectedEdgeColor));
  m_remainingPatchRenderer->setShowEdges(true);
  m_remainingPatchRenderer->setShowOccludedEdges(true);
  m_remainingPatchRenderer->setOccludedEdgeColor(RgbaF{
    pref(Preferences::SelectedEdgeColor).to<RgbF>(),
    pref(Preferences::OccludedSelectedEdgeAlpha)});
  m_remainingPatchRenderer->setTint(true);
  m_remainingPatchRenderer->setTintColor(pref(Preferences::SelectedFaceColor));
  m_remainingPatchRenderer->setForceTransparent(false);
  m_remainingPatchRenderer->setTransparencyAlpha(1.0f);
  m_remainingPatchRenderer->renderOpaque(renderContext, renderBatch);
  m_remainingPatchRenderer->renderTransparent(renderContext, renderBatch);

  m_clippedPatchRenderer->setDefaultColor(pref(Preferences::FaceColor));
  m_clippedPatchRenderer->setEdgeColor(
    RgbaF{pref(Preferences::EdgeColor).to<RgbF>(), 0.5f});
  m_clippedPatchRenderer->setShowEdges(true);
  m_clippedPatchRenderer->setShowOccludedEdges(false);
  m_clippedPatchRenderer->setTint(false);
  m_clippedPatchRenderer->setForceTransparent(true);
  m_clippedPatchRenderer->setTransparencyAlpha(0.5f);
  m_clippedPatchRenderer->renderOpaque(renderContext, renderBatch);
  m_clippedPatchRenderer->renderTransparent(renderContext, renderBatch);
}

void ClipTool::renderStrategy(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const mdl::PickResult& pickResult)
{
  if (!validateStrategyFaceHandle())
  {
    return;
  }
  if (m_strategy)
  {
    m_strategy->render(renderContext, renderBatch, pickResult);
  }
}

void ClipTool::renderPolygon2D(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const mdl::PickResult& pickResult,
  const std::optional<vm::ray3d>& pickRay,
  const bool shiftDown) const
{
  if (!m_extrudePreviewNodes.empty())
  {
    m_volumeBrushRenderer->setFaceColor(pref(Preferences::ClipFaceColor));
    m_volumeBrushRenderer->setEdgeColor(pref(Preferences::ClipHandleColor));
    m_volumeBrushRenderer->setShowEdges(true);
    m_volumeBrushRenderer->setShowOccludedEdges(true);
    m_volumeBrushRenderer->setOccludedEdgeColor(RgbaF{
      pref(Preferences::ClipHandleColor).to<RgbF>(),
      pref(Preferences::OccludedSelectedEdgeAlpha)});
    m_volumeBrushRenderer->setTint(true);
    m_volumeBrushRenderer->setTintColor(RgbaF{0.95f, 0.35f, 0.15f, 0.38f});
    m_volumeBrushRenderer->setForceTransparent(true);
    m_volumeBrushRenderer->setTransparencyAlpha(0.38f);
    m_volumeBrushRenderer->render(renderContext, renderBatch);

    if (m_extrudePreviewBounds)
    {
      auto boundsRenderer = render::SelectionBoundsRenderer{*m_extrudePreviewBounds};
      boundsRenderer.render(renderContext, renderBatch);
    }
  }

  auto renderService = render::RenderService{renderContext, renderBatch};
  renderService.setShowOccludedObjects();

  // Translucent fill of decomposed convex parts (handles arbitrary concave shapes!)
  if (m_polygonDecomp)
  {
    bool shiftHighlighted = false;
    if (shiftDown && pickRay && m_polygonPlane)
    {
      if (const auto dist = vm::intersect_ray_plane(*pickRay, *m_polygonPlane))
      {
        const auto hitPt = vm::point_at_distance(*pickRay, *dist);
        const auto hit2D = m_polygonDecomp->frame.to2D(hitPt);
        shiftHighlighted = mdl::pointInPolygon2D(hit2D, m_polygonDecomp->outer2D);
      }
    }

    const float fillAlpha = shiftHighlighted ? 0.45f : 0.22f;
    renderService.setForegroundColor(
      RgbaF{0.95f, 0.35f, 0.15f, fillAlpha});

    const vm::vec3d lift = m_polygonDecomp->frame.normal * 0.15;
    for (const auto& part : m_polygonDecomp->convexParts2D)
    {
      if (part.size() < 3u)
      {
        continue;
      }
      std::vector<vm::vec3f> verts;
      verts.reserve(part.size());
      for (const auto& q : part)
      {
        verts.emplace_back(m_polygonDecomp->frame.to3D(q) + lift);
      }
      renderService.renderFilledPolygon(verts);
      std::ranges::reverse(verts);
      renderService.renderFilledPolygon(verts);
    }
  }

  // Perimeter edges
  const size_t n = m_polygonPoints.size();
  const auto edgeColor =
    m_polygonError.empty() ? pref(Preferences::ClipHandleColor) : RgbaF{1.0f, 0.25f, 0.2f, 1.0f};
  renderService.setForegroundColor(edgeColor);
  renderService.setLineWidth(2.0f);
  for (size_t i = 0u; i + 1u < n; ++i)
  {
    renderService.renderLine(
      vm::vec3f{m_polygonPoints[i]}, vm::vec3f{m_polygonPoints[i + 1u]});
  }
  if (n >= 3u)
  {
    if (m_polygonClosed)
    {
      renderService.renderLine(
        vm::vec3f{m_polygonPoints.back()}, vm::vec3f{m_polygonPoints.front()});
    }
    else
    {
      renderService.setForegroundColor(RgbaF{edgeColor.to<RgbF>(), 0.45f});
      renderService.setLineWidth(1.5f);
      renderService.renderLine(
        vm::vec3f{m_polygonPoints.back()}, vm::vec3f{m_polygonPoints.front()});
    }
  }

  // Vertex handles
  renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
  for (const auto& pt : m_polygonPoints)
  {
    renderService.renderHandle(vm::vec3f{pt});
  }

  // Highlight hovered/dragged vertex (and closing ring indicator on point #0 when open)
  if (m_polygonDragState && m_polygonDragState->index < n)
  {
    renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
    renderService.renderHandleHighlight(vm::vec3f{m_polygonPoints[m_polygonDragState->index]});
  }
  else
  {
    using namespace mdl::HitFilters;
    const auto& hit = pickResult.first(type(PointHitType));
    if (hit.isMatch())
    {
      const size_t idx = hit.target<size_t>();
      if (idx == 0u && canClosePolygon())
      {
        renderClosingRingIndicator(
          renderContext, renderBatch, m_polygonPoints[0], m_polygonPlane);
      }
      else if (idx < n)
      {
        renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
        renderService.renderHandleHighlight(vm::vec3f{m_polygonPoints[idx]});
      }
    }
  }

  // HUD
  renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
  renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
  if (!m_polygonError.empty())
  {
    renderService.renderHeadsUp(fmt::format(
      "Subtract Polygon ({} pts): {} | Drag vertices, Backspace = Undo Point, Esc = Clear",
      n,
      m_polygonError));
  }
  else if (m_polygonDecomp)
  {
    const auto partText =
      m_polygonDecomp->convexParts2D.size() > 1u
        ? fmt::format(", {} parts", m_polygonDecomp->convexParts2D.size())
        : std::string{};
    const auto loopText = m_polygonClosed ? " [Closed]" : "";
    renderService.renderHeadsUp(fmt::format(
      "Subtract Polygon ({} pts{}{}){}: Enter = Cut Through | Shift+Drag = Extrude 3D | Backspace = Undo Point | Esc = Clear",
      n,
      partText,
      loopText,
      m_snapToGrid ? " [Grid]" : ""));
  }
}

void ClipTool::renderVolume3D(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const mdl::PickResult& pickResult) const
{
  if (m_volumePreviewNodes.empty() || m_volumeBrushes.empty())
  {
    return;
  }

  m_volumeBrushRenderer->setFaceColor(pref(Preferences::ClipFaceColor));
  m_volumeBrushRenderer->setEdgeColor(pref(Preferences::ClipHandleColor));
  m_volumeBrushRenderer->setShowEdges(true);
  m_volumeBrushRenderer->setShowOccludedEdges(true);
  m_volumeBrushRenderer->setOccludedEdgeColor(RgbaF{
    pref(Preferences::ClipHandleColor).to<RgbF>(),
    pref(Preferences::OccludedSelectedEdgeAlpha)});
  m_volumeBrushRenderer->setTint(true);
  m_volumeBrushRenderer->setTintColor(RgbaF{0.95f, 0.35f, 0.15f, 0.38f});
  m_volumeBrushRenderer->setForceTransparent(true);
  m_volumeBrushRenderer->setTransparencyAlpha(0.38f);
  m_volumeBrushRenderer->render(renderContext, renderBatch);

  const auto bounds = volumeBounds();
  if (bounds)
  {
    auto boundsRenderer = render::SelectionBoundsRenderer{*bounds};
    boundsRenderer.render(renderContext, renderBatch);
  }

  auto renderService = render::RenderService{renderContext, renderBatch};
  renderService.setShowOccludedObjectsTransparent();

  if (isSingleVolumeBrush())
  {
    const auto& volBrush = m_volumeBrushes.front();
    std::vector<vm::vec3f> vertexHandles;
    vertexHandles.reserve(volBrush.vertexCount());
    for (const auto* v : volBrush.vertices())
    {
      vertexHandles.emplace_back(v->position());
    }
    renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
    renderService.renderHandles(vertexHandles);
  }

  using namespace mdl::HitFilters;
  if (
    const auto& hit = pickResult.first(
      type(VolumeVertexHitType | VolumeEdgeHitType | VolumeFaceHitType));
    hit.isMatch())
  {
    renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
    if (hit.hasType(VolumeVertexHitType))
    {
      renderService.renderHandleHighlight(vm::vec3f{hit.target<vm::vec3d>()});
    }
    else if (hit.hasType(VolumeEdgeHitType))
    {
      const auto& seg = hit.target<vm::segment3d>();
      renderService.setLineWidth(3.0f);
      renderService.renderLine(vm::vec3f{seg.start()}, vm::vec3f{seg.end()});
    }
    else if (hit.hasType(VolumeFaceHitType))
    {
      const auto& faceHit = hit.target<ClipVolumeFaceHit>();
      if (
        faceHit.brushIndex < m_volumeBrushes.size()
        && faceHit.faceIndex < m_volumeBrushes[faceHit.brushIndex].faceCount())
      {
        const auto poly =
          m_volumeBrushes[faceHit.brushIndex].face(faceHit.faceIndex).polygon();
        std::vector<vm::vec3f> verts;
        verts.reserve(poly.vertices().size());
        for (const auto& v : poly.vertices())
        {
          verts.emplace_back(v);
        }
        renderService.setLineWidth(2.5f);
        renderService.renderPolygonOutline(verts);
        renderService.renderHandleHighlight(vm::vec3f{faceHit.center});
      }
    }
  }

  if (bounds)
  {
    const auto size = bounds->size();
    renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
    renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
    if (isSingleVolumeBrush())
    {
      renderService.renderHeadsUp(fmt::format(
        "Subtract Volume: {:.0f} x {:.0f} x {:.0f}{} | Drag faces/edges/verts (Alt = Move), Enter = Subtract, Esc = Clear",
        size.x(),
        size.y(),
        size.z(),
        m_snapToGrid ? " [Grid]" : ""));
    }
    else
    {
      renderService.renderHeadsUp(fmt::format(
        "Subtract Volume ({} parts): {:.0f} x {:.0f} x {:.0f}{} | Drag caps (Alt = Move), Enter = Subtract, Esc = Clear",
        m_volumeBrushes.size(),
        size.x(),
        size.y(),
        size.z(),
        m_snapToGrid ? " [Grid]" : ""));
    }
  }
}

void ClipTool::renderAutoTrim(
  render::RenderContext& renderContext, render::RenderBatch& renderBatch) const
{
  const auto& face = m_trimFaceHandle->face();
  const auto geom = computeAutoTrimGeometry(face, m_trimWidth);
  const vm::vec3d lift = geom.normal * 0.25;

  auto renderService = render::RenderService{renderContext, renderBatch};
  renderService.setShowOccludedObjectsTransparent();

  if (geom.outer3D.size() >= 3u)
  {
    std::vector<vm::vec3f> outerVerts;
    outerVerts.reserve(geom.outer3D.size());
    for (const auto& p : geom.outer3D)
    {
      outerVerts.emplace_back(p + lift);
    }
    renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
    renderService.setLineWidth(2.5f);
    renderService.renderPolygonOutline(outerVerts);
  }

  if (geom.valid())
  {
    std::vector<vm::vec3f> innerVerts;
    innerVerts.reserve(geom.inner3D.size());
    for (const auto& p : geom.inner3D)
    {
      innerVerts.emplace_back(p + lift);
    }
    renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
    renderService.setLineWidth(2.0f);
    renderService.renderPolygonOutline(innerVerts);

    const size_t m = geom.inner2D.size();
    for (size_t s = 0u; s < m; ++s)
    {
      const size_t prevS = (s + m - 1u) % m;
      const vm::vec3d bis3 =
        (-geom.innerEdgeInwardNormals[prevS]) + (-geom.innerEdgeInwardNormals[s]);
      const vm::vec3d dir3 = vm::length(bis3) > 1e-6
                               ? vm::normalize(bis3)
                               : (-geom.innerEdgeInwardNormals[s]);
      const vm::vec2d dir2{vm::dot(dir3, geom.uAxis), vm::dot(dir3, geom.vAxis)};
      if (const auto hit2 =
            intersectRayWithConvexPolygon2D(geom.inner2D[s], dir2, geom.outer2D))
      {
        const vm::vec3d hit3 =
          geom.origin + geom.uAxis * hit2->x() + geom.vAxis * hit2->y() + lift;
        renderService.renderLine(vm::vec3f{geom.inner3D[s] + lift}, vm::vec3f{hit3});
      }
    }

    renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
    renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
    renderService.renderHeadsUp(fmt::format(
      "Auto-Trim: Width {:.0f} u{} \u2014 Double-click face = Depth, Enter = Trim, Esc = Clear",
      m_trimWidth,
      m_trimFullDepth ? " (Full Depth)"
                      : fmt::format(" (Depth {:.0f} u)", m_trimDepth)));
  }
  else
  {
    renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
    renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
    renderService.renderHeadsUp(fmt::format(
      "Auto-Trim: Width {:.0f} u too wide for face \u2014 Reduce Trim Width or Esc to clear",
      m_trimWidth));
  }
}

void ClipTool::renderFeedback(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const vm::vec3d& point) const
{
  if (hasVolume() || hasTrimFace())
  {
    return;
  }

  if (hasPolygon())
  {
    auto renderService = render::RenderService{renderContext, renderBatch};
    renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
    renderService.renderHandle(vm::vec3f{point});
    return;
  }

  if (m_strategy)
  {
    m_strategy->renderFeedback(renderContext, renderBatch, point);
  }
  else
  {
    PointClipStrategy{}.renderFeedback(renderContext, renderBatch, point);
  }
}

bool ClipTool::hasBrushes() const
{
  return m_document.map().selection().hasBrushes();
}

bool ClipTool::hasGeometry() const
{
  const auto& selection = m_document.map().selection();
  return selection.hasBrushes() || selection.hasPatches();
}

bool ClipTool::canClip() const
{
  return !hasVolume() && !hasPolygon() && !hasTrimFace() && hasGeometry() && m_strategy
         && m_strategy->canClip()
         && (!m_strategy->isFaceStrategy() || isFaceHandleValid(m_strategy->faceHandle()));
}

void ClipTool::performClip()
{
  performAction();
}

bool ClipTool::performAction()
{
  cancelPendingSelectionSwap();

  if (m_dragging)
  {
    return false;
  }

  if (hasVolume())
  {
    return performSubtract();
  }

  if (hasPolygon())
  {
    return performPolygonFullDepthSubtract();
  }

  if (hasTrimFace())
  {
    return performAutoTrim();
  }

  if (!canClip())
  {
    return false;
  }

  const auto ignoreNotifications = kdl::set_temp{m_ignoreNotifications};

  auto& map = m_document.map();
  auto toRemove = std::vector<mdl::Node*>{};
  toRemove.reserve(map.selection().brushes.size() + map.selection().patches.size());
  for (auto* brush : map.selection().brushes)
  {
    toRemove.push_back(brush);
  }
  for (auto* patch : map.selection().patches)
  {
    toRemove.push_back(patch);
  }
  if (toRemove.empty())
  {
    return false;
  }

  auto preClipSnapshot = captureSnapshot();
  const auto preClipFaceHandle = m_strategy ? m_strategy->faceHandle() : std::nullopt;
  auto restorePreClip = [&]() {
    if (preClipFaceHandle)
    {
      m_strategy = std::make_unique<FaceClipStrategy>();
      m_strategy->setFace(*preClipFaceHandle);
      update();
    }
    else
    {
      restoreSnapshot(std::move(preClipSnapshot));
    }
  };

  const auto txName =
    map.selection().hasPatches()
      ? (map.selection().hasBrushes() ? "Clip Geometry" : "Clip Patches")
      : "Clip Brushes";
  auto transaction = mdl::Transaction{map, txName};

  const auto toAdd = clipBrushes();
  size_t expectedAdded = 0u;
  for (const auto& entry : toAdd)
  {
    expectedAdded += entry.second.size();
  }
  const auto addedNodes = addNodes(map, toAdd);
  if (addedNodes.size() != expectedAdded)
  {
    transaction.cancel();
    restorePreClip();
    return false;
  }

  deselectNodes(map, toRemove);
  removeNodes(map, toRemove);
  selectNodes(map, addedNodes);
  if (!transaction.commit())
  {
    restorePreClip();
    return false;
  }

  clearHistory();
  update();
  volumeDidChangeNotifier();
  return true;
}

kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>> ClipTool::clipBrushes()
{
  auto result = kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>>{};
  if (!m_frontBrushes.empty())
  {
    if (keepFrontBrushes())
    {
      result = kdl::map_merge(result, m_frontBrushes);
      m_frontBrushes.clear();
    }
    else
    {
      kdl::map_clear_and_delete(m_frontBrushes);
    }
  }

  if (!m_backBrushes.empty())
  {
    if (keepBackBrushes())
    {
      result = kdl::map_merge(result, m_backBrushes);
      m_backBrushes.clear();
    }
    else
    {
      kdl::map_clear_and_delete(m_backBrushes);
    }
  }

  resetStrategy();
  return result;
}

std::optional<vm::vec3d> ClipTool::defaultClipPointPos() const
{
  return m_document.map().selectionBounds()
         | kdl::optional_transform([](const auto& bounds) { return bounds.center(); });
}

bool ClipTool::canAddPoint(const vm::vec3d& point) const
{
  if (hasVolume() || !worldBounds().contains(point))
  {
    return false;
  }

  if (hasPolygon())
  {
    if (m_polygonClosed || !hasGeometry())
    {
      return false;
    }
    const vm::vec3d proj =
      m_polygonPlane ? projectPointOntoPlane(point, *m_polygonPlane) : point;
    if (!worldBounds().contains(proj))
    {
      return false;
    }
    return std::ranges::none_of(m_polygonPoints, [&](const auto& p) {
      return vm::is_equal(p, proj, vm::Cd::almost_zero());
    });
  }

  return hasGeometry() && (!m_strategy || m_strategy->canAddPoint(point));
}

bool ClipTool::hasPoints() const
{
  return hasPolygon() || (m_strategy && m_strategy->hasPoints());
}

size_t ClipTool::pointCount() const
{
  if (hasPolygon())
  {
    return m_polygonPoints.size();
  }
  if (m_strategy)
  {
    return m_strategy->explicitPointCount();
  }
  return 0u;
}

void ClipTool::addPoint(const vm::vec3d& point, const std::vector<vm::vec3d>& helpVectors)
{
  contract_pre(canAddPoint(point));

  cancelPendingSelectionSwap();
  m_justEnteredPolygonFromThreePts = false;

  if (m_trimFaceHandle || m_hoveredTrimFace)
  {
    m_trimFaceHandle = std::nullopt;
    m_hoveredTrimFace = std::nullopt;
    parametersDidChangeNotifier();
  }

  auto preSnapshot = captureSnapshot();

  if (hasPolygon())
  {
    const vm::vec3d coplanarPt =
      m_polygonPlane ? projectPointOntoPlane(point, *m_polygonPlane) : point;
    m_polygonPoints.push_back(coplanarPt);
    m_polygonHelpVectors.push_back(helpVectors);
    recomputePolygonDecomposition();
    pushHistory("Add Polygon Point", std::move(preSnapshot));
    volumeDidChangeNotifier();
    refreshViews();
    return;
  }

  if (m_strategy && !m_strategy->isFaceStrategy() && m_strategy->explicitPointCount() == 3u)
  {
    auto pts = m_strategy->explicitPoints();
    auto helps = m_strategy->explicitHelpVectors();
    m_polygonPlane = computeOrientedPlaneFromPoints(pts[0], pts[1], pts[2], helps);
    if (!m_polygonPlane)
    {
      m_polygonPlane = vm::plane3d{pts[0], vm::vec3d{0, 0, 1}};
    }

    const vm::vec3d coplanarPt = projectPointOntoPlane(point, *m_polygonPlane);
    pts.push_back(coplanarPt);
    helps.push_back(helpVectors);

    m_strategy.reset();
    clearRenderers();
    clearBrushes();

    m_polygonPoints = std::move(pts);
    m_polygonHelpVectors = std::move(helps);
    m_polygonClosed = false;
    m_justEnteredPolygonFromThreePts = true;
    m_enteredPolygonFromThreePtsTime = std::chrono::steady_clock::now();
    recomputePolygonDecomposition();

    pushHistory("Add Polygon Point", std::move(preSnapshot));
    volumeDidChangeNotifier();
    refreshViews();
    return;
  }

  if (!m_strategy)
  {
    m_strategy = std::make_unique<PointClipStrategy>();
  }

  m_strategy->addPoint(point, helpVectors);
  pushHistory("Add Clip Point", std::move(preSnapshot));
  update();
  volumeDidChangeNotifier();
}

bool ClipTool::canRemoveLastPoint() const
{
  if (hasPolygon())
  {
    return !m_polygonPoints.empty();
  }
  return m_strategy && m_strategy->canRemoveLastPoint();
}

bool ClipTool::removeLastPoint()
{
  if (!canRemoveLastPoint())
  {
    return false;
  }

  m_justEnteredPolygonFromThreePts = false;
  auto preSnapshot = captureSnapshot();

  if (hasPolygon())
  {
    cancelPolygonExtrudePreview();

    if (m_polygonClosed)
    {
      m_polygonClosed = false;
      if (m_polygonPoints.size() == 3u)
      {
        auto pts = std::move(m_polygonPoints);
        auto helps = std::move(m_polygonHelpVectors);
        clearPolygonState();

        auto strat = std::make_unique<PointClipStrategy>();
        for (size_t i = 0u; i < pts.size(); ++i)
        {
          strat->addPoint(
            pts[i], i < helps.size() ? helps[i] : std::vector<vm::vec3d>{});
        }
        m_strategy = std::move(strat);
        pushHistory("Reopen Polygon", std::move(preSnapshot));
        update();
        volumeDidChangeNotifier();
        return true;
      }

      recomputePolygonDecomposition();
      pushHistory("Reopen Polygon", std::move(preSnapshot));
      volumeDidChangeNotifier();
      refreshViews();
      return true;
    }

    m_polygonPoints.pop_back();
    if (!m_polygonHelpVectors.empty())
    {
      m_polygonHelpVectors.pop_back();
    }

    if (m_polygonPoints.size() <= 3u)
    {
      auto pts = std::move(m_polygonPoints);
      auto helps = std::move(m_polygonHelpVectors);
      clearPolygonState();

      if (!pts.empty())
      {
        auto strat = std::make_unique<PointClipStrategy>();
        for (size_t i = 0u; i < pts.size(); ++i)
        {
          strat->addPoint(
            pts[i], i < helps.size() ? helps[i] : std::vector<vm::vec3d>{});
        }
        m_strategy = std::move(strat);
      }
      pushHistory("Remove Polygon Point", std::move(preSnapshot));
      update();
      volumeDidChangeNotifier();
      return true;
    }

    recomputePolygonDecomposition();
    pushHistory("Remove Polygon Point", std::move(preSnapshot));
    volumeDidChangeNotifier();
    refreshViews();
    return true;
  }

  m_strategy->removeLastPoint();
  if (!m_strategy->hasPoints())
  {
    m_strategy.reset();
  }
  pushHistory("Remove Clip Point", std::move(preSnapshot));
  update();
  volumeDidChangeNotifier();
  return true;
}

std::optional<std::tuple<vm::vec3d, vm::vec3d>> ClipTool::beginDragPoint(
  const mdl::PickResult& pickResult)
{
  contract_pre(!m_dragging);

  if (hasPolygon())
  {
    using namespace mdl::HitFilters;
    const auto& hit = pickResult.first(type(PointHitType));
    if (!hit.isMatch())
    {
      return std::nullopt;
    }
    const size_t idx = hit.target<size_t>();
    if (idx >= m_polygonPoints.size())
    {
      return std::nullopt;
    }
    m_justEnteredPolygonFromThreePts = false;
    m_polygonDragState =
      PolygonDragState{idx, m_polygonPoints[idx], captureSnapshot()};
    m_dragging = true;
    return {{m_polygonPoints[idx], hit.hitPoint()}};
  }

  if (m_strategy)
  {
    const auto handlePositionAndHitPoint = m_strategy->canDragPoint(pickResult);
    if (handlePositionAndHitPoint)
    {
      m_pointDragPreSnapshot = captureSnapshot();
      m_pointDragStartPoints = m_strategy->explicitPoints();
      m_strategy->beginDragPoint(pickResult);
      m_dragging = true;
      return handlePositionAndHitPoint;
    }
  }

  return std::nullopt;
}

void ClipTool::beginDragLastPoint()
{
  contract_pre(!m_dragging);

  if (hasPolygon())
  {
    contract_pre(!m_polygonPoints.empty());
    const size_t idx = m_polygonPoints.size() - 1u;
    m_justEnteredPolygonFromThreePts = false;
    m_polygonDragState =
      PolygonDragState{idx, m_polygonPoints[idx], captureSnapshot()};
    m_dragging = true;
    return;
  }

  contract_pre(m_strategy != nullptr);
  m_pointDragPreSnapshot = captureSnapshot();
  m_pointDragStartPoints = m_strategy->explicitPoints();
  m_strategy->beginDragLastPoint();
  m_dragging = true;
}

bool ClipTool::dragPoint(
  const vm::vec3d& newPosition, const std::vector<vm::vec3d>& helpVectors)
{
  contract_pre(m_dragging);

  if (hasPolygon())
  {
    contract_pre(m_polygonDragState.has_value());
    const vm::vec3d coplanarPos =
      m_polygonPlane ? projectPointOntoPlane(newPosition, *m_polygonPlane) : newPosition;
    for (size_t i = 0u; i < m_polygonPoints.size(); ++i)
    {
      if (
        i != m_polygonDragState->index
        && vm::is_equal(m_polygonPoints[i], coplanarPos, vm::Cd::almost_zero()))
      {
        return false;
      }
    }
    m_polygonPoints[m_polygonDragState->index] = coplanarPos;
    recomputePolygonDecomposition();
    refreshViews();
    return true;
  }

  contract_pre(m_strategy != nullptr);

  if (!m_strategy->dragPoint(newPosition, helpVectors))
  {
    return false;
  }

  update();
  return true;
}

void ClipTool::endDragPoint()
{
  contract_pre(m_dragging);

  if (hasPolygon() && m_polygonDragState)
  {
    const size_t idx = m_polygonDragState->index;
    const bool moved =
      idx < m_polygonPoints.size()
      && !vm::is_equal(
        m_polygonPoints[idx], m_polygonDragState->originalPosition, vm::Cd::almost_zero());
    if (moved)
    {
      pushHistory("Move Polygon Vertex", std::move(m_polygonDragState->preDragSnapshot));
    }
    m_polygonDragState = std::nullopt;
    m_dragging = false;
    volumeDidChangeNotifier();
    refreshViews();
    return;
  }

  contract_pre(m_strategy != nullptr);

  m_strategy->endDragPoint();
  m_dragging = false;
  if (
    m_pointDragPreSnapshot && m_strategy->explicitPoints() != m_pointDragStartPoints)
  {
    pushHistory("Move Clip Point", std::move(*m_pointDragPreSnapshot));
    volumeDidChangeNotifier();
  }
  m_pointDragPreSnapshot = std::nullopt;
  m_pointDragStartPoints.clear();
  refreshViews();
}

void ClipTool::cancelDragPoint()
{
  contract_pre(m_dragging);

  if (hasPolygon() && m_polygonDragState)
  {
    const size_t idx = m_polygonDragState->index;
    if (idx < m_polygonPoints.size())
    {
      m_polygonPoints[idx] = m_polygonDragState->originalPosition;
    }
    m_polygonDragState = std::nullopt;
    m_dragging = false;
    recomputePolygonDecomposition();
    refreshViews();
    return;
  }

  contract_pre(m_strategy != nullptr);

  m_strategy->cancelDragPoint();
  m_dragging = false;
  m_pointDragPreSnapshot = std::nullopt;
  m_pointDragStartPoints.clear();
  update();
}

void ClipTool::setFace(const mdl::BrushFaceHandle& faceHandle)
{
  if (!hasGeometry() || hasVolume())
  {
    return;
  }
  cancelPendingSelectionSwap();
  clearPolygonState();
  m_trimFaceHandle = std::nullopt;
  m_hoveredTrimFace = std::nullopt;
  clearHistory();
  m_strategy = std::make_unique<FaceClipStrategy>();
  m_strategy->setFace(faceHandle);
  update();
  parametersDidChangeNotifier();
  volumeDidChangeNotifier();
}

bool ClipTool::reset()
{
  const bool hadAny =
    m_strategy != nullptr || hasPolygon() || hasVolume() || hasTrimFace()
    || !m_extrudePreviewNodes.empty();
  if (!hadAny)
  {
    return false;
  }

  clearAllState(true);
  refreshViews();
  return true;
}

bool ClipTool::cancel()
{
  return reset();
}

bool ClipTool::hasPolygon() const
{
  return !m_polygonPoints.empty();
}

bool ClipTool::isPolygonClosed() const
{
  return hasPolygon() && m_polygonClosed;
}

bool ClipTool::canClosePolygon() const
{
  if (m_dragging || hasVolume())
  {
    return false;
  }
  if (hasPolygon())
  {
    return !m_polygonClosed && m_polygonPoints.size() >= 3u;
  }
  return m_strategy && !m_strategy->isFaceStrategy()
         && m_strategy->explicitPointCount() == 3u;
}

bool ClipTool::closePolygon()
{
  if (!canClosePolygon())
  {
    return false;
  }

  auto preSnapshot = captureSnapshot();

  if (!hasPolygon())
  {
    auto pts = m_strategy->explicitPoints();
    auto helps = m_strategy->explicitHelpVectors();
    m_polygonPlane = computeOrientedPlaneFromPoints(pts[0], pts[1], pts[2], helps);
    if (!m_polygonPlane)
    {
      return false;
    }

    m_strategy.reset();
    clearRenderers();
    clearBrushes();

    m_polygonPoints = std::move(pts);
    m_polygonHelpVectors = std::move(helps);
  }

  m_justEnteredPolygonFromThreePts = false;
  m_polygonClosed = true;
  recomputePolygonDecomposition();
  pushHistory("Close Polygon", std::move(preSnapshot));
  volumeDidChangeNotifier();
  refreshViews();
  return true;
}

const std::vector<vm::vec3d>& ClipTool::polygonPoints() const
{
  return m_polygonPoints;
}

std::optional<vm::plane3d> ClipTool::polygonPlane() const
{
  if (hasPolygon())
  {
    return m_polygonPlane;
  }
  if (m_strategy && !m_strategy->isFaceStrategy() && m_strategy->explicitPointCount() == 3u)
  {
    const auto pts = m_strategy->explicitPoints();
    return computeOrientedPlaneFromPoints(
      pts[0], pts[1], pts[2], m_strategy->explicitHelpVectors());
  }
  return std::nullopt;
}

const std::optional<mdl::CoplanarPolygonDecomposition>&
ClipTool::polygonDecomposition() const
{
  return m_polygonDecomp;
}

const std::string& ClipTool::polygonError() const
{
  return m_polygonError;
}

bool ClipTool::canPerformPolygonSubtract() const
{
  return !m_dragging && hasPolygon() && m_polygonDecomp.has_value();
}

bool ClipTool::performPolygonFullDepthSubtract()
{
  if (m_dragging || !hasPolygon())
  {
    return false;
  }

  if (!m_polygonDecomp)
  {
    if (m_polygonError.empty())
    {
      m_polygonError = "Polygon is invalid or self-intersecting";
    }
    refreshViews();
    return false;
  }

  auto& map = m_document.map();
  const auto& selection = map.selection();
  const auto& editorContext = map.editorContext();
  const auto& wb = map.worldBounds();
  const auto& decomp = *m_polygonDecomp;
  const auto& frame = decomp.frame;

  // Compute analytic ray-box slab [slabLow, slabHigh] along frame.normal against worldBounds
  double slabLow = -std::numeric_limits<double>::max();
  double slabHigh = std::numeric_limits<double>::max();
  for (const auto& q : decomp.outer2D)
  {
    const vm::vec3d basePt = frame.to3D(q, 0.0);
    for (size_t axis = 0u; axis < 3u; ++axis)
    {
      const double nComp = frame.normal[axis];
      if (std::abs(nComp) <= 1e-6)
      {
        continue;
      }
      const double t1 = (wb.min[axis] - basePt[axis]) / nComp;
      const double t2 = (wb.max[axis] - basePt[axis]) / nComp;
      slabLow = std::max(slabLow, std::min(t1, t2));
      slabHigh = std::min(slabHigh, std::max(t1, t2));
    }
  }

  if (slabHigh - slabLow < 1e-2)
  {
    m_polygonError = "Polygon extrusion exceeds world bounds";
    refreshViews();
    return false;
  }

  // Full-depth 2D polygon cut targets brushes cleanly (never spikes Bezier patches).
  std::vector<vm::bbox3d> targetBoundsList;
  if (selection.hasBrushes() || selection.hasPatches())
  {
    for (auto* b : selection.brushes)
    {
      if (
        b && !b->locked() && editorContext.visible(*b)
        && mdl::findOutermostClosedGroup(b) == nullptr)
      {
        targetBoundsList.push_back(b->logicalBounds());
      }
    }
  }
  else
  {
    // Compute world-clamped prism bounds along normal and query spatial index
    std::optional<vm::bbox3d> prismBounds;
    for (const auto& q : decomp.outer2D)
    {
      const auto pMin = frame.to3D(q, slabLow);
      const auto pMax = frame.to3D(q, slabHigh);
      if (!prismBounds)
      {
        prismBounds = vm::bbox3d{vm::min(pMin, pMax), vm::max(pMin, pMax)};
      }
      else
      {
        prismBounds = vm::merge(*prismBounds, pMin);
        prismBounds = vm::merge(*prismBounds, pMax);
      }
    }
    if (prismBounds)
    {
      for (auto* node : map.worldNode().nodeTree().find_intersectors(*prismBounds))
      {
        if (auto* b = dynamic_cast<mdl::BrushNode*>(node))
        {
          if (
            !b->locked() && editorContext.visible(*b)
            && mdl::findOutermostClosedGroup(b) == nullptr)
          {
            targetBoundsList.push_back(b->logicalBounds());
          }
        }
      }
    }
  }

  if (targetBoundsList.empty())
  {
    return false;
  }

  double minProj = std::numeric_limits<double>::max();
  double maxProj = std::numeric_limits<double>::lowest();
  for (const auto& tb : targetBoundsList)
  {
    tb.for_each_vertex([&](const vm::vec3d& corner) {
      const double d = vm::dot(corner - frame.origin, frame.normal);
      minProj = std::min(minProj, d);
      maxProj = std::max(maxProj, d);
    });
  }

  // Clamp strictly inside [slabLow, slabHigh] by a tiny sub-grid margin (0.01 u << 0.125 u)
  // so Brush::create(worldBounds, ...) succeeds while brushes near worldBounds cut cleanly
  // with zero wafer left behind.
  constexpr double WorldMargin = 0.01;
  const double depthMin = std::max(minProj - 16.0, slabLow + WorldMargin);
  const double depthMax = std::min(maxProj + 16.0, slabHigh - WorldMargin);

  if (depthMax - depthMin < 1e-2)
  {
    m_polygonError = "Polygon extrusion exceeds world bounds";
    refreshViews();
    return false;
  }

  auto brushesRes = mdl::extrudePolygonToBrushes(
    decomp,
    depthMin,
    depthMax,
    map.worldNode().mapFormat(),
    wb,
    map.currentMaterialName(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes);
  if (!brushesRes.is_success())
  {
    m_polygonError = std::get<Error>(brushesRes.error()).msg;
    refreshViews();
    return false;
  }

  if (!executeBrushAndPatchSubtraction(brushesRes.value(), "Subtract Polygon", false))
  {
    return false;
  }

  clearAllState(true);
  refreshViews();
  return true;
}

bool ClipTool::updatePolygonExtrudePreview(const double signedDelta)
{
  if (!hasPolygon() || !m_polygonDecomp)
  {
    cancelPolygonExtrudePreview();
    return false;
  }

  if (std::abs(signedDelta) < 1e-3)
  {
    cancelPolygonExtrudePreview();
    return true;
  }

  const auto& map = m_document.map();
  auto res = mdl::extrudePolygonToBrushes(
    *m_polygonDecomp,
    0.0,
    signedDelta,
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.currentMaterialName(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes);
  if (!res.is_success())
  {
    return false;
  }

  m_volumeBrushRenderer->clear();
  m_extrudePreviewNodes.clear();
  std::optional<vm::bbox3d> previewBounds;
  for (auto& b : res.value())
  {
    previewBounds = previewBounds ? vm::merge(*previewBounds, b.bounds()) : b.bounds();
    auto node = std::make_unique<mdl::BrushNode>(std::move(b));
    m_volumeBrushRenderer->addBrush(*node);
    m_extrudePreviewNodes.push_back(std::move(node));
  }
  m_extrudePreviewBounds = previewBounds;
  refreshViews();
  return true;
}

bool ClipTool::commitPolygonExtrude(const double signedDelta, std::string actionName)
{
  cancelPolygonExtrudePreview();

  if (!hasPolygon() || !m_polygonDecomp || std::abs(signedDelta) < 1e-3)
  {
    return false;
  }

  const auto& map = m_document.map();
  auto res = mdl::extrudePolygonToBrushes(
    *m_polygonDecomp,
    0.0,
    signedDelta,
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.currentMaterialName(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes);
  if (!res.is_success() || res.value().empty())
  {
    return false;
  }

  auto preSnapshot = captureSnapshot();
  auto decompCopy = *m_polygonDecomp;
  auto brushes = std::move(res.value());

  clearPolygonState();

  if (decompCopy.isConvex && brushes.size() == 1u)
  {
    m_volumeBrushes = std::move(brushes);
    m_volumeBaseDecomp = std::nullopt;
    m_volumeDepthMin = 0.0;
    m_volumeDepthMax = 0.0;
  }
  else
  {
    m_volumeBrushes = std::move(brushes);
    m_volumeBaseDecomp = std::move(decompCopy);
    m_volumeDepthMin = std::min(0.0, signedDelta);
    m_volumeDepthMax = std::max(0.0, signedDelta);
  }

  rebuildVolumePreviewNodes();
  pushHistory(std::move(actionName), std::move(preSnapshot));
  volumeDidChangeNotifier();
  refreshViews();
  return true;
}

void ClipTool::cancelPolygonExtrudePreview()
{
  if (!m_extrudePreviewNodes.empty() || m_extrudePreviewBounds.has_value())
  {
    m_volumeBrushRenderer->clear();
    m_extrudePreviewNodes.clear();
    m_extrudePreviewBounds = std::nullopt;
    if (!m_volumeBrushes.empty())
    {
      rebuildVolumePreviewNodes();
    }
    refreshViews();
  }
}

bool ClipTool::hasVolume() const
{
  return !m_volumeBrushes.empty();
}

bool ClipTool::isSingleVolumeBrush() const
{
  return m_volumeBrushes.size() == 1u && !m_volumeBaseDecomp.has_value();
}

bool ClipTool::isCompoundVolume() const
{
  return !m_volumeBrushes.empty() && !isSingleVolumeBrush();
}

const std::vector<mdl::Brush>& ClipTool::volumeBrushes() const
{
  return m_volumeBrushes;
}

std::optional<mdl::Brush> ClipTool::volumeBrush() const
{
  if (m_volumeBrushes.size() == 1u)
  {
    return m_volumeBrushes.front();
  }
  return std::nullopt;
}

std::optional<vm::bbox3d> ClipTool::volumeBounds() const
{
  if (m_volumeBrushes.empty())
  {
    return std::nullopt;
  }
  auto bounds = m_volumeBrushes.front().bounds();
  for (size_t i = 1u; i < m_volumeBrushes.size(); ++i)
  {
    bounds = vm::merge(bounds, m_volumeBrushes[i].bounds());
  }
  return bounds;
}

const std::optional<mdl::CoplanarPolygonDecomposition>&
ClipTool::volumeBaseDecomposition() const
{
  return m_volumeBaseDecomp;
}

double ClipTool::volumeDepthMin() const
{
  return m_volumeDepthMin;
}

double ClipTool::volumeDepthMax() const
{
  return m_volumeDepthMax;
}

void ClipTool::setVolumeBrush(mdl::Brush brush)
{
  for (auto& face : brush.faces())
  {
    face.unsetMaterial();
  }
  m_strategy.reset();
  clearRenderers();
  clearBrushes();
  clearPolygonState();
  m_trimFaceHandle = std::nullopt;
  m_hoveredTrimFace = std::nullopt;

  m_volumeBrushes.clear();
  m_volumeBrushes.push_back(std::move(brush));
  m_volumeBaseDecomp = std::nullopt;
  m_volumeDepthMin = 0.0;
  m_volumeDepthMax = 0.0;
  rebuildVolumePreviewNodes();
  volumeDidChangeNotifier();
  refreshViews();
}

void ClipTool::setVolumeBrushes(
  std::vector<mdl::Brush> brushes,
  std::optional<mdl::CoplanarPolygonDecomposition> baseDecomp,
  const double depthMin,
  const double depthMax)
{
  for (auto& brush : brushes)
  {
    for (auto& face : brush.faces())
    {
      face.unsetMaterial();
    }
  }
  m_strategy.reset();
  clearRenderers();
  clearBrushes();
  clearPolygonState();
  m_trimFaceHandle = std::nullopt;
  m_hoveredTrimFace = std::nullopt;

  m_volumeBrushes = std::move(brushes);
  m_volumeBaseDecomp = std::move(baseDecomp);
  m_volumeDepthMin = depthMin;
  m_volumeDepthMax = depthMax;
  rebuildVolumePreviewNodes();
  volumeDidChangeNotifier();
  refreshViews();
}

bool ClipTool::setVolumeFromBounds(const vm::bbox3d& bounds)
{
  if (bounds.is_empty())
  {
    return false;
  }

  const auto& map = m_document.map();
  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

  auto res = builder.createCuboid(bounds, map.currentMaterialName());
  if (!res.is_success())
  {
    return false;
  }

  setVolumeBrush(std::move(res.value()));
  return true;
}

void ClipTool::clearVolume()
{
  clearAllState(true);
  refreshViews();
}

bool ClipTool::moveVolumeVertex(
  const vm::vec3d& oldPos, const vm::vec3d& delta, mdl::Brush& base)
{
  mdl::Brush candidate = base;
  const auto res = candidate.transformVertices(
    worldBounds(), {oldPos}, vm::translation_matrix(delta), false);
  if (!res.is_success())
  {
    return false;
  }
  setVolumeBrush(std::move(candidate));
  return true;
}

bool ClipTool::moveVolumeEdge(
  const vm::segment3d& oldSeg, const vm::vec3d& delta, mdl::Brush& base)
{
  mdl::Brush candidate = base;
  const auto res = candidate.transformEdges(
    worldBounds(), {oldSeg}, vm::translation_matrix(delta), false);
  if (!res.is_success())
  {
    return false;
  }
  setVolumeBrush(std::move(candidate));
  return true;
}

bool ClipTool::extrudeVolumeFace(
  const size_t faceIndex, const vm::vec3d& normalDelta, mdl::Brush& base)
{
  if (faceIndex >= base.faceCount())
  {
    return false;
  }
  mdl::Brush candidate = base;
  const auto res = candidate.moveBoundary(worldBounds(), faceIndex, normalDelta, false);
  if (!res.is_success())
  {
    return false;
  }
  setVolumeBrush(std::move(candidate));
  return true;
}

bool ClipTool::extrudeCompoundVolumeCap(
  const bool isMaxCap,
  const double signedDelta,
  const double baseDepthMin,
  const double baseDepthMax)
{
  if (!m_volumeBaseDecomp)
  {
    return false;
  }

  const double newMin = isMaxCap ? baseDepthMin : (baseDepthMin + signedDelta);
  const double newMax = isMaxCap ? (baseDepthMax + signedDelta) : baseDepthMax;
  if (newMax - newMin < 1e-2)
  {
    return false;
  }

  const auto& map = m_document.map();
  auto res = mdl::extrudePolygonToBrushes(
    *m_volumeBaseDecomp,
    newMin,
    newMax,
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.currentMaterialName(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes);
  if (!res.is_success() || res.value().empty())
  {
    return false;
  }

  m_volumeBrushes = std::move(res.value());
  m_volumeDepthMin = newMin;
  m_volumeDepthMax = newMax;
  rebuildVolumePreviewNodes();
  volumeDidChangeNotifier();
  refreshViews();
  return true;
}

bool ClipTool::moveVolume(const vm::vec3d& delta)
{
  if (m_volumeBrushes.empty())
  {
    return false;
  }
  return moveVolumeFromBase(
    m_volumeBrushes, m_volumeBaseDecomp, m_volumeDepthMin, m_volumeDepthMax, delta);
}

bool ClipTool::moveVolumeFromBase(
  const std::vector<mdl::Brush>& baseBrushes,
  const std::optional<mdl::CoplanarPolygonDecomposition>& baseDecomp,
  const double baseDepthMin,
  const double baseDepthMax,
  const vm::vec3d& delta)
{
  if (baseBrushes.empty())
  {
    return false;
  }

  std::vector<mdl::Brush> moved;
  moved.reserve(baseBrushes.size());
  const auto mat = vm::translation_matrix(delta);
  for (const auto& b : baseBrushes)
  {
    mdl::Brush candidate = b;
    const auto res = candidate.transform(worldBounds(), mat, false);
    if (!res.is_success())
    {
      return false;
    }
    for (auto& face : candidate.faces())
    {
      face.unsetMaterial();
    }
    moved.push_back(std::move(candidate));
  }

  auto shiftedDecomp = baseDecomp;
  if (shiftedDecomp)
  {
    shiftedDecomp->frame.origin = shiftedDecomp->frame.origin + delta;
  }

  m_volumeBrushes = std::move(moved);
  m_volumeBaseDecomp = std::move(shiftedDecomp);
  m_volumeDepthMin = baseDepthMin;
  m_volumeDepthMax = baseDepthMax;
  rebuildVolumePreviewNodes();
  volumeDidChangeNotifier();
  refreshViews();
  return true;
}

void ClipTool::recordVolumeEdit(const mdl::Brush& previousBrush, std::string actionName)
{
  if (!isSingleVolumeBrush() || m_volumeBrushes.front() == previousBrush)
  {
    return;
  }

  StateSnapshot snap;
  snap.volumeBrushes.push_back(previousBrush);
  pushHistory(std::move(actionName), std::move(snap));
}

void ClipTool::recordVolumeStateEdit(
  const std::vector<mdl::Brush>& previousBrushes,
  const std::optional<mdl::CoplanarPolygonDecomposition>& previousDecomp,
  const double previousDepthMin,
  const double previousDepthMax,
  std::string actionName)
{
  if (m_volumeBrushes.empty() || m_volumeBrushes == previousBrushes)
  {
    return;
  }

  StateSnapshot snap;
  snap.volumeBrushes = previousBrushes;
  snap.volumeBaseDecomp = previousDecomp;
  snap.volumeDepthMin = previousDepthMin;
  snap.volumeDepthMax = previousDepthMax;
  pushHistory(std::move(actionName), std::move(snap));
}

std::optional<mdl::Hit> ClipTool::pickVolume(
  const vm::ray3d& pickRay, const gl::Camera& camera, const double handleRadius) const
{
  if (m_volumeBrushes.empty())
  {
    return std::nullopt;
  }

  if (isSingleVolumeBrush())
  {
    const auto& volBrush = m_volumeBrushes.front();

    // 1. Vertex handles (highest priority)
    std::optional<mdl::Hit> bestVertexHit;
    double bestVertexDist = std::numeric_limits<double>::max();
    for (const auto* v : volBrush.vertices())
    {
      const vm::vec3d pos = v->position();
      if (const auto rayDist = camera.pickPointHandle(pickRay, pos, handleRadius * 1.4))
      {
        if (*rayDist < bestVertexDist)
        {
          bestVertexDist = *rayDist;
          bestVertexHit = mdl::Hit{
            VolumeVertexHitType, *rayDist, vm::point_at_distance(pickRay, *rayDist), pos};
        }
      }
    }
    if (bestVertexHit)
    {
      return bestVertexHit;
    }

    // 2. Edge handles
    std::optional<mdl::Hit> bestEdgeHit;
    double bestEdgeDist = std::numeric_limits<double>::max();
    for (const auto* edge : volBrush.edges())
    {
      const vm::segment3d seg = edge->segment();
      if (const auto rayDist = camera.pickLineSegmentHandle(pickRay, seg, handleRadius))
      {
        if (*rayDist < bestEdgeDist)
        {
          bestEdgeDist = *rayDist;
          bestEdgeHit = mdl::Hit{
            VolumeEdgeHitType, *rayDist, vm::point_at_distance(pickRay, *rayDist), seg};
        }
      }
    }
    if (bestEdgeHit)
    {
      return bestEdgeHit;
    }
  }

  // 3. Volume faces (single brush or compound volume)
  std::optional<mdl::Hit> bestFaceHit;
  double bestFaceDist = std::numeric_limits<double>::max();
  for (size_t bIdx = 0u; bIdx < m_volumeBrushes.size(); ++bIdx)
  {
    const auto& brush = m_volumeBrushes[bIdx];
    for (size_t fIdx = 0u; fIdx < brush.faceCount(); ++fIdx)
    {
      const auto& face = brush.face(fIdx);
      if (const auto rayDist = face.intersectWithRay(pickRay))
      {
        if (*rayDist < bestFaceDist)
        {
          bestFaceDist = *rayDist;
          const vm::vec3d normal = vm::normalize(face.boundary().normal);
          bool isCap = false;
          bool isMaxCap = false;
          if (m_volumeBaseDecomp)
          {
            const double dotN = vm::dot(normal, m_volumeBaseDecomp->frame.normal);
            isCap = std::abs(dotN) > 0.99;
            isMaxCap = dotN > 0.0;
          }
          bestFaceHit = mdl::Hit{
            VolumeFaceHitType,
            *rayDist,
            vm::point_at_distance(pickRay, *rayDist),
            ClipVolumeFaceHit{bIdx, fIdx, normal, face.boundsCenter(), isCap, isMaxCap}};
        }
      }
    }
  }

  return bestFaceHit;
}

bool ClipTool::canPerformSubtract() const
{
  return hasVolume() && !m_dragging;
}

bool ClipTool::performSubtract()
{
  if (!canPerformSubtract())
  {
    return false;
  }

  if (!executeBrushAndPatchSubtraction(m_volumeBrushes, "Subtract Volume"))
  {
    return false;
  }

  clearAllState(true);
  refreshViews();
  return true;
}

bool ClipTool::executeBrushAndPatchSubtraction(
  const std::vector<mdl::Brush>& subBrushes,
  const std::string& txName,
  const bool includePatches)
{
  if (subBrushes.empty())
  {
    return false;
  }

  auto volBounds = subBrushes.front().bounds();
  for (size_t i = 1u; i < subBrushes.size(); ++i)
  {
    volBounds = vm::merge(volBounds, subBrushes[i].bounds());
  }

  auto& map = m_document.map();
  const auto& selection = map.selection();
  const auto& editorContext = map.editorContext();
  const auto mapFormat = map.worldNode().mapFormat();
  const auto& wb = map.worldBounds();
  const auto defaultMaterial = map.currentMaterialName();
  const double step = gridStep();

  std::vector<mdl::BrushNode*> targetBrushes;
  std::vector<mdl::PatchNode*> targetPatches;

  const bool hadSelection = selection.hasBrushes() || selection.hasPatches();
  if (hadSelection)
  {
    for (auto* b : selection.brushes)
    {
      if (
        b && !b->locked() && editorContext.visible(*b)
        && mdl::findOutermostClosedGroup(b) == nullptr
        && b->logicalBounds().intersects(volBounds))
      {
        targetBrushes.push_back(b);
      }
    }
    if (includePatches)
    {
      for (auto* p : selection.patches)
      {
        if (
          p && !p->locked() && editorContext.visible(*p)
          && mdl::findOutermostClosedGroup(p) == nullptr
          && p->logicalBounds().intersects(volBounds))
        {
          targetPatches.push_back(p);
        }
      }
    }
  }
  else
  {
    std::unordered_set<mdl::Node*> seen;
    for (auto* node : map.worldNode().nodeTree().find_intersectors(volBounds))
    {
      if (!node || !seen.insert(node).second)
      {
        continue;
      }
      if (auto* b = dynamic_cast<mdl::BrushNode*>(node))
      {
        if (
          !b->locked() && editorContext.visible(*b)
          && mdl::findOutermostClosedGroup(b) == nullptr
          && b->logicalBounds().intersects(volBounds))
        {
          targetBrushes.push_back(b);
        }
      }
      else if (includePatches)
      {
        if (auto* p = dynamic_cast<mdl::PatchNode*>(node))
        {
          if (
            !p->locked() && editorContext.visible(*p)
            && mdl::findOutermostClosedGroup(p) == nullptr
            && p->logicalBounds().intersects(volBounds))
          {
            targetPatches.push_back(p);
          }
        }
      }
    }
  }

  if (targetBrushes.empty() && targetPatches.empty())
  {
    return false;
  }

  std::vector<std::pair<mdl::Node*, std::vector<std::unique_ptr<mdl::BrushNode>>>>
    pendingFragmentsByParent;
  std::vector<mdl::Node*> nodesToRemove;
  std::vector<std::pair<mdl::Node*, mdl::NodeContents>> patchUpdates;
  std::vector<mdl::Node*> nodesToSelect;

  for (auto* origBrush : targetBrushes)
  {
    bool anyIntersects = false;
    for (const auto& sb : subBrushes)
    {
      if (origBrush->brush().intersects(sb))
      {
        anyIntersects = true;
        break;
      }
    }
    if (!anyIntersects)
    {
      continue;
    }

    const auto beforeFits = mdl::captureBrushHotspotFits(map, origBrush->brush());

    const mdl::BrushFace* primaryRefFace = nullptr;
    for (const auto& sb : subBrushes)
    {
      for (const auto& volFace : sb.faces())
      {
        if (const auto idx = origBrush->brush().findFace(volFace.boundary()))
        {
          primaryRefFace = &origBrush->brush().face(*idx);
          break;
        }
      }
      if (primaryRefFace != nullptr)
      {
        break;
      }
    }

    std::vector<mdl::Brush> activeFrags;
    activeFrags.push_back(origBrush->brush());
    bool anyCut = false;
    bool partialFailure = false;

    for (const auto& sb : subBrushes)
    {
      std::vector<mdl::Brush> nextFrags;
      for (auto& frag : activeFrags)
      {
        if (!frag.intersects(sb))
        {
          nextFrags.push_back(std::move(frag));
          continue;
        }
        anyCut = true;
        auto results = frag.subtract(mapFormat, wb, defaultMaterial, sb);
        for (auto& res : results)
        {
          if (res.is_success())
          {
            nextFrags.push_back(std::move(res.value()));
          }
          else
          {
            partialFailure = true;
            break;
          }
        }
        if (partialFailure)
        {
          break;
        }
      }
      if (partialFailure)
      {
        break;
      }
      activeFrags = std::move(nextFrags);
    }

    if (partialFailure)
    {
      map.logger().warn()
        << txName << ": skipped brush whose CSG subtraction produced invalid geometry.";
      continue;
    }
    if (!anyCut)
    {
      continue;
    }

    std::vector<std::unique_ptr<mdl::BrushNode>> fragments;
    fragments.reserve(activeFrags.size());
    for (auto& fragBrush : activeFrags)
    {
      mdl::preserveBrushAttributesAndScale(fragBrush, origBrush->brush(), primaryRefFace);
      mdl::refitBrushHotspotFits(map, fragBrush, beforeFits, true, true, false);
      fragments.push_back(std::make_unique<mdl::BrushNode>(std::move(fragBrush)));
    }

    auto* parent = origBrush->parent() ? origBrush->parent() : &mdl::parentForNodes(map);
    pendingFragmentsByParent.emplace_back(parent, std::move(fragments));
    nodesToRemove.push_back(origBrush);
  }

  for (auto* origPatch : targetPatches)
  {
    auto currentPatch = origPatch->patch();
    bool anyModified = false;
    for (const auto& sb : subBrushes)
    {
      auto res = mdl::insetPatchWithVolume(currentPatch, sb, m_snapToGrid, step, wb);
      if (res.is_success())
      {
        currentPatch = std::move(res.value());
        anyModified = true;
      }
    }
    if (anyModified)
    {
      patchUpdates.emplace_back(origPatch, mdl::NodeContents{std::move(currentPatch)});
      nodesToSelect.push_back(origPatch);
    }
  }

  if (nodesToRemove.empty() && patchUpdates.empty())
  {
    return false;
  }

  const auto ignoreNotifications = kdl::set_temp{m_ignoreNotifications};
  auto transaction = mdl::Transaction{map, txName};
  bool ok = true;

  if (!patchUpdates.empty())
  {
    ok = mdl::updateNodeContents(map, txName, std::move(patchUpdates)) && ok;
  }

  if (ok && !nodesToRemove.empty())
  {
    kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>> nodesToAdd;
    size_t expectedAdded = 0u;
    for (auto& [parent, fragVec] : pendingFragmentsByParent)
    {
      auto& dest = nodesToAdd[parent];
      for (auto& fragPtr : fragVec)
      {
        dest.push_back(fragPtr.release());
        ++expectedAdded;
      }
    }

    // mdl::addNodes transfers unconditional ownership to AddRemoveNodesCommand,
    // which destroys all passed nodes on failure/rollback.
    const auto added = mdl::addNodes(map, nodesToAdd);
    if (added.size() != expectedAdded)
    {
      ok = false;
    }
    else
    {
      if (hadSelection)
      {
        mdl::deselectNodes(map, nodesToRemove);
      }
      mdl::removeNodes(map, nodesToRemove);
      if (hadSelection)
      {
        for (auto* n : added)
        {
          nodesToSelect.push_back(n);
        }
      }
    }
  }

  if (ok && hadSelection && !nodesToSelect.empty())
  {
    mdl::selectNodes(map, nodesToSelect);
  }

  if (ok)
  {
    ok = transaction.commit();
  }
  else
  {
    transaction.cancel();
  }

  return ok;
}

double ClipTool::trimWidth() const
{
  return m_trimWidth;
}

void ClipTool::setTrimWidth(const double width)
{
  const double clamped = std::clamp(width, 1.0, 1024.0);
  if (!vm::is_equal(m_trimWidth, clamped, 1e-6))
  {
    m_trimWidth = clamped;
    parametersDidChangeNotifier();
    if (m_trimFaceHandle)
    {
      volumeDidChangeNotifier();
    }
    refreshViews();
  }
}

bool ClipTool::trimFullDepth() const
{
  return m_trimFullDepth;
}

void ClipTool::setTrimFullDepth(const bool fullDepth)
{
  if (m_trimFullDepth != fullDepth)
  {
    m_trimFullDepth = fullDepth;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

double ClipTool::trimDepth() const
{
  return m_trimDepth;
}

void ClipTool::setTrimDepth(const double depth)
{
  const double clamped = std::clamp(depth, 1.0, 1024.0);
  if (!vm::is_equal(m_trimDepth, clamped, 1e-6))
  {
    m_trimDepth = clamped;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool ClipTool::hasTrimFace() const
{
  return isTrimFaceValid();
}

const std::optional<mdl::BrushFaceHandle>& ClipTool::trimFaceHandle() const
{
  return m_trimFaceHandle;
}

void ClipTool::setTrimFace(std::optional<mdl::BrushFaceHandle> faceHandle)
{
  cancelPendingSelectionSwap();
  if (m_trimFaceHandle == faceHandle)
  {
    return;
  }
  if (faceHandle)
  {
    m_strategy.reset();
    clearRenderers();
    clearBrushes();
    clearPolygonState();
    m_volumeBrushes.clear();
    m_volumeBaseDecomp = std::nullopt;
    rebuildVolumePreviewNodes();
  }
  m_trimFaceHandle = std::move(faceHandle);
  parametersDidChangeNotifier();
  volumeDidChangeNotifier();
  refreshViews();
}

bool ClipTool::setTrimDepthFromFace(
  const mdl::BrushFaceHandle& faceHandle, const vm::vec3d& hitPoint)
{
  if (!isTrimFaceValid() || !isFaceHandleValid(faceHandle))
  {
    return false;
  }

  const auto& trimFace = m_trimFaceHandle->face();
  const auto* trimNode = m_trimFaceHandle->node();
  const auto trimPlane = trimFace.boundary();
  const vm::vec3d trimNormal = vm::normalize(trimPlane.normal);

  double maxBrushDepth = 0.0;
  for (const auto* v : trimNode->brush().vertices())
  {
    maxBrushDepth = std::max(maxBrushDepth, -trimPlane.point_distance(v->position()));
  }

  auto applyDepth = [&](const double d) {
    if (maxBrushDepth > 0.5 && d >= maxBrushDepth - 0.5)
    {
      m_trimFullDepth = true;
    }
    else
    {
      m_trimFullDepth = false;
      m_trimDepth = std::clamp(d, 1.0, 1024.0);
    }
    parametersDidChangeNotifier();
    volumeDidChangeNotifier();
    refreshViews();
    return true;
  };

  // Case 1: clicked face is on the same brush as the armed trim face
  if (faceHandle.node() == trimNode)
  {
    const vm::vec3d clickedNormal = vm::normalize(faceHandle.face().boundary().normal);
    if (vm::dot(clickedNormal, trimNormal) < -0.85)
    {
      m_trimFullDepth = true;
      parametersDidChangeNotifier();
      volumeDidChangeNotifier();
      refreshViews();
      return true;
    }

    const double d = -trimPlane.point_distance(hitPoint);
    if (d > 0.5)
    {
      m_trimFullDepth = false;
      m_trimDepth = std::clamp(d, 1.0, 1024.0);
      parametersDidChangeNotifier();
      volumeDidChangeNotifier();
      refreshViews();
      return true;
    }
    return false;
  }

  // Case 2: clicked face is on another brush B
  const vm::vec3d clickedNormal = vm::normalize(faceHandle.face().boundary().normal);
  if (std::abs(vm::dot(clickedNormal, trimNormal)) >= 0.85)
  {
    const double d = -trimPlane.point_distance(faceHandle.face().center());
    if (d > 0.5)
    {
      return applyDepth(d);
    }
    // If d <= 0.5 (e.g. clicking the protruding top face of an intersecting brush B
    // above A's top trim face), fall through to compute volumetric overlap depth.
  }

  // Perpendicular/side/angled face of an intersecting brush B whose embedded face may be
  // hidden inside A
  if (
    const auto overlap = mdl::computeBrushOverlap(
      trimNode->brush(), faceHandle.node()->brush(), worldBounds()))
  {
    double maxOverlapDepth = 0.0;
    for (const auto* v : overlap->vertices())
    {
      maxOverlapDepth = std::max(maxOverlapDepth, -trimPlane.point_distance(v->position()));
    }
    if (maxOverlapDepth > 0.5)
    {
      return applyDepth(maxOverlapDepth);
    }
  }

  // Fallback when no volumetric overlap: project hitPoint onto inward normal
  const double d = -trimPlane.point_distance(hitPoint);
  if (d > 0.5)
  {
    m_trimFullDepth = false;
    m_trimDepth = std::clamp(d, 1.0, 1024.0);
    parametersDidChangeNotifier();
    volumeDidChangeNotifier();
    refreshViews();
    return true;
  }

  return false;
}

const std::optional<mdl::BrushFaceHandle>& ClipTool::hoveredTrimFaceHandle() const
{
  return m_hoveredTrimFace;
}

void ClipTool::updateHoveredTrimFace(std::optional<mdl::BrushFaceHandle> faceHandle)
{
  if (m_hoveredTrimFace == faceHandle)
  {
    return;
  }
  m_hoveredTrimFace = std::move(faceHandle);
  refreshViews();
}

std::optional<mdl::BrushFaceHandle> ClipTool::pickAutoTrimFace(
  const mdl::PickResult& pickResult) const
{
  using namespace mdl::HitFilters;
  const auto& map = m_document.map();
  const auto& editorContext = map.editorContext();

  if (map.selection().hasBrushes())
  {
    const mdl::HitFilter isSelectableSelectedBrushFace = [&](const mdl::Hit& hit) {
      if (const auto faceHandle = mdl::hitToFaceHandle(hit))
      {
        const auto* brushNode = faceHandle->node();
        return brushNode != nullptr && brushNode->selected() && !brushNode->locked()
               && editorContext.visible(*brushNode) && editorContext.selectable(*brushNode)
               && editorContext.selectable(*brushNode, faceHandle->face())
               && mdl::findOutermostClosedGroup(brushNode) == nullptr;
      }
      return false;
    };
    const auto& hit =
      pickResult.first(type(mdl::BrushNode::BrushHitType) && isSelectableSelectedBrushFace);
    return mdl::hitToFaceHandle(hit);
  }

  const mdl::HitFilter isSelectableNode = [&](const mdl::Hit& hit) {
    if (const auto faceHandle = mdl::hitToFaceHandle(hit))
    {
      if (!editorContext.selectable(*faceHandle->node(), faceHandle->face()))
      {
        return false;
      }
    }
    if (const auto* node = mdl::hitToNode(hit))
    {
      return editorContext.selectable(*mdl::findOutermostClosedGroupOrNode(node));
    }
    return false;
  };
  const auto& frontHit = pickResult.first(type(mdl::nodeHitType()) && isSelectableNode);
  if (const auto faceHandle = mdl::hitToFaceHandle(frontHit))
  {
    const auto* brushNode = faceHandle->node();
    if (
      brushNode != nullptr && !brushNode->locked() && editorContext.visible(*brushNode)
      && mdl::findOutermostClosedGroup(brushNode) == nullptr)
    {
      return faceHandle;
    }
  }
  return std::nullopt;
}

bool ClipTool::canPerformAutoTrim() const
{
  if (m_dragging || !isTrimFaceValid() || m_trimWidth <= 0.0)
  {
    return false;
  }
  const auto geom = computeAutoTrimGeometry(m_trimFaceHandle->face(), m_trimWidth);
  return geom.valid();
}

bool ClipTool::performAutoTrim()
{
  if (!canPerformAutoTrim())
  {
    return false;
  }

  auto& map = m_document.map();
  auto* origBrushNode = m_trimFaceHandle->node();
  const mdl::Brush origBrush = origBrushNode->brush();
  const mdl::BrushFace& face = origBrush.face(m_trimFaceHandle->faceIndex());
  const auto mapFormat = map.worldNode().mapFormat();
  const auto& bounds = map.worldBounds();

  const auto geom = computeAutoTrimGeometry(face, m_trimWidth);
  if (!geom.valid())
  {
    return false;
  }

  const vm::vec3d N = geom.normal;
  const size_t m = geom.inner3D.size();

  auto makeClipFace = [&](const vm::vec3d& origin, const vm::vec3d& outwardNormal)
    -> Result<mdl::BrushFace> {
    const vm::vec3d n = vm::normalize(outwardNormal);
    const vm::vec3d ref =
      std::abs(n.z()) < 0.9 ? vm::vec3d{0, 0, 1} : vm::vec3d{1, 0, 0};
    const vm::vec3d t1 = vm::normalize(vm::cross(ref, n));
    const vm::vec3d t2 = vm::normalize(vm::cross(n, t1));
    const vm::vec3d p0 = origin;
    const vm::vec3d p1 = origin + t2 * 64.0;
    const vm::vec3d p2 = origin + t1 * 64.0;
    return mdl::BrushFace::create(
      p0,
      p1,
      p2,
      face.materialName(),
      face.uvAttributes(),
      face.surfaceAttributes(),
      mapFormat);
  };

  auto clipBrushByPlane = [&](
                            mdl::Brush& target,
                            const vm::vec3d& origin,
                            const vm::vec3d& outwardNormal) -> bool {
    auto clipFaceRes = makeClipFace(origin, outwardNormal);
    if (!clipFaceRes.is_success())
    {
      return false;
    }
    return target.clip(bounds, std::move(clipFaceRes.value())).is_success();
  };

  mdl::Brush frontSlab = origBrush;
  std::optional<mdl::Brush> rearBrush;

  if (!m_trimFullDepth && m_trimDepth > 0.5)
  {
    double maxDepth = 0.0;
    const vm::vec3d faceAnchor = face.boundary().anchor();
    for (const auto* v : origBrush.vertices())
    {
      maxDepth = std::max(maxDepth, vm::dot(faceAnchor - v->position(), N));
    }
    if (m_trimDepth < maxDepth - 0.5)
    {
      const vm::vec3d backOrigin = faceAnchor - N * m_trimDepth;
      mdl::Brush rearCandidate = origBrush;
      if (!clipBrushByPlane(rearCandidate, backOrigin, N))
      {
        return false;
      }
      if (!clipBrushByPlane(frontSlab, backOrigin, -N))
      {
        return false;
      }
      mdl::preserveBrushAttributesAndScale(rearCandidate, origBrush, &face);
      rearBrush = std::move(rearCandidate);
    }
  }

  mdl::Brush centerBrush = frontSlab;
  for (size_t s = 0u; s < m; ++s)
  {
    if (!clipBrushByPlane(centerBrush, geom.inner3D[s], -geom.innerEdgeInwardNormals[s]))
    {
      return false;
    }
  }
  mdl::preserveBrushAttributesAndScale(centerBrush, origBrush, &face);

  std::vector<mdl::Brush> trimBrushes;
  trimBrushes.reserve(m);
  for (size_t s = 0u; s < m; ++s)
  {
    const size_t prevS = (s + m - 1u) % m;
    const size_t nextS = (s + 1u) % m;
    const vm::vec3d& uStart = geom.inner3D[s];
    const vm::vec3d& uEnd = geom.inner3D[nextS];
    const vm::vec3d& inPrev = geom.innerEdgeInwardNormals[prevS];
    const vm::vec3d& inCur = geom.innerEdgeInwardNormals[s];
    const vm::vec3d& inNext = geom.innerEdgeInwardNormals[nextS];

    const vm::vec3d sumStart = (-inPrev) + (-inCur);
    const vm::vec3d dirStart =
      vm::length(sumStart) > 1e-6 ? vm::normalize(sumStart) : (-inCur);
    const vm::vec3d sumEnd = (-inCur) + (-inNext);
    const vm::vec3d dirEnd =
      vm::length(sumEnd) > 1e-6 ? vm::normalize(sumEnd) : (-inCur);

    const vm::vec3d stripMid =
      0.5 * (uStart + uEnd) - inCur * std::max(0.5, m_trimWidth * 0.5);

    vm::vec3d nStart = vm::cross(dirStart, N);
    if (vm::length(nStart) <= 1e-9)
    {
      return false;
    }
    nStart = vm::normalize(nStart);
    if (vm::dot(stripMid - uStart, nStart) > 0.0)
    {
      nStart = -nStart;
    }

    vm::vec3d nEnd = vm::cross(dirEnd, N);
    if (vm::length(nEnd) <= 1e-9)
    {
      return false;
    }
    nEnd = vm::normalize(nEnd);
    if (vm::dot(stripMid - uEnd, nEnd) > 0.0)
    {
      nEnd = -nEnd;
    }

    vm::vec3d nInner = inCur;
    if (vm::dot(stripMid - uStart, nInner) > 0.0)
    {
      nInner = -nInner;
    }

    mdl::Brush trimPiece = frontSlab;
    if (
      !clipBrushByPlane(trimPiece, uStart, nInner)
      || !clipBrushByPlane(trimPiece, uStart, nStart)
      || !clipBrushByPlane(trimPiece, uEnd, nEnd))
    {
      return false;
    }
    mdl::preserveBrushAttributesAndScale(trimPiece, origBrush, &face);
    trimBrushes.push_back(std::move(trimPiece));
  }

  auto* parent =
    origBrushNode->parent() ? origBrushNode->parent() : &mdl::parentForNodes(map);

  std::vector<std::unique_ptr<mdl::BrushNode>> ownedNodes;
  std::vector<mdl::Node*> newNodes;
  std::vector<mdl::Node*> trimNodes;
  const size_t totalCount = trimBrushes.size() + 1u + (rearBrush ? 1u : 0u);
  ownedNodes.reserve(totalCount);
  newNodes.reserve(totalCount);
  trimNodes.reserve(trimBrushes.size());

  for (auto& tb : trimBrushes)
  {
    auto node = std::make_unique<mdl::BrushNode>(std::move(tb));
    trimNodes.push_back(node.get());
    ownedNodes.push_back(std::move(node));
  }
  ownedNodes.push_back(std::make_unique<mdl::BrushNode>(std::move(centerBrush)));
  if (rearBrush)
  {
    ownedNodes.push_back(std::make_unique<mdl::BrushNode>(std::move(*rearBrush)));
  }

  const auto ignoreNotifications = kdl::set_temp{m_ignoreNotifications};
  const auto savedTrimFaceHandle = m_trimFaceHandle;
  auto transaction = mdl::Transaction{map, "Auto-Trim Face"};
  m_trimFaceHandle = std::nullopt;
  mdl::deselectAll(map);

  for (auto& ptr : ownedNodes)
  {
    newNodes.push_back(ptr.release());
  }
  // mdl::addNodes transfers unconditional ownership to AddRemoveNodesCommand.
  const auto addedNodes = mdl::addNodes(map, {{parent, newNodes}});
  if (addedNodes.size() != newNodes.size())
  {
    transaction.cancel();
    m_trimFaceHandle = savedTrimFaceHandle;
    return false;
  }

  mdl::removeNodes(map, {origBrushNode});
  mdl::selectNodes(map, trimNodes);
  if (!transaction.commit())
  {
    m_trimFaceHandle = savedTrimFaceHandle;
    return false;
  }

  parametersDidChangeNotifier();
  volumeDidChangeNotifier();
  refreshViews();
  return true;
}

bool ClipTool::canUndo() const
{
  return !m_undoStack.empty();
}

bool ClipTool::canRedo() const
{
  return !m_redoStack.empty();
}

const std::string* ClipTool::undoName() const
{
  return m_undoStack.empty() ? nullptr : &m_undoStack.back().name;
}

const std::string* ClipTool::redoName() const
{
  return m_redoStack.empty() ? nullptr : &m_redoStack.back().name;
}

bool ClipTool::undo()
{
  if (m_undoStack.empty())
  {
    return false;
  }

  auto entry = std::move(m_undoStack.back());
  m_undoStack.pop_back();
  m_redoStack.push_back(HistoryEntry{entry.name, captureSnapshot()});

  restoreSnapshot(std::move(entry.state));
  volumeDidChangeNotifier();
  undoStateDidChangeNotifier();
  refreshViews();
  return true;
}

bool ClipTool::redo()
{
  if (m_redoStack.empty())
  {
    return false;
  }

  auto entry = std::move(m_redoStack.back());
  m_redoStack.pop_back();
  m_undoStack.push_back(HistoryEntry{entry.name, captureSnapshot()});

  restoreSnapshot(std::move(entry.state));
  volumeDidChangeNotifier();
  undoStateDidChangeNotifier();
  refreshViews();
  return true;
}

void ClipTool::clearHistory()
{
  const bool hadHistory = !m_undoStack.empty() || !m_redoStack.empty();
  m_undoStack.clear();
  m_redoStack.clear();
  if (hadHistory)
  {
    undoStateDidChangeNotifier();
  }
}

void ClipTool::clearRedoHistory()
{
  if (!m_redoStack.empty())
  {
    m_redoStack.clear();
    undoStateDidChangeNotifier();
  }
}

ClipTool::StateSnapshot ClipTool::captureSnapshot() const
{
  StateSnapshot snap;
  if (m_strategy && !m_strategy->isFaceStrategy())
  {
    snap.clipPoints = m_strategy->explicitPoints();
    snap.clipHelpVectors = m_strategy->explicitHelpVectors();
  }
  snap.polygonPoints = m_polygonPoints;
  snap.polygonHelpVectors = m_polygonHelpVectors;
  snap.polygonPlane = m_polygonPlane;
  snap.polygonClosed = m_polygonClosed;
  snap.volumeBrushes = m_volumeBrushes;
  snap.volumeBaseDecomp = m_volumeBaseDecomp;
  snap.volumeDepthMin = m_volumeDepthMin;
  snap.volumeDepthMax = m_volumeDepthMax;
  return snap;
}

void ClipTool::restoreSnapshot(StateSnapshot snapshot)
{
  m_strategy.reset();
  clearRenderers();
  clearBrushes();
  clearPolygonState();
  m_volumeBrushes.clear();
  m_volumeBaseDecomp = std::nullopt;
  m_volumeDepthMin = 0.0;
  m_volumeDepthMax = 0.0;
  m_volumePreviewNodes.clear();
  m_volumeBrushRenderer->clear();

  if (!snapshot.volumeBrushes.empty())
  {
    m_volumeBrushes = std::move(snapshot.volumeBrushes);
    m_volumeBaseDecomp = std::move(snapshot.volumeBaseDecomp);
    m_volumeDepthMin = snapshot.volumeDepthMin;
    m_volumeDepthMax = snapshot.volumeDepthMax;
    rebuildVolumePreviewNodes();
    return;
  }

  if (!snapshot.polygonPoints.empty())
  {
    m_polygonPoints = std::move(snapshot.polygonPoints);
    m_polygonHelpVectors = std::move(snapshot.polygonHelpVectors);
    m_polygonPlane = snapshot.polygonPlane;
    m_polygonClosed = snapshot.polygonClosed;
    recomputePolygonDecomposition();
    return;
  }

  if (!snapshot.clipPoints.empty())
  {
    auto strat = std::make_unique<PointClipStrategy>();
    for (size_t i = 0u; i < snapshot.clipPoints.size(); ++i)
    {
      strat->addPoint(
        snapshot.clipPoints[i],
        i < snapshot.clipHelpVectors.size() ? snapshot.clipHelpVectors[i]
                                            : std::vector<vm::vec3d>{});
    }
    m_strategy = std::move(strat);
    update();
  }
}

void ClipTool::pushHistory(std::string actionName, StateSnapshot preSnapshot)
{
  m_undoStack.push_back(HistoryEntry{std::move(actionName), std::move(preSnapshot)});
  m_redoStack.clear();
  m_lastHistoryModCount = m_document.map().modificationCount();
  undoStateDidChangeNotifier();
}

void ClipTool::recomputePolygonDecomposition()
{
  m_polygonDecomp = std::nullopt;
  m_polygonError.clear();

  if (m_polygonPoints.size() < 3u)
  {
    return;
  }

  const vm::vec3d prefNormal =
    m_polygonPlane ? m_polygonPlane->normal : vm::vec3d{0, 0, 0};
  auto res = mdl::decomposeCoplanarPolygon(m_polygonPoints, prefNormal);
  if (res.is_success())
  {
    m_polygonDecomp = std::move(res.value());
    if (!m_polygonPlane)
    {
      m_polygonPlane =
        vm::plane3d{m_polygonDecomp->frame.origin, m_polygonDecomp->frame.normal};
    }
  }
  else
  {
    m_polygonError = std::get<Error>(res.error()).msg;
  }
}

void ClipTool::clearPolygonState()
{
  m_polygonPoints.clear();
  m_polygonHelpVectors.clear();
  m_polygonPlane = std::nullopt;
  m_polygonClosed = false;
  m_justEnteredPolygonFromThreePts = false;
  m_polygonDecomp = std::nullopt;
  m_polygonError.clear();
  m_polygonDragState = std::nullopt;
  m_extrudePreviewNodes.clear();
  m_extrudePreviewBounds = std::nullopt;
}

void ClipTool::rebuildVolumePreviewNodes()
{
  m_volumeBrushRenderer->clear();
  m_volumePreviewNodes.clear();
  if (m_volumeBrushes.empty())
  {
    return;
  }

  m_volumePreviewNodes.reserve(m_volumeBrushes.size());
  for (const auto& brush : m_volumeBrushes)
  {
    auto node = std::make_unique<mdl::BrushNode>(brush);
    m_volumeBrushRenderer->addBrush(*node);
    m_volumePreviewNodes.push_back(std::move(node));
  }
}

void ClipTool::clearAllState(const bool notify)
{
  const bool hadTrim = m_trimFaceHandle.has_value();

  cancelPendingSelectionSwap();
  m_strategy.reset();
  clearRenderers();
  clearBrushes();
  clearPolygonState();

  m_volumeBrushRenderer->clear();
  m_volumePreviewNodes.clear();
  m_volumeBrushes.clear();
  m_volumeBaseDecomp = std::nullopt;
  m_volumeDepthMin = 0.0;
  m_volumeDepthMax = 0.0;

  m_trimFaceHandle = std::nullopt;
  m_hoveredTrimFace = std::nullopt;
  m_pointDragPreSnapshot = std::nullopt;
  m_pointDragStartPoints.clear();
  m_dragging = false;

  if (notify)
  {
    clearHistory();
    volumeDidChangeNotifier();
    if (hadTrim)
    {
      parametersDidChangeNotifier();
    }
  }
  else
  {
    m_undoStack.clear();
    m_redoStack.clear();
  }
}

bool ClipTool::validateStrategyFaceHandle()
{
  if (!m_strategy || !m_strategy->isFaceStrategy())
  {
    return true;
  }
  if (isFaceHandleValid(m_strategy->faceHandle()))
  {
    return true;
  }
  m_strategy.reset();
  clearRenderers();
  clearBrushes();
  parametersDidChangeNotifier();
  volumeDidChangeNotifier();
  return false;
}

bool ClipTool::isFaceHandleValid(
  const std::optional<mdl::BrushFaceHandle>& faceHandle) const
{
  if (!faceHandle)
  {
    return false;
  }
  const auto* node = faceHandle->node();
  if (!node)
  {
    return false;
  }
  const auto& map = m_document.map();
  if (!node->isDescendantOf(map.worldNode()))
  {
    return false;
  }
  if (faceHandle->faceIndex() >= node->brush().faceCount())
  {
    return false;
  }
  const auto& editorContext = map.editorContext();
  return editorContext.selectable(*node)
         && editorContext.selectable(*node, faceHandle->face())
         && mdl::findOutermostClosedGroup(node) == nullptr;
}

bool ClipTool::isTrimFaceValid() const
{
  return isFaceHandleValid(m_trimFaceHandle);
}

bool ClipTool::isHoveredTrimFaceValid() const
{
  return isFaceHandleValid(m_hoveredTrimFace);
}

void ClipTool::resetStrategy()
{
  m_strategy.reset();
  update();
}

void ClipTool::update()
{
  clearRenderers();
  clearBrushes();

  updateBrushes();
  updateRenderers();

  refreshViews();
}

void ClipTool::clearBrushes()
{
  kdl::map_clear_and_delete(m_frontBrushes);
  kdl::map_clear_and_delete(m_backBrushes);
}

void ClipTool::updateBrushes()
{
  if (!validateStrategyFaceHandle())
  {
    return;
  }
  if (!canClip())
  {
    return;
  }

  auto& map = m_document.map();
  const auto& brushNodes = map.selection().brushes;
  const auto& patchNodes = map.selection().patches;
  const auto& wb = map.worldBounds();

  const auto clip =
    [&](auto* node, const auto& p1, const auto& p2, const auto& p3, auto& brushMap) {
      auto brush = node->brush();
      const auto beforeFits = mdl::captureBrushHotspotFits(map, brush);
      mdl::BrushFace::create(
        p1,
        p2,
        p3,
        map.currentMaterialName(),
        mdl::UvAttributes{},
        mdl::SurfaceAttributes{},
        map.worldNode().mapFormat())
        | kdl::and_then([&](mdl::BrushFace&& clipFace) {
            setFaceAttributes(brush.faces(), clipFace);
            return brush.clip(wb, std::move(clipFace));
          })
        | kdl::transform([&]() {
            mdl::refitBrushHotspotFits(map, brush, beforeFits, true, true, false);
            brushMap[node->parent()].push_back(new mdl::BrushNode(std::move(brush)));
          })
        | kdl::transform_error(
          [&](auto e) { map.logger().error() << "Could not clip brush: " << e.msg; });
    };

  const auto points = m_strategy->getPoints();
  contract_assert(points.size() == 3);

  for (auto* brushNode : brushNodes)
  {
    clip(brushNode, points[0], points[1], points[2], m_frontBrushes);
    clip(brushNode, points[0], points[2], points[1], m_backBrushes);
  }

  if (!patchNodes.empty())
  {
    if (
      const auto frontPlane = vm::from_points(
        vm::correct(points[0]), vm::correct(points[1]), vm::correct(points[2])))
    {
      const auto backPlane = frontPlane->flip();
      for (auto* patchNode : patchNodes)
      {
        const auto& srcPatch = patchNode->patch();
        auto* const srcMaterial = const_cast<gl::Material*>(srcPatch.material());
        for (auto& clipped : mdl::clipPatchByPlane(srcPatch, *frontPlane))
        {
          clipped.setMaterial(srcMaterial);
          m_frontBrushes[patchNode->parent()].push_back(
            new mdl::PatchNode{std::move(clipped)});
        }
        for (auto& clipped : mdl::clipPatchByPlane(srcPatch, backPlane))
        {
          clipped.setMaterial(srcMaterial);
          m_backBrushes[patchNode->parent()].push_back(
            new mdl::PatchNode{std::move(clipped)});
        }
      }
    }
  }
}

void ClipTool::setFaceAttributes(
  const std::vector<mdl::BrushFace>& faces, mdl::BrushFace& toSet) const
{
  contract_pre(!faces.empty());

  auto faceIt = std::begin(faces);
  auto faceEnd = std::end(faces);
  auto bestMatch = faceIt++;

  while (faceIt != faceEnd)
  {
    const auto& face = *faceIt;

    const auto bestDiff = bestMatch->boundary().normal - toSet.boundary().normal;
    const auto curDiff = face.boundary().normal - toSet.boundary().normal;
    if (vm::squared_length(curDiff) < vm::squared_length(bestDiff))
    {
      bestMatch = faceIt;
    }

    ++faceIt;
  }

  toSet.copyAttributes(*bestMatch);
}

void ClipTool::clearRenderers()
{
  m_remainingBrushRenderer->clear();
  m_clippedBrushRenderer->clear();
  m_remainingPatchRenderer->clear();
  m_clippedPatchRenderer->clear();
}

void ClipTool::updateRenderers()
{
  if (!canClip())
  {
    return;
  }

  if (keepFrontBrushes())
  {
    addBrushesToRenderer(
      m_frontBrushes, *m_remainingBrushRenderer, *m_remainingPatchRenderer);
  }
  else
  {
    addBrushesToRenderer(
      m_frontBrushes, *m_clippedBrushRenderer, *m_clippedPatchRenderer);
  }

  if (keepBackBrushes())
  {
    addBrushesToRenderer(
      m_backBrushes, *m_remainingBrushRenderer, *m_remainingPatchRenderer);
  }
  else
  {
    addBrushesToRenderer(
      m_backBrushes, *m_clippedBrushRenderer, *m_clippedPatchRenderer);
  }
}

void ClipTool::addBrushesToRenderer(
  const kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>>& map,
  render::BrushRenderer& brushRenderer,
  render::PatchRenderer& patchRenderer)
{
  for (const auto& [parent, nodes] : map)
  {
    for (auto* node : nodes)
    {
      node->accept(kdl::overload(
        [](const mdl::WorldNode&) {},
        [](const mdl::LayerNode&) {},
        [](const mdl::GroupNode&) {},
        [](const mdl::EntityNode&) {},
        [&](mdl::BrushNode& brushNode) { brushRenderer.addBrush(brushNode); },
        [&](mdl::PatchNode& patchNode) { patchRenderer.addPatch(patchNode); }));
    }
  }
}

bool ClipTool::keepFrontBrushes() const
{
  return m_clipSide != ClipSide::Back;
}

bool ClipTool::keepBackBrushes() const
{
  return m_clipSide != ClipSide::Front;
}

bool ClipTool::doActivate()
{
  connectObservers();
  clearAllState(false);
  refreshViews();
  return true;
}

bool ClipTool::doDeactivate()
{
  m_notifierConnection.disconnect();
  clearAllState(false);
  refreshViews();
  return true;
}

void ClipTool::connectObservers()
{
  m_notifierConnection +=
    m_document.documentWasLoadedNotifier.connect(this, &ClipTool::documentWasLoaded);
  m_notifierConnection +=
    m_document.documentDidChangeNotifier.connect([&]() { refresh(); });
  m_notifierConnection +=
    m_document.selectionDidChangeNotifier.connect(this, &ClipTool::selectionDidChange);
  m_notifierConnection +=
    m_document.nodesWillBeRemovedNotifier.connect(this, &ClipTool::nodesWillBeRemoved);
  m_notifierConnection +=
    m_document.nodesWereRemovedNotifier.connect(this, &ClipTool::nodesWereRemoved);
  m_notifierConnection +=
    m_document.nodesDidChangeNotifier.connect(this, &ClipTool::nodesDidChange);
  m_notifierConnection +=
    m_document.nodeVisibilityDidChangeNotifier.connect(this, &ClipTool::nodeStateDidChange);
  m_notifierConnection +=
    m_document.nodeLockingDidChangeNotifier.connect(this, &ClipTool::nodeStateDidChange);
  m_notifierConnection += m_document.editorContextDidChangeNotifier.connect([this]() {
    bool needsRefresh = !validateStrategyFaceHandle();
    bool changedTrim = false;
    if (m_hoveredTrimFace && !isHoveredTrimFaceValid())
    {
      m_hoveredTrimFace = std::nullopt;
      needsRefresh = true;
    }
    if (m_trimFaceHandle && !isTrimFaceValid())
    {
      m_trimFaceHandle = std::nullopt;
      changedTrim = true;
      needsRefresh = true;
    }
    if (changedTrim)
    {
      parametersDidChangeNotifier();
      volumeDidChangeNotifier();
    }
    if (needsRefresh)
    {
      refreshViews();
    }
  });
  m_notifierConnection +=
    m_document.groupWasOpenedNotifier.connect(this, &ClipTool::handleGroupStateChanged);
  m_notifierConnection +=
    m_document.groupWasClosedNotifier.connect(this, &ClipTool::handleGroupStateChanged);
}

void ClipTool::refresh()
{
  cancelPendingSelectionSwap();

  if (!m_ignoreNotifications && !m_dragging)
  {
    if (
      (canUndo() || canRedo())
      && m_document.map().modificationCount() != m_lastHistoryModCount)
    {
      clearHistory();
    }
    if (!hasVolume() && !hasPolygon())
    {
      update();
    }
  }
}

void ClipTool::documentWasLoaded()
{
  clearAllState(true);
  refreshViews();
}

void ClipTool::selectionDidChange(const mdl::SelectionChange& selectionChange)
{
  cancelPendingSelectionSwap();

  if (m_hoveredTrimFace)
  {
    m_hoveredTrimFace = std::nullopt;
    refreshViews();
  }

  if (m_ignoreNotifications)
  {
    return;
  }

  if (hasVolume())
  {
    return;
  }

  if (hasPolygon() && !m_dragging)
  {
    const auto& sel = m_document.map().selection();
    std::unordered_set<const mdl::Node*> newlySelected{
      selectionChange.selectedNodes.begin(), selectionChange.selectedNodes.end()};
    const bool hasSurvivingGeometry =
      std::ranges::any_of(
        sel.brushes,
        [&](const auto* b) { return b != nullptr && !newlySelected.contains(b); })
      || std::ranges::any_of(
        sel.patches,
        [&](const auto* p) { return p != nullptr && !newlySelected.contains(p); });

    if (!hasSurvivingGeometry)
    {
      clearPolygonState();
      m_volumeBrushRenderer->clear();
      clearHistory();
      volumeDidChangeNotifier();
      refreshViews();
    }
    return;
  }

  update();
}

void ClipTool::nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes)
{
  cancelPendingSelectionSwap();

  bool changedStrategy = false;
  bool changedTrim = false;
  bool changedHover = false;

  if (m_strategy && m_strategy->isFaceStrategy())
  {
    if (const auto handle = m_strategy->faceHandle())
    {
      const auto* stratTarget = handle->node();
      for (const auto* node : nodes)
      {
        if (
          node != nullptr
          && (node == stratTarget || (stratTarget != nullptr && node->isAncestorOf(*stratTarget))))
        {
          m_strategy.reset();
          clearRenderers();
          clearBrushes();
          changedStrategy = true;
          break;
        }
      }
    }
  }

  if (m_hoveredTrimFace)
  {
    const auto* hoverTarget = m_hoveredTrimFace->node();
    for (const auto* node : nodes)
    {
      if (
        node != nullptr
        && (node == hoverTarget || (hoverTarget != nullptr && node->isAncestorOf(*hoverTarget))))
      {
        m_hoveredTrimFace = std::nullopt;
        changedHover = true;
        break;
      }
    }
  }

  if (m_trimFaceHandle)
  {
    const auto* target = m_trimFaceHandle->node();
    for (const auto* node : nodes)
    {
      if (
        node != nullptr
        && (node == target || (target != nullptr && node->isAncestorOf(*target))))
      {
        m_trimFaceHandle = std::nullopt;
        changedTrim = true;
        break;
      }
    }
  }

  if (changedStrategy || changedTrim)
  {
    parametersDidChangeNotifier();
    volumeDidChangeNotifier();
  }
  if (changedStrategy || changedTrim || changedHover)
  {
    refreshViews();
  }
}

void ClipTool::nodesWereRemoved(const std::vector<mdl::Node*>& nodes)
{
  nodesWillBeRemoved(nodes);
  if (!validateStrategyFaceHandle())
  {
    refreshViews();
  }
}

void ClipTool::nodesDidChange(const std::vector<mdl::Node*>& nodes)
{
  cancelPendingSelectionSwap();

  bool changedStrategy = false;
  bool changedTrim = false;
  bool changedHover = false;

  if (m_strategy && m_strategy->isFaceStrategy())
  {
    if (const auto handle = m_strategy->faceHandle())
    {
      const auto* stratTarget = handle->node();
      for (const auto* node : nodes)
      {
        if (node == stratTarget)
        {
          m_strategy.reset();
          clearRenderers();
          clearBrushes();
          changedStrategy = true;
          break;
        }
      }
    }
    if (!changedStrategy && !validateStrategyFaceHandle())
    {
      changedStrategy = true;
    }
  }

  if (m_hoveredTrimFace)
  {
    const auto* hoverTarget = m_hoveredTrimFace->node();
    for (const auto* node : nodes)
    {
      if (node == hoverTarget)
      {
        m_hoveredTrimFace = std::nullopt;
        changedHover = true;
        break;
      }
    }
  }

  if (m_trimFaceHandle)
  {
    const auto* target = m_trimFaceHandle->node();
    for (const auto* node : nodes)
    {
      if (node == target)
      {
        m_trimFaceHandle = std::nullopt;
        changedTrim = true;
        break;
      }
    }
  }

  if (changedStrategy || changedTrim)
  {
    parametersDidChangeNotifier();
    volumeDidChangeNotifier();
  }
  if (changedStrategy || changedTrim || changedHover)
  {
    refreshViews();
  }
}

void ClipTool::nodeStateDidChange(const std::vector<mdl::Node*>& nodes)
{
  bool changedStrategy = !validateStrategyFaceHandle();
  bool changedTrim = false;
  bool changedHover = false;

  if (m_hoveredTrimFace)
  {
    const auto* hoverTarget = m_hoveredTrimFace->node();
    for (const auto* node : nodes)
    {
      if (
        node != nullptr
        && (node == hoverTarget || (hoverTarget != nullptr && node->isAncestorOf(*hoverTarget))))
      {
        if (!isHoveredTrimFaceValid())
        {
          m_hoveredTrimFace = std::nullopt;
        }
        changedHover = true;
        break;
      }
    }
  }

  if (m_trimFaceHandle)
  {
    const auto* target = m_trimFaceHandle->node();
    for (const auto* node : nodes)
    {
      if (
        node != nullptr
        && (node == target || (target != nullptr && node->isAncestorOf(*target))))
      {
        if (!isTrimFaceValid())
        {
          m_trimFaceHandle = std::nullopt;
        }
        changedTrim = true;
        break;
      }
    }
  }

  if (changedTrim)
  {
    parametersDidChangeNotifier();
    volumeDidChangeNotifier();
  }
  if (changedStrategy || changedTrim || changedHover)
  {
    refreshViews();
  }
}

void ClipTool::handleGroupStateChanged()
{
  cancelPendingSelectionSwap();

  bool needsRefresh = !validateStrategyFaceHandle();
  bool changedTrim = false;

  if (m_hoveredTrimFace && !isHoveredTrimFaceValid())
  {
    m_hoveredTrimFace = std::nullopt;
    needsRefresh = true;
  }
  if (m_trimFaceHandle && !isTrimFaceValid())
  {
    m_trimFaceHandle = std::nullopt;
    changedTrim = true;
    needsRefresh = true;
  }
  if (changedTrim)
  {
    parametersDidChangeNotifier();
    volumeDidChangeNotifier();
  }

  refresh();
  if (needsRefresh)
  {
    refreshViews();
  }
}

} // namespace tb::ui
