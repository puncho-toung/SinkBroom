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

#include "base/Logger.h"
#include "mdl/BrushNode.h"
#include "mdl/Entity.h"
#include "mdl/EntityDefinition.h"
#include "mdl/EntityDefinitionManager.h"
#include "mdl/EntityNaming.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityProperties.h"
#include "mdl/Group.h"
#include "mdl/GroupNode.h"
#include "mdl/Layer.h"
#include "mdl/LayerNode.h"
#include "mdl/LinkedGroupUtils.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"

#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <utility>

namespace tb::mdl
{
using namespace aas_edit_detail;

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
