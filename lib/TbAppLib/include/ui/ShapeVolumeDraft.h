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

#include "ui/GestureTracker.h"

#include "vm/bbox.h"
#include "vm/util.h"
#include "vm/vec.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>

namespace tb
{
namespace mdl
{
class Grid;
} // namespace mdl

namespace render
{
class RenderBatch;
class RenderContext;
} // namespace render

namespace ui
{
class InputState;

/**
 * Holds state for the 2-stage free-form 3D volume drawing workflow used by
 * Cones, Spheres, Stairs, and Arches:
 *   Stage 1 (LMB drag -> release): draws the 2D base footprint.
 *   Stage 2 (mouse move -> LMB click / drag-release / Enter): extrudes the 3rd
 *   dimension freely to form a full 3D bounding volume with unwarped native UVs.
 */
struct ShapeVolumeDraft
{
  vm::bbox3d baseBounds;
  vm::bbox3d currentBounds;
  vm::vec3d extrusionAnchor;
  vm::axis::type extrusionAxis = vm::axis::z;
  double baseCoord = 0.0;
  double initialSign = 1.0;
  float startMouseX = 0.0f;
  float startMouseY = 0.0f;
  bool heightMoved = false;
  std::optional<vm::axis::type> sheetAxis;

  // Stage-2 left-click confirmation gate (prevents Stage 1's own LMB release or an
  // immediate bounce from prematurely committing Stage 2).
  bool stage1Released = false;
  bool confirmClickArmed = false;
  std::chrono::steady_clock::time_point createdAt = std::chrono::steady_clock::now();
};

inline constexpr auto ShapeVolumeConfirmBounceGuard = std::chrono::milliseconds{80};

bool isShapeVolumeConfirmGateOpen(const ShapeVolumeDraft& draft);
void noteShapeVolumeMouseDown(ShapeVolumeDraft& draft, const InputState& inputState);
bool consumeShapeVolumeMouseUp(ShapeVolumeDraft& draft, const InputState& inputState);
bool canCommitShapeVolumeOnClick(ShapeVolumeDraft& draft, const InputState& inputState);

/**
 * Builds an initial non-flat 3D volume bounding box from a 2D planar footprint
 * (`footprintBounds`), extending along `extrusionAxis` from `baseCoord` in
 * `preferredSign` direction by `max(gridSize, snap(min(spanA, spanB)))`.
 */
vm::bbox3d makeInitial3DVolumeBounds(
  const vm::bbox3d& footprintBounds,
  vm::axis::type extrusionAxis,
  double baseCoord,
  double preferredSign,
  const mdl::Grid& grid,
  const vm::bbox3d& worldBounds);

/**
 * Constructs a `ShapeVolumeDraft` entering Stage 2 extrusion from a completed Stage 1
 * footprint drag.
 */
ShapeVolumeDraft makeShapeVolumeDraft(
  const vm::bbox3d& footprintBounds,
  const vm::vec3d& extrusionAnchor,
  vm::axis::type extrusionAxis,
  double baseCoord,
  double preferredSign,
  float releaseMouseX,
  float releaseMouseY,
  const mdl::Grid& grid,
  const vm::bbox3d& worldBounds,
  std::optional<vm::axis::type> sheetAxis = std::nullopt);

/**
 * Updates `draft.currentBounds` along `draft.extrusionAxis` from mouse motion or
 * modifier changes (Shift locks height 1:1 to the max planar extent).
 * Works in 3D view, perpendicular 2D views (ray-to-line projection), and co-axial
 * 2D views (camera-zoom-scaled vertical screen motion).
 * Returns true if `draft.currentBounds` changed.
 */
bool updateShapeVolumeDraftFromInput(
  ShapeVolumeDraft& draft,
  const InputState& inputState,
  const mdl::Grid& grid,
  const vm::bbox3d& worldBounds,
  bool forceTrack = false);

/**
 * Renders the Stage 2 extrusion guide line, handle, and heads-up dimensions overlay.
 */
void renderShapeVolumeOverlay(
  const ShapeVolumeDraft& draft,
  std::string_view shapeName,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch);

/**
 * Creates a lightweight Stage 2 GestureTracker so that LMB-dragging during Stage 2
 * fine-tunes the extrusion height and commits on mouse release (while Escape cancels).
 */
std::unique_ptr<GestureTracker> makeShapeVolumeExtrudeTracker(
  std::function<void(const InputState&)> onUpdate,
  std::function<void()> onCommit,
  std::function<void()> onCancel,
  std::function<void(const InputState&)> onScroll = {});

} // namespace ui
} // namespace tb
