/*
 Copyright (C) 2026 NecroGame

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

#include "base/Result.h"
#include "mdl/Brush.h"
#include "mdl/SurfaceAttributes.h"
#include "mdl/UvAttributes.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace tb::mdl
{
class Map;
enum class MapFormat;

/**
 * Visportal curtains (stage 2C-7, K4): thin world brushes that split an open map into render
 * areas, the mapper's form of the openmap recipe. A curtain is a 64-unit slab from 32 units
 * inside the hull's floor to 32 units inside the sky; one of its two large faces is the
 * visportal, the other five faces are nodraw. A solid 128 x 128 post of the same height
 * stands at every crossing and at every curtain end, so no two curtains on one plane touch
 * in the open (dmap gives touching coplanar visportals one portal between them).
 */
inline constexpr double CurtainThickness = 64.0;
inline constexpr double CurtainPostSize = 128.0;
inline constexpr double CurtainOverlap = 32.0;
inline constexpr double CurtainMinSpacing = 2.0 * CurtainPostSize;
inline constexpr size_t CurtainMaxBrushes = 65536;
// The game's g_pvsMaxPortals default: past it the game builds no PVS (every area sees every
// other), and a curtain gives the PVS two portals.
inline constexpr size_t CurtainMaxPvsPortals = 40960;
// Material names as the editor holds them for Doom 3: below the game's material root
// "textures" (the compiler reads a Valve 220 map's names with "textures/" in front).
inline const std::string CurtainPortalMaterial = "editor/visportal";
inline const std::string CurtainOtherMaterial = "common/nodraw";
// An opaque material for the posts when the current one is not (caulk: forceOpaque, not drawn).
inline const std::string CurtainFallbackPostMaterial = "common/caulk";

enum class CurtainLayout
{
  Grid,
  Polyline,
};

struct VisportalCurtainSettings
{
  CurtainLayout layout = CurtainLayout::Grid;

  // Grid: curtains on the lines x = originX + k * spacing and y = originY + k * spacing that
  // lie inside the region, at least CurtainMinSpacing from the span's edges; each runs across
  // the whole span and ends at its edges.
  // The region is rounded out to whole units; only its x and y are used. The spacing and the
  // origin are rounded to the nearest whole unit; a spacing under CurtainMinSpacing, a grid
  // with no line inside the region, one of more than CurtainMaxBrushes curtains and posts and
  // one whose curtains give the game's PVS more than CurtainMaxPvsPortals portals are refused.
  std::optional<vm::bbox3d> region;
  // The extent the grid's curtains run across, wall to wall (the open space inside the hull),
  // so that each one seals; the region only chooses the lines. Empty: the region itself.
  std::optional<vm::bbox3d> span;
  double spacing = 4096.0;
  double originX = 0.0;
  double originY = 0.0;

  // Polyline: the curtains run from point to point (x and y rounded to the nearest whole unit,
  // z ignored); closed adds the segment from the last point back to the first. A segment
  // shorter than CurtainMinSpacing along its main axis is refused.
  std::vector<vm::vec3d> points;
  bool closed = false;

  // Curtains and posts run from bottomZ to topZ (rounded to the nearest whole unit; the top
  // must lie above the bottom).
  double bottomZ = 0.0;
  double topZ = 0.0;

  // The posts' material, read by createVisportalCurtains (empty means the map's current
  // material); planVisportalCurtains takes the material as its own argument instead.
  std::string postMaterial;
};

struct VisportalCurtainPlan
{
  std::vector<Brush> curtains;
  std::vector<Brush> posts;
};

/**
 * The curtain and post brushes for the settings, or an error that says what is wrong. Reads
 * only its arguments (settings.postMaterial is not used: postMaterial is): every vertex lies on
 * whole units, every face plane passes through three such vertices.
 */
Result<VisportalCurtainPlan> planVisportalCurtains(
  const VisportalCurtainSettings& settings,
  MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  const UvAttributes& uvAttributes,
  const SurfaceAttributes& surfaceAttributes,
  const std::string& postMaterial);

struct CurtainCounts
{
  size_t curtains = 0;
  size_t posts = 0;
  // the render areas a grid makes inside a hull with nothing else in it (0 for a line)
  size_t areas = 0;
  // the game's PVS portals: two a curtain
  size_t pvsPortals = 0;
};

/**
 * What the settings would make, or the error planVisportalCurtains would give for them
 * (everything but the brushes and the material): cheap, for the dialog's counts.
 */
Result<CurtainCounts> predictVisportalCurtains(const VisportalCurtainSettings& settings);

/** Visportals are id Tech 4's: the helper is for Doom 3 (Valve) maps. */
bool canCreateVisportalCurtains(const Map& map);

struct CurtainBounds
{
  // The bounds of the world's own brushes (layers and groups, no entity brushes; a layer left
  // out of the export does not count).
  std::optional<vm::bbox3d> world;
  // The sky: the highest piece of flat brushes (lower than wide, touching, their tops within a
  // unit) that covers at least half the area of the largest such piece; its footprint is the
  // hull's. skyBottom is its highest bottom, floorTop the lowest top of the other flat brushes
  // under it (a floor on several levels: the lowest); a curtain runs from floorTop - 32 to
  // skyBottom + 32.
  std::optional<double> floorTop;
  std::optional<double> skyBottom;
  // The open space inside the hull: the sky's footprint less its walls (brushes on it in its
  // outer quarter on a side, thinner than half of it, standing between the floor's top and
  // the sky's bottom; on each side the least inward face of them), from the floor's top to the
  // sky's bottom.
  std::optional<vm::bbox3d> interior;
};

CurtainBounds findCurtainBounds(const Map& map);

/**
 * The grid's region when none is given: the selection's bounds if brushes are selected (cut
 * in x and y to the open space inside the hull when there is one; empty when the selection
 * lies beside it), else the open space inside the hull, else the world brushes' bounds.
 */
std::optional<vm::bbox3d> defaultCurtainRegion(const Map& map, const CurtainBounds& bounds);

struct CurtainPolyline
{
  std::vector<vm::vec3d> points;
  bool closed = false;
  // whether target links gave the order (false for two unlinked point entities)
  bool linked = false;
};

/**
 * The origins of the selected point entities in the order of their "target" links (a chain,
 * or a ring when every one is targeted); two unlinked point entities make one segment.
 * Anything else is an error that says what to link; so is a target key that names no other
 * selected point entity.
 */
Result<CurtainPolyline> curtainPolylineFromSelection(const Map& map);

struct VisportalCurtainReport
{
  size_t curtainCount = 0;
  size_t postCount = 0;
  bool committed = false;
  std::string error;
  // Point entities whose origin lies inside a post, the selected ones left out (the curtains
  // are made all the same).
  std::string warning;
};

/**
 * Why a material cannot make posts, if it cannot: the compiler counts a brush opaque only when
 * each of its materials is, and an open post leaves the crossing's curtains open. The editor's
 * empty material, the visportal, nodraw, a known material whose coverage is not opaque (no
 * stages and no forceOpaque, blended) or that is an area portal, and, once the game's materials
 * are loaded, a name none of them has are refused.
 */
std::optional<std::string> curtainPostMaterialProblem(const Map& map, const std::string& name);

/**
 * Adds the curtains and posts of the settings, in a group of their own ("Visportal curtains
 * <spacing>", "Visportal curtain line"), to the open group or the current layer as one undo
 * step, and selects that group (nothing else stays selected); refused inside a linked group,
 * which would copy them, and in a layer left out of the export. A grid without a region takes defaultCurtainRegion's, without a span
 * the hull's interior. The posts' material must pass curtainPostMaterialProblem. Point
 * entities inside posts are reported in the warning.
 */
VisportalCurtainReport createVisportalCurtains(
  Map& map, const VisportalCurtainSettings& settings);

} // namespace tb::mdl
