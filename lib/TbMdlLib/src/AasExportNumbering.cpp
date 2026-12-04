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

#include "mdl/AasExportNumbering.h"

#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityProperties.h"
#include "mdl/GroupNode.h"
#include "mdl/Layer.h"
#include "mdl/LayerNode.h"
#include "mdl/PatchNode.h"
#include "mdl/TerrainNode.h"
#include "mdl/WorldNode.h"

#include "kd/overload.h"
#include "kd/string_compare.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace tb::mdl
{
namespace
{

// the compiler keeps planes and bounds in floats: a plane's normal within about 0.8
// degrees and its distance within 0.1 u; a corner within 0.25 u
constexpr double PlaneNormalTolerance = 1.0e-4;
constexpr double PlaneDistanceTolerance = 0.1;
constexpr double BoundsTolerance = 0.25;
constexpr double CentroidTolerance = 0.25;

class Walk
{
private:
  std::vector<AasExportNumbering::Entity>& m_entities;
  const std::optional<std::string>& m_stripEntityPattern;

public:
  Walk(
    std::vector<AasExportNumbering::Entity>& entities,
    const std::optional<std::string>& stripEntityPattern)
    : m_entities{entities}
    , m_stripEntityPattern{stripEntityPattern}
  {
  }

  /** NodeSerializer::entity: the entity and the brushes and patches of brushParent. */
  void entity(Node& node, const std::string_view classname, Node* brushParent)
  {
    if (
      m_stripEntityPattern
      && kdl::ci::str_matches_glob(classname, *m_stripEntityPattern))
    {
      return;
    }
    auto entity = AasExportNumbering::Entity{&node, {}};
    if (brushParent)
    {
      for (auto* child : brushParent->children())
      {
        child->accept(kdl::overload(
          [](WorldNode&) {},
          [](LayerNode&) {},
          [](GroupNode&) {},
          [](EntityNode&) {},
          [&](BrushNode& brushNode) { entity.primitives.push_back(&brushNode); },
          [&](PatchNode& patchNode) { entity.primitives.push_back(&patchNode); }));
      }
    }
    m_entities.push_back(std::move(entity));
  }

  /** NodeWriter's doWriteNodes: groups and entities in tree order. */
  void nodes(const std::vector<Node*>& nodes)
  {
    for (auto* node : nodes)
    {
      node->accept(kdl::overload(
        [](WorldNode&) {},
        [](LayerNode&) {},
        [&](GroupNode& groupNode) {
          entity(groupNode, EntityPropertyValues::GroupClassname, &groupNode);
          this->nodes(groupNode.children());
        },
        [&](EntityNode& entityNode) {
          entity(entityNode, entityNode.entity().classname(), &entityNode);
        },
        [](BrushNode&) {},
        [](PatchNode&) {}));
    }
  }
};

bool near(const double lhs, const double rhs, const double tolerance)
{
  return std::abs(lhs - rhs) <= tolerance;
}

std::string numberText(const AasCutPrimitive& primitive)
{
  return "entity " + std::to_string(primitive.entity)
         + (primitive.primitive >= 0 ? ", brush " + std::to_string(primitive.primitive)
                                     : std::string{});
}

bool sameCentroid(const vm::vec3f& recorded, const vm::vec3f& centroid)
{
  for (size_t i = 0; i < 3; ++i)
  {
    if (!near(double(recorded[i]), double(centroid[i]), CentroidTolerance))
    {
      return false;
    }
  }
  return true;
}

/**
 * Whether a brush or a patch has the recorded shape: its kind, side count, bounds and
 * vertex centroid. The centroid tells apart what the rest does not (the two halves of a
 * split cell have the same bounds and side count, their centroids lie a third of the
 * cell apart); the compiler's and the editor's centroids of one brush agree within
 * 0.0003 u (planner A, k4base32 and vor x8k), so 0.25 u leaves room and no twin.
 */
bool sameShape(const AasCutPrimitive& record, const Node& node)
{
  if (const auto* brushNode = dynamic_cast<const BrushNode*>(&node))
  {
    const auto& brush = brushNode->brush();
    return record.type == AasCutPrimitive::Type::Brush
           && size_t(record.sides) == brush.faceCount()
           && aasSameBounds(vm::bbox3d{record.bounds}, brush.bounds())
           && sameCentroid(record.centroid, aasVertexCentroid(node));
  }
  if (const auto* patchNode = dynamic_cast<const PatchNode*>(&node))
  {
    return record.type == AasCutPrimitive::Type::Patch
           && aasSameBounds(vm::bbox3d{record.bounds}, patchNode->patch().bounds())
           && sameCentroid(record.centroid, aasVertexCentroid(node));
  }
  return false;
}

std::string shapeText(const AasCutPrimitive& record)
{
  const auto& c = record.centroid;
  return (record.type == AasCutPrimitive::Type::Patch
            ? std::string{"a patch"}
            : "a brush of " + std::to_string(record.sides) + " sides")
         + " centred at " + std::to_string(int(std::lround(c.x()))) + " "
         + std::to_string(int(std::lround(c.y()))) + " "
         + std::to_string(int(std::lround(c.z())));
}

/** The node at a record's number, or null. */
Node* atNumber(const AasExportNumbering& numbering, const AasCutPrimitive& record)
{
  const auto& entities = numbering.entities();
  if (record.entity < 0 || size_t(record.entity) >= entities.size())
  {
    return nullptr;
  }
  const auto& primitives = entities[size_t(record.entity)].primitives;
  return record.primitive >= 0 && size_t(record.primitive) < primitives.size()
           ? primitives[size_t(record.primitive)]
           : nullptr;
}

/** A terrain tile holds the brush its fold made: the bounds within 0.25 u, the centre. */
bool holdsFoldBrush(const Node& node, const AasCutPrimitive& record)
{
  if (!dynamic_cast<const TerrainNode*>(&node))
  {
    return false;
  }
  const auto& bounds = node.logicalBounds();
  const auto recorded = vm::bbox3d{record.bounds};
  const auto grown = vm::bbox3d{
    bounds.min - vm::vec3d::fill(BoundsTolerance),
    bounds.max + vm::vec3d::fill(BoundsTolerance)};
  return grown.contains(recorded) && bounds.contains(recorded.center());
}

} // namespace

AasExportNumbering AasExportNumbering::build(
  WorldNode& world, const std::optional<std::string>& stripEntityPattern)
{
  auto result = AasExportNumbering{};
  auto walk = Walk{result.m_entities, stripEntityPattern};

  // NodeWriter::writeDefaultLayer: worldspawn always, its brushes and the layer's groups
  // and entities only when the layer is exported
  auto* defaultLayer = world.defaultLayer();
  const auto defaultExported = !defaultLayer->layer().omitFromExport();
  walk.entity(world, world.entity().classname(), defaultExported ? defaultLayer : nullptr);
  if (defaultExported)
  {
    walk.nodes(defaultLayer->children());
  }

  // NodeWriter::writeCustomLayers: an omitted layer writes nothing at all
  for (auto* layerNode : world.customLayers())
  {
    if (!layerNode->layer().omitFromExport())
    {
      walk.entity(*layerNode, EntityPropertyValues::LayerClassname, layerNode);
      walk.nodes(layerNode->children());
    }
  }

  for (const auto& entity : result.m_entities)
  {
    result.m_primitiveCount += entity.primitives.size();
  }
  return result;
}

const std::vector<AasExportNumbering::Entity>& AasExportNumbering::entities() const
{
  return m_entities;
}

size_t AasExportNumbering::primitiveCount() const
{
  return m_primitiveCount;
}

size_t AasExportNumbering::memoryBytes() const
{
  auto bytes = m_entities.capacity() * sizeof(Entity);
  for (const auto& entity : m_entities)
  {
    bytes += entity.primitives.capacity() * sizeof(Node*);
  }
  return bytes;
}

bool aasSamePlane(const vm::plane3d& lhs, const vm::plane3d& rhs)
{
  return vm::dot(lhs.normal, rhs.normal) >= 1.0 - PlaneNormalTolerance
         && near(lhs.distance, rhs.distance, PlaneDistanceTolerance);
}

bool aasSameBounds(const vm::bbox3d& lhs, const vm::bbox3d& rhs)
{
  for (size_t i = 0; i < 3; ++i)
  {
    if (
      !near(lhs.min[i], rhs.min[i], BoundsTolerance)
      || !near(lhs.max[i], rhs.max[i], BoundsTolerance))
    {
      return false;
    }
  }
  return true;
}

vm::vec3f aasVertexCentroid(const Node& primitive)
{
  // the core's centroid over the same points the compiler takes (core issue 12)
  auto points = std::vector<vm::vec3f>{};
  if (const auto* brushNode = dynamic_cast<const BrushNode*>(&primitive))
  {
    for (const auto* vertex : brushNode->brush().vertices())
    {
      points.push_back(vm::vec3f{vertex->position()});
    }
  }
  else if (const auto* patchNode = dynamic_cast<const PatchNode*>(&primitive))
  {
    for (const auto& point : patchNode->patch().controlPoints())
    {
      points.push_back(vm::vec3f{point.xyz()});
    }
  }
  return aasPointCentroid(points);
}

std::vector<AasShapeIndex::Place> AasShapeIndex::find(
  const AasExportNumbering& numbering, const AasCutPrimitive& record)
{
  if (!m_built)
  {
    m_built = true;
    m_entries.reserve(numbering.primitiveCount());
    const auto& entities = numbering.entities();
    for (size_t e = 0; e < entities.size(); ++e)
    {
      const auto& primitives = entities[e].primitives;
      for (size_t m = 0; m < primitives.size(); ++m)
      {
        m_entries.push_back(Entry{
          aasVertexCentroid(*primitives[m]),
          Place{primitives[m], int32_t(e), int32_t(m)}});
      }
    }
    std::ranges::sort(
      m_entries, [](const auto& lhs, const auto& rhs) { return lhs.centroid.x() < rhs.centroid.x(); });
  }

  // the entries whose centroid lies within the tolerance in x, then the whole shape
  auto result = std::vector<Place>{};
  const auto x = record.centroid.x();
  auto it = std::ranges::lower_bound(
    m_entries, x - float(CentroidTolerance), {}, [](const auto& entry) {
      return entry.centroid.x();
    });
  for (; it != m_entries.end() && it->centroid.x() <= x + float(CentroidTolerance); ++it)
  {
    if (sameShape(record, *it->place.node))
    {
      result.push_back(it->place);
    }
  }
  return result;
}

bool AasShapeIndex::built() const
{
  return m_built;
}

size_t AasShapeIndex::size() const
{
  return m_entries.size();
}

size_t AasShapeIndex::memoryBytes() const
{
  return m_entries.capacity() * sizeof(Entry);
}

AasSourceMatch matchAasCutSource(
  const AasExportNumbering& numbering,
  const AasCutSource& source,
  const AasCutPrimitive* primitive,
  AasShapeIndex* shapes)
{
  auto match = AasSourceMatch{};
  if (!primitive)
  {
    return match;
  }
  const auto& entities = numbering.entities();

  if (primitive->type == AasCutPrimitive::Type::Terrain)
  {
    // the func_terrain whose tile holds the folded brush: at its number, else the one tile
    // whose bounds hold the brush's centre (tiles do not overlap)
    auto found = std::optional<size_t>{};
    if (
      primitive->entity >= 0 && size_t(primitive->entity) < entities.size()
      && holdsFoldBrush(*entities[size_t(primitive->entity)].node, *primitive))
    {
      found = size_t(primitive->entity);
    }
    else
    {
      auto count = size_t(0);
      for (size_t e = 0; e < entities.size(); ++e)
      {
        if (holdsFoldBrush(*entities[e].node, *primitive))
        {
          found = e;
          ++count;
        }
      }
      if (count > 1)
      {
        match.status = AasSourceMatchStatus::Ambiguous;
        match.reason = std::to_string(count) + " terrain tiles hold the folded brush";
        return match;
      }
      match.foundByShape = found.has_value();
    }
    if (!found)
    {
      match.status = AasSourceMatchStatus::NoEntity;
      match.reason = "no terrain tile holds the brush the compile folded from "
                     + numberText(*primitive);
      return match;
    }
    match.status = AasSourceMatchStatus::MatchedEntity;
    match.entity = entities[*found].node;
    match.entityNumber = int32_t(*found);
    return match;
  }

  // the node at the recorded number; else the one node of the recorded shape
  auto place = AasShapeIndex::Place{};
  if (auto* node = atNumber(numbering, *primitive); node && sameShape(*primitive, *node))
  {
    place = AasShapeIndex::Place{node, primitive->entity, primitive->primitive};
  }
  else
  {
    const auto found = shapes ? shapes->find(numbering, *primitive)
                              : std::vector<AasShapeIndex::Place>{};
    if (found.size() > 1)
    {
      match.status = AasSourceMatchStatus::Ambiguous;
      match.reason = std::to_string(found.size()) + " brushes and patches have the shape of "
                     + numberText(*primitive) + " (" + shapeText(*primitive)
                     + "): the overlay cannot tell which one the compile read";
      return match;
    }
    if (found.empty())
    {
      match.status = AasSourceMatchStatus::NoBrush;
      match.reason = "no brush or patch has the shape of " + numberText(*primitive) + " ("
                     + shapeText(*primitive) + ") now";
      return match;
    }
    place = found.front();
    match.foundByShape = true;
  }
  match.entity = entities[size_t(place.entity)].node;
  match.primitive = place.node;
  match.entityNumber = place.entity;
  match.primitiveNumber = place.primitive;
  match.status = AasSourceMatchStatus::Matched;

  const auto* brushNode = dynamic_cast<const BrushNode*>(place.node);
  if (!brushNode || source.side < 0)
  {
    return match;
  }
  const auto& faces = brushNode->brush().faces();
  if (!source.sidePlane)
  {
    // a side the cut only names (a ledge's wall): the brush agrees, so its index does
    if (size_t(source.side) < faces.size())
    {
      match.face = size_t(source.side);
    }
    return match;
  }
  const auto plane = vm::plane3d{source.plane};
  const auto agrees = [&](const size_t index) {
    return aasSamePlane(plane, faces[index].boundary());
  };
  if (size_t(source.side) < faces.size() && agrees(size_t(source.side)))
  {
    match.face = size_t(source.side);
    return match;
  }
  // the same brush with its sides in another order (a vertex edit rebuilds them)
  for (size_t index = 0; index < faces.size(); ++index)
  {
    if (agrees(index))
    {
      match.face = index;
      match.faceMoved = true;
      return match;
    }
  }
  match.status = AasSourceMatchStatus::SideChanged;
  match.reason = numberText(*primitive) + " has no side with the plane of the compiled side "
                 + std::to_string(source.side);
  return match;
}

} // namespace tb::mdl
