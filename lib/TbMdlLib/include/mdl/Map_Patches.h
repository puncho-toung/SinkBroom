/*
 Copyright (C) 2026 Kristian Duske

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

#include "mdl/BezierPatch.h"
#include "mdl/Map_Brushes.h"
#include "mdl/UvAlignment.h"
#include "mdl/UvCoordSystem.h"
#include "mdl/UvWrap.h"

#include "vm/mat.h"
#include "vm/util.h"
#include "vm/vec.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace tb::mdl
{
class BezierPatch;
class BrushFace;
class Map;
class PatchNode;

void convertSelectionToPatches(Map& map, size_t pointRowCount, size_t pointColumnCount);

bool convertAndMergeBrushesToPatches(Map& map);

bool invertPatches(Map& map);

bool resamplePatches(Map& map, size_t pointRowCount, size_t pointColumnCount);

// lit::engineBounds::MaxPatchSubdivisions
inline constexpr size_t MaxPatchSubdivisions = 64;
inline constexpr PatchSubdivisions DefaultPatchSubdivisions{4, 4};

enum class PatchSubdivisionAxis
{
  Horizontal,
  Vertical
};

// the automatic equivalent of a patch without explicit subdivisions; empty:
// defaultAutomaticPatchSubdivisions
using AutomaticPatchSubdivisions = std::function<PatchSubdivisions(const BezierPatch&)>;

/**
 * Whether the patch is straight in the direction the given count subdivides: Horizontal
 * runs across the point ROWS (the engine's width), Vertical across the columns. Straight
 * when, for every line of control points in that direction and every 3-point span of it
 * (points 0-2, 2-4, ...), the middle point lies within 0.2 units of the infinite line
 * through the other two (within 0.2 of that point when they coincide): the engine's
 * RemoveLinearColumnsRows / ProjectPointOntoVector test (Surface_Patch.cpp) on the
 * control points, in doubles. More steps along a straight direction only add triangles.
 */
bool patchIsStraightAlong(const BezierPatch& patch, PatchSubdivisionAxis axis);

/**
 * The model's own automatic base, used where the engine code cannot give one (an empty
 * AutomaticPatchSubdivisions, a build without the lit preview, a patch the engine code
 * refuses): per direction 1 if the patch is straight along it (patchIsStraightAlong),
 * else DefaultPatchSubdivisions' count.
 */
PatchSubdivisions defaultAutomaticPatchSubdivisions(const BezierPatch& patch);

// The three functions below work out every selected patch's new subdivisions first and
// change only the patches that differ, as one command; they return false and store no
// command when nothing is selected or no selected patch would change. Like every command
// of applyAndSwap (invertPatches included), the command collates with an immediately
// preceding one on the same patches (SwapNodeContentsCommand::doCollateWith, within the
// command processor's collation interval), whatever its name: one undo step for both.

// explicit subdivisions of every selected patch, clamped to 1..MaxPatchSubdivisions;
// nullopt: automatic ("Auto"). Command name "Set Patch Subdivisions".
bool setPatchSubdivisions(Map& map, std::optional<PatchSubdivisions> subdivisions);

// one count of every selected patch, clamped to 1..MaxPatchSubdivisions (0 becomes 1:
// this never makes a patch automatic, which only setPatchSubdivisions(map, nullopt)
// does); an automatic patch takes automatic(patch) for the other count
bool setPatchSubdivisionAxis(
  Map& map,
  PatchSubdivisionAxis axis,
  size_t value,
  const AutomaticPatchSubdivisions& automatic = {});

// both counts of every selected patch + delta, clamped; an automatic patch starts from
// automatic(patch). A count whose direction is straight (patchIsStraightAlong) is left
// as it is (the explicit count, or the automatic base); a patch straight both ways is
// left out (an automatic one stays automatic). Undo names "Increase Patch Subdivisions" / "Decrease Patch
// Subdivisions".
bool adjustPatchSubdivisions(
  Map& map, int delta, const AutomaticPatchSubdivisions& automatic = {});

bool transformControlPoints(
  Map& map,
  const std::vector<vm::vec3d>& controlPointPositions,
  const vm::mat4x4d& transform);

bool setPatchMaterial(Map& map, const std::string& materialName);

bool applyBrushFaceToPatch(
  Map& map,
  const BrushFace& sourceFace,
  PatchNode& targetPatch,
  WrapStyle wrapStyle,
  const std::optional<vm::vec3d>& hitPoint = std::nullopt,
  bool materialOnly = false);

bool applyPatchToPatch(
  Map& map,
  const BezierPatch& sourcePatch,
  PatchNode& targetPatch,
  WrapStyle wrapStyle,
  const std::optional<vm::vec3d>& hitPoint = std::nullopt,
  bool materialOnly = false);

bool setPatchUvOffset(
  Map& map, std::optional<float> xOffset, std::optional<float> yOffset);
bool setPatchUvScale(
  Map& map, std::optional<float> xScale, std::optional<float> yScale);
bool setPatchUvRotation(Map& map, float angle);
bool rotatePatchUv(Map& map, float angleDelta);
bool flipPatchUv(Map& map, bool flipU, bool flipV);
bool flipPatchUvCameraRelative(
  Map& map,
  const vm::vec3f& cameraUp,
  const vm::vec3f& cameraRight,
  vm::direction direction);
bool translatePatchUv(
  Map& map,
  const vm::vec3f& cameraUp,
  const vm::vec3f& cameraRight,
  const vm::vec2f& delta);
bool translatePatchUvInUvSpace(Map& map, const vm::vec2f& deltaTexels);
bool rotatePatchUvAbout(
  Map& map, float angleDeltaDegrees, const vm::vec2f& pivotTexels);
bool scalePatchUvAbout(
  Map& map, const vm::vec2f& factor, const vm::vec2f& pivotTexels);
bool resetPatchUv(Map& map);
bool resetPatchUvToWorld(Map& map);
bool alignPatchUv(Map& map, UvPolicy policy);
bool justifyPatchUv(Map& map, UvJustifyDirection direction, UvPolicy policy);
bool fitPatchUv(
  Map& map, UvFitDirection direction, UvPolicy policy, UvFitMode fitMode);
bool autoFitPatchUv(Map& map);
bool wrapPatchUv(Map& map, UvWrapMode mode, bool seamlessFit = true);

} // namespace tb::mdl
