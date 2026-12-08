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
#include "mdl/EditorContext.h"
#include "mdl/GroupNode.h"
#include "mdl/Map.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "ui/MapDocument.h"

#include <algorithm>
#include <array>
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
        result.push_back(matched);
      }
    });

  return result;
}

} // namespace tb::ui
