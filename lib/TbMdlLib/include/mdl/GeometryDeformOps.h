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

#include "mdl/Brush.h"
#include "mdl/MapFormat.h"
#include "mdl/PatchGeometryOps.h"

#include "kd/result.h"

#include "vm/bbox.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace tb::mdl
{

struct BevelBrushResult
{
  Brush brush;
  int usedSegments = 1;
  double usedRadius = 0.0;
};

Result<BevelBrushResult> bevelBrushEdgesDetailed(
  const Brush& origBrush,
  const std::vector<vm::segment3d>& selectedEdges,
  int segments,
  double radius,
  bool snapToGrid,
  double gridStep,
  MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  bool uvLock);

Result<Brush> bevelBrushEdges(
  const Brush& origBrush,
  const std::vector<vm::segment3d>& selectedEdges,
  int segments,
  double radius,
  bool snapToGrid,
  double gridStep,
  MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  bool uvLock);

enum class BevelAllBrushStatus
{
  Beveled,
  Clamped,
  RefusedTooSmall,
  RefusedSliver,
};

struct BevelAllBrushResult
{
  std::optional<Brush> brush;
  BevelAllBrushStatus status = BevelAllBrushStatus::RefusedTooSmall;
  double usedRadius = 0.0;
  int usedSegments = 1;
};

double maxSafeBevelRadiusForBrush(const Brush& brush, double minRemainingEdge = 1.0);

BevelAllBrushResult bevelAllBrushEdges(
  const Brush& origBrush,
  int segments,
  double requestedRadius,
  bool snapToGrid,
  double gridStep,
  MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  bool uvLock);

std::vector<Brush> twistBrush(
  const Brush& origBrush,
  const vm::vec3d& axisDir,
  const vm::vec3d& pivot,
  double minProj,
  double maxProj,
  double totalAngle,
  int slices,
  bool centered,
  bool snapToGrid,
  double gridStep,
  MapFormat mapFormat,
  const vm::bbox3d& worldBounds);

std::vector<Brush> twistBrush(
  const Brush& origBrush,
  size_t axisIdx,
  const vm::vec3d& pivot,
  double minProj,
  double maxProj,
  double totalAngle,
  int slices,
  bool centered,
  bool snapToGrid,
  double gridStep,
  MapFormat mapFormat,
  const vm::bbox3d& worldBounds);

std::vector<Brush> bendBrush(
  const Brush& origBrush,
  const BendSpec& spec,
  int slices,
  bool snapToGrid,
  double gridStep,
  MapFormat mapFormat,
  const vm::bbox3d& worldBounds);

Result<Brush> buildDisconnectedExtrudedBrush(
  const Brush& origBrush,
  size_t faceIndex,
  const vm::vec3d& delta,
  MapFormat mapFormat,
  const vm::bbox3d& worldBounds);

} // namespace tb::mdl
