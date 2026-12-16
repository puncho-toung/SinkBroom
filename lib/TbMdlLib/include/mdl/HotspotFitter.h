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

#include "base/Result.h"
#include "mdl/HotspotSheet.h"

#include "vm/vec.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tb
{
class Logger;

namespace gl
{
class Material;
class MaterialManager;
} // namespace gl

namespace mdl
{
class BezierPatch;
class Brush;
class BrushFace;
class Map;
class PatchNode;

struct HotspotFaceFrame
{
  vm::vec3d uAxis;
  vm::vec3d vAxis;
  double uMin = 0.0;
  double uMax = 0.0;
  double vMin = 0.0;
  double vMax = 0.0;

  double width() const { return uMax - uMin; }
  double height() const { return vMax - vMin; }
};

struct HotspotFitOptions
{
  bool allowTurns = true;
  bool treatAdjoiningAsOne = false;
  uint64_t mapSeed = 0;
  uint32_t rerollSalt = 0;
  // Optional per-application sliding salt (defaults to sessionState->applicationCounter()).
  std::optional<uint64_t> applicationSalt;
  // When set, forces this specific island ID (bypasses scoring & session disable).
  std::optional<uint32_t> forceIslandId;
  // When non-zero, steps to the next (+1) or previous (-1) enabled island relative to the
  // currently fitted island ID.
  int islandCycleDelta = 0;
  // Optional explicit starting island ID for cycling (disambiguates identical duplicate
  // loose-texture regions whose UV bounds are indistinguishable).
  std::optional<uint32_t> cycleFromIslandId;
  // Optional material filter (used when auto-fitting a specific material from the
  // Materials tab or Alt-paste on a loose multi-material sheet so the face keeps its
  // requested material).
  std::string restrictToMaterialName;
  // When non-zero, records updates via BrushStrokeCommand so a drag across many faces or
  // patches collates into one compact undo command.
  uint64_t strokeId = 0u;
};

struct HotspotFitChoice
{
  uint32_t islandId = 0;
  int turn = 0; // 0, 1, 2, 3 (90 deg CW quarter-turns)
  bool mirrorU = false;
  bool mirrorV = false;
  bool withinTolerance = true;
  double error = 0.0;
  int polygonShift = 0; // cyclic vertex shift for polygonal islands
};

struct HotspotFitResult
{
  bool applied = false;
  bool withinTolerance = true;
  bool unloadedMaterial = false;
  bool allRegionsDisabled = false;
  std::optional<HotspotFitChoice> choice;
  std::string appliedMaterialName;
  std::string refusalReason;
};

struct HotspotDetectedFit
{
  uint32_t islandId = 0;
  int turn = 0;
  bool mirrorU = false;
  bool mirrorV = false;
  bool isTrim = false;
  int polygonShift = 0;
};

struct HotspotPatchFrame
{
  double width = 0.0;
  double height = 0.0;
  std::vector<double> uNorm;
  std::vector<double> vNorm;
  bool closedU = false;
  bool closedV = false;
  // -1 = none, 0 = row 0, 1 = row R-1, 2 = col 0, 3 = col C-1
  int collapsedEdge = -1;
  bool flipCanonicalU = false;
  bool flipCanonicalV = false;
  bool swapCanonicalUV = false;
  vm::vec3d center;
  vm::vec3d normal;
};

struct HotspotFittedFaceRecord
{
  std::string sheetKey;
  std::string materialName;
  HotspotDetectedFit fit;
  vm::vec3d normal;
  bool fitted = true;
};

/**
 * Zero-allocation case-insensitive check for whether `materialName` belongs to `sheet`
 * (either `sheet.materials` or any island's `sourceMaterial`).
 */
bool materialBelongsToSheet(std::string_view materialName, const HotspotSheet& sheet);

/**
 * Computes the geometry-only tangent frame `(uAxis, vAxis)` and projected face bounds for
 * a brush face (independent of its current UV attributes):
 * - Walls (|normal.z| <= cos(45 deg)): vAxis points down (-proj(worldZ)), uAxis = cross(n, vAxis)
 *   (viewer's right when facing the wall).
 * - Floors / ceilings (|normal.z| > cos(45 deg)): uAxis along the face's longest edge
 *   (canonicalized for deterministic sign, ties to +X), vAxis = cross(uAxis, n).
 */
HotspotFaceFrame computeHotspotFaceFrame(const BrushFace& face);

/**
 * Projects a set of world points into the given `(uAxis, vAxis)` frame and returns the
 * combined bounds (used by Adjoining-as-One fitting).
 */
HotspotFaceFrame computeHotspotGroupFrame(
  const vm::vec3d& uAxis,
  const vm::vec3d& vAxis,
  const std::vector<vm::vec3d>& worldPoints);

/**
 * Returns true if the material is safe for hotspot fitting (loaded, texture size > 1x1,
 * no stage transform, no clamped stage). Otherwise fills `reason` and sets
 * `isUnloaded` when the material is missing or has a 1x1 placeholder size.
 */
bool checkHotspotMaterialUsable(
  const gl::Material* material,
  std::string_view materialName,
  bool& isUnloaded,
  std::string& reason);

/**
 * Picks the best hotspot island & orientation for a face span (`faceW` x `faceH`) using
 * the sheet's islands filtered by `sessionState` (unless `options.forceIslandId` is set).
 * Returns `std::nullopt` if no enabled/matching island exists.
 */
std::optional<HotspotFitChoice> chooseHotspotIsland(
  const HotspotSheet& sheet,
  const std::string& sheetKey,
  const HotspotSessionState* sessionState,
  double faceW,
  double faceH,
  const vm::vec3d& faceCenter,
  const vm::vec3d& faceNormal,
  const HotspotFitOptions& options,
  const std::optional<uint32_t>& currentIslandId,
  bool& allRegionsDisabled);

/**
 * Applies a chosen island & orientation onto `face` using `BrushFace::setParallelUvAxes`
 * with `rotation = 0.0f` (quarter turns baked into axes, mirrors baked into negative
 * scale, unwrapped offset keeping `|st|` minimal inside `[0, 1]`).
 *
 * When `overrideBounds` is provided (for Adjoining-as-One), the face is mapped relative
 * to the merged coplanar group bounds instead of the individual face bounds.
 */
Result<void> applyHotspotIslandToFace(
  BrushFace& face,
  const HotspotSheet& sheet,
  const HotspotIsland& island,
  const HotspotFaceFrame& frame,
  int turn,
  bool mirrorU,
  bool mirrorV,
  const gl::MaterialManager* materialManager,
  const HotspotFaceFrame* overrideBounds = nullptr,
  Logger* logger = nullptr,
  int polygonShift = 0);

/**
 * High-level single-face fit: validates material, resolves enabled islands via
 * `sessionState`, chooses an island, sets the face material (respecting loose-sheet
 * per-island `sourceMaterial`), and applies the exact UV projection.
 */
HotspotFitResult fitBrushFaceToHotspotSheet(
  BrushFace& face,
  const HotspotSheet& sheet,
  const std::string& sheetKey,
  const HotspotSessionState* sessionState,
  const HotspotFitOptions& options,
  const gl::MaterialManager* materialManager,
  const HotspotFaceFrame* overrideFrame = nullptr,
  const vm::vec3d* overrideHashCenter = nullptr,
  Logger* logger = nullptr);

/**
 * Detects whether `face` is currently fitted to one of `sheet`'s islands (or trims),
 * matching texel bounds within `1/16` texel modulo texture size.
 */
std::optional<HotspotDetectedFit> detectHotspotFit(
  const BrushFace& face,
  const HotspotSheet& sheet,
  const gl::MaterialManager* materialManager = nullptr,
  Logger* logger = nullptr);

/**
 * Computes true quadratic Bezier arc-length parameterization, closed-loop / collapsed-pole
 * topology, and canonical world-aligned UV orientation for a BezierPatch.
 */
HotspotPatchFrame computePatchHotspotFrame(const BezierPatch& patch);

/**
 * Applies a chosen hotspot island directly onto a BezierPatch with arc-length
 * parameterization and convex-hull zero-bleed guarantees.
 */
Result<void> applyHotspotIslandToPatch(
  BezierPatch& patch,
  const HotspotSheet& sheet,
  const HotspotIsland& island,
  const HotspotPatchFrame& frame,
  int turn,
  bool mirrorU,
  bool mirrorV,
  const gl::MaterialManager* materialManager,
  Logger* logger = nullptr,
  int polygonShift = 0);

/**
 * High-level single-patch hotspot fit.
 */
HotspotFitResult fitPatchToHotspotSheet(
  BezierPatch& patch,
  const HotspotSheet& sheet,
  const std::string& sheetKey,
  const HotspotSessionState* sessionState,
  const HotspotFitOptions& options,
  const gl::MaterialManager* materialManager,
  Logger* logger = nullptr);

/**
 * Detects whether a BezierPatch is currently fitted to one of `sheet`'s islands.
 */
std::optional<HotspotDetectedFit> detectHotspotFit(
  const BezierPatch& patch,
  const HotspotSheet& sheet,
  const gl::MaterialManager* materialManager = nullptr,
  Logger* logger = nullptr);

/**
 * Flips a hotspot-fitted face horizontally or vertically strictly within its currently
 * fitted island rectangle (HS D13). Returns false if the face is not fitted to `sheet`.
 */
bool flipHotspotFittedFace(
  BrushFace& face,
  const HotspotSheet& sheet,
  bool flipHorizontal,
  const gl::MaterialManager* materialManager = nullptr,
  Logger* logger = nullptr);

/**
 * Rotates a hotspot-fitted face by 90 deg CW (`clockwise == true`) or 90 deg CCW within
 * its currently fitted island rectangle (HS D13). Returns false if the face is not fitted
 * to `sheet`.
 */
bool rotateHotspotFittedFace(
  BrushFace& face,
  const HotspotSheet& sheet,
  bool clockwise,
  const gl::MaterialManager* materialManager = nullptr,
  Logger* logger = nullptr);

/**
 * Captures which faces of `brush` are currently fitted to a hotspot sheet in `map`.
 * Returns an empty vector immediately when `Keep faces fitted` is off or no hotspot
 * sheets are loaded.
 */
std::vector<std::optional<HotspotFittedFaceRecord>> captureBrushHotspotFits(
  const Map& map, const Brush& brush);

/**
 * Returns true if any element in `records` holds a captured fitted-face record.
 */
bool hasAnyCapturedHotspotFits(
  const std::vector<std::optional<HotspotFittedFaceRecord>>& records);

/**
 * Re-fits faces on `brush` that were fitted before an edit (`beforeRecords`).
 * - When `allowIslandChange` is false (live drag, HS D21), keeps each face's previous
 *   island scaled to its new dimensions without re-running candidate search.
 * - When `allowIslandChange` is true (drag release / discrete edit), keeps the previous
 *   island if it is still enabled and within sheet tolerance; otherwise picks the best
 *   enabled island for the new dimensions.
 */
void refitBrushHotspotFits(
  const Map& map,
  Brush& brush,
  const std::vector<std::optional<HotspotFittedFaceRecord>>& beforeRecords,
  bool allowIslandChange,
  bool autoFitNewHotspotFaces = false,
  bool allowSameIndexHint = true);

} // namespace mdl
} // namespace tb
