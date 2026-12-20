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
#include "mdl/Brush.h"

#include "vm/bbox.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace tb::mdl
{
class BrushFace;
class BrushNode;
class Map;
enum class MapFormat;
struct SurfaceAttributes;
struct UvAttributes;

enum class BrushBooleanOp
{
  Subtract,
  Union,
  Intersect
};

struct BrushBooleanOptions
{
  bool keepSource = false;      // Subtract & Intersect: retain source brush(es)
  bool convexHullUnion = false; // Union: force single convex hull instead of true boolean union
};

struct BrushBooleanResult
{
  bool applied = false;
  size_t modifiedCount = 0u;
  size_t createdCount = 0u;
  std::string message;
};

struct UnionBrushPiece
{
  Brush brush;
  size_t sourceIndex = 0u;
  bool mergedAll = false;
};

void preserveBrushAttributesAndScale(
  Brush& fragBrush,
  const Brush& origBrush,
  const BrushFace* primaryRefFace = nullptr);

double brushVolume(const Brush& brush);

bool brushesVolumetricallyOverlap(
  const Brush& a, const Brush& b, const vm::bbox3d& worldBounds);

std::optional<Brush> computeBrushOverlap(
  const Brush& a, const Brush& b, const vm::bbox3d& worldBounds);

std::vector<BrushNode*> findOverlappingBrushes(
  const Map& map, const std::vector<BrushNode*>& sources);

Result<std::vector<UnionBrushPiece>> computeBrushUnionPieces(
  const std::vector<const Brush*>& operands,
  MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  const std::string& materialName,
  const UvAttributes& defaultUvAttribs,
  const SurfaceAttributes& defaultSurfaceAttribs,
  bool convexHullMode = false,
  bool allowConvexCollapse = true);

Result<std::vector<Brush>> computeBrushUnion(
  const std::vector<const Brush*>& operands,
  MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  const std::string& materialName,
  const UvAttributes& defaultUvAttribs,
  const SurfaceAttributes& defaultSurfaceAttribs,
  bool convexHullMode = false);

BrushBooleanResult executeBrushBoolean(
  Map& map,
  BrushBooleanOp op,
  const std::vector<BrushNode*>& sources,
  const std::vector<BrushNode*>& targets,
  const BrushBooleanOptions& options = {});

} // namespace tb::mdl
