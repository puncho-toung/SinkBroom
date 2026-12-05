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
#include "mdl/Brush.h"

#include "vm/bbox.h"
#include "vm/mat.h"
#include "vm/vec.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/*
 * Phase 2C H4: select AAS areas, then Delete (the editor writes editor/aassolid brushes, or
 * a func_aas_solid for one type) or Merge, named "Ramp over selected floors (monster clip)" in
 * the editor (a common/monster_clip prism). Nothing edits the compiled AAS: the written brushes
 * are ordinary map content, and the result shows after the next compile.
 *
 * Area numbers are new every compile, so a selection holds each area as geometry (its
 * floors, a point well inside them) and finds the areas again after each overlay load.
 *
 * The compiler expands every AAS-solid brush by the type's box before it builds areas: a
 * floor polygon is where the box's bottom centre can stand, half the box's width short of
 * walls. The planned brushes are drawn in map space so that what the compiler makes of them
 * is what the mapper selected.
 */

namespace tb::mdl
{
class GroupNode;
class EntityNode;
class Map;
class Node;

// ---- the selection, held as geometry -------------------------------------------------

/**
 * One selected area as captured from an overlay: what finds it again after a compile.
 * inside lies in the largest floor polygon, away from its edges, on its plane.
 */
struct AasAreaMark
{
  uint32_t area = 0; // its number in the overlay it was captured from (never a key)
  vm::vec3f inside;
  vm::bbox3f bounds;      // of its floor polygons
  float floorArea = 0.0f; // XY, u^2
  uint16_t flags = 0;     // AasBits::Area* as captured
  // its floor polygons, one after another; polygon k has counts[k] vertices
  std::vector<vm::vec3f> outline;
  std::vector<uint32_t> counts;
};

enum class AasMarkStatus : uint8_t
{
  Same,   // one area holds the point, its floor as captured (within 1 % and 1 u^2)
  Grown,  // now part of a larger area (it holds the captured floor and more)
  Shrunk, // one smaller area is left of it (the rest is gone)
  Split,  // the captured floor now lies in several areas
  Gone,   // no floor of the type there (within half the box's height)
};

/** What became of one mark at a resolve: the areas it now is (empty when gone). */
struct AasMarkResolution
{
  AasMarkStatus status = AasMarkStatus::Gone;
  vm::vec3f place;              // the captured inside point
  uint32_t oldArea = 0;         // its number before
  std::vector<uint32_t> areas;  // its areas now, sorted
  // Phase 2C H4 fix 1: its captured floor (XY, u^2) and the part of it a floor of the type
  // still covers, at its height (within a step, or half the box's height when that is more)
  double floorBefore = 0.0;
  double floorAfter = 0.0;
};

struct AasResolveReport
{
  bool typeMismatch = false; // the overlay is another type's: nothing changed
  size_t same = 0;
  size_t grown = 0;
  size_t shrunk = 0;
  size_t split = 0;
  size_t gone = 0;
  size_t areasBefore = 0; // the selection's areas before and after
  size_t areasAfter = 0;
  // Phase 2C H4 fix 1: the selected floor before (the marks' captured floors, XY, u^2) and the
  // part of it found again after (the sums of the marks' figures); removed = before - after.
  // Both 0 at a typeMismatch.
  double floorBefore = 0.0;
  double floorAfter = 0.0;
  std::vector<AasMarkResolution> marks; // one a mark, in the selection's order before
};

/**
 * The selected areas of one AAS type. After an overlay load, resolve() finds every mark again
 * by its geometry, reports what became of it, and recaptures the selection from the areas
 * found (a split area becomes its pieces, areas grown together become one mark, a gone one
 * is dropped), so the selection always holds the current overlay's areas.
 *
 * A selection is per type: an overlay of another type changes nothing (typeMismatch). The
 * panel keeps one selection a type, so switching back to a type finds its selection again
 * at the next resolve.
 */
class AasAreaSelection
{
public:
  AasAreaSelection() = default;
  explicit AasAreaSelection(std::string type);

  const std::string& type() const;
  bool empty() const;
  size_t size() const;
  const std::vector<AasAreaMark>& marks() const;

  /** The selected areas in the overlay last captured from or resolved against, sorted. */
  const std::vector<uint32_t>& areas() const;
  bool contains(uint32_t area) const;

  /**
   * Adds the area of the overlay (it must be this selection's type, the overlay the areas
   * were last resolved against); false when it has no floor, is already selected or the
   * type differs. An empty selection takes the overlay's type.
   */
  bool add(const AasOverlay& overlay, uint32_t area);
  /** Adds every area that add() takes; the number added. */
  size_t add(const AasOverlay& overlay, const std::vector<uint32_t>& areas);
  bool remove(uint32_t area);
  /** Removes every selected area of the list in one pass; the number removed. */
  size_t remove(const std::vector<uint32_t>& areas);
  /** Removes a selected area, else adds it; true when it is selected afterwards. */
  bool toggle(const AasOverlay& overlay, uint32_t area);
  void clear();

  /** Finds every mark in the overlay (see the class), cheap for thousands of marks. */
  AasResolveReport resolve(const AasOverlay& overlay);

private:
  std::string m_type;
  std::vector<AasAreaMark> m_marks;
  std::vector<uint32_t> m_areas; // sorted, one a mark
};

/** The mark for an area of the overlay (empty when the area has no floor polygon). */
std::optional<AasAreaMark> captureAasArea(const AasOverlay& overlay, uint32_t area);

std::string_view aasMarkStatusName(AasMarkStatus status);

// ---- the area queries ----------------------------------------------------------------

/** The floor a ray hits. */
struct AasAreaPick
{
  uint32_t area = 0;
  uint32_t floor = 0;   // into AasOverlay::floors
  vm::vec3f point;      // where the ray meets it
  float distance = 0.0f; // along the ray
};

/**
 * The shown floor the ray hits first within query.maxDistance: the edge pick's query
 * (origin, direction, maxDistance, shown; its screen fields are not read), so the area pick
 * and the edge pick agree on what is drawn and what a wall hides.
 */
std::optional<AasAreaPick> pickAasArea(const AasOverlay& overlay, const AasEdgePickQuery& query);

/**
 * A screen rectangle: the view's projection (projection x view) and viewport as for the edge
 * pick, the corners in its pixels (x to the right, y UP from the bottom: aasScreenPoint).
 */
struct AasAreaRectQuery
{
  vm::mat4x4f viewProjection;
  float viewportWidth = 1.0f;
  float viewportHeight = 1.0f;
  vm::vec2f corner0;
  vm::vec2f corner1;
  // false: a floor counts when its centroid lies in the rectangle; true: every vertex
  bool wholeFloor = false;
  std::function<bool(uint32_t floor)> shown; // the floors the view draws; empty: every floor
};

/**
 * The areas with a shown floor in the rectangle (in front of the near plane), sorted; no
 * occlusion test (a drag selects through walls, as a 2D view's would).
 */
std::vector<uint32_t> aasAreasInRect(const AasOverlay& overlay, const AasAreaRectQuery& query);

/** A point in the rectangle query's pixels (nullopt behind the near plane). */
std::optional<vm::vec2f> aasScreenPoint(
  const vm::mat4x4f& viewProjection,
  float viewportWidth,
  float viewportHeight,
  const vm::vec3f& point);

// ---- the Delete and Merge plans ------------------------------------------------------

inline const std::string AasSolidMaterial = "editor/aassolid";
inline const std::string AasMonsterClipMaterial = "common/monster_clip";
inline const std::string AasTypeSolidClassname = "func_aas_solid";
inline const std::string AasTypesKey = "aas_types";
// the undo step's names writeAasEditPlan gives (the panel tells its writes by them); Phase 2C
// H4 fix 1: Merge's is "AAS Ramp", the user's name
inline const std::string AasDeleteTransactionName = "AAS Delete";
inline const std::string AasMergeTransactionName = "AAS Ramp";
// Phase 2C H4 fix 1: the line a Merge's (a ramp's) confirmation always shows
inline const std::string AasRampAreasNote =
  "A ramp makes the AI floor and the collision agree (over stairs, rubble); it gives fewer "
  "areas only between walls or deep drops, not on open ground or terrain";
// Phase 2C H4 fix 1: a Delete of more brushes than this notes that one box may serve better;
// H4 fix 2 (Opus C C4): only for a compact region (AasDeleteCompactShare), and above 50 brushes
inline constexpr size_t AasDeleteManyBrushes = 50;
// Phase 2C H4 fix 2: a region is compact when its selected floor is at least this share of the
// type's floor in its bounding rectangle at its heights (the floor one box over it would take)
inline constexpr double AasDeleteCompactShare = 0.5;

enum class AasEditKind : uint8_t
{
  DeleteType, // a func_aas_solid listing the type, its brushes editor/aassolid
  DeleteAll,  // editor/aassolid world brushes: every type
  Merge,      // a ramp: a common/monster_clip prism; every type, and monsters collide with it
};

/** Another AAS type the written brushes also touch (from the headers; overlay if loaded). */
struct AasOtherType
{
  std::string type;
  vm::bbox3f box;
  const AasOverlay* overlay = nullptr;
};

/** What another type gets from the plan. */
struct AasOtherTypeEffect
{
  std::string type;
  bool unaffected = false;  // DeleteType: the compiler never reads the entity for it
  float reach = 0.0f;       // how much farther than the selected type's it reaches, u
  size_t areas = 0;         // its floors the brushes reach (an estimate; with its overlay)
  double floor = 0.0;       // their floor area, u^2 (an estimate; with its overlay)
  std::string text;         // one line for the confirmation
};

/** A warning with its place, for the confirmation and the view. */
struct AasPlanNote
{
  std::string text;
  vm::vec3f place;
};

/**
 * Phase 2C H4 fix 2: an entity the compiler starts a type's flood from (AASBuild.cpp
 * CheckForEntities, AASFile.cpp idAASSettings::ValidEntity, BrushBSP.cpp FloodFromEntities).
 */
struct AasFloodSeed
{
  std::string classname;
  vm::vec3d origin;
  // aas_seed itself: read only by a compile that names its types (-aasType, -aasTypes: the
  // one-type AAS preview profiles), not by dmap or the all-types preview
  bool namedTypesOnly = false;

  bool operator==(const AasFloodSeed&) const = default;
};

/**
 * Phase 2C H4 fix 2 (Opus C C3): the entities the compiler starts the type's flood from, in the
 * map's order: a class whose entity definition's use_aas is the type (whole, in any case; the
 * entity's own use_aas key is not read), aas_seed_<type> (its definition's use_aas is the type),
 * aas_seed (namedTypesOnly); each with an origin, not in a layer left out of the export. Player
 * starts and teleporters only seed a type with playerFlood, which def/aas.def sets for none.
 */
std::vector<AasFloodSeed> aasFloodSeeds(const Map& map, const std::string& type);

struct AasEditPlan
{
  AasEditKind kind = AasEditKind::DeleteAll;
  std::string type;
  std::string groupName;   // "AAS delete aas48", "AAS delete all types", "AAS ramp aas48"
  std::string classname;   // DeleteType: func_aas_solid; else empty (world brushes)
  std::string material;    // AasSolidMaterial or AasMonsterClipMaterial

  // empty and refusal set when the plan cannot be written cleanly
  std::string refusal;
  std::optional<vm::vec3f> refusalPlace;

  std::vector<Brush> brushes; // as they will be written (material set)

  // The floors the next compile should remove (Delete) or make (Merge), as the selected
  // type's polygons: for the view, beside the brushes.
  std::vector<std::vector<vm::vec3f>> predictedFloors;

  // the numbers for the confirmation
  std::vector<uint32_t> areas; // the selected areas the plan covers
  double selectedFloor = 0.0;  // their floor area, u^2
  // Phase 2C H4 fix 1, Delete: the part of selectedFloor the brushes remove (their outlines
  // grown by the box, at the floors' heights) and the part left (strips beside kept
  // neighbours, floors left out): removedFloor + leftFloor = selectedFloor. Merge: both 0
  double removedFloor = 0.0;
  double leftFloor = 0.0;
  size_t neighbourAreas = 0;   // other areas of the type the brushes reach (an estimate)
  double neighbourFloor = 0.0; // the floor they lose (Delete) or that the hull takes (Merge)
  std::vector<uint32_t> neighbours; // those areas, sorted
  // Delete: selected areas a floor of which no brush removes (too narrow for a brush of its
  // own beside areas not selected, and not reached by the brushes of its neighbours): they
  // keep that floor; sorted. Merge: empty
  std::vector<uint32_t> staying;

  // Merge: the largest height of the new floor above the selected floors under it, and where
  float lift = 0.0f;
  vm::vec3f liftPlace;

  std::vector<AasOtherTypeEffect> otherTypes;
  std::vector<AasPlanNote> warnings;

  // Phase 2C H4 fix 2, Delete: the flood seeds its warning read (aasFloodSeeds), so that the
  // panel plans it again when a point entity change makes them others; empty when not read
  std::optional<std::vector<AasFloodSeed>> floodSeeds;
};

struct AasEditOptions
{
  // Merge: a lift above this warns (8 u, the user's ruling)
  float liftWarning = 8.0f;
  // Merge: a lift above this refuses; below 0: the type's step height
  float liftRefusal = -1.0f;
};

/**
 * Delete: brushes that remove the selected areas of the overlay's type at the next compile,
 * from just under the floor to the ceiling or sky above it (a lower brush would leave a floor
 * on its top; under a terrain tile, its underside), their sides drawn in from the floors'
 * edges by the box's reach where another area lies across and left on the edge where a wall
 * does. Phase 2C H4 fix 1: one prism a group of adjacent selected floors whose convex hull
 * takes no floor that is not selected (a flat bottom under the group's lowest ground); one
 * prism a floor polygon only where a hull would. Above AasDeleteManyBrushes brushes a warning
 * says that one hand-drawn func_aas_solid box may serve better; H4 fix 2: only for a compact
 * region (AasDeleteCompactShare), saying what the box still wins (a smaller map; on a large
 * region, fewer areas).
 * DeleteType writes them into a func_aas_solid listing the type (no other type changes);
 * DeleteAll as editor/aassolid world brushes (every type: others lists what they lose).
 * Reads the map for the ceilings and the ground; never changes it.
 */
AasEditPlan planAasDelete(
  const Map& map,
  const AasOverlay& overlay,
  const std::vector<uint32_t>& areas,
  AasEditKind kind,
  const std::vector<AasOtherType>& others = {});

/**
 * Merge (the editor's "Ramp over selected floors (monster clip)"): one common/monster_clip
 * prism whose expanded top becomes one floor over the selected areas at the next compile: its
 * outline the convex hull of their floors, drawn in by the box's reach where another area
 * lies across or the ground drops away under its edge, its top the plane over their floors
 * (flat when they are, else a fitted walkable plane), lowered by the box's lift on a slope.
 * Refused: floors that are not one connected group, a lift above the refusal height, a floor
 * of another level above or below inside the hull, a drop under the hull that no selected
 * floor covers, a hull too narrow for the box. Areas of the same level inside the hull that
 * are not selected are listed (neighbours) and warned. It makes the AI floor and the collision
 * agree; it gives fewer areas only between walls or deep drops (AasRampAreasNote).
 */
AasEditPlan planAasMerge(
  const Map& map,
  const AasOverlay& overlay,
  const std::vector<uint32_t>& areas,
  const AasEditOptions& options = {},
  const std::vector<AasOtherType>& others = {});

// ---- writing --------------------------------------------------------------------------

/**
 * Why a plan cannot be written into the map now, or nullopt: a Doom 3 map is needed; the
 * open group or current layer must not be locked, hidden, left out of the export or linked.
 */
std::optional<std::string> aasEditWriteProblem(const Map& map);

struct AasEditWriteResult
{
  bool committed = false;
  std::string error;
  GroupNode* group = nullptr;   // the new group (selected)
  EntityNode* entity = nullptr; // DeleteType: the func_aas_solid in it
  std::vector<Node*> nodes;     // every node written: the group, the entity, the brushes
};

/**
 * Writes the plan as one undo step: a new group named plan.groupName in the open group or
 * the current layer, holding the brushes (DeleteType: a func_aas_solid made from its
 * definition, aas_types = the type, holding them); selects the group. Refused with a reason
 * when the plan is refused or empty, aasEditWriteProblem says why not, or staleReason is not
 * empty (the panel's: the map changed since the compile that wrote the overlay, other than
 * by H4's own writes).
 */
AasEditWriteResult writeAasEditPlan(
  Map& map, const AasEditPlan& plan, std::string_view staleReason = {});

} // namespace tb::mdl
