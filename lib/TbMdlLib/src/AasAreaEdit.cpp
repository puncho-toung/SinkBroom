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

#include "mdl/AasAreaEdit.h"

#include "base/Logger.h"
#include "gl/Material.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/Entity.h"
#include "mdl/EntityDefinition.h"
#include "mdl/EntityDefinitionManager.h"
#include "mdl/EntityNaming.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityProperties.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Group.h"
#include "mdl/GroupNode.h"
#include "mdl/Layer.h"
#include "mdl/LayerNode.h"
#include "mdl/LinkedGroupUtils.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Nodes.h"
#include "mdl/PropertyDefinition.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/PatchNode.h"
#include "mdl/Terrain.h"
#include "mdl/TerrainNode.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"

#include "kd/overload.h"
#include "kd/string_compare.h"

#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <numeric>
#include <unordered_map>
#include <utility>
#include <variant>

namespace tb::mdl
{
namespace
{

// ---- small geometry, in double ---------------------------------------------------------

using Poly2 = std::vector<vm::vec2d>;
using Poly3 = std::vector<vm::vec3d>;

constexpr double Inf = std::numeric_limits<double>::infinity();

// the brush's bottom under the ground the floor stands on, u
constexpr double DeleteSink = 1.0;
constexpr double MergeSink = 2.0;
// a floor polygon or brush outline narrower than this is no brush
constexpr double MinWidth = 0.5;
// Phase 2C H4 fix 1: Merge's drop test probes at most about this many points (Opus B: it is
// planned again at every selection change); H4 fix 2: more over a hull so large that they would
// lie farther apart than the type's box is wide
constexpr size_t MaxDropProbes = 16384;
// the engine's minFloorCos for every type (def/aas.def)
constexpr double MinFloorCos = 0.7;

vm::vec3d toD(const vm::vec3f& v)
{
  return vm::vec3d{double(v.x()), double(v.y()), double(v.z())};
}

vm::vec3f toF(const vm::vec3d& v)
{
  return vm::vec3f{float(v.x()), float(v.y()), float(v.z())};
}

double cross2(const vm::vec2d& a, const vm::vec2d& b)
{
  return a.x() * b.y() - a.y() * b.x();
}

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

struct Plane
{
  vm::vec3d n{0, 0, 1}; // unit, n.z > 0
  double d = 0.0;       // n.p = d

  double zAt(const vm::vec2d& p) const
  {
    return (d - n.x() * p.x() - n.y() * p.y()) / n.z();
  }
};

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

/** A floor polygon the plans and the resolve read: counter-clockwise outline and plane. */
struct FloorInfo
{
  uint32_t floor = 0;
  uint32_t area = 0;
  Poly2 xy;
  Plane plane;
  vm::bbox2d box;
  double xyArea = 0.0;
};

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

/**
 * The floors of an overlay in a grid of x-y cells (each floor in every cell its bounds touch),
 * restricted to a region when one is given: the point queries of the resolve and the plans.
 */
class FloorGrid
{
public:
  static constexpr double CellSize = 128.0;

  FloorGrid(const AasOverlay& overlay, const std::optional<vm::bbox2d>& region)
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

  const std::vector<FloorInfo>& floors() const { return m_floors; }

  const FloorInfo* byFloor(const uint32_t f) const
  {
    const auto it = m_byFloor.find(f);
    return it != m_byFloor.end() ? &m_floors[it->second] : nullptr;
  }

  /** Every floor holding the x-y point (within eps) whose plane there lies in [zlo, zhi]. */
  template <typename F>
  void at(const vm::vec2d& p, const double zlo, const double zhi, const double eps, F&& f) const
  {
    const auto it = m_cells.find(key(cell(p.x()), cell(p.y())));
    if (it == m_cells.end())
    {
      return;
    }
    for (const auto index : it->second)
    {
      const auto& info = m_floors[index];
      if (
        p.x() < info.box.min.x() - eps || p.x() > info.box.max.x() + eps
        || p.y() < info.box.min.y() - eps || p.y() > info.box.max.y() + eps)
      {
        continue;
      }
      const auto z = info.plane.zAt(p);
      if (z < zlo || z > zhi || !insideCcw(info.xy, p, eps))
      {
        continue;
      }
      f(info, z);
    }
  }

  /** Every floor whose bounds touch the x-y box (each once). */
  template <typename F>
  void touching(const vm::bbox2d& box, F&& f) const
  {
    auto seen = std::vector<uint32_t>{};
    for (auto x = cell(box.min.x()); x <= cell(box.max.x()); ++x)
    {
      for (auto y = cell(box.min.y()); y <= cell(box.max.y()); ++y)
      {
        const auto it = m_cells.find(key(x, y));
        if (it == m_cells.end())
        {
          continue;
        }
        for (const auto index : it->second)
        {
          const auto& info = m_floors[index];
          if (
            info.box.max.x() < box.min.x() || info.box.min.x() > box.max.x()
            || info.box.max.y() < box.min.y() || info.box.min.y() > box.max.y())
          {
            continue;
          }
          seen.push_back(index);
        }
      }
    }
    std::sort(seen.begin(), seen.end());
    seen.erase(std::unique(seen.begin(), seen.end()), seen.end());
    for (const auto index : seen)
    {
      f(m_floors[index]);
    }
  }

private:
  static int64_t cell(const double v) { return int64_t(std::floor(v / CellSize)); }
  static int64_t key(const int64_t x, const int64_t y)
  {
    return (x << 32) ^ (y & int64_t(0xffffffff));
  }

  std::vector<FloorInfo> m_floors;
  std::unordered_map<int64_t, std::vector<uint32_t>> m_cells;
  std::unordered_map<uint32_t, uint32_t> m_byFloor;
};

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

/** A convex AAS solid: its planes (outward) and bounds. */
struct Solid
{
  vm::bbox3d bounds;
  std::vector<vm::plane3d> planes;
  // Phase 2C H4 fix 1: a terrain span's prism (the ground check skips terrain)
  bool terrain = false;
};

/** The brushes the compiler reads as AAS solid for the type, in an x-y grid. */
class SolidGrid
{
public:
  static constexpr double CellSize = 256.0;

  SolidGrid(const Map& map, const std::string& type, const vm::bbox2d& region)
  {
    const auto add = [&](
                       const vm::bbox3d& bounds,
                       std::vector<vm::plane3d> planes,
                       const bool terrain = false) {
      if (
        bounds.max.x() < region.min.x() || bounds.min.x() > region.max.x()
        || bounds.max.y() < region.min.y() || bounds.min.y() > region.max.y())
      {
        return;
      }
      const auto index = uint32_t(m_solids.size());
      m_highest = std::max(m_highest, bounds.max.z());
      m_solids.push_back(Solid{bounds, std::move(planes), terrain});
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
    // Phase 2C H4 fix 1 (Fable M-F1, M-F3): the compiler folds a terrain tile into world
    // brushes, one prism a span of a column's triangle (TC7: its top and bottom caps and three
    // vertical sides); read as such, so that the ground and the ceilings answer over terrain
    const auto addTerrain = [&](const Terrain& terrain) {
      const auto& tileBounds = terrain.bounds();
      if (
        tileBounds.max.x() < region.min.x() || tileBounds.min.x() > region.max.x()
        || tileBounds.max.y() < region.min.y() || tileBounds.min.y() > region.max.y())
      {
        return;
      }
      const auto* origin = terrain.origin();
      const auto& spans = terrain.spans();
      const auto& samples = terrain.samples();
      const auto point = [&](const uint16_t index) {
        const auto& sample = samples[index];
        return vm::vec3d{
          double(origin[0]) + double(sample.x),
          double(origin[1]) + double(sample.y),
          double(origin[2]) + double(sample.z)};
      };
      for (const auto& column : terrain.columns())
      {
        for (size_t tri = 0; tri < 2; ++tri)
        {
          for (size_t k = 0; k < column.count[tri]; ++k)
          {
            const auto spanIndex = size_t(column.first[tri]) + k;
            if (spanIndex >= spans.size())
            {
              continue;
            }
            const auto& span = spans[spanIndex];
            if (std::any_of(std::begin(span.sample), std::end(span.sample), [&](const auto s) {
                  return size_t(s) >= samples.size();
                }))
            {
              continue;
            }
            // the triangle's vertices counter-clockwise from above: bottom 0-2, top 3-5
            auto p = std::array<vm::vec3d, 6>{};
            auto bounds = vm::bbox3d{point(span.sample[0]), point(span.sample[0])};
            for (size_t v = 0; v < 6; ++v)
            {
              p[v] = point(span.sample[v]);
              bounds = vm::merge(bounds, p[v]);
            }
            const auto bottomN = vm::cross(p[1] - p[0], p[2] - p[0]);
            const auto topN = vm::cross(p[4] - p[3], p[5] - p[3]);
            if (bottomN.z() <= 1e-9 || topN.z() <= 1e-9)
            {
              continue;
            }
            auto planes = std::vector<vm::plane3d>{};
            planes.reserve(5);
            planes.emplace_back(p[3], vm::normalize(topN));
            planes.emplace_back(p[0], -vm::normalize(bottomN));
            for (size_t v = 0; v < 3; ++v)
            {
              const auto e = vm::vec2d{p[(v + 1) % 3].x() - p[v].x(), p[(v + 1) % 3].y() - p[v].y()};
              const auto len = vm::length(e);
              if (len <= 0.0)
              {
                continue;
              }
              planes.emplace_back(p[v], vm::vec3d{e.y() / len, -e.x() / len, 0.0});
            }
            add(bounds, std::move(planes), true);
          }
        }
      }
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
        if (const auto* terrainNode = asTerrainNode(&node))
        {
          addTerrain(terrainNode->terrain());
          return;
        }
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

  /**
   * The lowest bottom of a solid above (x, y, z) on the vertical line through it (z itself
   * when the point is inside one), or +inf.
   */
  double ceiling(const vm::vec2d& p, const double z) const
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
  double ground(const vm::vec2d& p, const double z) const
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
  double highest() const { return m_highest; }

  /** Whether a terrain tile's prism stands on the point (the ground check skips it). */
  bool overTerrain(const vm::vec2d& p) const
  {
    auto found = false;
    visit(p, [&](const Solid& solid) {
      if (!found && solid.terrain)
      {
        const auto [lo, hi] = span(solid, p);
        found = lo <= hi;
      }
    });
    return found;
  }

  /**
   * Phase 2C H4 fix 1: the ground the type's box stands on with its bottom centre over the
   * point: the highest top at or below z under the box's footprint (its corners, edge middles
   * and centre), or -inf; the AAS floor's height there when there is one.
   */
  double standGround(const vm::vec2d& p, const double z, const vm::bbox3f& box) const
  {
    auto best = -Inf;
    for (const auto fx : {0.0, 0.5, 1.0})
    {
      for (const auto fy : {0.0, 0.5, 1.0})
      {
        const auto s = vm::vec2d{
          p.x() + double(box.min.x()) + fx * double(box.max.x() - box.min.x()),
          p.y() + double(box.min.y()) + fy * double(box.max.y() - box.min.y())};
        best = std::max(best, ground(s, z));
      }
    }
    return best;
  }

private:
  template <typename F>
  void visit(const vm::vec2d& p, F&& f) const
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

  /** The z range of the vertical line through p inside the convex solid. */
  static std::pair<double, double> span(const Solid& solid, const vm::vec2d& p)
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

  static int64_t cell(const double v) { return int64_t(std::floor(v / CellSize)); }
  static int64_t key(const int64_t x, const int64_t y)
  {
    return (x << 32) ^ (y & int64_t(0xffffffff));
  }

  std::vector<Solid> m_solids;
  std::unordered_map<int64_t, std::vector<uint32_t>> m_cells;
  double m_highest = -Inf;
};

// ---- planning helpers --------------------------------------------------------------------

/** The distances past an edge at which the plans look for floors across it. */
constexpr auto AcrossSteps = std::to_array<double>(
  {0.25, 1.0, 2.0, 3.0, 4.0, 6.0, 8.0, 10.0, 12.0, 14.0, 16.0, 18.0, 20.0, 22.0, 24.0, 28.0,
   32.0, 36.0, 40.0, 44.0, 48.0, 56.0, 64.0, 80.0, 96.0, 128.0});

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
  auto ground = -Inf;
  for (const auto fx : {0.0, 0.5, 1.0})
  {
    for (const auto fy : {0.0, 0.5, 1.0})
    {
      const auto s = vm::vec2d{
        c.x() + double(box.min.x()) + fx * double(box.max.x() - box.min.x()),
        c.y() + double(box.min.y()) + fy * double(box.max.y() - box.min.y())};
      if (solids.overTerrain(s))
      {
        // a terrain tile's surface is not read here
        return;
      }
      ground = std::max(ground, solids.ground(s, z + 1.0));
    }
  }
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

} // namespace

// ---- the selection ---------------------------------------------------------------------

namespace
{
/** Whether the area's floors are the mark's, vertex for vertex (within 0.01 u). */
bool sameFloors(const AasOverlay& overlay, const uint32_t area, const AasAreaMark& mark)
{
  if (area == 0 || area >= overlay.areas.size())
  {
    return false;
  }
  const auto& a = overlay.areas[area];
  if (a.floorCount != mark.counts.size())
  {
    return false;
  }
  auto k = size_t(0);
  for (uint32_t f = a.firstFloor; f < a.firstFloor + a.floorCount; ++f)
  {
    const auto& floor = overlay.floors[f];
    if (floor.count != mark.counts[f - a.firstFloor] || k + floor.count > mark.outline.size())
    {
      return false;
    }
    for (uint32_t i = 0; i < floor.count; ++i, ++k)
    {
      const auto& v = overlay.vertices[overlay.floorVertexIndices[floor.first + i]];
      if (vm::squared_distance(v, mark.outline[k]) > 1e-4f)
      {
        return false;
      }
    }
  }
  return true;
}
} // namespace

std::optional<AasAreaMark> captureAasArea(const AasOverlay& overlay, const uint32_t area)
{
  if (area == 0 || area >= overlay.areas.size() || overlay.areas[area].floorCount == 0)
  {
    return std::nullopt;
  }
  const auto& a = overlay.areas[area];
  auto mark = AasAreaMark{};
  mark.area = area;
  mark.flags = a.flags;
  auto best = -1.0;
  auto bounds = std::optional<vm::bbox3f>{};
  for (uint32_t f = a.firstFloor; f < a.firstFloor + a.floorCount; ++f)
  {
    const auto p3 = floorPolygon(overlay, f);
    mark.counts.push_back(uint32_t(p3.size()));
    for (const auto& v : p3)
    {
      mark.outline.push_back(toF(v));
      bounds = bounds ? vm::merge(*bounds, toF(v)) : vm::bbox3f{toF(v), toF(v)};
    }
    const auto xy = ccw(toXY(p3));
    const auto xyArea = std::abs(signedArea(xy));
    mark.floorArea += float(xyArea);
    const auto plane = upPlane(p3);
    if (plane && xy.size() >= 3 && xyArea > best)
    {
      best = xyArea;
      const auto c = centroid(xy);
      mark.inside = toF(vm::vec3d{c.x(), c.y(), plane->zAt(c)});
    }
  }
  if (best < 0.0 || !bounds)
  {
    return std::nullopt;
  }
  mark.bounds = *bounds;
  return mark;
}

std::string_view aasMarkStatusName(const AasMarkStatus status)
{
  switch (status)
  {
  case AasMarkStatus::Same:
    return "same";
  case AasMarkStatus::Grown:
    return "grown";
  case AasMarkStatus::Shrunk:
    return "shrunk";
  case AasMarkStatus::Split:
    return "split";
  case AasMarkStatus::Gone:
    return "gone";
  }
  return "gone";
}

AasAreaSelection::AasAreaSelection(std::string type)
  : m_type{std::move(type)}
{
}

const std::string& AasAreaSelection::type() const
{
  return m_type;
}

bool AasAreaSelection::empty() const
{
  return m_marks.empty();
}

size_t AasAreaSelection::size() const
{
  return m_marks.size();
}

const std::vector<AasAreaMark>& AasAreaSelection::marks() const
{
  return m_marks;
}

const std::vector<uint32_t>& AasAreaSelection::areas() const
{
  return m_areas;
}

bool AasAreaSelection::contains(const uint32_t area) const
{
  return std::binary_search(m_areas.begin(), m_areas.end(), area);
}

bool AasAreaSelection::add(const AasOverlay& overlay, const uint32_t area)
{
  if (m_marks.empty() && m_type.empty())
  {
    m_type = overlay.type;
  }
  if (overlay.type != m_type || contains(area))
  {
    return false;
  }
  auto mark = captureAasArea(overlay, area);
  if (!mark)
  {
    return false;
  }
  m_marks.push_back(std::move(*mark));
  m_areas.insert(std::upper_bound(m_areas.begin(), m_areas.end(), area), area);
  return true;
}

size_t AasAreaSelection::add(const AasOverlay& overlay, const std::vector<uint32_t>& areas)
{
  auto added = size_t(0);
  for (const auto area : areas)
  {
    added += add(overlay, area) ? 1 : 0;
  }
  return added;
}

bool AasAreaSelection::remove(const uint32_t area)
{
  const auto it = std::find_if(
    m_marks.begin(), m_marks.end(), [&](const auto& mark) { return mark.area == area; });
  if (it == m_marks.end())
  {
    return false;
  }
  m_marks.erase(it);
  m_areas.erase(std::lower_bound(m_areas.begin(), m_areas.end(), area));
  return true;
}

size_t AasAreaSelection::remove(const std::vector<uint32_t>& areas)
{
  // Phase 2C H4 fix 1 (Opus B m2): one pass against the sorted list, then the area list again
  auto sorted = areas;
  std::sort(sorted.begin(), sorted.end());
  const auto before = m_marks.size();
  std::erase_if(m_marks, [&](const auto& mark) {
    return std::binary_search(sorted.begin(), sorted.end(), mark.area);
  });
  if (m_marks.size() == before)
  {
    return 0;
  }
  m_areas.clear();
  m_areas.reserve(m_marks.size());
  for (const auto& mark : m_marks)
  {
    m_areas.push_back(mark.area);
  }
  std::sort(m_areas.begin(), m_areas.end());
  return before - m_marks.size();
}

bool AasAreaSelection::toggle(const AasOverlay& overlay, const uint32_t area)
{
  if (remove(area))
  {
    return false;
  }
  return add(overlay, area);
}

void AasAreaSelection::clear()
{
  m_marks.clear();
  m_areas.clear();
}

AasResolveReport AasAreaSelection::resolve(const AasOverlay& overlay)
{
  auto report = AasResolveReport{};
  report.areasBefore = m_areas.size();
  if (!m_type.empty() && overlay.type != m_type)
  {
    report.typeMismatch = true;
    report.areasAfter = m_areas.size();
    return report;
  }
  if (m_marks.empty())
  {
    return report;
  }

  auto region = std::optional<vm::bbox2d>{};
  for (const auto& mark : m_marks)
  {
    const auto b = boxXY(mark.bounds, 1.0);
    region = region ? vm::merge(*region, b) : b;
  }
  const auto grid = FloorGrid{overlay, region};
  // a floor of another level is at least the box's height away; one moved by a Merge's lift
  // is within a step
  const auto zTolerance = std::max(
    double(overlay.stepHeight) + 1.0, 0.5 * double(overlay.box.max.z() - overlay.box.min.z()));

  report.marks.reserve(m_marks.size());
  auto order = std::vector<uint32_t>{};
  for (const auto& mark : m_marks)
  {
    auto resolution = AasMarkResolution{};
    resolution.place = mark.inside;
    resolution.oldArea = mark.area;

    // the area whose floors are the captured ones, vertex for vertex: under its old number
    // (an unchanged overlay) or one whose floor holds the inside point (renumbered); else the
    // area whose floor holds the inside point, the nearest in z
    const auto inside = vm::vec2d{double(mark.inside.x()), double(mark.inside.y())};
    auto exact = sameFloors(overlay, mark.area, mark) ? mark.area : uint32_t(0);
    auto primary = uint32_t(0);
    auto primaryDz = Inf;
    if (exact == 0)
    {
      grid.at(
        inside,
        double(mark.inside.z()) - zTolerance,
        double(mark.inside.z()) + zTolerance,
        0.01,
        [&](const FloorInfo& info, const double z) {
          if (exact == 0 && sameFloors(overlay, info.area, mark))
          {
            exact = info.area;
          }
          const auto dz = std::abs(z - double(mark.inside.z()));
          if (dz < primaryDz)
          {
            primaryDz = dz;
            primary = info.area;
          }
        });
    }
    resolution.floorBefore = double(mark.floorArea);
    report.floorBefore += resolution.floorBefore;
    if (exact != 0)
    {
      resolution.status = AasMarkStatus::Same;
      ++report.same;
      resolution.areas = {exact};
      resolution.floorAfter = resolution.floorBefore;
      report.floorAfter += resolution.floorAfter;
      order.push_back(exact);
      report.marks.push_back(std::move(resolution));
      continue;
    }

    // the areas with a floor whose centre lies in a captured polygon, at its height
    auto found = std::vector<uint32_t>{};
    if (primary != 0)
    {
      found.push_back(primary);
    }
    auto first = size_t(0);
    for (const auto count : mark.counts)
    {
      auto p3 = Poly3{};
      for (size_t k = 0; k < count; ++k)
      {
        p3.push_back(toD(mark.outline[first + k]));
      }
      first += count;
      const auto plane = upPlane(p3);
      const auto xy = ccw(toXY(p3));
      if (!plane || xy.size() < 3)
      {
        continue;
      }
      auto box = vm::bbox2d{xy.front(), xy.front()};
      for (const auto& v : xy)
      {
        box = vm::merge(box, v);
      }
      // Phase 2C H4 fix 1: what of the captured floor the floors at its height still cover
      auto uncovered = std::vector<Poly2>{xy};
      grid.touching(box, [&](const FloorInfo& info) {
        const auto c = centroid(info.xy);
        if (
          insideCcw(xy, c, -0.01)
          && std::abs(info.plane.zAt(c) - plane->zAt(c)) <= zTolerance
          && overlapArea(info.xy, xy) >= 0.5 * info.xyArea)
        {
          found.push_back(info.area);
        }
        if (!uncovered.empty())
        {
          const auto shared = intersectConvex(xy, info.xy);
          if (
            shared.size() >= 3
            && std::abs(info.plane.zAt(centroid(shared)) - plane->zAt(centroid(shared)))
                 <= zTolerance)
          {
            uncovered = subtractConvex(uncovered, info.xy);
          }
        }
      });
      auto left = std::abs(signedArea(xy));
      for (const auto& piece : uncovered)
      {
        left -= std::abs(signedArea(piece));
      }
      resolution.floorAfter += std::max(0.0, left);
    }
    resolution.floorAfter = std::min(resolution.floorAfter, resolution.floorBefore);
    report.floorAfter += resolution.floorAfter;
    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end()), found.end());

    if (found.empty())
    {
      resolution.status = AasMarkStatus::Gone;
      ++report.gone;
    }
    else if (found.size() > 1)
    {
      resolution.status = AasMarkStatus::Split;
      ++report.split;
    }
    else
    {
      const auto now = areaFloor(overlay, found.front());
      const auto was = double(mark.floorArea);
      if (std::abs(now - was) <= std::max(1.0, 0.01 * was))
      {
        resolution.status = AasMarkStatus::Same;
        ++report.same;
      }
      else if (now > was)
      {
        resolution.status = AasMarkStatus::Grown;
        ++report.grown;
      }
      else
      {
        resolution.status = AasMarkStatus::Shrunk;
        ++report.shrunk;
      }
    }
    for (const auto a : found)
    {
      order.push_back(a);
    }
    resolution.areas = std::move(found);
    report.marks.push_back(std::move(resolution));
  }

  // recapture: the selection now holds the areas found, each once, in the order found
  auto marks = std::vector<AasAreaMark>{};
  auto areas = std::vector<uint32_t>{};
  auto seen = std::vector<uint32_t>{};
  for (const auto a : order)
  {
    const auto it = std::lower_bound(seen.begin(), seen.end(), a);
    if (it != seen.end() && *it == a)
    {
      continue;
    }
    seen.insert(it, a);
    if (auto mark = captureAasArea(overlay, a))
    {
      marks.push_back(std::move(*mark));
      areas.push_back(a);
    }
  }
  std::sort(areas.begin(), areas.end());
  m_marks = std::move(marks);
  m_areas = std::move(areas);
  m_type = overlay.type;
  report.areasAfter = m_areas.size();
  return report;
}

// ---- the queries -----------------------------------------------------------------------

std::optional<AasAreaPick> pickAasArea(
  const AasOverlay& overlay, const AasEdgePickQuery& query)
{
  const auto origin = toD(query.origin);
  const auto direction = toD(query.direction);
  auto best = std::optional<AasAreaPick>{};
  auto bestT = double(query.maxDistance);
  for (const auto& chunk : overlay.chunks)
  {
    // the chunk's bounds grown by a unit, entered within the best distance so far
    auto tmin = 0.0;
    auto tmax = bestT;
    auto miss = false;
    for (size_t i = 0; i < 3 && !miss; ++i)
    {
      const auto lo = double(chunk.bounds.min[i]) - 1.0;
      const auto hi = double(chunk.bounds.max[i]) + 1.0;
      if (std::abs(direction[i]) < 1e-12)
      {
        miss = origin[i] < lo || origin[i] > hi;
        continue;
      }
      auto t1 = (lo - origin[i]) / direction[i];
      auto t2 = (hi - origin[i]) / direction[i];
      if (t1 > t2)
      {
        std::swap(t1, t2);
      }
      tmin = std::max(tmin, t1);
      tmax = std::min(tmax, t2);
      miss = tmin > tmax;
    }
    if (miss)
    {
      continue;
    }
    for (const auto f : chunk.floors)
    {
      const auto& floor = overlay.floors[f];
      if (floor.count < 3 || (query.shown && !query.shown(f)))
      {
        continue;
      }
      const auto p3 = floorPolygon(overlay, f);
      const auto plane = upPlane(p3);
      if (!plane)
      {
        continue;
      }
      const auto denominator = vm::dot(plane->n, direction);
      if (std::abs(denominator) < 1e-12)
      {
        continue;
      }
      const auto t = (plane->d - vm::dot(plane->n, origin)) / denominator;
      if (t < 0.0 || t >= bestT)
      {
        continue;
      }
      const auto hit = origin + direction * t;
      if (!insideCcw(ccw(toXY(p3)), vm::vec2d{hit.x(), hit.y()}, 1e-3))
      {
        continue;
      }
      bestT = t;
      best = AasAreaPick{floor.area, f, toF(hit), float(t)};
    }
  }
  return best;
}

std::optional<vm::vec2f> aasScreenPoint(
  const vm::mat4x4f& viewProjection,
  const float viewportWidth,
  const float viewportHeight,
  const vm::vec3f& point)
{
  const auto c = viewProjection * vm::vec4f{point, 1.0f};
  // in front of the near plane (OpenGL's clip volume: z >= -w), as the edge pick's
  if (c.z() + c.w() < 0.0f || c.w() <= 0.0f)
  {
    return std::nullopt;
  }
  return vm::vec2f{
    (c.x() / c.w() * 0.5f + 0.5f) * viewportWidth,
    (c.y() / c.w() * 0.5f + 0.5f) * viewportHeight};
}

std::vector<uint32_t> aasAreasInRect(
  const AasOverlay& overlay, const AasAreaRectQuery& query)
{
  const auto lo = vm::min(query.corner0, query.corner1);
  const auto hi = vm::max(query.corner0, query.corner1);
  const auto in = [&](const vm::vec3f& p) {
    const auto s =
      aasScreenPoint(query.viewProjection, query.viewportWidth, query.viewportHeight, p);
    return s && s->x() >= lo.x() && s->x() <= hi.x() && s->y() >= lo.y() && s->y() <= hi.y();
  };
  auto areas = std::vector<uint32_t>{};
  for (const auto& chunk : overlay.chunks)
  {
    // a chunk whose screen rectangle misses the query's is skipped (one reaching behind the
    // near plane is tested floor by floor)
    auto slo = vm::vec2f{std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    auto shi = -slo;
    auto behind = false;
    for (size_t k = 0; k < 8 && !behind; ++k)
    {
      const auto s = aasScreenPoint(
        query.viewProjection,
        query.viewportWidth,
        query.viewportHeight,
        vm::vec3f{
          k & 1 ? chunk.bounds.max.x() : chunk.bounds.min.x(),
          k & 2 ? chunk.bounds.max.y() : chunk.bounds.min.y(),
          k & 4 ? chunk.bounds.max.z() : chunk.bounds.min.z()});
      if (!s)
      {
        behind = true;
        continue;
      }
      slo = vm::min(slo, *s);
      shi = vm::max(shi, *s);
    }
    if (
      !behind
      && (shi.x() < lo.x() || slo.x() > hi.x() || shi.y() < lo.y() || slo.y() > hi.y()))
    {
      continue;
    }
    for (const auto f : chunk.floors)
    {
      const auto& floor = overlay.floors[f];
      if (floor.count < 3 || (query.shown && !query.shown(f)))
      {
        continue;
      }
      auto taken = true;
      if (query.wholeFloor)
      {
        for (uint32_t k = 0; k < floor.count && taken; ++k)
        {
          taken = in(overlay.vertices[overlay.floorVertexIndices[floor.first + k]]);
        }
      }
      else
      {
        auto c = vm::vec3f{0, 0, 0};
        for (uint32_t k = 0; k < floor.count; ++k)
        {
          c = c + overlay.vertices[overlay.floorVertexIndices[floor.first + k]];
        }
        taken = in(c / float(floor.count));
      }
      if (taken)
      {
        areas.push_back(floor.area);
      }
    }
  }
  std::sort(areas.begin(), areas.end());
  areas.erase(std::unique(areas.begin(), areas.end()), areas.end());
  return areas;
}

// ---- Delete ------------------------------------------------------------------------------

// Phase 2C H4 fix 1 (planner B's request 2) as floodSeeds; H4 fix 2 (Opus C C3): as the compiler
// reads the seeds (the header says which)
std::vector<AasFloodSeed> aasFloodSeeds(const Map& map, const std::string& type)
{
  auto seeds = std::vector<AasFloodSeed>{};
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
      // FloodFromEntities passes over an entity without an origin key
      const auto& entity = node.entity();
      if (asTerrainNode(&node) || !entity.property(EntityPropertyKeys::Origin))
      {
        return;
      }
      const auto& classname = entity.classname();
      // CheckForEntities: aas_seed when the compile names its types; ValidEntity: a class whose
      // definition's use_aas equals the type (Icmp), as aas_seed_<type>'s does (def/aas_seed.def;
      // by its name also without the definitions); playerFlood is set for no type
      const auto namedOnly = kdl::ci::str_is_equal(classname, "aas_seed");
      auto seed = namedOnly || kdl::ci::str_is_equal(classname, "aas_seed_" + type);
      if (!seed)
      {
        if (const auto* definition = entity.definition())
        {
          for (const auto& property : definition->propertyDefinitions)
          {
            if (property.key == "use_aas")
            {
              const auto value = PropertyDefinition::defaultValue(property);
              seed = value && kdl::ci::str_is_equal(*value, type);
              break;
            }
          }
        }
      }
      if (seed)
      {
        seeds.push_back(AasFloodSeed{classname, entity.origin(), namedOnly});
      }
    },
    [](const BrushNode&) {},
    [](const PatchNode&) {}));
  return seeds;
}

AasEditPlan planAasDelete(
  const Map& map,
  const AasOverlay& overlay,
  const std::vector<uint32_t>& selected,
  const AasEditKind kind,
  const std::vector<AasOtherType>& others)
{
  auto plan = AasEditPlan{};
  plan.kind = kind == AasEditKind::DeleteType ? AasEditKind::DeleteType : AasEditKind::DeleteAll;
  plan.type = overlay.type;
  plan.material = AasSolidMaterial;
  if (plan.kind == AasEditKind::DeleteType)
  {
    plan.classname = AasTypeSolidClassname;
    plan.groupName = fmt::format("AAS delete {}", overlay.type);
  }
  else
  {
    plan.groupName = "AAS delete all types";
  }
  plan.areas = validAreas(overlay, selected);
  if (plan.areas.empty())
  {
    plan.refusal = "No AAS area with a floor is selected";
    return plan;
  }
  if (overlay.refused)
  {
    plan.refusal = "The compiler refused this type: compile it again first";
    return plan;
  }

  const auto& box = overlay.box;
  const auto boxHeight = double(box.max.z());
  auto maxReach = 0.0;
  for (const auto& n : {vm::vec2d{1, 0}, vm::vec2d{-1, 0}, vm::vec2d{0, 1}, vm::vec2d{0, -1}})
  {
    maxReach = std::max(maxReach, sideReach(n, box));
  }
  // the floors near the selection, the selected ones' areas marked
  auto region = std::optional<vm::bbox2d>{};
  for (const auto a : plan.areas)
  {
    const auto& area = overlay.areas[a];
    for (uint32_t f = area.firstFloor; f < area.firstFloor + area.floorCount; ++f)
    {
      for (const auto& v : toXY(floorPolygon(overlay, f)))
      {
        region = region ? vm::merge(*region, v) : vm::bbox2d{v, v};
      }
    }
  }
  const auto margin = 2.0 * maxReach + 132.0;
  region = vm::bbox2d{region->min - vm::vec2d{margin, margin}, region->max + vm::vec2d{margin, margin}};
  const auto grid = FloorGrid{overlay, region};
  const auto solids = SolidGrid{map, overlay.type, *region};
  const auto taken = [&](const uint32_t a) {
    return std::binary_search(plan.areas.begin(), plan.areas.end(), a);
  };

  auto outlines = std::vector<Poly2>{};
  auto lowest = Inf;
  auto highest = -Inf;
  auto narrow = size_t(0);
  auto uneven = size_t(0);
  // Phase 2C H4 fix 1 (wave r12): the summaries take the place of the last warning they sum up
  auto lastNarrow = vm::vec3f{};
  auto lastUneven = vm::vec3f{};
  // what each brush removes (its outline grown by the box) and at what height, and the floors
  // left out as too narrow: those the other brushes remove anyway are no loss
  struct Removal
  {
    Poly2 removed;
    vm::bbox2d box;
    double zlo = 0.0;
    double zhi = 0.0;
  };
  auto removals = std::vector<Removal>{};
  auto leftOut = std::vector<const FloorInfo*>{};
  auto neighbourLoss = std::unordered_map<uint32_t, double>{};

  // the ceiling over a floor: the lowest bottom of a solid above its outline's corners and
  // centre, and the highest (with where)
  struct Ceiling
  {
    double lo = Inf;
    double hi = -Inf;
    vm::vec2d hiAt;
  };
  const auto addCeiling = [&](const FloorInfo& info, Ceiling& ceiling) {
    const auto c = centroid(info.xy);
    auto samples = Poly2{c};
    for (const auto& v : info.xy)
    {
      const auto toC = c - v;
      const auto len = vm::length(toC);
      samples.push_back(len > 2.0 ? v + toC / len * 1.0 : c);
    }
    for (const auto& s : samples)
    {
      const auto top = solids.ceiling(s, info.plane.zAt(s) + 1.0);
      ceiling.lo = std::min(ceiling.lo, top);
      if (top > ceiling.hi)
      {
        ceiling.hi = top;
        ceiling.hiAt = s;
      }
    }
  };
  // what the compiler removes with a brush of this outline in the band: the outline grown by
  // the box; and the neighbours' floor in reach of it
  const auto addRemoval = [&](const Poly2& outline, const double zlo, const double zhi) {
    auto removed = growByBox(outline, box);
    auto touched = vm::bbox2d{removed.front(), removed.front()};
    for (const auto& v : removed)
    {
      touched = vm::merge(touched, v);
    }
    grid.touching(touched, [&](const FloorInfo& other) {
      if (taken(other.area))
      {
        return;
      }
      const auto z = other.plane.zAt(centroid(other.xy));
      if (z < zlo || z > zhi)
      {
        return;
      }
      const auto lost = overlapArea(other.xy, removed);
      if (lost > 1.0)
      {
        neighbourLoss[other.area] += lost;
      }
    });
    outlines.push_back(outline);
    removals.push_back(Removal{removed, touched, zlo, zhi});
    return removed;
  };

  // Phase 2C H4 fix 1 (planner B's request 3): with nothing above a floor, the brush reaches the
  // highest solid near the selection (at least twice the box's height over the floor), inside
  // the editor's world bounds (round 1 took their top: a face on them leaves the brush
  // incomplete, so a map whose sky brush became an entity refused every Delete)
  const auto openTop = [&](const double floorHi) {
    return std::min(
      map.worldBounds().max.z() - 1.0, std::max(solids.highest(), floorHi + 2.0 * boxHeight));
  };

  // one prism over one floor polygon (round 1's shape): its bottom under the floor's plane,
  // its top at the lowest ceiling over it
  const auto planFloor = [&](const FloorInfo* info) {
    const auto a = info->area;
    const auto& xy = info->xy;
    const auto groundOffset = liftOverFace(info->plane.n, box) + DeleteSink;
    const auto bottomAt = [&](const vm::vec2d& p) { return info->plane.zAt(p) - groundOffset; };
    auto floorLo = Inf;
    auto floorHi = -Inf;
    for (const auto& v : xy)
    {
      floorLo = std::min(floorLo, info->plane.zAt(v));
      floorHi = std::max(floorHi, info->plane.zAt(v));
    }

    // the ceiling over the floor first (the reach band's top)
    const auto c = centroid(xy);
    auto ceiling = Ceiling{};
    addCeiling(*info, ceiling);
    if (!std::isfinite(ceiling.lo))
    {
      // nothing above
      ceiling.lo = openTop(floorHi);
    }
    const auto top = ceiling.lo;
    if (top <= floorHi + 1.0)
    {
      plan.warnings.push_back(AasPlanNote{
        fmt::format(
          "Area {}: a brush lies on its floor (z {:.0f}): the map changed since the "
          "compile; left out",
          a,
          top),
        toF(vm::vec3d{c.x(), c.y(), floorHi})});
      return;
    }
    if (std::isfinite(ceiling.hi) && ceiling.hi - top >= boxHeight)
    {
      ++uneven;
      lastUneven = toF(vm::vec3d{ceiling.hiAt.x(), ceiling.hiAt.y(), ceiling.hi});
      if (uneven <= 8)
      {
        plan.warnings.push_back(AasPlanNote{
          fmt::format(
            "Area {}: the ceiling over it is uneven (z {:.0f} to {:.0f}); the brush stops at "
            "the lower one and a floor may stay on its top under the higher one",
            a,
            top,
            ceiling.hi),
          lastUneven});
      }
    }

    // each edge drawn in where another area lies across within the box's reach
    const auto zlo = floorLo - groundOffset - boxHeight - 1.0;
    const auto zhi = top + 1.0;
    auto shrink = std::vector<double>(xy.size(), 0.0);
    for (size_t k = 0; k < xy.size(); ++k)
    {
      const auto e = xy[(k + 1) % xy.size()] - xy[k];
      const auto len = vm::length(e);
      if (len <= 0.0)
      {
        continue;
      }
      const auto normal = vm::vec2d{e.y(), -e.x()} / len;
      shrink[k] = edgeShrink(
        grid, xy[k], xy[(k + 1) % xy.size()], sideReach(normal, box), zlo, zhi, taken, nullptr);
    }
    auto outline = shrinkOutline(xy, shrink);
    if (outline.size() < 3 || width(outline) < MinWidth)
    {
      leftOut.push_back(info);
      return;
    }

    auto brush = prism(map, outline, bottomAt, [&](const vm::vec2d&) { return top; }, plan.material);
    if (brush.is_error())
    {
      plan.warnings.push_back(AasPlanNote{
        fmt::format("Area {}: no brush ({}); left out", a, resultError(brush)),
        toF(vm::vec3d{c.x(), c.y(), info->plane.zAt(c)})});
      return;
    }
    plan.brushes.push_back(std::move(brush).value());
    lowest = std::min(lowest, floorLo - groundOffset);
    highest = std::max(highest, top);

    // what the compiler removes: the outline grown by the box, at the floor
    const auto removed = addRemoval(outline, zlo, zhi);
    auto drawn = std::vector<vm::vec3f>{};
    for (const auto& v : removed)
    {
      drawn.push_back(toF(vm::vec3d{v.x(), v.y(), info->plane.zAt(v)}));
    }
    plan.predictedFloors.push_back(std::move(drawn));
  };

  // Phase 2C H4 fix 1 (Opus A F3, Fable M-F2): one prism over a group of selected floors: the
  // convex hull of their outlines, drawn in by the box's reach where another area lies across,
  // a flat bottom under the group's lowest ground, its top at the lowest ceiling over the
  // floors. Not when the hull takes a floor that is not selected in the band the brush removes
  // (another level under or over it, a floor the selection goes round), when the ceiling over
  // the group is uneven by the box's height, or when no brush fits: false, nothing planned
  const auto planGroup = [&](const std::vector<const FloorInfo*>& group) {
    auto points = Poly2{};
    auto groundLow = Inf;
    auto floorHi = -Inf;
    auto ceiling = Ceiling{};
    for (const auto* info : group)
    {
      for (const auto& v : info->xy)
      {
        points.push_back(v);
        groundLow = std::min(groundLow, info->plane.zAt(v) - liftOverFace(info->plane.n, box));
        floorHi = std::max(floorHi, info->plane.zAt(v));
      }
      addCeiling(*info, ceiling);
    }
    const auto hull = convexHull(points);
    if (hull.size() < 3 || width(hull) < MinWidth)
    {
      return false;
    }
    const auto top = std::isfinite(ceiling.lo) ? ceiling.lo : openTop(floorHi);
    if (top <= floorHi + 1.0 || (std::isfinite(ceiling.hi) && ceiling.hi - top >= boxHeight))
    {
      return false;
    }
    const auto bottom = groundLow - DeleteSink;
    const auto zlo = bottom - boxHeight - 1.0;
    const auto zhi = top + 1.0;
    auto hullBox = vm::bbox2d{hull.front(), hull.front()};
    for (const auto& v : hull)
    {
      hullBox = vm::merge(hullBox, v);
    }
    auto takes = false;
    grid.touching(hullBox, [&](const FloorInfo& other) {
      if (takes || taken(other.area))
      {
        return;
      }
      // the part of the floor under the hull (an edge shared with it is no part)
      auto part = other.xy;
      for (size_t k = 0; k < hull.size() && part.size() >= 3; ++k)
      {
        const auto e = hull[(k + 1) % hull.size()] - hull[k];
        const auto len = vm::length(e);
        if (len <= 0.0)
        {
          continue;
        }
        const auto normal = vm::vec2d{e.y(), -e.x()} / len;
        part = clip(part, normal, vm::dot(normal, hull[k]) - 0.25);
      }
      if (part.size() < 3 || std::abs(signedArea(part)) < 1.0)
      {
        return;
      }
      const auto z = other.plane.zAt(centroid(part));
      takes = z >= zlo && z <= zhi;
    });
    if (takes)
    {
      return false;
    }
    auto shrink = std::vector<double>(hull.size(), 0.0);
    for (size_t k = 0; k < hull.size(); ++k)
    {
      const auto e = hull[(k + 1) % hull.size()] - hull[k];
      const auto len = vm::length(e);
      if (len <= 0.0)
      {
        continue;
      }
      const auto normal = vm::vec2d{e.y(), -e.x()} / len;
      shrink[k] = edgeShrink(
        grid, hull[k], hull[(k + 1) % hull.size()], sideReach(normal, box), zlo, zhi, taken, nullptr);
    }
    const auto outline = shrinkOutline(hull, shrink);
    if (outline.size() < 3 || width(outline) < MinWidth)
    {
      return false;
    }
    auto brush = prism(
      map,
      outline,
      [&](const vm::vec2d&) { return bottom; },
      [&](const vm::vec2d&) { return top; },
      plan.material);
    if (brush.is_error())
    {
      return false;
    }
    plan.brushes.push_back(std::move(brush).value());
    lowest = std::min(lowest, bottom);
    highest = std::max(highest, top);
    const auto removed = addRemoval(outline, zlo, zhi);
    // the predicted floors: the group's floors where the grown outline reaches them
    for (const auto* info : group)
    {
      const auto part = intersectConvex(info->xy, removed);
      if (part.size() >= 3)
      {
        auto drawn = std::vector<vm::vec3f>{};
        for (const auto& v : part)
        {
          drawn.push_back(toF(vm::vec3d{v.x(), v.y(), info->plane.zAt(v)}));
        }
        plan.predictedFloors.push_back(std::move(drawn));
      }
    }
    return true;
  };

  // the selected floors
  auto floors = std::vector<const FloorInfo*>{};
  for (const auto a : plan.areas)
  {
    const auto& area = overlay.areas[a];
    for (uint32_t f = area.firstFloor; f < area.firstFloor + area.floorCount; ++f)
    {
      if (const auto* info = grid.byFloor(f))
      {
        plan.selectedFloor += info->xyArea;
        checkGround(plan, solids, *info, box);
        floors.push_back(info);
      }
    }
  }

  // Phase 2C H4 fix 1: the groups of adjacent floors (a point just past an edge of one lies in
  // another within the box's height); a group whose hull would take a floor not selected is
  // split in two across its longer extent until it fits, a single floor gets round 1's prism
  const auto groupsOf = [&](const std::vector<const FloorInfo*>& set) {
    auto parent = std::vector<size_t>(set.size());
    std::iota(parent.begin(), parent.end(), size_t(0));
    const auto find = [&](size_t i) {
      while (parent[i] != i)
      {
        parent[i] = parent[parent[i]];
        i = parent[i];
      }
      return i;
    };
    auto index = std::unordered_map<uint32_t, size_t>{};
    for (size_t i = 0; i < set.size(); ++i)
    {
      index.emplace(set[i]->floor, i);
    }
    for (size_t i = 0; i < set.size(); ++i)
    {
      const auto& xy = set[i]->xy;
      for (size_t k = 0; k < xy.size(); ++k)
      {
        const auto e = xy[(k + 1) % xy.size()] - xy[k];
        const auto len = vm::length(e);
        if (len <= 0.0)
        {
          continue;
        }
        const auto normal = vm::vec2d{e.y(), -e.x()} / len;
        for (const auto t : {0.1, 0.5, 0.9})
        {
          const auto z = set[i]->plane.zAt(xy[k] + e * t);
          grid.at(
            xy[k] + e * t + normal * 0.25,
            z - boxHeight,
            z + boxHeight,
            0.01,
            [&](const FloorInfo& other, double) {
              const auto it = index.find(other.floor);
              if (it != index.end())
              {
                parent[find(i)] = find(it->second);
              }
            });
        }
      }
    }
    auto byRoot = std::unordered_map<size_t, size_t>{};
    auto groups = std::vector<std::vector<const FloorInfo*>>{};
    for (size_t i = 0; i < set.size(); ++i)
    {
      const auto [it, added] = byRoot.emplace(find(i), groups.size());
      if (added)
      {
        groups.emplace_back();
      }
      groups[it->second].push_back(set[i]);
    }
    return groups;
  };
  auto pending = groupsOf(floors);
  while (!pending.empty())
  {
    auto group = std::move(pending.back());
    pending.pop_back();
    if (group.size() == 1)
    {
      planFloor(group.front());
      continue;
    }
    if (planGroup(group))
    {
      continue;
    }
    // split across the longer extent of the floors' centres, between two different centres
    // nearest the middle (floors in one row or column stay together)
    auto lo = vm::vec2d{Inf, Inf};
    auto hi = vm::vec2d{-Inf, -Inf};
    for (const auto* info : group)
    {
      const auto c = centroid(info->xy);
      lo = vm::min(lo, c);
      hi = vm::max(hi, c);
    }
    auto half = size_t(0);
    for (const auto axis : hi.x() - lo.x() >= hi.y() - lo.y() ? std::array<size_t, 2>{0, 1}
                                                                 : std::array<size_t, 2>{1, 0})
    {
      std::sort(group.begin(), group.end(), [&](const FloorInfo* l, const FloorInfo* r) {
        const auto cl = centroid(l->xy)[axis];
        const auto cr = centroid(r->xy)[axis];
        return cl < cr || (cl == cr && l->floor < r->floor);
      });
      for (size_t i = 1; i < group.size(); ++i)
      {
        const auto gap = centroid(group[i]->xy)[axis] - centroid(group[i - 1]->xy)[axis];
        const auto distance = [&](const size_t k) {
          return k > group.size() / 2 ? k - group.size() / 2 : group.size() / 2 - k;
        };
        if (gap > 0.5 && (half == 0 || distance(i) < distance(half)))
        {
          half = i;
        }
      }
      if (half != 0)
      {
        break;
      }
    }
    if (half == 0)
    {
      half = group.size() / 2;
    }
    for (auto&& part : {
           std::vector<const FloorInfo*>(group.begin(), group.begin() + long(half)),
           std::vector<const FloorInfo*>(group.begin() + long(half), group.end())})
    {
      for (auto& g : groupsOf(part))
      {
        pending.push_back(std::move(g));
      }
    }
  }

  // a floor too narrow for a brush of its own (an overhang strip at a brush's edge, a sliver
  // between other areas) goes with the brushes of its selected neighbours when they reach
  // over it; otherwise it stays, and the plan says so (Phase 2C H4 fix 1, Opus A F9: once an
  // area)
  for (const auto* info : leftOut)
  {
    const auto z = info->plane.zAt(centroid(info->xy));
    auto covered = 0.0;
    for (const auto& removal : removals)
    {
      if (
        z >= removal.zlo && z <= removal.zhi && removal.box.min.x() <= info->box.max.x()
        && removal.box.max.x() >= info->box.min.x() && removal.box.min.y() <= info->box.max.y()
        && removal.box.max.y() >= info->box.min.y())
      {
        covered += overlapArea(info->xy, removal.removed);
      }
    }
    if (covered >= 0.99 * info->xyArea - 1.0)
    {
      continue;
    }
    if (std::find(plan.staying.begin(), plan.staying.end(), info->area) != plan.staying.end())
    {
      continue;
    }
    plan.staying.push_back(info->area);
    ++narrow;
    const auto c = centroid(info->xy);
    lastNarrow = toF(vm::vec3d{c.x(), c.y(), info->plane.zAt(c)});
    if (narrow <= 8)
    {
      plan.warnings.push_back(AasPlanNote{
        fmt::format(
          "Area {} stays: its floor ({:.0f} u across) is narrower than the box where areas "
          "not selected (or a floor below) lie beside it, so a brush of its own would take "
          "floor from them; select its neighbours too",
          info->area,
          width(info->xy)),
        lastNarrow});
    }
  }
  if (narrow > 8)
  {
    plan.warnings.push_back(AasPlanNote{
      fmt::format("{} more areas with a floor too narrow for a brush stay", narrow - 8),
      lastNarrow});
  }
  if (uneven > 8)
  {
    plan.warnings.push_back(AasPlanNote{
      fmt::format("{} more floors have an uneven ceiling", uneven - 8), lastUneven});
  }
  if (plan.brushes.empty())
  {
    plan.refusal = plan.warnings.empty()
                     ? std::string{"No floor of the selection can take a brush"}
                     : "No floor of the selection can take a brush: " + plan.warnings.front().text;
    if (!plan.warnings.empty())
    {
      plan.refusalPlace = plan.warnings.front().place;
    }
    return plan;
  }
  // Phase 2C H4 fix 1: the selected floor the brushes remove (their grown outlines over it, in
  // their bands) and the floor left
  for (const auto* info : floors)
  {
    const auto z = info->plane.zAt(centroid(info->xy));
    auto pieces = std::vector<Poly2>{info->xy};
    for (const auto& removal : removals)
    {
      if (
        !pieces.empty() && z >= removal.zlo && z <= removal.zhi
        && removal.box.min.x() <= info->box.max.x() && removal.box.max.x() >= info->box.min.x()
        && removal.box.min.y() <= info->box.max.y() && removal.box.max.y() >= info->box.min.y())
      {
        pieces = subtractConvex(pieces, removal.removed);
      }
    }
    for (const auto& piece : pieces)
    {
      plan.leftFloor += std::abs(signedArea(piece));
    }
  }
  plan.leftFloor = std::min(plan.leftFloor, plan.selectedFloor);
  plan.removedFloor = plan.selectedFloor - plan.leftFloor;
  for (const auto& [area, lost] : neighbourLoss)
  {
    plan.neighbours.push_back(area);
    plan.neighbourFloor += std::min(lost, areaFloor(overlay, area));
  }
  std::sort(plan.neighbours.begin(), plan.neighbours.end());
  plan.neighbourAreas = plan.neighbours.size();
  std::sort(plan.staying.begin(), plan.staying.end());
  plan.staying.erase(std::unique(plan.staying.begin(), plan.staying.end()), plan.staying.end());
  // Phase 2C H4 fix 1 (Fable M-F2): for a large region one box drawn by hand serves better;
  // the first warning (planner B: the panel lists the first few). H4 fix 2 (Opus C C4): only for
  // a compact region, whose selected floor is at least AasDeleteCompactShare of the type's floor
  // in its bounding rectangle at its heights (walls and holes in the rectangle do not count
  // against one box over it, a floor not selected does: the box would take it); a scattered
  // selection, which one box cannot serve, gets none. What the box still wins (Opus C's table):
  // a smaller map, and fewer areas over a large region
  if (plan.brushes.size() > AasDeleteManyBrushes)
  {
    auto rect = floors.front()->box;
    auto zlo = Inf;
    auto zhi = -Inf;
    for (const auto* info : floors)
    {
      rect = vm::merge(rect, info->box);
      for (const auto& v : info->xy)
      {
        zlo = std::min(zlo, info->plane.zAt(v));
        zhi = std::max(zhi, info->plane.zAt(v));
      }
    }
    zlo -= boxHeight;
    zhi += boxHeight;
    const auto rectangle = Poly2{
      rect.min, vm::vec2d{rect.max.x(), rect.min.y()}, rect.max, vm::vec2d{rect.min.x(), rect.max.y()}};
    auto otherFloor = 0.0;
    for (const auto& other : grid.floors())
    {
      if (
        taken(other.area) || other.box.max.x() <= rect.min.x() || other.box.min.x() >= rect.max.x()
        || other.box.max.y() <= rect.min.y() || other.box.min.y() >= rect.max.y())
      {
        continue;
      }
      const auto z = other.plane.zAt(centroid(other.xy));
      if (z >= zlo && z <= zhi)
      {
        otherFloor += overlapArea(other.xy, rectangle);
      }
    }
    const auto share = plan.selectedFloor / std::max(1.0, plan.selectedFloor + otherFloor);
    if (share >= AasDeleteCompactShare)
    {
      const auto c = (rect.min + rect.max) * 0.5;
      plan.warnings.insert(plan.warnings.begin(), AasPlanNote{
        fmt::format(
          "{} brushes over a compact region ({:.0f} % of the floor in its rectangle selected): one "
          "func_aas_solid box drawn over it by hand (aas_types {}) makes a smaller map and, over a "
          "large region, fewer areas; these brushes leave less of the selected floor and take "
          "less from the areas beside it",
          plan.brushes.size(),
          100.0 * share,
          overlay.type),
        toF(vm::vec3d{c.x(), c.y(), std::isfinite(lowest) ? lowest : 0.0})});
    }
  }
  // Phase 2C H4 fix 1 (planner B's request 2): the brushes must not enclose the entities the
  // compiler starts the type from: with none left the next compile drops the type (and its
  // overlay); one enclosed stands on no area. The first warning. H4 fix 2 (Opus C C3): the seeds
  // as the compiler reads them (aasFloodSeeds), kept with the plan for the panel; an aas_seed
  // keeps the type only in a compile that names its types
  {
    const auto seeds = aasFloodSeeds(map, overlay.type);
    plan.floodSeeds = seeds;
    auto enclosed = std::vector<const AasFloodSeed*>{};
    auto namedOnly = size_t(0);
    auto namedOnlyEnclosed = size_t(0);
    const AasFloodSeed* firstRead = nullptr; // the first enclosed seed a full compile reads
    for (const auto& seed : seeds)
    {
      namedOnly += seed.namedTypesOnly ? 1 : 0;
      const auto p = vm::vec2d{seed.origin.x(), seed.origin.y()};
      for (const auto& removal : removals)
      {
        if (
          seed.origin.z() >= removal.zlo && seed.origin.z() <= removal.zhi
          && p.x() >= removal.box.min.x() && p.x() <= removal.box.max.x()
          && p.y() >= removal.box.min.y() && p.y() <= removal.box.max.y()
          && insideCcw(removal.removed, p, 0.0))
        {
          enclosed.push_back(&seed);
          namedOnlyEnclosed += seed.namedTypesOnly ? 1 : 0;
          if (!seed.namedTypesOnly && !firstRead)
          {
            firstRead = &seed;
          }
          break;
        }
      }
    }
    // every seed a full compile reads is enclosed; only an aas_seed is left outside
    const auto fullDrops = enclosed.size() < seeds.size() && seeds.size() > namedOnly
                           && enclosed.size() - namedOnlyEnclosed == seeds.size() - namedOnly;
    if (fullDrops)
    {
      plan.warnings.insert(
        plan.warnings.begin(),
        AasPlanNote{
          fmt::format(
            "The brushes enclose every entity the compiler starts {} from in a full compile ({}: "
            "{} at {}); only an aas_seed is left outside them, which only a compile of named "
            "types reads (-aasType: the one-type AAS preview): dmap and the all-types preview "
            "would drop {} with its overlay; keep one of them outside",
            overlay.type,
            seeds.size() - namedOnly,
            firstRead->classname,
            describe(firstRead->origin),
            overlay.type),
          toF(firstRead->origin)});
    }
    else if (!enclosed.empty())
    {
      const auto& first = *enclosed.front();
      plan.warnings.insert(
        plan.warnings.begin(),
        AasPlanNote{
          enclosed.size() == seeds.size()
            ? fmt::format(
                "The brushes enclose every entity the compiler starts {} from ({}: {} at {}): "
                "the next compile would find none inside the map and drop {} with its overlay; "
                "keep one of them outside",
                overlay.type,
                seeds.size(),
                first.classname,
                describe(first.origin),
                overlay.type)
            : fmt::format(
                "The brushes enclose {} of the {} entities the compiler starts {} from ({} at "
                "{}): they will stand on no area",
                enclosed.size(),
                seeds.size(),
                overlay.type,
                first.classname,
                describe(first.origin)),
          toF(first.origin)});
    }
  }
  otherTypesEffect(plan, overlay, others, outlines, lowest, highest);
  return plan;
}

// ---- Merge -------------------------------------------------------------------------------

AasEditPlan planAasMerge(
  const Map& map,
  const AasOverlay& overlay,
  const std::vector<uint32_t>& selected,
  const AasEditOptions& options,
  const std::vector<AasOtherType>& others)
{
  auto plan = AasEditPlan{};
  plan.kind = AasEditKind::Merge;
  plan.type = overlay.type;
  plan.material = AasMonsterClipMaterial;
  plan.groupName = fmt::format("AAS ramp {}", overlay.type);
  plan.areas = validAreas(overlay, selected);
  if (plan.areas.size() < 2)
  {
    plan.refusal = "Select two or more AAS areas with a floor for a ramp";
    return plan;
  }
  if (overlay.refused)
  {
    plan.refusal = "The compiler refused this type: compile it again first";
    return plan;
  }
  const auto& box = overlay.box;
  const auto boxHeight = double(box.max.z());
  const auto step = double(overlay.stepHeight);
  const auto refusalHeight = options.liftRefusal >= 0.0f ? double(options.liftRefusal) : step;

  auto region = std::optional<vm::bbox2d>{};
  for (const auto a : plan.areas)
  {
    const auto& area = overlay.areas[a];
    for (uint32_t f = area.firstFloor; f < area.firstFloor + area.floorCount; ++f)
    {
      for (const auto& v : toXY(floorPolygon(overlay, f)))
      {
        region = region ? vm::merge(*region, v) : vm::bbox2d{v, v};
      }
    }
  }
  const auto margin = 260.0;
  const auto grid = FloorGrid{
    overlay,
    vm::bbox2d{region->min - vm::vec2d{margin, margin}, region->max + vm::vec2d{margin, margin}}};
  const auto solids = SolidGrid{
    map,
    overlay.type,
    vm::bbox2d{region->min - vm::vec2d{margin, margin}, region->max + vm::vec2d{margin, margin}}};

  // the selected floors
  auto floors = std::vector<const FloorInfo*>{};
  for (const auto a : plan.areas)
  {
    const auto& area = overlay.areas[a];
    for (uint32_t f = area.firstFloor; f < area.firstFloor + area.floorCount; ++f)
    {
      if (const auto* info = grid.byFloor(f))
      {
        floors.push_back(info);
        plan.selectedFloor += info->xyArea;
        checkGround(plan, solids, *info, box);
      }
    }
  }

  // one connected group: floors joined where a point just past an edge of one lies in another
  // within a step in height (or the refusal height, when it is higher)
  const auto joinHeight = std::max(step, refusalHeight);
  {
    auto parent = std::vector<size_t>(floors.size());
    std::iota(parent.begin(), parent.end(), size_t(0));
    const auto find = [&](size_t i) {
      while (parent[i] != i)
      {
        parent[i] = parent[parent[i]];
        i = parent[i];
      }
      return i;
    };
    auto index = std::unordered_map<uint32_t, size_t>{};
    for (size_t i = 0; i < floors.size(); ++i)
    {
      index.emplace(floors[i]->floor, i);
    }
    for (size_t i = 0; i < floors.size(); ++i)
    {
      const auto& xy = floors[i]->xy;
      for (size_t k = 0; k < xy.size(); ++k)
      {
        const auto e = xy[(k + 1) % xy.size()] - xy[k];
        const auto len = vm::length(e);
        if (len <= 0.0)
        {
          continue;
        }
        const auto normal = vm::vec2d{e.y(), -e.x()} / len;
        for (const auto t : {0.1, 0.5, 0.9})
        {
          const auto p = xy[k] + e * t + normal * 0.25;
          const auto z = floors[i]->plane.zAt(xy[k] + e * t);
          grid.at(p, z - joinHeight - 1.0, z + joinHeight + 1.0, 0.01, [&](const FloorInfo& other, double) {
            const auto it = index.find(other.floor);
            if (it != index.end())
            {
              parent[find(i)] = find(it->second);
            }
          });
        }
      }
    }
    auto groups = size_t(0);
    auto second = std::optional<size_t>{};
    for (size_t i = 0; i < floors.size(); ++i)
    {
      if (find(i) == i)
      {
        ++groups;
        if (groups == 2)
        {
          second = i;
        }
      }
    }
    if (groups > 1)
    {
      const auto c = centroid(floors[*second]->xy);
      plan.refusal = fmt::format(
        "The selected floors are {} groups that do not touch: make a ramp over each group on "
        "its own",
        groups);
      plan.refusalPlace = toF(vm::vec3d{c.x(), c.y(), floors[*second]->plane.zAt(c)});
      return plan;
    }
  }

  // the hull and the floors' points
  auto points = Poly2{};
  auto points3 = std::vector<vm::vec3d>{};
  for (const auto* info : floors)
  {
    for (const auto& v : info->xy)
    {
      points.push_back(v);
      points3.emplace_back(v.x(), v.y(), info->plane.zAt(v));
    }
  }
  const auto hull = convexHull(points);
  if (hull.size() < 3 || width(hull) < MinWidth)
  {
    plan.refusal = "The selected floors have no area for a ramp";
    return plan;
  }
  auto hullBox = vm::bbox2d{hull.front(), hull.front()};
  for (const auto& v : hull)
  {
    hullBox = vm::merge(hullBox, v);
  }

  auto lowest = Inf;
  auto highest = -Inf;
  for (const auto& p : points3)
  {
    lowest = std::min(lowest, p.z());
    highest = std::max(highest, p.z());
  }

  // other floors under the hull: of the same level they are taken into the merge, of
  // another level below the clip or within reach above its top they refuse it
  auto inHull = std::vector<const FloorInfo*>{};
  // Phase 2C H4 fix 1 (Opus A F7): the part of each under the hull
  auto inHullParts = std::vector<Poly2>{};
  {
    auto refusedAt = std::optional<vm::vec3d>{};
    auto refusedWhy = std::string{};
    grid.touching(hullBox, [&](const FloorInfo& other) {
      if (std::binary_search(plan.areas.begin(), plan.areas.end(), other.area) || refusedAt)
      {
        return;
      }
      // the part of the floor under the hull
      auto part = other.xy;
      for (size_t k = 0; k < hull.size() && part.size() >= 3; ++k)
      {
        const auto e = hull[(k + 1) % hull.size()] - hull[k];
        const auto len = vm::length(e);
        if (len <= 0.0)
        {
          continue;
        }
        const auto normal = vm::vec2d{e.y(), -e.x()} / len;
        part = clip(part, normal, vm::dot(normal, hull[k]) - 0.25);
      }
      if (part.size() < 3 || std::abs(signedArea(part)) < 1.0)
      {
        return;
      }
      const auto c = centroid(part);
      const auto z = other.plane.zAt(c);
      if (z >= lowest - step - 1.0 && z <= highest + step + 1.0)
      {
        inHull.push_back(&other);
        inHullParts.push_back(part);
      }
      else if (z < lowest - step - 1.0 && z > lowest - MergeSink - boxHeight - 2.0 * step)
      {
        refusedAt = vm::vec3d{c.x(), c.y(), z};
        refusedWhy = fmt::format(
          "Area {} lies under the hull {:.0f} u below the selected floors: the ramp would "
          "remove it; leave out the floors over it",
          other.area,
          lowest - z);
      }
      else if (z > highest + step + 1.0 && z < highest + boxHeight + step)
      {
        refusedAt = vm::vec3d{c.x(), c.y(), z};
        refusedWhy = fmt::format(
          "Area {} lies over the hull {:.0f} u above the selected floors: the ramp's floor "
          "would have no headroom there; leave out the floors under it",
          other.area,
          z - highest);
      }
    });
    if (refusedAt)
    {
      plan.refusal = refusedWhy;
      plan.refusalPlace = toF(*refusedAt);
      return plan;
    }
  }
  for (size_t i = 0; i < inHull.size(); ++i)
  {
    for (const auto& v : inHullParts[i])
    {
      points3.emplace_back(v.x(), v.y(), inHull[i]->plane.zAt(v));
    }
  }

  // the new floor: flat at the highest point, or a fitted walkable plane over every point
  // when it lifts less
  auto floorPlane = Plane{vm::vec3d{0, 0, 1}, -Inf};
  for (const auto& p : points3)
  {
    floorPlane.d = std::max(floorPlane.d, p.z());
  }
  const auto liftOf = [&](const Plane& plane, vm::vec3d* where) {
    auto lift = 0.0;
    for (const auto& p : points3)
    {
      const auto l = plane.zAt(vm::vec2d{p.x(), p.y()}) - p.z();
      if (l > lift || (where && l == lift && lift == 0.0))
      {
        lift = l;
        if (where)
        {
          *where = p;
        }
      }
    }
    return lift;
  };
  {
    // least squares z = a x + b y + c over the points, about their mean
    auto mean = vm::vec3d{0, 0, 0};
    for (const auto& p : points3)
    {
      mean = mean + p;
    }
    mean = mean / double(points3.size());
    auto sxx = 0.0, sxy = 0.0, syy = 0.0, sxz = 0.0, syz = 0.0;
    for (const auto& p : points3)
    {
      const auto q = p - mean;
      sxx += q.x() * q.x();
      sxy += q.x() * q.y();
      syy += q.y() * q.y();
      sxz += q.x() * q.z();
      syz += q.y() * q.z();
    }
    const auto det = sxx * syy - sxy * sxy;
    if (std::abs(det) > 1e-6)
    {
      const auto ga = (sxz * syy - syz * sxy) / det;
      const auto gb = (sxx * syz - sxy * sxz) / det;
      auto n = vm::normalize(vm::vec3d{-ga, -gb, 1.0});
      if (n.z() >= MinFloorCos)
      {
        // through the mean, then up to the highest point above it
        auto fitted = Plane{n, vm::dot(n, mean)};
        auto rise = 0.0;
        for (const auto& p : points3)
        {
          rise = std::max(rise, p.z() - fitted.zAt(vm::vec2d{p.x(), p.y()}));
        }
        fitted.d += rise * n.z();
        if (liftOf(fitted, nullptr) < liftOf(floorPlane, nullptr) - 1.0)
        {
          floorPlane = fitted;
        }
      }
    }
  }
  auto liftAt = vm::vec3d{};
  plan.lift = float(liftOf(floorPlane, &liftAt));
  plan.liftPlace = toF(liftAt);
  if (double(plan.lift) > refusalHeight)
  {
    plan.refusal = fmt::format(
      "The floors lie {:.0f} u apart in height under one walkable plane (more than {:.0f} u): "
      "a ramp over them would lift monsters {:.0f} u at {}",
      plan.lift,
      refusalHeight,
      plan.lift,
      describe(liftAt));
    plan.refusalPlace = plan.liftPlace;
    return plan;
  }
  if (double(plan.lift) > double(options.liftWarning))
  {
    // Phase 2C H4 fix 1: the user's text (Opus A's game run: leg IK reaches the ground)
    plan.warnings.push_back(AasPlanNote{
      fmt::format(
        "The ramp lifts monsters {:.0f} u above the floor at {} (more than {:.0f} u): monsters "
        "with leg IK keep their feet on the visible ground up to about 24 u while their "
        "collision box rides on the ramp; monsters without leg IK (maggot, wraith, pinky) stand "
        "on the ramp, floating {:.0f} u",
        plan.lift,
        describe(liftAt),
        options.liftWarning,
        plan.lift),
      plan.liftPlace});
  }

  // the outline: the hull drawn in by the box's reach where an area not merged lies across
  auto taken = std::vector<uint32_t>{plan.areas};
  for (const auto* other : inHull)
  {
    taken.push_back(other->area);
  }
  std::sort(taken.begin(), taken.end());
  taken.erase(std::unique(taken.begin(), taken.end()), taken.end());
  const auto isTaken = [&](const uint32_t a) {
    return std::binary_search(taken.begin(), taken.end(), a);
  };
  auto groundLow = Inf;
  for (const auto* info : floors)
  {
    for (const auto& v : info->xy)
    {
      groundLow = std::min(groundLow, info->plane.zAt(v) - liftOverFace(info->plane.n, box));
    }
  }
  for (const auto* info : inHull)
  {
    const auto c = centroid(info->xy);
    groundLow = std::min(groundLow, info->plane.zAt(c) - liftOverFace(info->plane.n, box));
  }
  const auto bottom = groundLow - MergeSink;
  auto topMax = -Inf;
  for (const auto& v : hull)
  {
    topMax = std::max(topMax, floorPlane.zAt(v));
  }
  const auto zlo = bottom - boxHeight - 1.0;
  const auto zhi = topMax + 1.0;
  auto shrink = std::vector<double>(hull.size(), 0.0);
  auto across = std::vector<uint32_t>{};
  for (size_t k = 0; k < hull.size(); ++k)
  {
    const auto e = hull[(k + 1) % hull.size()] - hull[k];
    const auto len = vm::length(e);
    if (len <= 0.0)
    {
      continue;
    }
    const auto normal = vm::vec2d{e.y(), -e.x()} / len;
    shrink[k] = edgeShrink(
      grid, hull[k], hull[(k + 1) % hull.size()], sideReach(normal, box), zlo, zhi, isTaken, &across);
  }
  // H4 review (Opus A): the ground under the plan, below which a floor is over a drop (a ledge,
  // a hole) rather than over a step
  const auto dropBelow = [&](const vm::vec2d& p) {
    return floorPlane.zAt(p) - double(plan.lift) - step - 1.0;
  };
  // an edge whose floor overhangs a drop deeper than the band (no ground within a step under
  // the hull just inside the edge: a ledge, a balcony, a cliff) is drawn in by the reach, as
  // against a floor across: left on the edge, the clip stood out over the drop by the reach
  // and its floor by twice the reach. Phase 2C H4 fix 1: over terrain too; a floor on a slope
  // stands above the ground under its edge by its box's lift (liftOverFace), so that much is
  // allowed below the band (the slope of the floor holding the point, else the steepest)
  auto steepest = 0.0;
  for (const auto* info : floors)
  {
    steepest = std::max(steepest, liftOverFace(info->plane.n, box));
  }
  const auto slopeAllowance = [&](const vm::vec2d& p) {
    auto allowance = -1.0;
    grid.at(p, -Inf, Inf, 0.0, [&](const FloorInfo& info, double) {
      if (isTaken(info.area))
      {
        allowance = std::max(allowance, liftOverFace(info.plane.n, box));
      }
    });
    return allowance >= 0.0 ? allowance : steepest;
  };
  for (size_t k = 0; k < hull.size(); ++k)
  {
    const auto e = hull[(k + 1) % hull.size()] - hull[k];
    const auto len = vm::length(e);
    if (shrink[k] > 0.0 || len <= 0.0)
    {
      continue;
    }
    const auto normal = vm::vec2d{e.y(), -e.x()} / len;
    const auto steps = std::max(size_t(2), size_t(std::ceil(len / 16.0)) + 1);
    for (size_t i = 0; i < steps; ++i)
    {
      const auto t = double(i) / double(steps - 1);
      const auto along = std::clamp(t * len, std::min(1.0, len / 2), len - std::min(1.0, len / 2));
      const auto p = hull[k] + e / len * along - normal * 1.0;
      const auto ground = solids.ground(p, floorPlane.zAt(p) + 1.0);
      if (ground < dropBelow(p) && ground < dropBelow(p) - slopeAllowance(p))
      {
        shrink[k] = sideReach(normal, box);
        break;
      }
    }
  }
  const auto outline = shrinkOutline(hull, shrink);
  if (outline.size() < 3 || width(outline) < MinWidth)
  {
    const auto c = centroid(hull);
    plan.refusal = fmt::format(
      "The selection ({:.0f} u across) is narrower than the box between areas not selected: "
      "a ramp would lift floor of theirs; select them too",
      width(hull));
    plan.refusalPlace = toF(vm::vec3d{c.x(), c.y(), floorPlane.zAt(c)});
    return plan;
  }

  // the clip's top: the floor plane lowered by the box's lift on its slope, so that the
  // expanded top is the floor plane
  const auto topLowering = liftOverFace(floorPlane.n, box);
  const auto topAt = [&](const vm::vec2d& p) { return floorPlane.zAt(p) - topLowering; };
  for (const auto& v : outline)
  {
    if (topAt(v) <= bottom + 1.0)
    {
      plan.refusal = "The ramp would have no height: the map changed since the compile";
      plan.refusalPlace = toF(vm::vec3d{v.x(), v.y(), floorPlane.zAt(v)});
      return plan;
    }
  }
  // H4 review (Opus A): a drop under the outline that no floor of the merge covers (a hole or a
  // gap the selected floors surround, deeper than the band the floors under the hull are read
  // in) would be bridged by the clip and sealed: refused. Phase 2C H4 fix 1: over terrain too;
  // the ground is where the type's box stands (a hole narrower than the box is none to the
  // compiler, and on a slope the box stands on its high side); a large hull probes coarser
  {
    auto lo = vm::vec2d{Inf, Inf};
    auto hi = vm::vec2d{-Inf, -Inf};
    for (const auto& v : outline)
    {
      lo = vm::min(lo, v);
      hi = vm::max(hi, v);
    }
    // H4 fix 2 (Opus C): never farther apart than the box is wide (at the cap they lay up to 64
    // u apart, and a hole 49 to 112 u wide could lie between them), and the refusal names the
    // deepest drop found, not the first
    const auto boxWidth =
      std::min(double(box.max.x() - box.min.x()), double(box.max.y() - box.min.y()));
    const auto spacing = std::min(
      boxWidth,
      std::max(16.0, std::sqrt((hi.x() - lo.x()) * (hi.y() - lo.y()) / double(MaxDropProbes))));
    auto deepest = -Inf;
    auto deepestAt = vm::vec2d{};
    auto deepestGround = -Inf;
    for (auto x = lo.x() + spacing / 2; x < hi.x(); x += spacing)
    {
      for (auto y = lo.y() + spacing / 2; y < hi.y(); y += spacing)
      {
        const auto p = vm::vec2d{x, y};
        if (!insideCcw(outline, p, -1.0))
        {
          continue;
        }
        auto covered = false;
        grid.at(p, -Inf, Inf, 0.0, [&](const FloorInfo& info, double) {
          covered = covered || isTaken(info.area);
        });
        if (covered)
        {
          continue;
        }
        auto ground = solids.ground(p, floorPlane.zAt(p) + 1.0);
        if (ground < dropBelow(p))
        {
          ground = solids.standGround(p, floorPlane.zAt(p) + 1.0, box);
        }
        if (ground < dropBelow(p) && floorPlane.zAt(p) - ground > deepest)
        {
          deepest = floorPlane.zAt(p) - ground;
          deepestAt = p;
          deepestGround = ground;
        }
      }
    }
    if (deepest > -Inf)
    {
      const auto at = vm::vec3d{deepestAt.x(), deepestAt.y(), floorPlane.zAt(deepestAt)};
      plan.refusal = fmt::format(
        "The ramp would bridge a drop at {} ({:.0f} u under its floor) that the selected "
        "floors surround: make a ramp on each side of it on its own",
        describe(at),
        std::isfinite(deepestGround) ? at.z() - deepestGround : Inf);
      plan.refusalPlace = toF(at);
      return plan;
    }
  }
  // a clip whose top is the top of the brushes already under it everywhere changes nothing:
  // such floors are split by cuts a clip does not remove (an overhang strip at the brush's
  // edge, a grid or midsplit cut, another brush's plane); H4 review (Opus A): not when the
  // plan lifts a floor (a dip the samples miss)
  if (double(plan.lift) <= 0.5)
  {
    const auto oc = centroid(outline);
    auto samples = Poly2{oc};
    for (const auto& v : outline)
    {
      const auto toC = oc - v;
      const auto len = vm::length(toC);
      samples.push_back(len > 2.0 ? v + toC / len * 1.0 : oc);
    }
    if (std::all_of(samples.begin(), samples.end(), [&](const vm::vec2d& sp) {
          return solids.ground(sp, topAt(sp) + 0.5) >= topAt(sp) - 0.5;
        }))
    {
      plan.refusal =
        "The ramp would lie inside the brushes the floors stand on (its top is their top): "
        "it changes nothing. These areas are split by cuts a ramp does not remove (an overhang "
        "strip at a brush's edge, a grid or midsplit cut, another brush's plane: pick an edge "
        "to see which)";
      plan.refusalPlace = toF(vm::vec3d{oc.x(), oc.y(), floorPlane.zAt(oc)});
      return plan;
    }
  }
  auto brush = prism(map, outline, [&](const vm::vec2d&) { return bottom; }, topAt, plan.material);
  if (brush.is_error())
  {
    plan.refusal = "No ramp brush: " + resultError(brush);
    return plan;
  }
  plan.brushes.push_back(std::move(brush).value());

  // the predicted floor: the outline grown by the box, on the floor plane
  auto predicted = std::vector<vm::vec3f>{};
  for (const auto& v : growByBox(outline, box))
  {
    predicted.push_back(toF(vm::vec3d{v.x(), v.y(), floorPlane.zAt(v)}));
  }
  plan.predictedFloors.push_back(std::move(predicted));

  // the neighbours: the areas taken into it, and any area across that the grown outline
  // still reaches (a residue of the edge samples)
  const auto grown = growByBox(outline, box);
  auto loss = std::unordered_map<uint32_t, double>{};
  for (const auto* other : inHull)
  {
    loss[other->area] += other->xyArea;
  }
  auto grownBox = vm::bbox2d{grown.front(), grown.front()};
  for (const auto& v : grown)
  {
    grownBox = vm::merge(grownBox, v);
  }
  grid.touching(grownBox, [&](const FloorInfo& other) {
    if (isTaken(other.area))
    {
      return;
    }
    const auto z = other.plane.zAt(centroid(other.xy));
    if (z < zlo || z > zhi)
    {
      return;
    }
    const auto lost = overlapArea(other.xy, grown);
    if (lost > 1.0)
    {
      loss[other.area] += lost;
    }
  });
  for (const auto& [area, lost] : loss)
  {
    plan.neighbours.push_back(area);
    plan.neighbourFloor += std::min(lost, areaFloor(overlay, area));
  }
  std::sort(plan.neighbours.begin(), plan.neighbours.end());
  plan.neighbourAreas = plan.neighbours.size();
  if (!inHull.empty())
  {
    const auto c = centroid(inHull.front()->xy);
    plan.warnings.push_back(AasPlanNote{
      fmt::format(
        "The hull also takes {} areas you did not select ({:.0f} u^2 of floor)",
        inHull.size(),
        std::accumulate(
          inHull.begin(), inHull.end(), 0.0, [](double s, const FloorInfo* f) {
            return s + f->xyArea;
          })),
      toF(vm::vec3d{c.x(), c.y(), inHull.front()->plane.zAt(c)})});
  }
  otherTypesEffect(plan, overlay, others, {outline}, bottom, topMax);
  return plan;
}

// ---- writing -----------------------------------------------------------------------------

std::optional<std::string> aasEditWriteProblem(const Map& map)
{
  if (map.worldNode().mapFormat() != MapFormat::Doom3_Valve)
  {
    return std::string{"AAS edits are for Doom 3 maps"};
  }
  const auto& parent = parentForNodes(map);
  const auto* layer = dynamic_cast<const LayerNode*>(&parent);
  if (!layer)
  {
    layer = findContainingLayer(const_cast<Node*>(&parent));
  }
  if (layer)
  {
    if (layer->locked())
    {
      return fmt::format("The layer {} is locked: unlock it or make another layer current", layer->name());
    }
    if (layer->hidden())
    {
      return fmt::format("The layer {} is hidden: show it or make another layer current", layer->name());
    }
    if (layer->layer().omitFromExport())
    {
      return fmt::format(
        "The layer {} is left out of the export: the compiler would never see the brushes; "
        "make another layer current",
        layer->name());
    }
  }
  if (parent.locked())
  {
    return std::string{"The open group is locked: close it first"};
  }
  for (const auto& linkId : collectParentLinkedGroupIds(parent))
  {
    if (collectGroupsWithLinkId({&const_cast<Map&>(map).worldNode()}, linkId).size() > 1)
    {
      return std::string{"The open group is linked: its copies would get the brushes too; close it first"};
    }
  }
  return std::nullopt;
}

AasEditWriteResult writeAasEditPlan(
  Map& map, const AasEditPlan& plan, const std::string_view staleReason)
{
  auto result = AasEditWriteResult{};
  const auto fail = [&](std::string error) {
    result.error = std::move(error);
    map.logger().warn() << "AAS edit: " << result.error;
    return result;
  };
  if (!plan.refusal.empty())
  {
    return fail(plan.refusal);
  }
  if (plan.brushes.empty())
  {
    return fail("The plan holds no brush");
  }
  if (!staleReason.empty())
  {
    return fail(fmt::format(
      "{}: compile again (an AAS preview profile) and select again", staleReason));
  }
  if (const auto problem = aasEditWriteProblem(map))
  {
    return fail(*problem);
  }

  auto owned = std::vector<std::unique_ptr<BrushNode>>{};
  owned.reserve(plan.brushes.size());
  for (const auto& brush : plan.brushes)
  {
    owned.push_back(std::make_unique<BrushNode>(brush));
  }
  auto ownedEntity = std::unique_ptr<EntityNode>{};
  if (plan.kind == AasEditKind::DeleteType)
  {
    auto entity = Entity{};
    entity.addOrUpdateProperty(EntityPropertyKeys::Classname, plan.classname);
    if (const auto* definition = map.entityDefinitionManager().definition(plan.classname))
    {
      if (map.worldNode().entityPropertyConfig().setDefaultProperties)
      {
        setDefaultProperties(*definition, entity, SetDefaultPropertyMode::SetAll);
      }
    }
    entity.addOrUpdateProperty(AasTypesKey, plan.type);
    if (map.worldNode().entityPropertyConfig().naming)
    {
      auto allocator = EntityNameAllocator{map};
      auto naming = EntityNamingResult{};
      allocateEntityName(entity, true, allocator, EntityNamingMode::Create, naming);
    }
    ownedEntity = std::make_unique<EntityNode>(std::move(entity));
  }

  auto& parent = parentForNodes(map);
  // the group first, then the rest straight into it (no reparenting); each add command
  // owns what it is given
  auto* group = new GroupNode{Group{plan.groupName}};
  const auto& transactionName = plan.kind == AasEditKind::Merge ? AasMergeTransactionName
                                                                 : AasDeleteTransactionName;
  auto transaction = Transaction{map, transactionName};
  deselectAll(map);
  if (addNodes(map, {{&parent, {group}}}).empty())
  {
    transaction.cancel();
    return fail("The group could not be added");
  }
  Node* brushParent = group;
  if (ownedEntity)
  {
    auto* entityNode = ownedEntity.release();
    if (addNodes(map, {{group, {entityNode}}}).empty())
    {
      transaction.cancel();
      return fail("The func_aas_solid could not be added");
    }
    result.entity = entityNode;
    brushParent = entityNode;
  }
  auto nodes = std::vector<Node*>{};
  nodes.reserve(owned.size());
  for (auto& node : owned)
  {
    nodes.push_back(node.release());
  }
  const auto brushNodes = nodes;
  if (addNodes(map, {{brushParent, std::move(nodes)}}).empty())
  {
    transaction.cancel();
    result.entity = nullptr;
    return fail("The brushes could not be added");
  }
  selectNodes(map, {group});
  result.committed = transaction.commit();
  if (!result.committed)
  {
    result.entity = nullptr;
    return fail("The editor refused the change");
  }
  result.group = group;
  result.nodes.push_back(group);
  if (result.entity)
  {
    result.nodes.push_back(result.entity);
  }
  result.nodes.insert(result.nodes.end(), brushNodes.begin(), brushNodes.end());
  map.logger().info() << fmt::format(
    "{}: {} brushes for {} areas of {}", plan.groupName, plan.brushes.size(), plan.areas.size(), plan.type);
  return result;
}

} // namespace tb::mdl
