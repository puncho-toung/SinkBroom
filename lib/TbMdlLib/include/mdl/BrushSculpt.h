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

#include "vm/bbox.h"
#include "vm/vec.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tb::mdl
{
class BrushNode;
class Map;
class PatchNode;

enum class SculptOperation
{
  Raise,
  Lower,
  Level,
  Ramp,
  Smooth,
  Roughen,
  Paint,
  Erase
};

enum class SculptShape
{
  Circle,
  Square,
  Oval,
  Triangle,
  Hexagon,
  Trapezoid
};

struct SculptParams
{
  SculptOperation op = SculptOperation::Raise;
  SculptShape shape = SculptShape::Circle;
  double size = 128.0;
  double intensity = 16.0;
  bool snapToGrid = true;
  bool alsoPaint = false;
  std::string paintMaterial;
  uint64_t randomSeed = 1u;
};

struct SculptFrame
{
  vm::vec3d center;
  vm::vec3d normal;
  vm::vec3d tangent;
  vm::vec3d bitangent;
};

struct SculptBrushResult
{
  std::optional<Brush> singleBrush;
  std::vector<Brush> splitBrushes;
  bool becameNonConvex = false;
};

SculptFrame makeSculptFrame(const vm::vec3d& center, const vm::vec3d& normal);

vm::vec3d sculptPlaneMoveAxis(const vm::vec3d& faceNormal, SculptOperation op);

SculptFrame sculptStrokeFrame(const SculptFrame& startFrame, SculptOperation op);

double sculptShapeNormalizedDistance(SculptShape shape, double u, double v);

std::vector<vm::vec2d> sculptShapeOutline2D(
  SculptShape shape, size_t circleSegments = 48u);

double sculptFalloff(double normalizedDist, double size);

vm::vec3d snapPointToGrid(const vm::vec3d& point, double gridStep);

SculptFrame snapSculptFrameToGrid(const SculptFrame& frame, double gridStep);

/**
 * Rebuilds a brush whose vertices moved according to `movedVertices` (old -> new),
 * optionally applying/erasing `paintMaterial` on faces aligned with `strokeNormal`.
 * Guards against non-convex or invalid deformations: when rejected, sets
 * `becameNonConvex = true` and leaves `singleBrush = std::nullopt` and `splitBrushes` empty.
 */
SculptBrushResult rebuildOrSplitSculptedBrush(
  const Brush& origBrush,
  const std::unordered_map<const BrushVertex*, vm::vec3d>& movedVertices,
  MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  bool uvLock,
  const vm::vec3d& strokeNormal,
  const std::optional<std::string>& paintMaterial = std::nullopt,
  const std::vector<std::pair<vm::vec3d, std::string>>* eraseMaterials = nullptr,
  const std::unordered_set<const BrushVertex*>* paintTouchedVertices = nullptr);

/**
 * Stateful per-stroke sculpt/paint session (TW2).
 *
 * Uses incremental spatial queries via NodeTree (never walking all world brushes on
 * entry), coalesces live strokes via BrushStrokeCommand, switches to preview wireframes
 * when touched selected brush count exceeds `liveBrushLimit`, and guards against
 * non-convex or degenerate deformations while preserving existing brushes.
 */
class BrushSculptSession
{
public:
  using PrePaintMaterialMap =
    std::unordered_map<const BrushNode*, std::vector<std::pair<vm::vec3d, std::string>>>;
  using PrePaintPatchMaterialMap = std::unordered_map<const PatchNode*, std::string>;

private:
  struct PendingSplit
  {
    BrushNode* brushNode = nullptr;
    std::vector<Brush> splitBrushes;
  };

  struct Impl;
  std::unique_ptr<Impl> m_impl;

public:
  BrushSculptSession();
  ~BrushSculptSession();

  BrushSculptSession(BrushSculptSession&&) noexcept;
  BrushSculptSession& operator=(BrushSculptSession&&) noexcept;

  bool active() const;
  bool previewMode() const;
  bool hasPendingSplits() const;
  size_t blockedNonConvexCount() const;

  void beginStroke(
    Map& map,
    const SculptFrame& startFrame,
    const SculptParams& params,
    uint64_t strokeId,
    size_t liveBrushLimit = 256u);

  void applyStep(
    Map& map,
    const vm::vec3d& cursorPos,
    const SculptParams& params,
    PrePaintMaterialMap& prePaintMaterials,
    PrePaintPatchMaterialMap* prePaintPatchMaterials = nullptr);

  bool endStroke(
    Map& map,
    const SculptParams& params,
    PrePaintMaterialMap& prePaintMaterials,
    PrePaintPatchMaterialMap* prePaintPatchMaterials = nullptr);

  void cancelStroke(Map& map);

  std::vector<vm::vec3f> previewEdgeLines() const;
};

} // namespace tb::mdl
