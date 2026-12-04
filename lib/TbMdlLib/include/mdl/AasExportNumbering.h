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

#include "mdl/AasOverlay.h"

#include "vm/plane.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tb::mdl
{
class Node;
class WorldNode;

/**
 * Phase 2C H3: the numbers the editor gives a map's entities and primitives when it
 * exports the map (NodeWriter with exporting on, as every compilation profile does), the
 * "// entity N" and "// brush M" comments the compiler records for each cut source.
 *
 * The walk is NodeWriter::writeMap's: worldspawn first (always; without its brushes when
 * the default layer is omitted from export), then the default layer's groups and entities
 * in tree order (a group is a func_group with its own brushes and patches, followed by
 * its children), then each custom layer not omitted from export (a func_group with its
 * own brushes and patches, followed by its children). An entity's brushes and patches
 * keep its child order and share one count. An entity whose classname matches the strip
 * pattern is not written and takes no number. The entity a compilation profile adds is
 * written last and has no node here.
 *
 * It holds the nodes, so it is only valid until the map changes: build it again after an
 * edit.
 */
class AasExportNumbering
{
public:
  struct Entity
  {
    Node* node = nullptr;          // the WorldNode, LayerNode, GroupNode or EntityNode
    std::vector<Node*> primitives; // its BrushNodes and PatchNodes
  };

private:
  std::vector<Entity> m_entities;
  size_t m_primitiveCount = 0;

public:
  static AasExportNumbering build(
    WorldNode& world, const std::optional<std::string>& stripEntityPattern = std::nullopt);

  const std::vector<Entity>& entities() const;
  size_t primitiveCount() const;
  /** The bytes it holds (vectors' capacities), for the cost gate. */
  size_t memoryBytes() const;
};

/**
 * Phase 2C H3: the map's brushes and patches by their shape (kind, side count, bounds and
 * vertex centroid), to find a recorded primitive whose number moved: an edit before it in
 * the export's order renumbers it, but leaves its shape. Built from the numbering the
 * first time a search needs it; it holds node pointers, so it is dropped with the
 * numbering.
 */
class AasShapeIndex
{
public:
  struct Place
  {
    Node* node = nullptr;
    int32_t entity = -1;    // its number in the export now
    int32_t primitive = -1;
  };

private:
  struct Entry
  {
    vm::vec3f centroid;
    Place place;
  };
  std::vector<Entry> m_entries; // by the centroid's x
  bool m_built = false;

public:
  /** Every brush or patch whose shape agrees with the record (built on the first call). */
  std::vector<Place> find(const AasExportNumbering& numbering, const AasCutPrimitive& record);

  bool built() const;
  size_t size() const;
  /** The bytes it holds (the vector's capacity), for the cost gate. */
  size_t memoryBytes() const;
};

/**
 * Phase 2C H3: the centroid of a brush's vertices or of a patch's control points, as the
 * compiler records it for each primitive (aasPointCentroid over the points as floats).
 */
vm::vec3f aasVertexCentroid(const Node& primitive);

enum class AasSourceMatchStatus
{
  NoPrimitive,   // the cut names no map primitive (grid, air, bounds ...)
  Matched,       // the brush or patch is there, at its number or found by its shape
  MatchedEntity, // the cut names an entity alone (a terrain tile), and it is there
  NoEntity,      // no terrain tile holds the folded brush now
  NoBrush,       // no brush or patch of the recorded shape is in the map now
  Ambiguous,     // several brushes or patches have the recorded shape
  SideChanged,   // the brush has no side with the recorded plane
};

struct AasSourceMatch
{
  AasSourceMatchStatus status = AasSourceMatchStatus::NoPrimitive;
  Node* entity = nullptr;
  Node* primitive = nullptr;  // never select it unless the status is Matched
  int32_t entityNumber = -1;  // where the export numbers it now
  int32_t primitiveNumber = -1;
  bool foundByShape = false;  // its number moved since the compile; found by its shape
  std::optional<size_t> face; // the brush side, in the brush's face order
  bool faceMoved = false;     // the side was found by its plane at another index
  std::string reason;         // why it does not match (empty when it does)
};

/**
 * Phase 2C H3: finds a cut's recorded primitive among the map's nodes by its geometry. The
 * node at the recorded number first: the same kind, side count, bounds and vertex
 * centroid (each within 0.25 u an axis); else every brush and patch of the map, through the
 * shape index (null: no search): one of that shape is the one (its number moved), several
 * are refused, none is gone. Then the side's plane where the cut records the side as
 * written (side, midsplit, gravity): at the recorded index, else at any index of the
 * same brush. A terrain record names the func_terrain whose tile holds the folded brush:
 * at the recorded number first, else the one tile that holds the brush's centre.
 */
AasSourceMatch matchAasCutSource(
  const AasExportNumbering& numbering,
  const AasCutSource& source,
  const AasCutPrimitive* primitive,
  AasShapeIndex* shapes = nullptr);

/** Phase 2C H3: whether two planes agree within what the compiler's floats keep. */
bool aasSamePlane(const vm::plane3d& lhs, const vm::plane3d& rhs);

/** Phase 2C H3: whether two boxes agree within what the compiler's floats keep. */
bool aasSameBounds(const vm::bbox3d& lhs, const vm::bbox3d& rhs);

} // namespace tb::mdl
