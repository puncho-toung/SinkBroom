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

#include "mdl/Map_Brushes.h"
#include "mdl/UvAlignment.h"
#include "mdl/UvCoordSystem.h"
#include "mdl/UvWrap.h"

#include "vm/mat.h"
#include "vm/util.h"
#include "vm/vec.h"

#include <cstddef>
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
