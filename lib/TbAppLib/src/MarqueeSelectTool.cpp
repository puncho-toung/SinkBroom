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

#include "ui/MarqueeSelectTool.h"

#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/EntityNode.h"
#include "mdl/GroupNode.h"
#include "mdl/Map.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/NodeTree.h"
#include "mdl/PatchGeometryOps.h"
#include "mdl/PatchNode.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "ui/MapDocument.h"

#include "kd/overload.h"

#include "vm/intersection.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace tb::ui
{
namespace
{

constexpr double ClipWEpsilon = 1e-9;

constexpr std::array<std::pair<int, int>, 12> BoxEdges = {{
  {0, 1},
  {2, 3},
  {4, 5},
  {6, 7},
  {0, 2},
  {1, 3},
  {4, 6},
  {5, 7},
  {0, 4},
  {1, 5},
  {2, 6},
  {3, 7},
}};

} // namespace

ScreenMarqueeFrustum::ScreenMarqueeFrustum(
  const gl::Camera& camera, const vm::vec2f& fromWindow, const vm::vec2f& toWindow)
{
  const auto& vp = camera.viewport();
  if (vp.width <= 0 || vp.height <= 0)
  {
    m_valid = false;
    return;
  }

  const auto ndcX = [&](const float x) {
    return 2.0 * (static_cast<double>(x) - static_cast<double>(vp.x))
             / static_cast<double>(vp.width)
           - 1.0;
  };
  const auto ndcY = [&](const float y) {
    return 2.0 * (static_cast<double>(vp.height + vp.y) - static_cast<double>(y))
             / static_cast<double>(vp.height)
           - 1.0;
  };

  const auto x0 = ndcX(fromWindow.x());
  const auto x1 = ndcX(toWindow.x());
  const auto y0 = ndcY(fromWindow.y());
  const auto y1 = ndcY(toWindow.y());

  m_ndcMinX = std::min(x0, x1);
  m_ndcMaxX = std::max(x0, x1);
  m_ndcMinY = std::min(y0, y1);
  m_ndcMaxY = std::max(y0, y1);

  m_viewProj = vm::mat4x4d{camera.projectionMatrix()} * vm::mat4x4d{camera.viewMatrix()};

  // vm::mat4x4d is column-major (m[col][row]): extract rows for inward clip-space planes
  const auto row = [&](const size_t r) {
    return vm::vec4d{
      m_viewProj[0][r], m_viewProj[1][r], m_viewProj[2][r], m_viewProj[3][r]};
  };
  const auto r0 = row(0u);
  const auto r1 = row(1u);
  const auto r2 = row(2u);
  const auto r3 = row(3u);

  m_planes[0] = r0 - m_ndcMinX * r3; // Left
  m_planes[1] = m_ndcMaxX * r3 - r0; // Right
  m_planes[2] = r1 - m_ndcMinY * r3; // Bottom
  m_planes[3] = m_ndcMaxY * r3 - r1; // Top
  m_planes[4] = r2 + r3;             // Near
  m_planes[5] = r3 - r2;             // Far
  m_valid = true;
}

bool ScreenMarqueeFrustum::valid() const
{
  return m_valid;
}

double ScreenMarqueeFrustum::ndcMinX() const
{
  return m_ndcMinX;
}

double ScreenMarqueeFrustum::ndcMaxX() const
{
  return m_ndcMaxX;
}

double ScreenMarqueeFrustum::ndcMinY() const
{
  return m_ndcMinY;
}

double ScreenMarqueeFrustum::ndcMaxY() const
{
  return m_ndcMaxY;
}

bool ScreenMarqueeFrustum::containsProjectedPoint(const vm::vec3d& worldPoint) const
{
  if (!m_valid)
  {
    return false;
  }
  const auto clip = m_viewProj * vm::vec4d{worldPoint, 1.0};
  if (clip.w() <= ClipWEpsilon)
  {
    return false;
  }
  if (clip.z() + clip.w() < 0.0 || clip.z() > clip.w())
  {
    return false;
  }
  const double invW = 1.0 / clip.w();
  const double x = clip.x() * invW;
  const double y = clip.y() * invW;
  return x >= m_ndcMinX && x <= m_ndcMaxX && y >= m_ndcMinY && y <= m_ndcMaxY;
}

mdl::TreeOverlap ScreenMarqueeFrustum::classifyBounds(const vm::bbox3d& bounds) const
{
  if (!m_valid)
  {
    return mdl::TreeOverlap::Outside;
  }

  bool allInside = true;
  for (const auto& plane : m_planes)
  {
    const auto px = plane.x() >= 0.0 ? bounds.max.x() : bounds.min.x();
    const auto py = plane.y() >= 0.0 ? bounds.max.y() : bounds.min.y();
    const auto pz = plane.z() >= 0.0 ? bounds.max.z() : bounds.min.z();
    if (plane.x() * px + plane.y() * py + plane.z() * pz + plane.w() < 0.0)
    {
      return mdl::TreeOverlap::Outside;
    }

    if (allInside)
    {
      const auto nx = plane.x() >= 0.0 ? bounds.min.x() : bounds.max.x();
      const auto ny = plane.y() >= 0.0 ? bounds.min.y() : bounds.max.y();
      const auto nz = plane.z() >= 0.0 ? bounds.min.z() : bounds.max.z();
      if (plane.x() * nx + plane.y() * ny + plane.z() * nz + plane.w() < 0.0)
      {
        allInside = false;
      }
    }
  }

  return allInside ? mdl::TreeOverlap::Inside : mdl::TreeOverlap::Intersecting;
}

bool ScreenMarqueeFrustum::matchesBounds(
  const vm::bbox3d& bounds, const MarqueeMode mode) const
{
  const auto overlap = classifyBounds(bounds);
  if (overlap == mdl::TreeOverlap::Outside)
  {
    return false;
  }
  if (overlap == mdl::TreeOverlap::Inside)
  {
    return true;
  }

  std::array<vm::vec4d, 8> clipCorners{};
  std::array<bool, 8> inFront{};
  int frontCount = 0;

  for (int i = 0; i < 8; ++i)
  {
    const auto worldCorner = vm::vec4d{
      (i & 1) ? bounds.max.x() : bounds.min.x(),
      (i & 2) ? bounds.max.y() : bounds.min.y(),
      (i & 4) ? bounds.max.z() : bounds.min.z(),
      1.0};
    const auto clip = m_viewProj * worldCorner;
    clipCorners[static_cast<size_t>(i)] = clip;

    const bool front = (clip.z() + clip.w() >= 0.0) && (clip.w() > ClipWEpsilon);
    inFront[static_cast<size_t>(i)] = front;
    if (front)
    {
      ++frontCount;
    }
  }

  if (frontCount == 0)
  {
    return false;
  }

  if (frontCount == 8)
  {
    auto sMinX = clipCorners[0].x() / clipCorners[0].w();
    auto sMaxX = sMinX;
    auto sMinY = clipCorners[0].y() / clipCorners[0].w();
    auto sMaxY = sMinY;
    auto sMinZ = clipCorners[0].z() / clipCorners[0].w();
    auto sMaxZ = sMinZ;

    for (size_t i = 1u; i < 8u; ++i)
    {
      const auto invW = 1.0 / clipCorners[i].w();
      const auto x = clipCorners[i].x() * invW;
      const auto y = clipCorners[i].y() * invW;
      const auto z = clipCorners[i].z() * invW;
      sMinX = std::min(sMinX, x);
      sMaxX = std::max(sMaxX, x);
      sMinY = std::min(sMinY, y);
      sMaxY = std::max(sMaxY, y);
      sMinZ = std::min(sMinZ, z);
      sMaxZ = std::max(sMaxZ, z);
    }

    if (mode == MarqueeMode::Enclose)
    {
      return sMinX >= m_ndcMinX && sMaxX <= m_ndcMaxX && sMinY >= m_ndcMinY
             && sMaxY <= m_ndcMaxY && sMinZ >= -1.0 && sMaxZ <= 1.0;
    }
    return sMaxX >= m_ndcMinX && sMinX <= m_ndcMaxX && sMaxY >= m_ndcMinY
           && sMinY <= m_ndcMaxY && sMinZ <= 1.0;
  }

  if (mode == MarqueeMode::Enclose)
  {
    return false;
  }

  bool hasProjected = false;
  double sMinX = 0.0;
  double sMaxX = 0.0;
  double sMinY = 0.0;
  double sMaxY = 0.0;
  const auto includePoint = [&](const vm::vec4d& p) {
    if (p.w() <= ClipWEpsilon)
    {
      return;
    }
    const auto invW = 1.0 / p.w();
    const auto x = p.x() * invW;
    const auto y = p.y() * invW;
    if (!hasProjected)
    {
      sMinX = sMaxX = x;
      sMinY = sMaxY = y;
      hasProjected = true;
    }
    else
    {
      sMinX = std::min(sMinX, x);
      sMaxX = std::max(sMaxX, x);
      sMinY = std::min(sMinY, y);
      sMaxY = std::max(sMaxY, y);
    }
  };

  for (size_t i = 0u; i < 8u; ++i)
  {
    if (inFront[i])
    {
      includePoint(clipCorners[i]);
    }
  }

  for (const auto [u, v] : BoxEdges)
  {
    const auto su = static_cast<size_t>(u);
    const auto sv = static_cast<size_t>(v);
    if (inFront[su] != inFront[sv])
    {
      const auto du = clipCorners[su].z() + clipCorners[su].w();
      const auto dv = clipCorners[sv].z() + clipCorners[sv].w();
      const auto denom = du - dv;
      if (std::abs(denom) > 1e-12)
      {
        const auto t = std::clamp(du / denom, 0.0, 1.0);
        includePoint(clipCorners[su] + t * (clipCorners[sv] - clipCorners[su]));
      }
    }
  }

  return hasProjected && sMaxX >= m_ndcMinX && sMinX <= m_ndcMaxX
         && sMaxY >= m_ndcMinY && sMinY <= m_ndcMaxY;
}

mdl::Node* evaluateMarqueeLeafCandidate(
  mdl::Node* leaf,
  const bool fullyInside,
  const ScreenMarqueeFrustum& frustum,
  const MarqueeMode mode,
  const MarqueeOp op,
  const mdl::EditorContext& editorContext,
  std::unordered_set<const mdl::GroupNode*>& visitedGroups,
  std::unordered_set<mdl::Node*>& matchedSet)
{
  auto* target = mdl::findOutermostClosedGroupOrNode(leaf);
  if (!target)
  {
    return nullptr;
  }
  if (op == MarqueeOp::Subtract && !target->selected())
  {
    return nullptr;
  }
  if (!editorContext.selectable(*target))
  {
    return nullptr;
  }

  if (target != leaf)
  {
    const auto* groupNode = static_cast<const mdl::GroupNode*>(target);
    if (!visitedGroups.insert(groupNode).second)
    {
      return nullptr;
    }
    if (!frustum.matchesBounds(groupNode->physicalBounds(), mode))
    {
      return nullptr;
    }
  }
  else if (!fullyInside && !frustum.matchesBounds(target->physicalBounds(), mode))
  {
    return nullptr;
  }

  if (!matchedSet.insert(target).second)
  {
    return nullptr;
  }
  return target;
}

bool isNodeVisibleInMarquee(
  const mdl::Node& target,
  const gl::Camera& camera,
  const ScreenMarqueeFrustum& frustum,
  const mdl::WorldNode& worldNode,
  const mdl::EditorContext& editorContext)
{
  if (!camera.perspectiveProjection() || !frustum.valid())
  {
    return true;
  }

  const vm::vec3d camPos{camera.position()};
  const auto& tree = worldNode.nodeTree();

  const auto isRayUnoccluded = [&](
                                 const vm::ray3d& ray,
                                 const double targetDist,
                                 const mdl::Node& rootTarget) {
    if (targetDist <= 0.5)
    {
      return true;
    }
    for (const auto* node : tree.find_intersectors(ray))
    {
      if (!node || node == &rootTarget || node->isDescendantOf(rootTarget))
      {
        continue;
      }
      if (!editorContext.visible(*node))
      {
        continue;
      }
      if (const auto* occluder = dynamic_cast<const mdl::BrushNode*>(node))
      {
        const auto boxHit = vm::intersect_ray_bbox(ray, occluder->logicalBounds());
        if (!boxHit || *boxHit >= targetDist - 0.5)
        {
          continue;
        }
        for (const auto& face : occluder->brush().faces())
        {
          if (const auto hitDist = face.intersectWithRay(ray);
              hitDist && *hitDist > 0.01 && *hitDist < targetDist - 0.5)
          {
            return false;
          }
        }
      }
      else if (const auto* patchOccluder = dynamic_cast<const mdl::PatchNode*>(node))
      {
        const auto boxHit = vm::intersect_ray_bbox(ray, patchOccluder->logicalBounds());
        if (!boxHit || *boxHit >= targetDist - 0.5)
        {
          continue;
        }
        if (const auto patchHit = mdl::pickPatchSurfaceClosest(*patchOccluder, ray);
            patchHit && patchHit->distance > 0.01 && patchHit->distance < targetDist - 0.5)
        {
          return false;
        }
      }
    }
    return true;
  };

  const auto isPointUnoccluded = [&](
                                   const vm::vec3d& worldPt,
                                   const mdl::Node& rootTarget) {
    const vm::vec3d diff = worldPt - camPos;
    const double targetDist = vm::length(diff);
    if (targetDist <= 1e-4)
    {
      return true;
    }
    const vm::ray3d ray{camPos, diff / targetDist};
    return isRayUnoccluded(ray, targetDist, rootTarget);
  };

  const auto testScreenGridOnBrush = [&](
                                       const mdl::BrushNode& brushNode,
                                       const mdl::Node& rootTarget) {
    const auto& vp = camera.viewport();
    if (vp.width <= 0 || vp.height <= 0)
    {
      return false;
    }
    constexpr std::array<double, 3> ratios{0.5, 0.2, 0.8};
    for (const double rx : ratios)
    {
      const double ndcX =
        frustum.ndcMinX() + (frustum.ndcMaxX() - frustum.ndcMinX()) * rx;
      const float wx = static_cast<float>(
        static_cast<double>(vp.x) + (ndcX + 1.0) * 0.5 * static_cast<double>(vp.width));
      for (const double ry : ratios)
      {
        const double ndcY =
          frustum.ndcMinY() + (frustum.ndcMaxY() - frustum.ndcMinY()) * ry;
        const float wy = static_cast<float>(
          static_cast<double>(vp.height + vp.y)
          - (ndcY + 1.0) * 0.5 * static_cast<double>(vp.height));
        const vm::ray3d ray{camera.pickRay(wx, wy)};
        if (!vm::intersect_ray_bbox(ray, brushNode.logicalBounds()))
        {
          continue;
        }
        std::optional<double> minDist;
        for (const auto& face : brushNode.brush().faces())
        {
          if (const auto d = face.intersectWithRay(ray))
          {
            if (!minDist || *d < *minDist)
            {
              minDist = *d;
            }
          }
        }
        if (minDist && isRayUnoccluded(ray, *minDist, rootTarget))
        {
          return true;
        }
      }
    }
    return false;
  };

  const auto testBrushVisible = [&](
                                  const mdl::BrushNode& brushNode,
                                  const mdl::Node& rootTarget) {
    for (const auto& face : brushNode.brush().faces())
    {
      const vm::vec3d center = face.center();
      if (vm::dot(face.normal(), center - camPos) >= 0.0)
      {
        continue;
      }
      if (
        frustum.containsProjectedPoint(center) && isPointUnoccluded(center, rootTarget))
      {
        return true;
      }
      for (const auto* v : face.vertices())
      {
        const vm::vec3d inset = v->position() + (center - v->position()) * 0.05;
        if (
          frustum.containsProjectedPoint(inset) && isPointUnoccluded(inset, rootTarget))
        {
          return true;
        }
      }
    }
    return testScreenGridOnBrush(brushNode, rootTarget);
  };

  const auto testBoundsVisible = [&](
                                   const vm::bbox3d& bounds,
                                   const mdl::Node& rootTarget) {
    const vm::vec3d center = bounds.center();
    const vm::vec3d half = bounds.size() * 0.5;
    std::array<vm::vec3d, 15> pts{};
    size_t idx = 0u;
    pts[idx++] = center;
    pts[idx++] = center + vm::vec3d{half.x(), 0.0, 0.0};
    pts[idx++] = center - vm::vec3d{half.x(), 0.0, 0.0};
    pts[idx++] = center + vm::vec3d{0.0, half.y(), 0.0};
    pts[idx++] = center - vm::vec3d{0.0, half.y(), 0.0};
    pts[idx++] = center + vm::vec3d{0.0, 0.0, half.z()};
    pts[idx++] = center - vm::vec3d{0.0, 0.0, half.z()};
    for (int c = 0; c < 8; ++c)
    {
      const vm::vec3d corner{
        (c & 1) ? bounds.max.x() : bounds.min.x(),
        (c & 2) ? bounds.max.y() : bounds.min.y(),
        (c & 4) ? bounds.max.z() : bounds.min.z()};
      pts[idx++] = corner + (center - corner) * 0.05;
    }

    for (const auto& pt : pts)
    {
      if (frustum.containsProjectedPoint(pt) && isPointUnoccluded(pt, rootTarget))
      {
        return true;
      }
    }

    const auto& vp = camera.viewport();
    if (vp.width <= 0 || vp.height <= 0)
    {
      return false;
    }
    constexpr std::array<std::pair<double, double>, 5> screenPts{{
      {0.5, 0.5},
      {0.15, 0.15},
      {0.85, 0.15},
      {0.15, 0.85},
      {0.85, 0.85},
    }};
    for (const auto& [rx, ry] : screenPts)
    {
      const double ndcX =
        frustum.ndcMinX() + (frustum.ndcMaxX() - frustum.ndcMinX()) * rx;
      const double ndcY =
        frustum.ndcMinY() + (frustum.ndcMaxY() - frustum.ndcMinY()) * ry;
      const float wx = static_cast<float>(
        static_cast<double>(vp.x) + (ndcX + 1.0) * 0.5 * static_cast<double>(vp.width));
      const float wy = static_cast<float>(
        static_cast<double>(vp.height + vp.y)
        - (ndcY + 1.0) * 0.5 * static_cast<double>(vp.height));
      const vm::ray3d ray{camera.pickRay(wx, wy)};
      if (const auto boxDist = vm::intersect_ray_bbox(ray, bounds))
      {
        if (isRayUnoccluded(ray, *boxDist, rootTarget))
        {
          return true;
        }
      }
    }
    return false;
  };

  if (const auto* brushNode = dynamic_cast<const mdl::BrushNode*>(&target))
  {
    return testBrushVisible(*brushNode, target);
  }
  if (const auto* groupNode = dynamic_cast<const mdl::GroupNode*>(&target))
  {
    bool visible = false;
    groupNode->visitChildren(kdl::overload(
      [](const mdl::WorldNode&) {},
      [](const mdl::LayerNode&) {},
      [&](auto&& self, const mdl::GroupNode& g) {
        if (!visible)
        {
          g.visitChildren(self);
        }
      },
      [&](auto&& self, const mdl::EntityNode& e) {
        if (visible)
        {
          return;
        }
        if (e.hasChildren())
        {
          e.visitChildren(self);
        }
        else if (testBoundsVisible(e.physicalBounds(), target))
        {
          visible = true;
        }
      },
      [&](const mdl::BrushNode& b) {
        if (!visible && testBrushVisible(b, target))
        {
          visible = true;
        }
      },
      [&](const mdl::PatchNode& p) {
        if (!visible && testBoundsVisible(p.physicalBounds(), target))
        {
          visible = true;
        }
      }));
    return visible;
  }

  return testBoundsVisible(target.physicalBounds(), target);
}

MarqueeSelectTool::MarqueeSelectTool(MapDocument& document)
  : Tool{true}
  , m_document{document}
{
}

bool MarqueeSelectTool::enclose() const
{
  return pref(Preferences::MarqueeSelectEnclose);
}

void MarqueeSelectTool::setEnclose(const bool enclose)
{
  if (this->enclose() != enclose)
  {
    setPref(Preferences::MarqueeSelectEnclose, enclose);
    encloseModeDidChangeNotifier(enclose);
  }
}

void MarqueeSelectTool::toggleEnclose()
{
  setEnclose(!enclose());
}

MarqueeMode MarqueeSelectTool::mode() const
{
  return enclose() ? MarqueeMode::Enclose : MarqueeMode::Touch;
}

bool MarqueeSelectTool::visibleOnly() const
{
  return pref(Preferences::MarqueeSelectVisibleOnly);
}

void MarqueeSelectTool::setVisibleOnly(const bool visibleOnly)
{
  setPref(Preferences::MarqueeSelectVisibleOnly, visibleOnly);
}

std::vector<mdl::Node*> MarqueeSelectTool::evaluateNodes(
  const gl::Camera& camera,
  const vm::vec2f& fromWindow,
  const vm::vec2f& toWindow,
  const MarqueeOp op) const
{
  const auto frustum = ScreenMarqueeFrustum{camera, fromWindow, toWindow};
  auto result = std::vector<mdl::Node*>{};
  if (!frustum.valid())
  {
    return result;
  }

  const auto& map = m_document.map();
  const auto& editorContext = map.editorContext();
  const auto currentMode = mode();
  const bool filterVisible = visibleOnly() && camera.perspectiveProjection();

  auto visitedGroups = std::unordered_set<const mdl::GroupNode*>{};
  auto matchedSet = std::unordered_set<mdl::Node*>{};

  map.worldNode().nodeTree().visit_classified(
    [&](const vm::bbox3d& bounds) { return frustum.classifyBounds(bounds); },
    [&](mdl::Node* leaf, const bool fullyInside) {
      if (
        auto* matched = evaluateMarqueeLeafCandidate(
          leaf,
          fullyInside,
          frustum,
          currentMode,
          op,
          editorContext,
          visitedGroups,
          matchedSet))
      {
        if (
          !filterVisible
          || isNodeVisibleInMarquee(*matched, camera, frustum, map.worldNode(), editorContext))
        {
          result.push_back(matched);
        }
      }
    });

  return result;
}

} // namespace tb::ui
