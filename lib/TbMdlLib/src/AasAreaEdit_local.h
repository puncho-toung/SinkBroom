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

#pragma once

#include "mdl/AasAreaEdit.h"

#include "vm/plane.h"

#include <algorithm>
#include <limits>
#include <unordered_map>
#include <utility>

namespace tb::mdl::aas_edit_detail
{

using Poly2 = std::vector<vm::vec2d>;
using Poly3 = std::vector<vm::vec3d>;

inline constexpr double Inf = std::numeric_limits<double>::infinity();

// the brush's bottom under the ground the floor stands on, u
inline constexpr double DeleteSink = 1.0;
inline constexpr double MergeSink = 2.0;
// a floor polygon or brush outline narrower than this is no brush
inline constexpr double MinWidth = 0.5;
// Phase 2C H4 fix 1: Merge's drop test probes at most about this many points (Opus B: it is
// planned again at every selection change); H4 fix 2: more over a hull so large that they would
// lie farther apart than the type's box is wide
inline constexpr size_t MaxDropProbes = 16384;
// the engine's minFloorCos for every type (def/aas.def)
inline constexpr double MinFloorCos = 0.7;

struct Plane
{
  vm::vec3d n{0, 0, 1}; // unit, n.z > 0
  double d = 0.0;       // n.p = d

  double zAt(const vm::vec2d& p) const
  {
    return (d - n.x() * p.x() - n.y() * p.y()) / n.z();
  }
};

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

/** A convex AAS solid: its planes (outward) and bounds. */
struct Solid
{
  vm::bbox3d bounds;
  std::vector<vm::plane3d> planes;
};

vm::vec3d toD(const vm::vec3f& v);
vm::vec3f toF(const vm::vec3d& v);
double signedArea(const Poly2& p);
vm::vec2d centroid(const Poly2& p);
Poly2 ccw(Poly2 p);
bool insideCcw(const Poly2& p, const vm::vec2d& q, double eps);
Poly2 clip(const Poly2& p, const vm::vec2d& n, double c);
Poly2 convexHull(Poly2 points);
double width(const Poly2& p);
Poly2 growByBox(const Poly2& p, const vm::bbox3f& box);
double overlapArea(const Poly2& a, const Poly2& b);
Poly2 intersectConvex(const Poly2& a, const Poly2& b);
std::vector<Poly2> subtractConvex(const std::vector<Poly2>& pieces, const Poly2& q);
std::optional<Plane> upPlane(const Poly3& p);
Poly3 floorPolygon(const AasOverlay& overlay, uint32_t f);
Poly2 toXY(const Poly3& p);
double areaFloor(const AasOverlay& overlay, uint32_t area);
vm::bbox2d boxXY(const vm::bbox3f& b, double margin);
std::string describe(const vm::vec3d& p);

/**
 * The floors of an overlay in a grid of x-y cells (each floor in every cell its bounds touch),
 * restricted to a region when one is given: the point queries of the resolve and the plans.
 */
class FloorGrid
{
public:
  static constexpr double CellSize = 128.0;

  FloorGrid(const AasOverlay& overlay, const std::optional<vm::bbox2d>& region);

  const std::vector<FloorInfo>& floors() const;
  const FloorInfo* byFloor(uint32_t f) const;

  template <typename F>
  void at(const vm::vec2d& p, double zlo, double zhi, double eps, F&& f) const;

  template <typename F>
  void touching(const vm::bbox2d& box, F&& f) const;

private:
  static int64_t cell(double v);
  static int64_t key(int64_t x, int64_t y);

  std::vector<FloorInfo> m_floors;
  std::unordered_map<int64_t, std::vector<uint32_t>> m_cells;
  std::unordered_map<uint32_t, uint32_t> m_byFloor;
};

/** Every floor holding the x-y point (within eps) whose plane there lies in [zlo, zhi]. */
template <typename F>
void FloorGrid::at(const vm::vec2d& p, const double zlo, const double zhi, const double eps, F&& f) const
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
void FloorGrid::touching(const vm::bbox2d& box, F&& f) const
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

/** The brushes the compiler reads as AAS solid for the type, in an x-y grid. */
class SolidGrid
{
public:
  static constexpr double CellSize = 256.0;

  SolidGrid(const Map& map, const std::string& type, const vm::bbox2d& region);

  double ceiling(const vm::vec2d& p, double z) const;
  double ground(const vm::vec2d& p, double z) const;
  double highest() const;
  double standGround(const vm::vec2d& p, double z, const vm::bbox3f& box) const;

private:
  template <typename F>
  void visit(const vm::vec2d& p, F&& f) const;

  static std::pair<double, double> span(const Solid& solid, const vm::vec2d& p);
  static double highestTop(
    const Solid& solid,
    const vm::vec2d& min,
    const vm::vec2d& max,
    double z,
    std::vector<vm::vec2d>& polygon,
    std::vector<vm::vec2d>& clipped);

  static int64_t cell(double v);
  static int64_t key(int64_t x, int64_t y);

  std::vector<Solid> m_solids;
  std::unordered_map<int64_t, std::vector<uint32_t>> m_cells;
  double m_highest = -Inf;
};

double edgeShrink(
  const FloorGrid& grid,
  const vm::vec2d& a,
  const vm::vec2d& b,
  double reach,
  double zlo,
  double zhi,
  const std::function<bool(uint32_t area)>& taken,
  std::vector<uint32_t>* across);
Poly2 shrinkOutline(const Poly2& outline, const std::vector<double>& shrink);
double sideReach(const vm::vec2d& normal, const vm::bbox3f& box);
double liftOverFace(const vm::vec3d& n, const vm::bbox3f& box);
Result<Brush> prism(
  const Map& map,
  const Poly2& outline,
  const std::function<double(const vm::vec2d&)>& bottom,
  const std::function<double(const vm::vec2d&)>& top,
  const std::string& material);
std::string resultError(const Result<Brush>& result);
void otherTypesEffect(
  AasEditPlan& plan,
  const AasOverlay& overlay,
  const std::vector<AasOtherType>& others,
  const std::vector<Poly2>& outlines,
  double bottom,
  double top);
std::vector<uint32_t> validAreas(const AasOverlay& overlay, std::vector<uint32_t> areas);
void checkGround(
  AasEditPlan& plan, const SolidGrid& solids, const FloorInfo& info, const vm::bbox3f& box);

} // namespace tb::mdl::aas_edit_detail
