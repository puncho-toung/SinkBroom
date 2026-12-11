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

#include "vm/bbox.h"
#include "vm/util.h"
#include "vm/vec.h"

#include <optional>
#include <vector>

namespace tb::mdl
{
class BezierPatch;
class BrushFace;
struct UvAttributes;

struct PatchUvSummary
{
  vm::vec2f offset{0.0f, 0.0f};
  vm::vec2f scale{1.0f, 1.0f};
  float rotation = 0.0f;
};

vm::vec2f patchTextureSize(const BezierPatch& patch);
PatchUvSummary computePatchUvSummary(const BezierPatch& patch);

void applyFaceToPatch(
  BezierPatch& patch,
  const BrushFace& sourceFace,
  WrapStyle wrapStyle,
  const std::optional<vm::vec3d>& hitPoint = std::nullopt,
  bool materialOnly = false);

void applyPatchToPatch(
  BezierPatch& targetPatch,
  const BezierPatch& sourcePatch,
  WrapStyle wrapStyle,
  const std::optional<vm::vec3d>& hitPoint = std::nullopt,
  bool materialOnly = false);

void applyPatchToFace(
  BrushFace& targetFace,
  const BezierPatch& sourcePatch,
  WrapStyle wrapStyle,
  bool materialOnly = false);

void setPatchUvOffset(
  BezierPatch& patch, std::optional<float> xOffset, std::optional<float> yOffset);
void setPatchUvScale(
  BezierPatch& patch, std::optional<float> xScale, std::optional<float> yScale);
void setPatchUvRotation(BezierPatch& patch, float newAngleDegrees);
void rotatePatchUv(BezierPatch& patch, float angleDeltaDegrees);
void flipPatchUv(BezierPatch& patch, bool flipU, bool flipV);
void flipPatchUvCameraRelative(
  BezierPatch& patch,
  const vm::vec3d& cameraUp,
  const vm::vec3d& cameraRight,
  vm::direction direction);
void translatePatchUv(
  BezierPatch& patch,
  const vm::vec3d& cameraUp,
  const vm::vec3d& cameraRight,
  const vm::vec2f& deltaTexels);
void translatePatchUvInUvSpace(BezierPatch& patch, const vm::vec2f& deltaTexels);
void rotatePatchUvAbout(
  BezierPatch& patch, float angleDeltaDegrees, const vm::vec2f& pivotTexels);
void scalePatchUvAbout(
  BezierPatch& patch, const vm::vec2f& factor, const vm::vec2f& pivotTexels);
void resetPatchUv(BezierPatch& patch, const UvAttributes& defaultUvAttributes);
void resetPatchUvToWorld(BezierPatch& patch, const UvAttributes& defaultUvAttributes);
void alignPatchUv(BezierPatch& patch, UvPolicy policy);
void justifyPatchUv(BezierPatch& patch, UvJustifyDirection direction, UvPolicy policy);
void fitPatchUv(
  BezierPatch& patch, UvFitDirection direction, UvPolicy policy, UvFitMode fitMode);
void autoFitPatchUv(BezierPatch& patch);
void wrapPatchUv(
  BezierPatch& patch,
  const vm::bbox3d& selectionBounds,
  const vm::vec3d& symmetryAxis,
  UvWrapMode mode,
  bool seamlessFit = true);
} // namespace tb::mdl
