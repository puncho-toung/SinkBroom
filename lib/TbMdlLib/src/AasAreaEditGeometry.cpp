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

#include "AasAreaEdit_local.h"

#include "gl/Material.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/GroupNode.h"
#include "mdl/Layer.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/PatchNode.h"
#include "mdl/WorldNode.h"

#include "kd/overload.h"

#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <utility>
#include <variant>

namespace tb::mdl::aas_edit_detail
{

// ---- small geometry, in double ---------------------------------------------------------

vm::vec3d toD(const vm::vec3f& v)
{
  return vm::vec3d{double(v.x()), double(v.y()), double(v.z())};
}

vm::vec3f toF(const vm::vec3d& v)
{
  return vm::vec3f{float(v.x()), float(v.y()), float(v.z())};
}

namespace
{
double cross2(const vm::vec2d& a, const vm::vec2d& b)
{
  return a.x() * b.y() - a.y() * b.x();
}
} // namespace

double signedArea(const Poly2& p)
{
  auto a = 0.0;
  for (size_t i = 0, n = p.size(); i < n; ++i)
  {
    a += cross2(p[i], p[(i + 1) % n]);
  }
  return 0.5 * a;
}

vm::vec2d centroid(const Poly2& p)
{
  auto a = 0.0;
  auto c = vm::vec2d{0, 0};
  for (size_t i = 0, n = p.size(); i < n; ++i)
  {
    const auto w = cross2(p[i], p[(i + 1) % n]);
    a += w;
    c = c + (p[i] + p[(i + 1) % n]) * w;
  }
  if (std::abs(a) < 1e-9)
  {
    auto m = vm::vec2d{0, 0};
    for (const auto& v : p)
    {
      m = m + v;
    }
    return p.empty() ? m : m / double(p.size());
  }
  return c / (3.0 * a);
}

/** Counter-clockwise seen from above, repeated points (within 1e-6 u) dropped. */
Poly2 ccw(Poly2 p)
{
  auto out = Poly2{};
  for (const auto& v : p)
  {
    if (out.empty() || vm::squared_distance(out.back(), v) > 1e-12)
    {
      out.push_back(v);
    }
  }
  while (out.size() > 1 && vm::squared_distance(out.front(), out.back()) <= 1e-12)
  {
    out.pop_back();
  }
  if (signedArea(out) < 0.0)
  {
    std::reverse(out.begin(), out.end());
  }
  return out;
}

/** Inside or within eps of a counter-clockwise convex polygon. */
bool insideCcw(const Poly2& p, const vm::vec2d& q, const double eps)
{
  if (p.size() < 3)
  {
    return false;
  }
  for (size_t i = 0, n = p.size(); i < n; ++i)
  {
    const auto e = p[(i + 1) % n] - p[i];
    const auto len = vm::length(e);
    if (len > 0.0 && cross2(e, q - p[i]) / len < -eps)
    {
      return false;
    }
  }
  return true;
}

/** The part of a convex polygon with n.p <= c (Sutherland-Hodgman). */
Poly2 clip(const Poly2& p, const vm::vec2d& n, const double c)
{
  auto out = Poly2{};
  for (size_t i = 0, k = p.size(); i < k; ++i)
  {
    const auto& a = p[i];
    const auto& b = p[(i + 1) % k];
    const auto da = vm::dot(n, a) - c;
    const auto db = vm::dot(n, b) - c;
    if (da <= 0.0)
    {
      out.push_back(a);
    }
    if ((da < 0.0 && db > 0.0) || (da > 0.0 && db < 0.0))
    {
      out.push_back(a + (b - a) * (da / (da - db)));
    }
  }
  return out;
}

/** The convex hull, counter-clockwise (Andrew's monotone chain). */
Poly2 convexHull(Poly2 points)
{
  std::sort(points.begin(), points.end(), [](const auto& a, const auto& b) {
    return a.x() < b.x() || (a.x() == b.x() && a.y() < b.y());
  });
  points.erase(
    std::unique(
      points.begin(),
      points.end(),
      [](const auto& a, const auto& b) { return vm::squared_distance(a, b) <= 1e-12; }),
    points.end());
  if (points.size() < 3)
  {
    return points;
  }
  auto hull = Poly2(2 * points.size());
  size_t k = 0;
  for (size_t i = 0; i < points.size(); ++i)
  {
    while (k >= 2 && cross2(hull[k - 1] - hull[k - 2], points[i] - hull[k - 2]) <= 1e-9)
    {
      --k;
    }
    hull[k++] = points[i];
  }
  for (size_t i = points.size() - 1, t = k + 1; i > 0; --i)
  {
    while (k >= t && cross2(hull[k - 1] - hull[k - 2], points[i - 1] - hull[k - 2]) <= 1e-9)
    {
      --k;
    }
    hull[k++] = points[i - 1];
  }
  hull.resize(k - 1);
  return hull;
}

/** The smallest extent of a convex polygon (its width over its edge normals). */
double width(const Poly2& p)
{
  if (p.size() < 3)
  {
    return 0.0;
  }
  auto best = Inf;
  for (size_t i = 0, n = p.size(); i < n; ++i)
  {
    const auto e = p[(i + 1) % n] - p[i];
    const auto len = vm::length(e);
    if (len <= 0.0)
    {
      continue;
    }
    const auto normal = vm::vec2d{e.y(), -e.x()} / len;
    auto lo = Inf;
    auto hi = -Inf;
    for (const auto& v : p)
    {
      lo = std::min(lo, vm::dot(normal, v));
      hi = std::max(hi, vm::dot(normal, v));
    }
    best = std::min(best, hi - lo);
  }
  return best;
}

namespace
{
/** How far the compiler moves a brush side of this outward normal: -n.v (Brush.cpp's rule). */
double expansion(const vm::vec3d& n, const vm::bbox3f& box)
{
  auto v = 0.0;
  for (size_t j = 0; j < 3; ++j)
  {
    v += n[j] > 0.0 ? n[j] * double(box.min[j]) : n[j] * double(box.max[j]);
  }
  return -v;
}
} // namespace

/** A convex polygon grown by the box's x-y extent (Minkowski sum). */
Poly2 growByBox(const Poly2& p, const vm::bbox3f& box)
{
  auto points = Poly2{};
  points.reserve(p.size() * 4);
  for (const auto& v : p)
  {
    // the positions whose box touches v: v - box (x-y)
    points.push_back(v - vm::vec2d{double(box.min.x()), double(box.min.y())});
    points.push_back(v - vm::vec2d{double(box.max.x()), double(box.min.y())});
    points.push_back(v - vm::vec2d{double(box.min.x()), double(box.max.y())});
    points.push_back(v - vm::vec2d{double(box.max.x()), double(box.max.y())});
  }
  return convexHull(std::move(points));
}

/** The area two convex counter-clockwise polygons share. */
double overlapArea(const Poly2& a, const Poly2& b)
{
  auto part = a;
  for (size_t i = 0, n = b.size(); i < n && part.size() >= 3; ++i)
  {
    const auto e = b[(i + 1) % n] - b[i];
    const auto len = vm::length(e);
    if (len <= 0.0)
    {
      continue;
    }
    const auto normal = vm::vec2d{e.y(), -e.x()} / len;
    part = clip(part, normal, vm::dot(normal, b[i]));
  }
  return part.size() >= 3 ? std::abs(signedArea(part)) : 0.0;
}

/** Phase 2C H4 fix 1: the part of a convex polygon inside a convex counter-clockwise one. */
Poly2 intersectConvex(const Poly2& a, const Poly2& b)
{
  auto part = a;
  for (size_t i = 0, n = b.size(); i < n && part.size() >= 3; ++i)
  {
    const auto e = b[(i + 1) % n] - b[i];
    const auto len = vm::length(e);
    if (len <= 0.0)
    {
      continue;
    }
    const auto normal = vm::vec2d{e.y(), -e.x()} / len;
    part = clip(part, normal, vm::dot(normal, b[i]));
  }
  return part.size() >= 3 ? part : Poly2{};
}

/**
 * Phase 2C H4 fix 1: the convex pieces of the given convex pieces that lie outside the convex
 * counter-clockwise polygon q (pieces under 0.001 u^2 dropped): areas covered by several
 * polygons counted once.
 */
std::vector<Poly2> subtractConvex(const std::vector<Poly2>& pieces, const Poly2& q)
{
  auto out = std::vector<Poly2>{};
  // H4 review (Opus C): a piece clear of q's bounds stays whole (else every piece is split
  // by q's edge lines and the pieces grow with the floors subtracted)
  auto qlo = vm::vec2d{Inf, Inf};
  auto qhi = vm::vec2d{-Inf, -Inf};
  for (const auto& v : q)
  {
    qlo = vm::min(qlo, v);
    qhi = vm::max(qhi, v);
  }
  for (const auto& piece : pieces)
  {
    auto plo = vm::vec2d{Inf, Inf};
    auto phi = vm::vec2d{-Inf, -Inf};
    for (const auto& v : piece)
    {
      plo = vm::min(plo, v);
      phi = vm::max(phi, v);
    }
    if (phi.x() <= qlo.x() || plo.x() >= qhi.x() || phi.y() <= qlo.y() || plo.y() >= qhi.y())
    {
      out.push_back(piece);
      continue;
    }
    auto rest = piece;
    for (size_t i = 0, n = q.size(); i < n && rest.size() >= 3; ++i)
    {
      const auto e = q[(i + 1) % n] - q[i];
      const auto len = vm::length(e);
      if (len <= 0.0)
      {
        continue;
      }
      const auto normal = vm::vec2d{e.y(), -e.x()} / len;
      const auto c = vm::dot(normal, q[i]);
      auto outside = clip(rest, -normal, -c);
      if (outside.size() >= 3 && std::abs(signedArea(outside)) > 1e-3)
      {
        out.push_back(std::move(outside));
      }
      rest = clip(rest, normal, c);
    }
  }
  return out;
}

/** Newell's plane of a polygon, facing up; nullopt when vertical or degenerate. */
std::optional<Plane> upPlane(const Poly3& p)
{
  auto n = vm::vec3d{0, 0, 0};
  auto c = vm::vec3d{0, 0, 0};
  for (size_t i = 0, k = p.size(); i < k; ++i)
  {
    const auto& a = p[i];
    const auto& b = p[(i + 1) % k];
    n = n
        + vm::vec3d{
          (a.y() - b.y()) * (a.z() + b.z()),
          (a.z() - b.z()) * (a.x() + b.x()),
          (a.x() - b.x()) * (a.y() + b.y())};
    c = c + a;
  }
  const auto len = vm::length(n);
  if (p.size() < 3 || len < 1e-9)
  {
    return std::nullopt;
  }
  n = n / len;
  if (n.z() < 0.0)
  {
    n = -n;
  }
  if (n.z() < 1e-3)
  {
    return std::nullopt;
  }
  c = c / double(p.size());
  return Plane{n, vm::dot(n, c)};
}

// ---- the overlay's floors ------------------------------------------------------------------

Poly3 floorPolygon(const AasOverlay& overlay, const uint32_t f)
{
  const auto& floor = overlay.floors[f];
  auto p = Poly3{};
  p.reserve(floor.count);
  for (uint32_t k = 0; k < floor.count; ++k)
  {
    p.push_back(toD(overlay.vertices[overlay.floorVertexIndices[floor.first + k]]));
  }
  return p;
}

Poly2 toXY(const Poly3& p)
{
  auto out = Poly2{};
  out.reserve(p.size());
  for (const auto& v : p)
  {
    out.emplace_back(v.x(), v.y());
  }
  return out;
}

namespace
{
std::optional<FloorInfo> floorInfo(const AasOverlay& overlay, const uint32_t f)
{
  const auto p3 = floorPolygon(overlay, f);
  const auto plane = upPlane(p3);
  if (!plane)
  {
    return std::nullopt;
  }
  auto info = FloorInfo{};
  info.floor = f;
  info.area = overlay.floors[f].area;
  info.xy = ccw(toXY(p3));
  if (info.xy.size() < 3)
  {
    return std::nullopt;
  }
  info.plane = *plane;
  info.box = vm::bbox2d{info.xy.front(), info.xy.front()};
  for (const auto& v : info.xy)
  {
    info.box = vm::merge(info.box, v);
  }
  info.xyArea = signedArea(info.xy);
  return info;
}
} // namespace

FloorGrid::FloorGrid(const AasOverlay& overlay, const std::optional<vm::bbox2d>& region)
{
  for (const auto& chunk : overlay.chunks)
  {
    if (
      region
      && (chunk.bounds.max.x() < region->min.x() || chunk.bounds.min.x() > region->max.x()
          || chunk.bounds.max.y() < region->min.y()
          || chunk.bounds.min.y() > region->max.y()))
    {
      continue;
    }
    for (const auto f : chunk.floors)
    {
      auto info = floorInfo(overlay, f);
      if (!info)
      {
        continue;
      }
      if (
        region
        && (info->box.max.x() < region->min.x() || info->box.min.x() > region->max.x()
            || info->box.max.y() < region->min.y()
            || info->box.min.y() > region->max.y()))
      {
        continue;
      }
      const auto index = uint32_t(m_floors.size());
      for (auto x = cell(info->box.min.x()); x <= cell(info->box.max.x()); ++x)
      {
        for (auto y = cell(info->box.min.y()); y <= cell(info->box.max.y()); ++y)
        {
          m_cells[key(x, y)].push_back(index);
        }
      }
      m_byFloor.emplace(f, index);
      m_floors.push_back(std::move(*info));
    }
  }
}

const std::vector<FloorInfo>& FloorGrid::floors() const
{
  return m_floors;
}

const FloorInfo* FloorGrid::byFloor(const uint32_t f) const
{
  const auto it = m_byFloor.find(f);
  return it != m_byFloor.end() ? &m_floors[it->second] : nullptr;
}

int64_t FloorGrid::cell(const double v)
{
  return int64_t(std::floor(v / CellSize));
}

int64_t FloorGrid::key(const int64_t x, const int64_t y)
{
  return (x << 32) ^ (y & int64_t(0xffffffff));
}

double areaFloor(const AasOverlay& overlay, const uint32_t area)
{
  if (area == 0 || area >= overlay.areas.size())
  {
    return 0.0;
  }
  const auto& a = overlay.areas[area];
  auto sum = 0.0;
  for (uint32_t f = a.firstFloor; f < a.firstFloor + a.floorCount; ++f)
  {
    sum += std::abs(signedArea(toXY(floorPolygon(overlay, f))));
  }
  return sum;
}

vm::bbox2d boxXY(const vm::bbox3f& b, const double margin)
{
  return vm::bbox2d{
    vm::vec2d{double(b.min.x()) - margin, double(b.min.y()) - margin},
    vm::vec2d{double(b.max.x()) + margin, double(b.max.y()) + margin}};
}

std::string describe(const vm::vec3d& p)
{
  return fmt::format("({:.0f} {:.0f} {:.0f})", p.x(), p.y(), p.z());
}

// ---- the map's AAS solids: the ceilings over the floors and the ground under them -------

namespace
{
/** Whether the compiler reads a brush with this material as AAS solid (Material.cpp's infoParms). */
bool aasSolidMaterial(const BrushFace& face)
{
  const auto* material = face.material();
  if (!material)
  {
    // a name the game does not declare becomes the default material: solid
    return true;
  }
  const auto& parms = material->surfaceParms();
  if (parms.contains("aassolid") || parms.contains("monsterclip") || parms.contains("solid"))
  {
    return true;
  }
  return !(
    parms.contains("nonsolid") || parms.contains("water") || parms.contains("areaportal")
    || parms.contains("qer_nocarve") || parms.contains("discrete"));
}

/** Whether the text lists the type (the compiler's separators, AASBuild.cpp AASSolidListsType). */
bool listsTypeIn(std::string text, const std::string& type)
{
  // the compiler's separators (AASBuild.cpp AASSolidListsType): white space , + " ' /
  for (auto& c : text)
  {
    if (c == ',' || c == '+' || c == '"' || c == '\'' || c == '/' || c == '\t')
    {
      c = ' ';
    }
  }
  size_t i = 0;
  while (i < text.size())
  {
    while (i < text.size() && text[i] == ' ')
    {
      ++i;
    }
    const auto start = i;
    while (i < text.size() && text[i] != ' ')
    {
      ++i;
    }
    if (
      i > start && i - start == type.size()
      && std::equal(text.begin() + long(start), text.begin() + long(i), type.begin(), [](char a, char b) {
           return std::tolower(static_cast<unsigned char>(a))
                  == std::tolower(static_cast<unsigned char>(b));
         }))
    {
      return true;
    }
  }
  return false;
}

bool listsType(const Entity& entity, const std::string& type)
{
  const auto* value = entity.property(AasTypesKey);
  return value && listsTypeIn(*value, type);
}
} // namespace

SolidGrid::SolidGrid(const Map& map, const std::string& type, const vm::bbox2d& region)
{
  const auto add = [&](const vm::bbox3d& bounds, std::vector<vm::plane3d> planes) {
    if (
      bounds.max.x() < region.min.x() || bounds.min.x() > region.max.x()
      || bounds.max.y() < region.min.y() || bounds.min.y() > region.max.y())
    {
      return;
    }
    const auto index = uint32_t(m_solids.size());
    m_highest = std::max(m_highest, bounds.max.z());
    m_solids.push_back(Solid{bounds, std::move(planes)});
    for (auto x = cell(bounds.min.x()); x <= cell(bounds.max.x()); ++x)
    {
      for (auto y = cell(bounds.min.y()); y <= cell(bounds.max.y()); ++y)
      {
        m_cells[key(x, y)].push_back(index);
      }
    }
  };
  const auto addBrush = [&](const BrushNode& node, const bool forced) {
    const auto& brush = node.brush();
    if (
      !forced
      && std::none_of(brush.faces().begin(), brush.faces().end(), [](const auto& face) {
           return aasSolidMaterial(face);
         }))
    {
      return;
    }
    auto planes = std::vector<vm::plane3d>{};
    planes.reserve(brush.faceCount());
    for (const auto& face : brush.faces())
    {
      planes.push_back(face.boundary());
    }
    add(brush.bounds(), std::move(planes));
  };
  map.worldNode().accept(kdl::overload(
    [](auto&& thisLambda, const WorldNode& node) { node.visitChildren(thisLambda); },
    [](auto&& thisLambda, const LayerNode& node) {
      if (!node.layer().omitFromExport())
      {
        node.visitChildren(thisLambda);
      }
    },
    [](auto&& thisLambda, const GroupNode& node) { node.visitChildren(thisLambda); },
    [&](const EntityNode& node) {
      const auto& entity = node.entity();
      if (entity.classname() == AasTypeSolidClassname && listsType(entity, type))
      {
        for (const auto* child : node.children())
        {
          if (const auto* brushNode = dynamic_cast<const BrushNode*>(child))
          {
            addBrush(*brushNode, true);
          }
        }
      }
      // H4 review (Opus A): the map loader moves a plain func_group's primitives into worldspawn
      // (MapFile.cpp:1982), so the compiler reads them as world brushes
      else if (entity.classname() == "func_group")
      {
        for (const auto* child : node.children())
        {
          if (const auto* brushNode = dynamic_cast<const BrushNode*>(child))
          {
            addBrush(*brushNode, false);
          }
        }
      }
    },
    [&](const BrushNode& node) { addBrush(node, false); },
    [](const PatchNode&) {}));
}

template <typename F>
void SolidGrid::visit(const vm::vec2d& p, F&& f) const
{
  const auto it = m_cells.find(key(cell(p.x()), cell(p.y())));
  if (it == m_cells.end())
  {
    return;
  }
  for (const auto index : it->second)
  {
    const auto& solid = m_solids[index];
    if (
      p.x() >= solid.bounds.min.x() && p.x() <= solid.bounds.max.x()
      && p.y() >= solid.bounds.min.y() && p.y() <= solid.bounds.max.y())
    {
      f(solid);
    }
  }
}

/**
 * The lowest bottom of a solid above (x, y, z) on the vertical line through it (z itself
 * when the point is inside one), or +inf.
 */
double SolidGrid::ceiling(const vm::vec2d& p, const double z) const
{
  auto best = Inf;
  visit(p, [&](const Solid& solid) {
    if (solid.bounds.max.z() <= z)
    {
      return;
    }
    const auto [lo, hi] = span(solid, p);
    if (lo < hi && hi > z)
    {
      best = std::min(best, std::max(lo, z));
    }
  });
  return best;
}

/** The highest top of a solid at or below (x, y, z) on the vertical line, or -inf. */
double SolidGrid::ground(const vm::vec2d& p, const double z) const
{
  auto best = -Inf;
  visit(p, [&](const Solid& solid) {
    if (solid.bounds.min.z() >= z)
    {
      return;
    }
    const auto [lo, hi] = span(solid, p);
    if (lo < hi && lo < z)
    {
      best = std::max(best, std::min(hi, z));
    }
  });
  return best;
}

/** Phase 2C H4 fix 1: the highest top of the solids in the region, or -inf. */
double SolidGrid::highest() const
{
  return m_highest;
}

/**
 * Phase 2C H4 fix 1: the ground the type's box stands on with its bottom centre over the
 * point: the highest top at or below z under the box's footprint, or -inf; the AAS floor's
 * height there when there is one. Exact: on a crest, a cliff's corner or a wall's edge the
 * box rests on a point that can lie anywhere under it.
 */
double SolidGrid::standGround(const vm::vec2d& p, const double z, const vm::bbox3f& box) const
{
  const auto min = vm::vec2d{p.x() + double(box.min.x()), p.y() + double(box.min.y())};
  const auto max = vm::vec2d{p.x() + double(box.max.x()), p.y() + double(box.max.y())};
  auto polygon = std::vector<vm::vec2d>{};
  auto clipped = std::vector<vm::vec2d>{};
  auto best = -Inf;
  for (auto x = cell(min.x()); x <= cell(max.x()); ++x)
  {
    for (auto y = cell(min.y()); y <= cell(max.y()); ++y)
    {
      const auto it = m_cells.find(key(x, y));
      if (it == m_cells.end())
      {
        continue;
      }
      for (const auto index : it->second)
      {
        const auto& solid = m_solids[index];
        if (
          solid.bounds.min.z() < z && std::min(solid.bounds.max.z(), z) > best
          && solid.bounds.max.x() >= min.x() && solid.bounds.min.x() <= max.x()
          && solid.bounds.max.y() >= min.y() && solid.bounds.min.y() <= max.y())
        {
          best = std::max(best, highestTop(solid, min, max, z, polygon, clipped));
        }
      }
    }
  }
  return best;
}

/** The z range of the vertical line through p inside the convex solid. */
std::pair<double, double> SolidGrid::span(const Solid& solid, const vm::vec2d& p)
{
  auto lo = -Inf;
  auto hi = Inf;
  for (const auto& plane : solid.planes)
  {
    const auto& n = plane.normal;
    const auto rest = plane.distance - n.x() * p.x() - n.y() * p.y();
    if (std::abs(n.z()) < 1e-9)
    {
      if (rest < -1e-6)
      {
        return {Inf, -Inf};
      }
      continue;
    }
    if (n.z() > 0.0)
    {
      hi = std::min(hi, rest / n.z());
    }
    else
    {
      lo = std::max(lo, rest / n.z());
    }
  }
  return {lo, hi};
}

/**
 * The highest point over the rectangle of the solid cut off at z, or -inf. Each of its
 * upward faces, the cut included, is the rectangle clipped to where the face is. The two
 * lists are the caller's, to be used again.
 */
double SolidGrid::highestTop(
  const Solid& solid,
  const vm::vec2d& min,
  const vm::vec2d& max,
  const double z,
  std::vector<vm::vec2d>& polygon,
  std::vector<vm::vec2d>& clipped)
{
  const auto cut = vm::plane3d{z, vm::vec3d{0, 0, 1}};
  const auto planeAt = [&](const size_t i) -> const vm::plane3d& {
    return i < solid.planes.size() ? solid.planes[i] : cut;
  };
  auto best = -Inf;
  for (size_t i = 0; i <= solid.planes.size(); ++i)
  {
    const auto& top = planeAt(i);
    if (top.normal.z() < 1e-9)
    {
      continue;
    }
    // the face's height at (x, y): h + hx x + hy y
    const auto h = top.distance / top.normal.z();
    const auto hx = -top.normal.x() / top.normal.z();
    const auto hy = -top.normal.y() / top.normal.z();
    polygon.assign({min, {max.x(), min.y()}, max, {min.x(), max.y()}});
    for (size_t j = 0; j <= solid.planes.size() && !polygon.empty(); ++j)
    {
      if (j == i)
      {
        continue;
      }
      // how far the face's point over q lies outside the plane
      const auto& plane = planeAt(j);
      const auto outside = [&](const vm::vec2d& q) {
        const auto& n = plane.normal;
        return n.x() * q.x() + n.y() * q.y() + n.z() * (h + hx * q.x() + hy * q.y())
               - plane.distance - 1e-6;
      };
      clipped.clear();
      for (size_t k = 0; k < polygon.size(); ++k)
      {
        const auto& q0 = polygon[k];
        const auto& q1 = polygon[(k + 1) % polygon.size()];
        const auto d0 = outside(q0), d1 = outside(q1);
        if (d0 <= 0.0)
        {
          clipped.push_back(q0);
        }
        if ((d0 <= 0.0) != (d1 <= 0.0))
        {
          clipped.push_back(q0 + (q1 - q0) * (d0 / (d0 - d1)));
        }
      }
      std::swap(polygon, clipped);
    }
    for (const auto& q : polygon)
    {
      best = std::max(best, h + hx * q.x() + hy * q.y());
    }
  }
  return best;
}

int64_t SolidGrid::cell(const double v)
{
  return int64_t(std::floor(v / CellSize));
}

int64_t SolidGrid::key(const int64_t x, const int64_t y)
{
  return (x << 32) ^ (y & int64_t(0xffffffff));
}

// ---- planning helpers --------------------------------------------------------------------

namespace
{
/** The distances past an edge at which the plans look for floors across it. */
constexpr auto AcrossSteps = std::to_array<double>(
  {0.25, 1.0, 2.0, 3.0, 4.0, 6.0, 8.0, 10.0, 12.0, 14.0, 16.0, 18.0, 20.0, 22.0, 24.0, 28.0,
   32.0, 36.0, 40.0, 44.0, 48.0, 56.0, 64.0, 80.0, 96.0, 128.0});
} // namespace

/**
 * How far an edge of a brush outline (a to b, counter-clockwise: outward is to the right)
 * must move in so that the brush, grown by the box's reach there, touches no floor of
 * another area: a floor not taken whose plane lies in [zlo, zhi] across it within the reach.
 * 0 where only walls, drops or taken floors lie across.
 */
double edgeShrink(
  const FloorGrid& grid,
  const vm::vec2d& a,
  const vm::vec2d& b,
  const double reach,
  const double zlo,
  const double zhi,
  const std::function<bool(uint32_t area)>& taken,
  std::vector<uint32_t>* across)
{
  const auto e = b - a;
  const auto len = vm::length(e);
  if (len <= 0.0)
  {
    return 0.0;
  }
  const auto normal = vm::vec2d{e.y(), -e.x()} / len;
  auto shrink = 0.0;
  // samples along the edge: its ends (pulled in by a unit) and every 16 u between
  const auto steps = std::max(size_t(2), size_t(std::ceil(len / 16.0)) + 1);
  for (size_t i = 0; i < steps; ++i)
  {
    const auto t = std::clamp(double(i) / double(steps - 1), 0.0, 1.0);
    const auto along = std::clamp(t * len, std::min(1.0, len / 2), len - std::min(1.0, len / 2));
    const auto base = a + e / len * along;
    for (const auto step : AcrossSteps)
    {
      if (step > reach + 0.25)
      {
        break;
      }
      auto hit = false;
      grid.at(base + normal * step, zlo, zhi, 0.0, [&](const FloorInfo& info, double) {
        if (!taken(info.area))
        {
          hit = true;
          if (across)
          {
            across->push_back(info.area);
          }
        }
      });
      if (hit)
      {
        shrink = std::max(shrink, std::min(reach, reach - step + 0.25));
        break;
      }
    }
  }
  return shrink;
}

/** The outline with each edge k moved in by shrink[k] (convex: the intersection). */
Poly2 shrinkOutline(const Poly2& outline, const std::vector<double>& shrink)
{
  auto part = outline;
  for (size_t k = 0, n = outline.size(); k < n && part.size() >= 3; ++k)
  {
    if (shrink[k] <= 0.0)
    {
      continue;
    }
    const auto e = outline[(k + 1) % n] - outline[k];
    const auto len = vm::length(e);
    if (len <= 0.0)
    {
      continue;
    }
    const auto normal = vm::vec2d{e.y(), -e.x()} / len;
    part = clip(part, normal, vm::dot(normal, outline[k]) - shrink[k]);
  }
  return ccw(part);
}

/** The box's reach past a vertical brush side of this outward x-y normal. */
double sideReach(const vm::vec2d& normal, const vm::bbox3f& box)
{
  return expansion(vm::vec3d{normal.x(), normal.y(), 0.0}, box);
}

/** How far the expanded top of a face with this upward normal lies above the face. */
double liftOverFace(const vm::vec3d& n, const vm::bbox3f& box)
{
  return expansion(n, box) / n.z();
}

Result<Brush> prism(
  const Map& map,
  const Poly2& outline,
  const std::function<double(const vm::vec2d&)>& bottom,
  const std::function<double(const vm::vec2d&)>& top,
  const std::string& material)
{
  auto points = std::vector<vm::vec3d>{};
  points.reserve(outline.size() * 2);
  for (const auto& v : outline)
  {
    points.emplace_back(v.x(), v.y(), bottom(v));
    points.emplace_back(v.x(), v.y(), top(v));
  }
  const auto& faceConfig = map.gameInfo().gameConfig.faceAttribsConfig;
  const auto builder = BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    faceConfig.defaultUvAttributes,
    faceConfig.defaultSurfaceAttributes};
  return builder.createBrush(points, material);
}

std::string resultError(const Result<Brush>& result)
{
  return std::visit([](const auto& e) { return e.msg; }, result.error());
}

/** The other types' line for a plan whose brushes every type reads. */
void otherTypesEffect(
  AasEditPlan& plan,
  const AasOverlay& overlay,
  const std::vector<AasOtherType>& others,
  const std::vector<Poly2>& outlines,
  const double bottom,
  const double top)
{
  for (const auto& other : others)
  {
    if (other.type == overlay.type)
    {
      continue;
    }
    auto effect = AasOtherTypeEffect{};
    effect.type = other.type;
    if (plan.kind == AasEditKind::DeleteType)
    {
      effect.unaffected = true;
      effect.text = fmt::format(
        "{}: unchanged (the compiler reads the func_aas_solid only for {})",
        other.type,
        overlay.type);
      plan.otherTypes.push_back(std::move(effect));
      continue;
    }
    // the farthest the other box reaches past a side, against this type's
    for (const auto& n : {vm::vec2d{1, 0}, vm::vec2d{-1, 0}, vm::vec2d{0, 1}, vm::vec2d{0, -1}})
    {
      effect.reach = std::max(
        effect.reach, float(sideReach(n, other.box) - sideReach(n, overlay.box)));
    }
    if (other.overlay)
    {
      auto grown = std::vector<Poly2>{};
      grown.reserve(outlines.size());
      // Phase 2C H4 fix 1 (Opus B m4): each grown outline's bounds, tested before its overlap
      auto grownBoxes = std::vector<vm::bbox2d>{};
      grownBoxes.reserve(outlines.size());
      auto region = std::optional<vm::bbox2d>{};
      for (const auto& outline : outlines)
      {
        grown.push_back(growByBox(outline, other.box));
        grownBoxes.emplace_back(grown.back().front(), grown.back().front());
        for (const auto& v : grown.back())
        {
          region = region ? vm::merge(*region, v) : vm::bbox2d{v, v};
          grownBoxes.back() = vm::merge(grownBoxes.back(), v);
        }
      }
      if (region)
      {
        const auto grid = FloorGrid{*other.overlay, region};
        const auto zlo = bottom - double(other.box.max.z()) - 1.0;
        auto areas = std::vector<uint32_t>{};
        for (const auto& info : grid.floors())
        {
          const auto z = info.plane.zAt(centroid(info.xy));
          if (z < zlo || z > top + 1.0)
          {
            continue;
          }
          auto lost = 0.0;
          for (size_t g = 0; g < grown.size(); ++g)
          {
            const auto& b = grownBoxes[g];
            if (
              b.max.x() >= info.box.min.x() && b.min.x() <= info.box.max.x()
              && b.max.y() >= info.box.min.y() && b.min.y() <= info.box.max.y())
            {
              lost += overlapArea(info.xy, grown[g]);
            }
          }
          if (lost > 1.0)
          {
            areas.push_back(info.area);
            effect.floor += std::min(lost, info.xyArea);
          }
        }
        std::sort(areas.begin(), areas.end());
        areas.erase(std::unique(areas.begin(), areas.end()), areas.end());
        effect.areas = areas.size();
      }
    }
    const auto what =
      plan.kind == AasEditKind::Merge ? "its ramp's floor reaches" : "it loses floor";
    effect.text = other.overlay ? fmt::format(
                                    "{}: {} {:.0f} u farther (its box); {} areas, {:.0f} u^2 "
                                    "of its floor under or beside the brushes",
                                    other.type,
                                    what,
                                    effect.reach,
                                    effect.areas,
                                    effect.floor)
                                : fmt::format(
                                    "{}: {} {:.0f} u farther than {} (its box)",
                                    other.type,
                                    what,
                                    effect.reach,
                                    overlay.type);
    plan.otherTypes.push_back(std::move(effect));
  }
}

/** The plan's selected areas: sorted, unique, with a floor, of the overlay. */
std::vector<uint32_t> validAreas(const AasOverlay& overlay, std::vector<uint32_t> areas)
{
  std::sort(areas.begin(), areas.end());
  areas.erase(std::unique(areas.begin(), areas.end()), areas.end());
  std::erase_if(areas, [&](const auto a) {
    return a == 0 || a >= overlay.areas.size() || overlay.areas[a].floorCount == 0;
  });
  return areas;
}

/** The ground check: the selected floors still stand on the map's solids (else warnings). */
void checkGround(
  AasEditPlan& plan,
  const SolidGrid& solids,
  const FloorInfo& info,
  const vm::bbox3f& box)
{
  // the box at the floor's centre rests on the highest ground under its footprint (on a
  // slope its lowest corner, at a brush's edge the part of it over the brush): the AAS floor's
  // height there
  const auto c = centroid(info.xy);
  const auto z = info.plane.zAt(c);
  const auto ground = solids.standGround(c, z + 1.0, box);
  if (!(std::abs(ground - z) <= 1.5))
  {
    plan.warnings.push_back(AasPlanNote{
      std::isfinite(ground)
        ? fmt::format(
            "The ground under area {} is at z {:.0f}, the compile found it at z {:.0f}: the "
            "map changed since the compile",
            info.area,
            ground,
            z)
        : fmt::format(
            "No brush under area {}: the map changed since the compile", info.area),
      toF(vm::vec3d{c.x(), c.y(), z})});
  }
}

} // namespace tb::mdl::aas_edit_detail
