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

#include "mdl/BrushFaceHandle.h"
#include "mdl/HotspotFitter.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace tb::mdl
{
class BezierPatch;
class BrushNode;
struct HotspotEntry;
class Map;
class Node;
class PatchNode;

struct HotspotFitReport
{
  size_t fittedFaces = 0;
  size_t unmatchedFaces = 0;
  size_t fittedPatches = 0;
  size_t unmatchedPatches = 0;
  size_t unloadedFaces = 0;
  size_t refusedFaces = 0;
  bool allRegionsDisabled = false;
  std::vector<BrushFaceHandle> unmatchedFaceHandles;
  std::vector<PatchNode*> unmatchedPatchNodes;

  bool anyApplied() const { return fittedFaces > 0u || fittedPatches > 0u; }
};

/**
 * Fits `faces` to the given hotspot sheet in a single atomic undoable command.
 * Respects session-only region ON/OFF state on `map.hotspotSessionState()`, supports
 * `options.treatAdjoiningAsOne` coplanar clustering, and never aborts the batch when
 * individual faces are unloaded or refused.
 */
HotspotFitReport fitFacesToHotspotSheet(
  Map& map,
  const std::vector<BrushFaceHandle>& faces,
  const HotspotEntry& entry,
  const HotspotFitOptions& options = {},
  std::string commandName = "Fit to Hotspot Sheet");

/**
 * Fits `patches` to the given hotspot sheet in a single atomic undoable command.
 */
HotspotFitReport fitPatchesToHotspotSheet(
  Map& map,
  const std::vector<PatchNode*>& patches,
  const HotspotEntry& entry,
  const HotspotFitOptions& options = {},
  std::string commandName = "Fit Patches to Hotspot Sheet");

/**
 * Fits the currently selected brush faces and patches (`allBrushFaces()` + `allPatches()`)
 * to `entry` in a single undoable transaction.
 */
HotspotFitReport fitSelectedFacesToHotspotSheet(
  Map& map, const HotspotEntry& entry, const HotspotFitOptions& options = {});

/**
 * Steps selected hotspot-material brush faces to the next (`delta > 0`) or previous
 * (`delta < 0`) enabled island on their active hotspot sheet.
 */
HotspotFitReport cycleSelectedHotspotIsland(
  Map& map,
  int delta,
  bool allowTurns = true,
  bool treatAdjoiningAsOne = false);

/**
 * Re-rolls selected hotspot-material brush faces using `rerollSalt`.
 */
HotspotFitReport rerollSelectedHotspotFaces(
  Map& map,
  uint32_t rerollSalt,
  bool allowTurns = true,
  bool treatAdjoiningAsOne = false);

/**
 * Intrinsic auto-fit hook: for each face whose material (or `materialNameOverride` when
 * non-empty) belongs to a hotspot sheet in `map.hotspotLibrary()`, fits the face using
 * its default/last-used sheet. No-op with zero overhead when no hotspot material is
 * involved.
 */
HotspotFitReport autoFitFacesIfHotspotMaterial(
  Map& map,
  const std::vector<BrushFaceHandle>& faces,
  std::string_view materialNameOverride = {},
  const HotspotFitOptions& options = {});

/**
 * Intrinsic auto-fit hook for newly created/modified brush nodes (brush creation, CSG,
 * clip, sweep, terrain). Fast O(1) no-op when no hotspot sheets are loaded.
 */
HotspotFitReport autoFitNodesIfHotspotMaterial(
  Map& map, const std::vector<Node*>& nodes, const HotspotFitOptions& options = {});

/**
 * Flips selected brush faces horizontally or vertically. Hotspot-fitted faces flip
 * strictly within their currently fitted island rectangle (HS D13); non-fitted faces
 * fall back to standard UV scale flip in the same undo command.
 */
bool flipSelectedHotspotFaces(Map& map, bool flipHorizontal);

/**
 * Rotates selected brush faces 90 deg CW or CCW. Hotspot-fitted faces rotate strictly
 * within their currently fitted island rectangle (HS D13); non-fitted faces fall back
 * to standard 90 deg UV rotation in the same undo command.
 */
bool rotateSelectedHotspotFaces(Map& map, bool clockwise);

struct ChangedHotspotSheetMatches
{
  std::string sheetKey;
  std::string sheetName;
  std::vector<BrushFaceHandle> editableFaces;
  std::vector<BrushFaceHandle> lockedFaces;
};

/**
 * Scans the map for brush faces fitted to any previous layout snapshot (`_previous_<k>`)
 * of `entry` that are not already fitted to its current layout. Separates editable faces
 * from faces in locked nodes/layers (HS §3.6, D22).
 */
ChangedHotspotSheetMatches findFacesFittedToPreviousLayouts(
  const Map& map, const HotspotEntry& entry);

/**
 * Re-fits `editableFaces` onto `entry`'s current layout in a single undoable command.
 */
HotspotFitReport refitChangedSheetFaces(
  Map& map,
  const HotspotEntry& entry,
  const std::vector<BrushFaceHandle>& editableFaces);

/**
 * Re-evaluates fitted faces on currently selected brushes (called at drag release so
 * faces that outgrew their previous island switch to a better-fitting island in the same
 * transaction, HS D21).
 */
HotspotFitReport refitSelectedHotspotFittedFaces(Map& map);

/**
 * Re-evaluates fitted faces on the specified brushes (called at drag release when the
 * drag tracked the specific brushes edited, avoiding an O(B_selected) scan).
 */
HotspotFitReport refitHotspotFittedFaces(
  Map& map, const std::vector<BrushNode*>& brushes);

/**
 * Returns true if `face` is currently detected as fitted to any hotspot sheet in
 * `map.hotspotLibrary()` that references `face.materialName()`.
 */
bool isFaceHotspotFitted(const Map& map, const BrushFace& face);

/**
 * Returns true if `patch` is currently detected as fitted to any hotspot sheet in
 * `map.hotspotLibrary()` that references `patch.materialName()`.
 */
bool isPatchHotspotFitted(const Map& map, const BezierPatch& patch);

/**
 * Applies `materialName` to all selected brush faces in a single atomic command.
 * Faces currently detected as hotspot-fitted have their UVs reset to default regular UVs
 * (releasing hotspot sizing); regular faces keep their existing UVs untouched.
 */
bool setMaterialReleasingHotspotFits(Map& map, const std::string& materialName);

/**
 * Resets UVs to default regular UVs on all selected brush faces that are currently
 * detected as hotspot-fitted, without changing their material name.
 */
bool releaseSelectedHotspotFits(Map& map);

} // namespace tb::mdl
