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

#include "kd/result.h"

#include "vm/bbox.h"
#include "vm/plane.h"
#include "vm/ray.h"
#include "vm/vec.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace tb::mdl
{
class Brush;
class PatchNode;

enum class PatchEdgeSide
{
  Top,
  Bottom,
  Left,
  Right
};

struct PatchSurfaceHit
{
  double distance = 0.0;
  vm::vec3d hitPoint;
  vm::vec3d normal;
};

struct PatchOuterEdgeInfo
{
  PatchEdgeSide side = PatchEdgeSide::Top;
  std::vector<vm::vec3d> polyline;
  vm::vec3d avgOutwardTangent;
};

struct BendSpec
{
  vm::vec3d anchor;
  vm::vec3d spineAxis;
  vm::vec3d bendDir;
  vm::vec3d hingeAxis;
  double spanLength = 1.0;
  double totalAngle = 0.0;
};

vm::vec3d evaluateCantileverBendPoint(const BendSpec& spec, const vm::vec3d& point);

std::optional<PatchSurfaceHit> pickPatchSurfaceClosest(
  const PatchNode& patchNode, const vm::ray3d& pickRay);

std::vector<PatchOuterEdgeInfo> openPatchOuterEdges(const PatchNode& patchNode);

vm::vec3d patchDominantNormal(const BezierPatch& patch);

Result<BezierPatch> extrudePatchOuterEdge(
  const BezierPatch& patch,
  PatchEdgeSide side,
  double distance,
  bool snapToGrid,
  double gridStep,
  const vm::bbox3d& worldBounds);

Result<BezierPatch> bevelPatchEdge(
  const BezierPatch& patch,
  PatchEdgeSide side,
  int segments,
  double radius,
  bool snapToGrid,
  double gridStep,
  const vm::bbox3d& worldBounds);

Result<BezierPatch> twistPatch(
  const BezierPatch& patch,
  const vm::vec3d& axisDir,
  const vm::vec3d& pivot,
  double minProj,
  double maxProj,
  double totalAngle,
  bool centered,
  bool snapToGrid,
  double gridStep,
  const vm::bbox3d& worldBounds);

Result<BezierPatch> twistPatch(
  const BezierPatch& patch,
  size_t axisIdx,
  const vm::vec3d& pivot,
  double minProj,
  double maxProj,
  double totalAngle,
  bool centered,
  bool snapToGrid,
  double gridStep,
  const vm::bbox3d& worldBounds);

Result<BezierPatch> bendPatch(
  const BezierPatch& patch,
  const BendSpec& spec,
  bool snapToGrid,
  double gridStep,
  const vm::bbox3d& worldBounds);

Result<BezierPatch> insetPatchWithVolume(
  const BezierPatch& patch,
  const Brush& volumeBrush,
  bool snapToGrid,
  double gridStep,
  const vm::bbox3d& worldBounds);

BezierPatch snapPatchControlPointsToGrid(const BezierPatch& patch, double gridStep);

/**
 * Clips a Bezier patch against `clipPlane`, keeping the half-space where
 * `clipPlane.point_distance(p) <= 0.0` (matching `Brush::clip`).
 * Returns 0, 1, or more valid quadratic Bezier patches preserving material,
 * explicit subdivisions, UVs, and surface orientation.
 */
std::vector<BezierPatch> clipPatchByPlane(
  const BezierPatch& patch, const vm::plane3d& clipPlane);

struct PatchMergeResult
{
  BezierPatch patch;
  std::vector<size_t> sourceIndices;
};

/**
 * Greedily stitches Bezier patches that share an outer boundary edge (with matching
 * control-point counts or exact shared boundary curve via L2 resampling) into larger
 * continuous Bezier patches. Preserves surface orientation using orientation-preserving
 * 90-degree grid rotations (only inverting a patch if its shared seam runs in opposite
 * order and no orientation-preserving match exists) and keeps UVs continuous across
 * integer tile wraps. Unmerged patches are returned as single-element entries with
 * `sourceIndices.size() == 1`.
 */
std::vector<PatchMergeResult> mergePatches(
  const std::vector<const BezierPatch*>& patches);

} // namespace tb::mdl
