/*
 Copyright (C) 2026 NecroGame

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

#include "mdl/TerrainGenerator.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <limits>
#include <numeric>
#include <optional>

namespace tb::mdl
{
namespace
{

// the thinnest ground above the bottom
constexpr auto MinThickness = 4;
// what a monster walks up without jumping, and the steepest floor it stands on
constexpr auto StepHeight = 18;
constexpr auto MinFloorCos = 0.7;

int64_t floorDiv(const int64_t a, const int64_t b)
{
  return a / b - (a % b < 0 ? 1 : 0);
}

uint32_t hash(const int32_t x, const int32_t y, const int32_t seed, const uint32_t salt)
{
  auto h = uint32_t(seed) ^ salt;
  h ^= uint32_t(x) + 0x9e3779b9u + (h << 6u) + (h >> 2u);
  h ^= uint32_t(y) + 0x85ebca6bu + (h << 6u) + (h >> 2u);
  h ^= h >> 16u;
  h *= 0x7feb352du;
  h ^= h >> 15u;
  h *= 0x846ca68bu;
  h ^= h >> 16u;
  return h;
}

double hash01(const int32_t x, const int32_t y, const int32_t seed, const uint32_t salt)
{
  return double(hash(x, y, seed, salt) & 0x00FFFFFFu) / double(0x01000000u);
}

double smooth(const double a, const double b, const double x)
{
  const auto t = std::clamp((x - a) / (b - a), 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

/**
 * Gradient noise, about -1..1: 8 integer gradients, quintic fade. Also its derivative in the
 * noise's own coordinates when dx and dy are given.
 */
double gradientNoise(
  const double x,
  const double y,
  const int32_t seed,
  double* dx = nullptr,
  double* dy = nullptr)
{
  static constexpr double gradients[8][2] = {
    {2, 1}, {1, 2}, {-1, 2}, {-2, 1}, {-2, -1}, {-1, -2}, {1, -2}, {2, -1}};
  constexpr auto scale = 0.6324555320336759; // 2 / sqrt(10)

  const auto fx = std::floor(x), fy = std::floor(y);
  const auto tx = x - fx, ty = y - fy;
  const auto ix = int32_t(fx), iy = int32_t(fy);
  double v[4];
  const double* g[4];
  for (int k = 0; k < 4; ++k)
  {
    g[k] = gradients[hash(ix + (k & 1), iy + (k >> 1), seed, 0x51edu) >> 29];
    v[k] = g[k][0] * (tx - (k & 1)) + g[k][1] * (ty - (k >> 1));
  }
  const auto u = tx * tx * tx * (tx * (tx * 6.0 - 15.0) + 10.0);
  const auto w = ty * ty * ty * (ty * (ty * 6.0 - 15.0) + 10.0);
  const auto a = v[0] + (v[1] - v[0]) * u;
  const auto b = v[2] + (v[3] - v[2]) * u;
  if (dx && dy)
  {
    const auto du = 30.0 * tx * tx * (tx - 1.0) * (tx - 1.0);
    const auto dw = 30.0 * ty * ty * (ty - 1.0) * (ty - 1.0);
    const auto ax = g[0][0] + (g[1][0] - g[0][0]) * u + (v[1] - v[0]) * du;
    const auto ay = g[0][1] + (g[1][1] - g[0][1]) * u;
    const auto bx = g[2][0] + (g[3][0] - g[2][0]) * u + (v[3] - v[2]) * du;
    const auto by = g[2][1] + (g[3][1] - g[2][1]) * u;
    *dx = (ax + (bx - ax) * w) * scale;
    *dy = (ay + (by - ay) * w + (b - a) * dw) * scale;
  }
  return (a + (b - a) * w) * scale;
}

/** Voronoi noise, 0..1: cones around scattered points, blended into ridges between them. */
double voronoi(const double x, const double y, const int32_t seed, const double roughness)
{
  const auto cellX = int32_t(std::floor(x)), cellY = int32_t(std::floor(y));
  auto nearest = std::numeric_limits<double>::max();
  auto second = nearest;
  for (int dy = -1; dy <= 1; ++dy)
  {
    for (int dx = -1; dx <= 1; ++dx)
    {
      const auto cx = cellX + dx, cy = cellY + dy;
      const auto ex = x - (double(cx) + hash01(cx, cy, seed, 0x1234u));
      const auto ey = y - (double(cy) + hash01(cx, cy, seed, 0x9abcu));
      const auto distance = std::sqrt(ex * ex + ey * ey);
      if (distance < nearest)
      {
        second = nearest;
        nearest = distance;
      }
      else if (distance < second)
      {
        second = distance;
      }
    }
  }
  const auto peak = 1.0 - std::clamp(nearest / std::sqrt(2.0), 0.0, 1.0);
  const auto ridge = std::clamp((second - nearest) * 1.35, 0.0, 1.0);
  const auto r = std::clamp(roughness, 0.0, 2.0) / 2.0;
  return std::clamp(peak * (1.0 - r) + ridge * r, 0.0, 1.0);
}

/**
 * cos of 0..90 whole degrees times 2^20, so that the dunes come out the same whatever the
 * compiler's math library.
 */
constexpr int32_t Cosines[91] = {
  1048576, 1048416, 1047937, 1047139, 1046022, 1044586, 1042832, 1040760,
  1038371, 1035666, 1032646, 1029311, 1025662, 1021701, 1017429, 1012847,
  1007956, 1002758, 997255, 991448, 985339, 978930, 972223, 965219,
  957922, 950333, 942454, 934288, 925838, 917105, 908093, 898805,
  889243, 879410, 869309, 858943, 848316, 837430, 826289, 814897,
  803256, 791370, 779244, 766880, 754282, 741455, 728402, 715127,
  701634, 687928, 674012, 659890, 645568, 631049, 616338, 601438,
  586356, 571095, 555661, 540057, 524288, 508360, 492277, 476044,
  459665, 443147, 426494, 409711, 392803, 375776, 358634, 341383,
  324028, 306574, 289027, 271391, 253673, 235878, 218011, 200078,
  182083, 164033, 145934, 127789, 109606, 91389, 73145, 54878,
  36595, 18300, 0
};

/** What the landform is at a lattice vertex. */
struct Vertex
{
  double field = 0.0;
  double shelf = 0.0; // terraces: the field stretched over the levels; mesa: the mask
  int32_t level = 0;  // 0: sloped ground; 1 and up: a level that ends in walls
};

class Landform
{
private:
  const TerrainSettings& m_s;
  int32_t m_facet = 1; // heights are read on every m_facet-th vertex
  int64_t m_quantum = 16;
  int64_t m_lowest = 0;
  double m_windX = 1.0;
  double m_windY = 0.0;
  double m_cut = 1.0; // the mesa mask's threshold

public:
  explicit Landform(const TerrainSettings& settings)
    : m_s{settings}
  {
    m_facet = m_s.detail == TerrainDetail::Coarse && m_s.cellSize == 128 ? 2 : 1;
    m_quantum = m_s.detail == TerrainDetail::Fine ? 8 : 16;
    m_lowest = -floorDiv(-(int64_t(m_s.bottom) + MinThickness), m_quantum) * m_quantum;

    const auto degrees = ((m_s.wind % 360) + 360) % 360;
    const auto c = Cosines[degrees % 90] / 1048576.0;
    const auto s = Cosines[90 - degrees % 90] / 1048576.0;
    switch (degrees / 90)
    {
    case 0:
      m_windX = c;
      m_windY = s;
      break;
    case 1:
      m_windX = -s;
      m_windY = c;
      break;
    case 2:
      m_windX = -c;
      m_windY = -s;
      break;
    default:
      m_windX = s;
      m_windY = -c;
      break;
    }
    m_cut = 0.72 - 0.44 * m_s.cover;
  }

  int32_t facet() const { return m_facet; }

  Vertex vertex(const int32_t i, const int32_t j) const
  {
    const auto x = double(i) * m_s.cellSize;
    const auto y = double(j) * m_s.cellSize;
    auto result = Vertex{};
    result.field = m_s.kind == TerrainKind::Dunes ? dunes(x, y) : noise(x, y);
    if (!hasLevels())
    {
      return result;
    }

    auto wall = int32_t(0);
    if (m_s.kind == TerrainKind::Terraces)
    {
      // the noise keeps to about 0.25..0.75
      result.shelf = std::clamp(2.0 * result.field - 0.5, 0.0, 1.0);
      wall = std::min(m_s.levels - 1, int32_t(std::floor(result.shelf * m_s.levels)));
    }
    else
    {
      result.shelf = mesaMask(x, y);
      wall = result.shelf < m_cut
               ? 0
               : 1
                   + std::min(
                     m_s.levels - 1,
                     int32_t(
                       std::floor((result.shelf - m_cut) / (1.0 - m_cut) * m_s.levels)));
    }
    const auto wave = 14.0 * m_s.cellSize;
    const auto open =
      m_s.ramps
      || (m_s.breaks > 0.0 && gradientNoise(x / wave, y / wave, m_s.seed + 77) > 1.0 - 2.0 * m_s.breaks);
    result.level = open ? 0 : 1 + wall;
    return result;
  }

  /** The top of the given level at the vertex, rounded. */
  int64_t top(const Vertex& vertex, const int32_t level) const
  {
    const auto z = int64_t(std::floor(exactTop(vertex, level) / double(m_quantum) + 0.5))
                   * m_quantum;
    return std::max(z, m_lowest);
  }

private:
  bool hasLevels() const
  {
    return m_s.kind == TerrainKind::Mesa || m_s.kind == TerrainKind::Terraces;
  }

  /**
   * Octaves from the feature size down to 4 cells, none shorter than 8 cells ridged.
   * Sharpness blends each octave into a ridged one and warps the domain; erosion damps each
   * octave by the slope of the octaves before it.
   */
  double noise(const double x, const double y) const
  {
    const auto sharpness = m_s.sharpness;
    auto wx = x, wy = y;
    if (sharpness > 0.0)
    {
      const auto wave = 1.5 * m_s.size, amount = 0.25 * sharpness * m_s.size;
      wx = x + amount * gradientNoise(x / wave, y / wave, m_s.seed + 5);
      wy = y + amount * gradientNoise(x / wave, y / wave, m_s.seed + 6);
    }
    const auto gain = 0.75 * m_s.roughness, erode = 6.0 * m_s.erosion;
    const auto shortest = 4.0 * m_s.cellSize, shortestRidge = 8.0 * m_s.cellSize;
    double sum = 0, norm = 0, amp = 1, gx = 0, gy = 0, wave = m_s.size;
    for (int32_t o = 0; o < 16 && wave >= shortest && amp > 0.0; ++o)
    {
      const auto s = wave >= shortestRidge ? sharpness : 0.0;
      double dnx = 0, dny = 0;
      const auto n = gradientNoise(
        wx / wave,
        wy / wave,
        m_s.seed + o * 131,
        erode > 0.0 ? &dnx : nullptr,
        erode > 0.0 ? &dny : nullptr);
      const auto r = 1.0 - std::fabs(n);
      const auto term = (1.0 - s) * (0.5 + 0.5 * n) + s * r * r;
      const auto k = 1.0 / (1.0 + erode * (gx * gx + gy * gy));
      sum += amp * k * term;
      norm += amp;
      if (erode > 0.0)
      {
        const auto slope = (1.0 - s) * 0.5 - 2.0 * s * r * (n < 0.0 ? -1.0 : 1.0);
        gx += amp * k * slope * dnx;
        gy += amp * k * slope * dny;
      }
      amp *= gain;
      wave *= 0.5;
    }
    return sum / norm;
  }

  /**
   * A warped sawtooth along the wind: a smooth windward rise over 72 % of the spacing, then a
   * straight lee face; the height varies slowly.
   */
  double dunes(const double x, const double y) const
  {
    const double size = m_s.size;
    const auto warp =
      0.45 * gradientNoise(x * 5.0 / (12.0 * size), y * 5.0 / (12.0 * size), m_s.seed + 7);
    const auto phase = (x * m_windX + y * m_windY) / size + warp;
    const auto t = phase - std::floor(phase);
    const auto rise = 0.72;
    const auto profile = t < rise ? smooth(0.0, 1.0, t / rise) : 1.0 - (t - rise) / (1.0 - rise);
    return (0.55
            + 0.45
                * gradientNoise(
                  x * 5.0 / (16.0 * size), y * 5.0 / (16.0 * size), m_s.seed + 19))
           * profile;
  }

  double mesaMask(const double x, const double y) const
  {
    const auto wave = 1.5 * m_s.size;
    const auto a = 0.5 + 0.5 * gradientNoise(x / wave, y / wave, m_s.seed + 3001);
    const auto b = 0.5 + 0.5 * gradientNoise(2.0 * x / wave, 2.0 * y / wave, m_s.seed + 3132);
    return (a + 0.5 * b) / 1.5;
  }

  /** How far up a ramp is at q levels: flat for half a level, then up to the next one. */
  double rampLevel(const double q) const
  {
    const auto level = std::min(m_s.levels - 1, int32_t(std::floor(q)));
    return level + (level < m_s.levels - 1 ? smooth(0.5, 1.0, q - level) : 0.0);
  }

  double exactTop(const Vertex& vertex, const int32_t level) const
  {
    const auto ground = m_s.ground + m_s.height * vertex.field;
    if (!hasLevels())
    {
      return ground;
    }
    if (m_s.kind == TerrainKind::Terraces)
    {
      return m_s.ground
             + (level > 0 ? double(level - 1) : rampLevel(vertex.shelf * m_s.levels))
                 * m_s.levelHeight;
    }
    // mesa: plateau k stands k levels above the highest ground
    const auto base = double(m_s.ground) + m_s.height;
    if (level == 1)
    {
      return ground;
    }
    if (level > 1)
    {
      return base + double(level - 1) * m_s.levelHeight;
    }
    if (vertex.shelf < m_cut)
    {
      return ground
             + (base + m_s.levelHeight - ground) * smooth(m_cut - 0.25, m_cut, vertex.shelf);
    }
    return base
           + (1 + rampLevel((vertex.shelf - m_cut) / (1.0 - m_cut) * m_s.levels))
               * m_s.levelHeight;
  }
};

/** The diagonal whose two ends are closer in height; a checkerboard where they tie. */
uint8_t closerDiagonal(
  const int64_t sw,
  const int64_t se,
  const int64_t nw,
  const int64_t ne,
  const int64_t i,
  const int64_t j)
{
  const auto a = std::llabs(sw - ne), b = std::llabs(se - nw);
  return a == b ? uint8_t(uint64_t(i + j) & 1) : uint8_t(a < b ? 0 : 1);
}

TerrainCell makeCell(
  const uint8_t diagonal,
  const std::array<std::array<int32_t, 3>, 2>& tops,
  const int32_t cellSize)
{
  auto cell = TerrainCell{tops, diagonal, {}};
  for (size_t t = 0; t < 2; ++t)
  {
    const auto& c = terrainTriangleCorners(diagonal, t);
    const auto& z = tops[t];
    const auto ax = double(c[1][0] - c[0][0]) * cellSize;
    const auto ay = double(c[1][1] - c[0][1]) * cellSize;
    const auto az = double(z[1]) - z[0];
    const auto bx = double(c[2][0] - c[0][0]) * cellSize;
    const auto by = double(c[2][1] - c[0][1]) * cellSize;
    const auto bz = double(z[2]) - z[0];
    const auto nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
    cell.steep[t] = nz <= MinFloorCos * std::sqrt(nx * nx + ny * ny + nz * nz);
  }
  return cell;
}

/** Flat and Noise. */
void makeNoiseCells(
  const TerrainSettings& s, TerrainGeneration& g, const std::atomic<bool>& cancel)
{
  const auto i0 = g.x / s.cellSize, j0 = g.y / s.cellSize;
  const auto stride = size_t(g.columns + 1);
  auto tops = std::vector<int32_t>(stride * size_t(g.rows + 1), s.ground);
  if (s.kind == TerrainKind::Noise)
  {
    const auto frequency = 1024.0 / double(s.size);
    for (int32_t j = 0; j <= g.rows && !cancel; ++j)
    {
      for (int32_t i = 0; i <= g.columns; ++i)
      {
        const auto u = double(i0 + i) * s.cellSize / 1024.0 * frequency;
        const auto v = double(j0 + j) * s.cellSize / 1024.0 * frequency;
        tops[size_t(j) * stride + size_t(i)] +=
          int32_t(std::floor(s.height * voronoi(u, v, s.seed, s.roughness) + 0.5));
      }
    }
  }
  for (int32_t j = 0; j < g.rows && !cancel; ++j)
  {
    for (int32_t i = 0; i < g.columns; ++i)
    {
      const auto diagonal = uint8_t(uint32_t(i0 + i + j0 + j) & 1);
      auto z = std::array<std::array<int32_t, 3>, 2>{};
      for (size_t t = 0; t < 2; ++t)
      {
        const auto& corners = terrainTriangleCorners(diagonal, t);
        for (size_t k = 0; k < 3; ++k)
        {
          z[t][k] = tops[size_t(j + corners[k][1]) * stride + size_t(i + corners[k][0])];
        }
      }
      g.cells.push_back(makeCell(diagonal, z, s.cellSize));
    }
  }
}

/**
 * The landforms. A triangle takes the lowest level of its three vertices, so that a level
 * ends in a vertical wall along the edges of triangles.
 */
void makeLandformCells(
  const TerrainSettings& s, TerrainGeneration& g, const std::atomic<bool>& cancel)
{
  const auto landform = Landform{s};
  const auto f = landform.facet();
  // the vertices of every facet that the area touches
  const auto i0 = int32_t(floorDiv(g.x / s.cellSize, f) * f);
  const auto j0 = int32_t(floorDiv(g.y / s.cellSize, f) * f);
  const auto i1 = int32_t(-floorDiv(-(g.x / s.cellSize + g.columns), f) * f);
  const auto j1 = int32_t(-floorDiv(-(g.y / s.cellSize + g.rows), f) * f);
  const auto stride = size_t(i1 - i0 + 1);
  auto vertices = std::vector<Vertex>{};
  vertices.reserve(stride * size_t(j1 - j0 + 1));
  for (auto j = j0; j <= j1; ++j)
  {
    if (cancel)
    {
      return;
    }
    for (auto i = i0; i <= i1; ++i)
    {
      vertices.push_back(landform.vertex(i, j));
    }
  }

  const auto vertex = [&](const int32_t i, const int32_t j) -> const Vertex& {
    return vertices[size_t(j - j0) * stride + size_t(i - i0)];
  };
  const auto corner = [&](const int32_t i, const int32_t j, const int32_t level) {
    return landform.top(vertex(i, j), level);
  };
  // the diagonal of the facet whose south west corner is (fi, fj)
  const auto facetDiagonal = [&](const int32_t fi, const int32_t fj, const int32_t level) {
    return closerDiagonal(
      corner(fi, fj, level),
      corner(fi + f, fj, level),
      corner(fi, fj + f, level),
      corner(fi + f, fj + f, level),
      fi / f,
      fj / f);
  };
  // the top at a vertex of that facet: on the plane of the facet's triangle
  const auto top = [&](
                     const int32_t i,
                     const int32_t j,
                     const int32_t fi,
                     const int32_t fj,
                     const int32_t level) -> int64_t {
    if (f == 1)
    {
      return corner(i, j, level);
    }
    const auto sw = corner(fi, fj, level), se = corner(fi + f, fj, level);
    const auto nw = corner(fi, fj + f, level), ne = corner(fi + f, fj + f, level);
    const auto u = i - fi, v = j - fj;
    if (facetDiagonal(fi, fj, level) == 0)
    {
      return v <= u ? sw + (se - sw) / f * u + (ne - se) / f * v
                    : sw + (ne - nw) / f * u + (nw - sw) / f * v;
    }
    return u + v <= f ? sw + (se - sw) / f * u + (nw - sw) / f * v
                      : ne + (nw - ne) / f * (f - u) + (se - ne) / f * (f - v);
  };

  for (int32_t row = 0; row < g.rows; ++row)
  {
    if (cancel)
    {
      return;
    }
    for (int32_t column = 0; column < g.columns; ++column)
    {
      const auto i = g.x / s.cellSize + column, j = g.y / s.cellSize + row;
      const auto fi = int32_t(floorDiv(i, f) * f), fj = int32_t(floorDiv(j, f) * f);
      const auto sw = vertex(i, j).level, se = vertex(i + 1, j).level;
      const auto nw = vertex(i, j + 1).level, ne = vertex(i + 1, j + 1).level;
      // where a wall crosses the cell, its corners are compared on their own levels
      const auto diagonal = sw == se && se == nw && nw == ne
                              ? facetDiagonal(fi, fj, sw)
                              : closerDiagonal(
                                  top(i, j, fi, fj, sw),
                                  top(i + 1, j, fi, fj, se),
                                  top(i, j + 1, fi, fj, nw),
                                  top(i + 1, j + 1, fi, fj, ne),
                                  i,
                                  j);
      auto z = std::array<std::array<int32_t, 3>, 2>{};
      for (size_t t = 0; t < 2; ++t)
      {
        const auto& corners = terrainTriangleCorners(diagonal, t);
        auto level = std::numeric_limits<int32_t>::max();
        for (const auto& c : corners)
        {
          level = std::min(level, vertex(i + c[0], j + c[1]).level);
        }
        for (size_t k = 0; k < 3; ++k)
        {
          z[t][k] = int32_t(top(i + corners[k][0], j + corners[k][1], fi, fj, level));
        }
      }
      g.cells.push_back(makeCell(diagonal, z, s.cellSize));
    }
  }
}

/** Joins the walkable triangles across each edge that is at most a step high. */
std::vector<uint32_t> findWalkableParts(const TerrainGeneration& g)
{
  auto parent = std::vector<uint32_t>(g.cells.size() * 2);
  std::iota(parent.begin(), parent.end(), 0u);
  const auto find = [&](uint32_t t) {
    while (parent[t] != t)
    {
      parent[t] = parent[parent[t]];
      t = parent[t];
    }
    return t;
  };

  // the height of a cell's triangle at the cell's corner, for the one of its triangles that
  // has the edge between two corners
  struct Side
  {
    uint32_t triangle;
    int32_t a;
    int32_t b;
    bool walkable;
  };
  const auto side = [&](
                      const size_t index,
                      const size_t t,
                      const std::array<int32_t, 2> a,
                      const std::array<int32_t, 2> b) -> std::optional<Side> {
    const auto& cell = g.cells[index];
    const auto& corners = terrainTriangleCorners(cell.diagonal, t);
    const auto ka = std::ranges::find(corners, a), kb = std::ranges::find(corners, b);
    return ka != corners.end() && kb != corners.end()
             ? std::optional{Side{
                 uint32_t(index * 2 + t),
                 cell.tops[t][size_t(ka - corners.begin())],
                 cell.tops[t][size_t(kb - corners.begin())],
                 !cell.steep[t]}}
             : std::nullopt;
  };
  const auto outerSide = [&](
                           const size_t index,
                           const std::array<int32_t, 2> a,
                           const std::array<int32_t, 2> b) {
    const auto first = side(index, 0, a, b);
    return first ? *first : *side(index, 1, a, b);
  };
  const auto join = [&](const Side& lhs, const Side& rhs) {
    if (
      lhs.walkable && rhs.walkable && std::abs(lhs.a - rhs.a) <= StepHeight
      && std::abs(lhs.b - rhs.b) <= StepHeight)
    {
      parent[find(lhs.triangle)] = find(rhs.triangle);
    }
  };

  for (size_t i = 0; i < g.cells.size(); ++i)
  {
    const auto diagonal = int32_t(g.cells[i].diagonal);
    const auto a = std::array{diagonal, 0}, b = std::array{1 - diagonal, 1};
    join(*side(i, 0, a, b), *side(i, 1, a, b));
    if ((i + 1) % size_t(g.columns) != 0)
    {
      join(outerSide(i, {1, 0}, {1, 1}), outerSide(i + 1, {0, 0}, {0, 1}));
    }
    if (i + size_t(g.columns) < g.cells.size())
    {
      join(outerSide(i, {0, 1}, {1, 1}), outerSide(i + size_t(g.columns), {0, 0}, {1, 0}));
    }
  }

  auto counts = std::vector<uint32_t>(parent.size(), 0);
  for (size_t i = 0; i < parent.size(); ++i)
  {
    if (!g.cells[i / 2].steep[i % 2])
    {
      ++counts[find(uint32_t(i))];
    }
  }
  std::erase(counts, 0u);
  std::ranges::sort(counts, std::greater{});
  return counts;
}

} // namespace

void setTerrainPreset(TerrainSettings& s, const TerrainKind kind)
{
  // ridges are large and steep: they look the same on fewer brushes
  const auto defaultCellSize = [](const TerrainKind k) {
    return k == TerrainKind::Ridges ? 256 : 128;
  };
  if (s.cellSize == defaultCellSize(s.kind))
  {
    s.cellSize = defaultCellSize(kind);
  }
  s.kind = kind;
  s.ground = s.bottom + 256;
  s.sharpness = 0.0;
  s.erosion = 0.0;
  s.roughness = 0.67;
  s.wind = 37;
  s.detail = TerrainDetail::Medium;
  s.levels = 4;
  s.levelHeight = 128;
  s.ramps = false;
  s.breaks = 0.5;
  s.cover = 0.4;
  switch (kind)
  {
  case TerrainKind::Flat:
  case TerrainKind::Noise:
    s.height = 256;
    s.size = 2048;
    s.roughness = 0.5;
    break;
  case TerrainKind::Plains:
    s.height = 128;
    s.size = 4096;
    s.roughness = 0.5;
    break;
  case TerrainKind::Hills:
    s.height = 320;
    s.size = 2048;
    break;
  case TerrainKind::Dunes:
    s.height = 224;
    s.size = 1280;
    break;
  case TerrainKind::Ridges:
    s.ground = s.bottom + 128;
    s.height = 1800;
    s.size = 4096;
    s.sharpness = 1.0;
    s.erosion = 0.5;
    s.detail = TerrainDetail::Coarse;
    break;
  case TerrainKind::Mesa:
    s.height = 160;
    s.size = 2048;
    s.roughness = 0.5;
    s.levels = 1;
    s.levelHeight = 384;
    s.cover = 0.35;
    break;
  case TerrainKind::Terraces:
    s.height = 768;
    s.size = 4096;
    s.levels = 6;
    break;
  }
  s.size = std::max(s.size, terrainMinSize(kind, s.cellSize));
}

int32_t terrainMinSize(const TerrainKind kind, const int32_t cellSize)
{
  return (kind == TerrainKind::Dunes ? 8 : 4) * cellSize;
}

bool TerrainCell::flat() const
{
  // the triangles' shared corners, then the two corners that are not shared
  const auto shared = diagonal == 0
                        ? tops[0][0] == tops[1][0] && tops[0][2] == tops[1][1]
                        : tops[0][1] == tops[1][0] && tops[0][2] == tops[1][2];
  const auto sum = diagonal == 0 ? tops[0][0] + tops[0][2] : tops[0][1] + tops[0][2];
  const auto others = diagonal == 0 ? tops[0][1] + tops[1][2] : tops[0][0] + tops[1][1];
  return shared && sum == others;
}

const std::array<std::array<int32_t, 2>, 3>& terrainTriangleCorners(
  const uint8_t diagonal, const size_t triangle)
{
  static constexpr std::array<std::array<int32_t, 2>, 3> corners[2][2] = {
    {{{{0, 0}, {1, 0}, {1, 1}}}, {{{0, 0}, {1, 1}, {0, 1}}}},
    {{{{0, 0}, {1, 0}, {0, 1}}}, {{{1, 0}, {1, 1}, {0, 1}}}},
  };
  return corners[diagonal][triangle];
}

TerrainGeneration generateTerrain(
  const TerrainSettings& s, const std::atomic<bool>* cancelFlag)
{
  const auto never = std::atomic<bool>{false};
  const auto& cancel = cancelFlag ? *cancelFlag : never;

  auto g = TerrainGeneration{};
  g.bottom = s.bottom;
  g.cellSize = s.cellSize;
  g.x = int32_t(floorDiv(s.x, s.cellSize) * s.cellSize);
  g.y = int32_t(floorDiv(s.y, s.cellSize) * s.cellSize);
  g.columns =
    std::max(1, int32_t(-floorDiv(-(int64_t(s.x) + s.width - g.x), s.cellSize)));
  g.rows = std::max(1, int32_t(-floorDiv(-(int64_t(s.y) + s.depth - g.y), s.cellSize)));
  g.cells.reserve(size_t(g.columns) * size_t(g.rows));

  if (s.kind == TerrainKind::Flat || s.kind == TerrainKind::Noise)
  {
    makeNoiseCells(s, g, cancel);
  }
  else
  {
    makeLandformCells(s, g, cancel);
  }
  if (cancel)
  {
    g.cancelled = true;
    return g;
  }

  g.minTop = std::numeric_limits<int32_t>::max();
  g.maxTop = std::numeric_limits<int32_t>::min();
  for (const auto& cell : g.cells)
  {
    g.brushCount += cell.flat() ? 1 : 2;
    for (const auto& tops : cell.tops)
    {
      const auto [lo, hi] = std::ranges::minmax(tops);
      g.minTop = std::min(g.minTop, lo);
      g.maxTop = std::max(g.maxTop, hi);
    }
  }
  // a landform's tops are kept above the bottom, where they would come out flat
  if (s.ground < s.bottom + MinThickness || g.minTop < s.bottom + MinThickness)
  {
    g.error = "Ground Z has to be above Bottom Z.";
    return g;
  }
  if (s.kind == TerrainKind::Mesa || s.kind == TerrainKind::Terraces)
  {
    g.walkableParts = findWalkableParts(g);
  }
  return g;
}

} // namespace tb::mdl
