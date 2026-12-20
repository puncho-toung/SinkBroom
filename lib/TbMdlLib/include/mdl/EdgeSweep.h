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

#include "base/Result.h"

#include "vm/vec.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace tb::mdl
{

struct EdgeSweepInput
{
  std::vector<vm::vec3d> face; // counter-clockwise seen from outside, convex, >= 3 points
  vm::vec3d normal;            // outward unit normal
  std::vector<size_t> edges;   // edge i runs from face[i] to face[(i + 1) % face.size()]
  size_t grabbedEdge = 0;      // one of edges: the edge the drag started on
};

struct EdgeSweepParams
{
  double across = 0.0;       // distance across the face from grabbed edge along inward a
  double lift = 0.0;         // distance lifted above the face along outward normal n
  int steps = 4;             // slices per quarter turn, 1..16
  int rollNotches = 0;       // wheel notches adjusting the angle (backward compatibility)
  double gridSize = 0.0;     // > 0: snap the generated points to this grid
  double rollAngle = 0.0;    // explicit angle offset in radians added to the drag angle
  double arcTurnAngle = 90.0; // degrees, 1..180: total sweep arc turn angle
  double pitchAngle = 0.0;    // degrees, -75..+75: launch/pitch tilt relative to face normal
  bool straightOnly = false;  // true: build a straight strip prism extrusion (no bend)
  int elbowSegments = 1;      // 1 = straight riser (default); >= 2 = inner-radius elbow segments per quarter turn
};

enum class EdgeSweepKind
{
  Bend,
  Fold,
  Dome,
  Straight,
};

struct EdgeSweepResult
{
  EdgeSweepKind kind = EdgeSweepKind::Bend;
  std::vector<std::vector<vm::vec3d>> brushes; // one point list per convex brush
  double angle = 0.0;       // radians: the bend, fold or roll angle actually built
  double innerRadius = 0.0; // Bend: inner curve radius (or riser height when elbowSegments == 1)
  double radius = 0.0;      // Bend: active curve strip width / radius R
  double riser = 0.0;       // Bend: vertical riser extrusion height below the curve
  double straight = 0.0;    // Bend: exit-tangent straight run length actually built
  double height = 0.0;      // Bend, Fold, Dome: height of the highest built point above the face
  size_t dropped = 0;       // pieces left out because they would be degenerate
};

/**
 * Sweep kind selected for the input: faces with 5 or more points always build Dome
 * panels; 3- and 4-edged faces Bend with 1 edge, Fold with 2, and Dome with 3+.
 */
EdgeSweepKind edgeSweepKind(const EdgeSweepInput& input);

/**
 * Distance the cursor must travel across the face from the grabbed edge for a quarter
 * turn (at lift = 0).
 */
double edgeSweepReach(const EdgeSweepInput& input);

/**
 * Full extent of the face across the grabbed edge along its inward direction.
 */
double edgeSweepFaceExtent(const EdgeSweepInput& input);

Result<EdgeSweepResult> sweepFaceEdges(
  const EdgeSweepInput& input, const EdgeSweepParams& params);

struct MultiSweepFaceCandidate
{
  size_t faceIndex = 0u;
  vm::vec3d normal;
  vm::vec3d inward;
  vm::vec3d edgeDir;
  double reach = 0.0;
  bool frontFacing = true;
  double faceExtent = 0.0;
  EdgeSweepKind kind = EdgeSweepKind::Bend;
};

struct MultiSweepBrushCandidate
{
  vm::vec3d anchorPoint;
  bool fixedFace = false;
  std::vector<MultiSweepFaceCandidate> candidates;
};

enum class MultiSweepGroupMode
{
  Identical,
  Mirrored,
  Radial,
  Heterogenous,
};

struct MultiSweepResolvedBrush
{
  size_t brushIndex = 0u;
  size_t candidateIndex = 0u;
  size_t faceIndex = 0u;
  vm::vec3d normal;
  vm::vec3d inward;
  vm::vec3d edgeDir;
  double reach = 0.0;
  bool fixedFace = false;
  bool straightOnly = false;
  bool mirrorLiftFromPrimary = false;
  double faceExtent = 0.0;
  EdgeSweepKind kind = EdgeSweepKind::Bend;
};

struct MultiSweepPlan
{
  MultiSweepGroupMode mode = MultiSweepGroupMode::Identical;
  bool symmetricLockstep = false;
  vm::vec3d centroid;
  std::vector<MultiSweepResolvedBrush> brushes;
};

struct MultiSweepBrushDrive
{
  double across = 0.0;
  double lift = 0.0;
  bool straightOnly = false;
};

std::optional<MultiSweepPlan> resolveMultiBrushSweep(
  const std::vector<MultiSweepBrushCandidate>& brushes, const vm::vec3d& dragDir);

std::vector<MultiSweepBrushDrive> evaluateMultiBrushSweep(
  const MultiSweepPlan& plan,
  const vm::vec3d& worldDelta,
  double maxDist,
  double gridStep);

} // namespace tb::mdl
