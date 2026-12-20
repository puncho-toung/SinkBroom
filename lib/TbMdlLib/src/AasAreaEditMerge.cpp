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
#include "AasAreaEdit_local.h"

#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <unordered_map>
#include <utility>

namespace tb::mdl
{
using namespace aas_edit_detail;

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

} // namespace tb::mdl
