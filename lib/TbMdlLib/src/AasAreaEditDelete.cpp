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

#include "mdl/BrushNode.h"
#include "mdl/Entity.h"
#include "mdl/EntityDefinition.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityProperties.h"
#include "mdl/GroupNode.h"
#include "mdl/Layer.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/PatchNode.h"
#include "mdl/PropertyDefinition.h"
#include "mdl/WorldNode.h"

#include "kd/overload.h"
#include "kd/string_compare.h"

#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <unordered_map>
#include <utility>

namespace tb::mdl
{
using namespace aas_edit_detail;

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
      if (!entity.property(EntityPropertyKeys::Origin))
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

} // namespace tb::mdl
