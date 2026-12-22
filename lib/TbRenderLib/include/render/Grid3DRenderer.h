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

#include "base/Color.h"
#include "gl/VertexArray.h"
#include "gl/VertexType.h"
#include "render/Renderable.h"

#include "vm/bbox.h"
#include "vm/util.h"
#include "vm/vec.h"

#include <array>
#include <optional>
#include <vector>

namespace tb
{
namespace gl
{
class Camera;
class Gl;
class VboManager;
} // namespace gl

namespace render
{
class RenderBatch;
class RenderContext;

struct Grid3DLodSteps
{
  double fineStep = 16.0;
  double coarseStep = 64.0;

  bool operator==(const Grid3DLodSteps&) const = default;
};

struct Grid3DAxisSegment
{
  vm::axis::type axis = vm::axis::x;
  vm::vec3d start = vm::vec3d::zero();
  vm::vec3d end = vm::vec3d::zero();
  bool valid = false;

  bool operator==(const Grid3DAxisSegment&) const = default;
};

/**
 * Computes power-of-2 LOD fine and coarse grid spacings for the 3D cursor sphere and
 * ambient lattice so dense grids stay legible at distance without aliasing.
 */
Grid3DLodSteps computeGrid3DLodSteps(
  double rawGridStep, float worldUnitsPerPixelAtCursor);

/**
 * Computes the world-space highlight sphere radius from the active displayed grid step
 * and user-configured radius in grid squares (0 disables cursor highlights).
 */
double computeGrid3DSphereRadius(double usedGridStep, int radiusInGridSquares);

/**
 * Computes the 3 closest X/Y/Z grid axis segments forming a camera-facing triad at the
 * grid cell containing `cursorPos`, clipped to `sphereRadius` and `worldBounds`.
 * When `cursorPos` lies on a grid boundary (e.g. a brush face), selects the camera-side
 * grid cell (`abs(C[a] - m*s) <= 1e-3 -> (cameraPos[a] >= m*s) ? m : m-1`).
 */
std::array<Grid3DAxisSegment, 3> computeClosestGrid3DAxisSegments(
  const vm::vec3d& cursorPos,
  const vm::vec3d& cameraPos,
  double step,
  double sphereRadius,
  const vm::bbox3d& worldBounds);

/**
 * Persistent 3D spatial grid renderer for empty space in MapView3D:
 * - Pass 0: subtle 5% ambient 3D lattice around the camera (discarded inside cursor sphere)
 * - Pass 1: grid-scaled cursor-centered 3D grid sphere smoothly fading into ambient/0
 * - Pass 2: 3 closest X/Y/Z RGB axis segments with camera-side brush-face tie-breaking
 */
class Grid3DRenderer : public DirectRenderable
{
public:
  static constexpr int DefaultHighlightRadiusSquares = 2;

private:
  using Vertex = gl::VertexTypes::P3C4::Vertex;

  gl::VertexArray m_ambientArray;
  gl::VertexArray m_sphereArray;
  gl::VertexArray m_highlightArray;

  // Ambient cache key
  bool m_showLattice = true;
  bool m_hasAmbientCache = false;
  vm::vec3d m_cachedAmbientCell = vm::vec3d::zero();
  double m_cachedAmbientStep = 0.0;
  vm::bbox3d m_cachedAmbientBounds;
  Color m_cachedAmbientColor;

  // Cursor sphere + highlight cache key
  bool m_hasCursor = false;
  vm::vec3d m_cursorPos = vm::vec3d::zero();
  double m_sphereRadius = 0.0;
  bool m_hasSphereCache = false;
  vm::vec3d m_cachedCursorPos = vm::vec3d::zero();
  double m_cachedFineStep = 0.0;
  double m_cachedCoarseStep = 0.0;
  double m_cachedSphereRadius = -1.0;
  vm::bbox3d m_cachedSphereBounds;
  Color m_cachedSphereColor;
  Color m_cachedXColor;
  Color m_cachedYColor;
  Color m_cachedZColor;
  std::array<Grid3DAxisSegment, 3> m_cachedHighlights{};

  float m_ambientMaxDist = 512.0f;

public:
  Grid3DRenderer();
  ~Grid3DRenderer() override;

  double activeSphereRadius() const;
  bool latticeEnabled() const;
  bool highlightsEnabled() const;

  void update(
    const gl::Camera& camera,
    const std::optional<vm::vec3d>& cursorPos,
    double rawGridStep,
    const vm::bbox3d& worldBounds);

  void enqueue(RenderBatch& renderBatch);

  void prepare(gl::Gl& gl, gl::VboManager& vboManager) override;
  void render(RenderContext& renderContext) override;

private:
  static std::vector<Vertex> buildAmbientVertices(
    const vm::vec3d& cameraCellOrigin,
    double coarseStep,
    int halfCells,
    const vm::bbox3d& worldBounds,
    const RgbF& gridRgb);

  static std::vector<Vertex> buildSphereVertices(
    const vm::vec3d& cursorPos,
    double fineStep,
    double coarseStep,
    double sphereRadius,
    const vm::bbox3d& worldBounds,
    const std::array<Grid3DAxisSegment, 3>& highlights,
    const RgbF& gridRgb);

  static std::vector<Vertex> buildHighlightVertices(
    const std::array<Grid3DAxisSegment, 3>& highlights,
    const RgbaF& xColor,
    const RgbaF& yColor,
    const RgbaF& zColor);
};

} // namespace render
} // namespace tb
