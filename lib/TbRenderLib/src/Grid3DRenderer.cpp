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

#include "render/Grid3DRenderer.h"

#include "base/PreferenceManager.h"
#include "gl/ActiveShader.h"
#include "gl/Camera.h"
#include "gl/GlInterface.h"
#include "gl/GlUtils.h"
#include "gl/PrimType.h"
#include "gl/Shaders.h"
#include "prefs/Preferences.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"

#include "vm/scalar.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace tb::render
{
namespace
{

constexpr double MinPixelsPerGridCell = 8.0;
constexpr double MinCoarseStep = 64.0;
constexpr double MaxLodStep = 1024.0;
constexpr int AmbientHalfCells = 8;
constexpr double FaceTieBreakEpsilon = 1e-3;
constexpr double GridAlignEpsilon = 1e-4;

bool isMultipleOf(const double coord, const double step)
{
  if (step <= 0.0)
  {
    return false;
  }
  const double q = std::round(coord / step);
  return std::abs(coord - q * step) <= GridAlignEpsilon;
}

std::optional<std::pair<double, double>> clipIntervalToSphereAndBounds(
  const double aMin,
  const double aMax,
  const double centerA,
  const double perpDistSq,
  const double sphereRadius,
  const double worldMinA,
  const double worldMaxA)
{
  const double rSq = sphereRadius * sphereRadius;
  if (perpDistSq >= rSq)
  {
    return std::nullopt;
  }
  const double halfChord = std::sqrt(rSq - perpDistSq);
  const double lo = std::max({aMin, centerA - halfChord, worldMinA});
  const double hi = std::min({aMax, centerA + halfChord, worldMaxA});
  if (hi - lo <= 1e-5)
  {
    return std::nullopt;
  }
  return std::pair{lo, hi};
}

} // namespace

Grid3DLodSteps computeGrid3DLodSteps(
  const double rawGridStep, const float worldUnitsPerPixelAtCursor)
{
  const double baseStep = rawGridStep > 1e-6 ? rawGridStep : 1.0;
  const double minWorldStep =
    std::max(0.0, static_cast<double>(worldUnitsPerPixelAtCursor)) * MinPixelsPerGridCell;

  double fine = baseStep;
  while (fine < minWorldStep && fine < MaxLodStep)
  {
    fine *= 2.0;
  }

  double coarse = fine;
  while (coarse < MinCoarseStep && coarse < MaxLodStep)
  {
    coarse *= 2.0;
  }

  return Grid3DLodSteps{fine, coarse};
}

double computeGrid3DSphereRadius(
  const double usedGridStep, const int radiusInGridSquares)
{
  if (radiusInGridSquares <= 0 || usedGridStep <= 0.0)
  {
    return 0.0;
  }
  return usedGridStep * static_cast<double>(radiusInGridSquares);
}

std::array<Grid3DAxisSegment, 3> computeClosestGrid3DAxisSegments(
  const vm::vec3d& cursorPos,
  const vm::vec3d& cameraPos,
  const double step,
  const double sphereRadius,
  const vm::bbox3d& worldBounds)
{
  auto result = std::array<Grid3DAxisSegment, 3>{};
  const double s = step > 1e-6 ? step : 1.0;

  vm::vec3d corner{};
  std::array<double, 3> cellIndex{};

  for (size_t a = 0u; a < 3u; ++a)
  {
    const double m = std::round(cursorPos[a] / s);
    corner[a] = m * s;
    if (std::abs(cursorPos[a] - m * s) <= FaceTieBreakEpsilon)
    {
      // Camera-side brush-face tie-break: choose the grid cell on the camera's side
      cellIndex[a] = (cameraPos[a] >= m * s) ? m : (m - 1.0);
    }
    else
    {
      cellIndex[a] = std::floor(cursorPos[a] / s);
    }
  }

  for (size_t a = 0u; a < 3u; ++a)
  {
    const size_t b = (a + 1u) % 3u;
    const size_t c = (a + 2u) % 3u;

    auto seg = Grid3DAxisSegment{};
    seg.axis = a;

    // Perpendicular coordinates must lie within world bounds
    if (
      corner[b] < worldBounds.min[b] - GridAlignEpsilon
      || corner[b] > worldBounds.max[b] + GridAlignEpsilon
      || corner[c] < worldBounds.min[c] - GridAlignEpsilon
      || corner[c] > worldBounds.max[c] + GridAlignEpsilon)
    {
      result[a] = seg;
      continue;
    }

    const double db = corner[b] - cursorPos[b];
    const double dc = corner[c] - cursorPos[c];
    const double perpDistSq = db * db + dc * dc;

    const double rawLo = cellIndex[a] * s;
    const double rawHi = (cellIndex[a] + 1.0) * s;

    if (const auto clipped = clipIntervalToSphereAndBounds(
          rawLo,
          rawHi,
          cursorPos[a],
          perpDistSq,
          sphereRadius,
          worldBounds.min[a],
          worldBounds.max[a]))
    {
      auto p0 = corner;
      auto p1 = corner;
      p0[a] = clipped->first;
      p1[a] = clipped->second;
      seg.start = p0;
      seg.end = p1;
      seg.valid = true;
    }

    result[a] = seg;
  }

  return result;
}

Grid3DRenderer::Grid3DRenderer() = default;
Grid3DRenderer::~Grid3DRenderer() = default;

double Grid3DRenderer::activeSphereRadius() const
{
  return m_sphereRadius;
}

bool Grid3DRenderer::latticeEnabled() const
{
  return m_showLattice;
}

bool Grid3DRenderer::highlightsEnabled() const
{
  return m_hasCursor && m_sphereRadius > 0.0;
}

void Grid3DRenderer::update(
  const gl::Camera& camera,
  const std::optional<vm::vec3d>& cursorPos,
  const double rawGridStep,
  const vm::bbox3d& worldBounds)
{
  const auto gridColor = pref(Preferences::GridColor2D);
  const auto gridRgb = gridColor.to<RgbF>();

  const auto refPoint =
    cursorPos ? vm::vec3f{*cursorPos}
              : vm::point_at_distance(camera.viewRay(), 128.0f);
  const float worldUnitsPerPixel = camera.perspectiveScalingFactor(refPoint);
  const auto lod = computeGrid3DLodSteps(rawGridStep, worldUnitsPerPixel);

  // 1. Update camera-cell-cached ambient lattice
  const auto camPos = vm::vec3d{camera.position()};
  m_showLattice = pref(Preferences::Show3DGridLattice);
  m_ambientMaxDist = static_cast<float>(lod.coarseStep * static_cast<double>(AmbientHalfCells));

  if (m_showLattice)
  {
    const auto ambientCell = vm::vec3d{
      std::floor(camPos.x() / lod.coarseStep) * lod.coarseStep,
      std::floor(camPos.y() / lod.coarseStep) * lod.coarseStep,
      std::floor(camPos.z() / lod.coarseStep) * lod.coarseStep,
    };

    if (
      !m_hasAmbientCache || ambientCell != m_cachedAmbientCell
      || lod.coarseStep != m_cachedAmbientStep || worldBounds != m_cachedAmbientBounds
      || gridColor != m_cachedAmbientColor)
    {
      m_ambientArray = gl::VertexArray::move(buildAmbientVertices(
        ambientCell, lod.coarseStep, AmbientHalfCells, worldBounds, gridRgb));
      m_cachedAmbientCell = ambientCell;
      m_cachedAmbientStep = lod.coarseStep;
      m_cachedAmbientBounds = worldBounds;
      m_cachedAmbientColor = gridColor;
      m_hasAmbientCache = true;
    }
  }

  // 2. Update cursor sphere + 3 axis highlights scaled to active grid size
  const int radiusSquares = std::max(0, pref(Preferences::Grid3DHighlightRadius));
  m_sphereRadius = computeGrid3DSphereRadius(lod.fineStep, radiusSquares);
  m_hasCursor = cursorPos.has_value() && m_sphereRadius > 0.0;
  if (!m_hasCursor)
  {
    return;
  }
  m_cursorPos = *cursorPos;

  const auto highlights = computeClosestGrid3DAxisSegments(
    m_cursorPos, camPos, lod.fineStep, m_sphereRadius, worldBounds);

  const auto xAxisPref = pref(Preferences::XAxisColor);
  const auto yAxisPref = pref(Preferences::YAxisColor);
  const auto zAxisPref = pref(Preferences::ZAxisColor);

  const bool cursorMoved =
    !m_hasSphereCache || vm::distance(m_cursorPos, m_cachedCursorPos) > 1e-4;
  if (
    cursorMoved || lod.fineStep != m_cachedFineStep
    || lod.coarseStep != m_cachedCoarseStep
    || std::abs(m_sphereRadius - m_cachedSphereRadius) > 1e-4
    || worldBounds != m_cachedSphereBounds || gridColor != m_cachedSphereColor
    || xAxisPref != m_cachedXColor || yAxisPref != m_cachedYColor
    || zAxisPref != m_cachedZColor || highlights != m_cachedHighlights)
  {
    m_sphereArray = gl::VertexArray::move(buildSphereVertices(
      m_cursorPos,
      lod.fineStep,
      lod.coarseStep,
      m_sphereRadius,
      worldBounds,
      highlights,
      gridRgb));

    const auto xColor = RgbaF{xAxisPref.to<RgbF>(), 0.95f};
    const auto yColor = RgbaF{yAxisPref.to<RgbF>(), 0.95f};
    const auto zColor = RgbaF{zAxisPref.to<RgbF>(), 0.95f};
    m_highlightArray =
      gl::VertexArray::move(buildHighlightVertices(highlights, xColor, yColor, zColor));

    m_cachedCursorPos = m_cursorPos;
    m_cachedFineStep = lod.fineStep;
    m_cachedCoarseStep = lod.coarseStep;
    m_cachedSphereRadius = m_sphereRadius;
    m_cachedSphereBounds = worldBounds;
    m_cachedSphereColor = gridColor;
    m_cachedXColor = xAxisPref;
    m_cachedYColor = yAxisPref;
    m_cachedZColor = zAxisPref;
    m_cachedHighlights = highlights;
    m_hasSphereCache = true;
  }
}

void Grid3DRenderer::enqueue(RenderBatch& renderBatch)
{
  renderBatch.add(this);
}

void Grid3DRenderer::prepare(gl::Gl& gl, gl::VboManager& vboManager)
{
  m_ambientArray.prepare(gl, vboManager);
  m_sphereArray.prepare(gl, vboManager);
  m_highlightArray.prepare(gl, vboManager);
}

void Grid3DRenderer::render(RenderContext& renderContext)
{
  if (!renderContext.showGrid())
  {
    return;
  }

  const float gridAlpha = pref(Preferences::GridAlpha);
  if (gridAlpha <= 0.0f)
  {
    return;
  }

  const bool drawLattice = m_showLattice;
  const bool drawHighlights = highlightsEnabled();
  if (!drawLattice && !drawHighlights)
  {
    return;
  }

  const float ambientAlpha = drawLattice ? std::min(0.05f, gridAlpha) : 0.0f;
  auto& gl = renderContext.gl();
  const auto& camera = renderContext.camera();
  const float dpiScale = renderContext.dpiScale();

  gl.pushAttrib(GL_DEPTH_BUFFER_BIT | GL_LINE_BIT);
  gl.enable(GL_DEPTH_TEST);
  gl.depthMask(GL_FALSE);
  gl.depthFunc(GL_LEQUAL);

  {
    auto shader =
      gl::ActiveShader{gl, renderContext.shaderManager(), gl::Shaders::Grid3DShader};
    shader.set("CameraPos", camera.position());
    shader.set("CursorPos", vm::vec3f{m_cursorPos});
    shader.set("HasCursor", drawHighlights ? 1.0f : 0.0f);
    shader.set("SphereRadius", static_cast<float>(m_sphereRadius));
    shader.set("AmbientMaxDist", m_ambientMaxDist);
    shader.set("GridAlpha", gridAlpha);
    shader.set("AmbientAlpha", ambientAlpha);

    // Passes 0 & 1: depth-biased behind brush faces slightly so grid doesn't z-fight
    gl.depthRange(0.0002, 1.0);
    gl.lineWidth(dpiScale);

    // Pass 0: ambient lattice
    if (drawLattice)
    {
      shader.set("PassMode", 0);
      if (m_ambientArray.setup(gl, shader.program()))
      {
        m_ambientArray.render(gl, gl::PrimType::Lines);
        m_ambientArray.cleanup(gl, shader.program());
      }
    }

    // Pass 1: cursor sphere scaled to grid size
    if (drawHighlights)
    {
      shader.set("PassMode", 1);
      if (m_sphereArray.setup(gl, shader.program()))
      {
        m_sphereArray.render(gl, gl::PrimType::Lines);
        m_sphereArray.cleanup(gl, shader.program());
      }

      // Pass 2: 3 closest X/Y/Z axis segments (with slight forward edge offset)
      gl::glSetEdgeOffset(gl, 0.02);
      gl.depthFunc(GL_LEQUAL);
      gl.lineWidth(2.0f * dpiScale);

      shader.set("PassMode", 2);
      if (m_highlightArray.setup(gl, shader.program()))
      {
        m_highlightArray.render(gl, gl::PrimType::Lines);
        m_highlightArray.cleanup(gl, shader.program());
      }
    }
  }

  gl::glResetEdgeOffset(gl);
  gl.depthFunc(GL_LEQUAL);
  gl.depthMask(GL_TRUE);
  gl.popAttrib();
}

std::vector<Grid3DRenderer::Vertex> Grid3DRenderer::buildAmbientVertices(
  const vm::vec3d& cameraCellOrigin,
  const double coarseStep,
  const int halfCells,
  const vm::bbox3d& worldBounds,
  const RgbF& gridRgb)
{
  auto verts = std::vector<Vertex>{};
  const double extent = coarseStep * static_cast<double>(halfCells);
  const auto colorVec = vm::vec4f{
    gridRgb.get<ColorChannel::r>(),
    gridRgb.get<ColorChannel::g>(),
    gridRgb.get<ColorChannel::b>(),
    1.0f};

  const size_t perAxis = static_cast<size_t>(2 * halfCells + 1);
  verts.reserve(perAxis * perAxis * 3u * 2u);

  for (size_t a = 0u; a < 3u; ++a)
  {
    const size_t b = (a + 1u) % 3u;
    const size_t c = (a + 2u) % 3u;

    const double loA = std::max(worldBounds.min[a], cameraCellOrigin[a] - extent);
    const double hiA = std::min(worldBounds.max[a], cameraCellOrigin[a] + extent);
    if (hiA - loA <= 1e-4)
    {
      continue;
    }

    for (int ib = -halfCells; ib <= halfCells; ++ib)
    {
      const double cb = cameraCellOrigin[b] + static_cast<double>(ib) * coarseStep;
      if (cb < worldBounds.min[b] || cb > worldBounds.max[b])
      {
        continue;
      }
      for (int ic = -halfCells; ic <= halfCells; ++ic)
      {
        const double cc = cameraCellOrigin[c] + static_cast<double>(ic) * coarseStep;
        if (cc < worldBounds.min[c] || cc > worldBounds.max[c])
        {
          continue;
        }

        vm::vec3d p0{};
        vm::vec3d p1{};
        p0[a] = loA;
        p1[a] = hiA;
        p0[b] = p1[b] = cb;
        p0[c] = p1[c] = cc;

        verts.emplace_back(vm::vec3f{p0}, colorVec);
        verts.emplace_back(vm::vec3f{p1}, colorVec);
      }
    }
  }

  return verts;
}

std::vector<Grid3DRenderer::Vertex> Grid3DRenderer::buildSphereVertices(
  const vm::vec3d& cursorPos,
  const double fineStep,
  const double coarseStep,
  const double sphereRadius,
  const vm::bbox3d& worldBounds,
  const std::array<Grid3DAxisSegment, 3>& highlights,
  const RgbF& gridRgb)
{
  auto verts = std::vector<Vertex>{};
  const double s = fineStep > 1e-6 ? fineStep : 1.0;

  const auto coarseColor = vm::vec4f{
    gridRgb.get<ColorChannel::r>(),
    gridRgb.get<ColorChannel::g>(),
    gridRgb.get<ColorChannel::b>(),
    1.0f};
  const auto fineColor = vm::vec4f{
    gridRgb.get<ColorChannel::r>(),
    gridRgb.get<ColorChannel::g>(),
    gridRgb.get<ColorChannel::b>(),
    0.0f};

  for (size_t a = 0u; a < 3u; ++a)
  {
    const size_t b = (a + 1u) % 3u;
    const size_t c = (a + 2u) % 3u;
    const auto& hl = highlights[a];

    const int minIb =
      static_cast<int>(std::ceil((cursorPos[b] - sphereRadius) / s));
    const int maxIb =
      static_cast<int>(std::floor((cursorPos[b] + sphereRadius) / s));
    const int minIc =
      static_cast<int>(std::ceil((cursorPos[c] - sphereRadius) / s));
    const int maxIc =
      static_cast<int>(std::floor((cursorPos[c] + sphereRadius) / s));

    for (int ib = minIb; ib <= maxIb; ++ib)
    {
      const double cb = static_cast<double>(ib) * s;
      if (cb < worldBounds.min[b] || cb > worldBounds.max[b])
      {
        continue;
      }
      const double db = cb - cursorPos[b];

      for (int ic = minIc; ic <= maxIc; ++ic)
      {
        const double cc = static_cast<double>(ic) * s;
        if (cc < worldBounds.min[c] || cc > worldBounds.max[c])
        {
          continue;
        }
        const double dc = cc - cursorPos[c];
        const double perpDistSq = db * db + dc * dc;

        const auto chord = clipIntervalToSphereAndBounds(
          cursorPos[a] - sphereRadius,
          cursorPos[a] + sphereRadius,
          cursorPos[a],
          perpDistSq,
          sphereRadius,
          worldBounds.min[a],
          worldBounds.max[a]);
        if (!chord)
        {
          continue;
        }

        const bool isCoarse =
          isMultipleOf(cb, coarseStep) && isMultipleOf(cc, coarseStep);
        const auto& col = isCoarse ? coarseColor : fineColor;

        const auto emitSpan = [&](const double lo, const double hi) {
          if (hi - lo <= 1e-5)
          {
            return;
          }
          vm::vec3d p0{};
          vm::vec3d p1{};
          p0[a] = lo;
          p1[a] = hi;
          p0[b] = p1[b] = cb;
          p0[c] = p1[c] = cc;
          verts.emplace_back(vm::vec3f{p0}, col);
          verts.emplace_back(vm::vec3f{p1}, col);
        };

        // Highlighted-interval splitting: avoid drawing Pass 1 under Pass 2's highlight
        if (
          hl.valid && std::abs(cb - hl.start[b]) <= GridAlignEpsilon
          && std::abs(cc - hl.start[c]) <= GridAlignEpsilon)
        {
          const double hlLo = std::min(hl.start[a], hl.end[a]);
          const double hlHi = std::max(hl.start[a], hl.end[a]);
          emitSpan(chord->first, std::min(chord->second, hlLo));
          emitSpan(std::max(chord->first, hlHi), chord->second);
        }
        else
        {
          emitSpan(chord->first, chord->second);
        }
      }
    }
  }

  return verts;
}

std::vector<Grid3DRenderer::Vertex> Grid3DRenderer::buildHighlightVertices(
  const std::array<Grid3DAxisSegment, 3>& highlights,
  const RgbaF& xColor,
  const RgbaF& yColor,
  const RgbaF& zColor)
{
  const auto colors = std::array<vm::vec4f, 3>{
    vm::vec4f{
      xColor.get<ColorChannel::r>(),
      xColor.get<ColorChannel::g>(),
      xColor.get<ColorChannel::b>(),
      xColor.get<ColorChannel::a>()},
    vm::vec4f{
      yColor.get<ColorChannel::r>(),
      yColor.get<ColorChannel::g>(),
      yColor.get<ColorChannel::b>(),
      yColor.get<ColorChannel::a>()},
    vm::vec4f{
      zColor.get<ColorChannel::r>(),
      zColor.get<ColorChannel::g>(),
      zColor.get<ColorChannel::b>(),
      zColor.get<ColorChannel::a>()},
  };

  auto verts = std::vector<Vertex>{};
  verts.reserve(6u);
  for (size_t a = 0u; a < 3u; ++a)
  {
    if (!highlights[a].valid)
    {
      continue;
    }
    verts.emplace_back(vm::vec3f{highlights[a].start}, colors[a]);
    verts.emplace_back(vm::vec3f{highlights[a].end}, colors[a]);
  }
  return verts;
}

} // namespace tb::render
