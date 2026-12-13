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

#include "mdl/HotspotFitter.h"

#include "base/Logger.h"
#include "gl/Material.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/EditorContext.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/Map.h"
#include "mdl/ParallelUvCoordSystem.h"
#include "mdl/UvAttributes.h"
#include "mdl/UvCoordSystem.h"

#include "kd/result.h"
#include "kd/string_compare.h"

#include "vm/constants.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <numeric>
#include <ranges>
#include <span>

namespace tb::mdl
{
namespace
{

constexpr double WallCosThreshold = 0.70710678118654752440; // cos(45 deg)
constexpr double DetectTexelTolerance = 1.0 / 16.0;

uint64_t fnv1aMix(uint64_t hash, const uint64_t value)
{
  constexpr uint64_t FnvPrime = 1099511628211ull;
  for (int i = 0; i < 8; ++i)
  {
    const auto byte = static_cast<uint8_t>((value >> (i * 8)) & 0xFFu);
    hash ^= static_cast<uint64_t>(byte);
    hash *= FnvPrime;
  }
  return hash;
}

uint64_t hashFaceKey(
  const vm::vec3d& center,
  const vm::vec3d& normal,
  const uint64_t mapSeed,
  const uint32_t rerollSalt)
{
  uint64_t hash = 14695981039346656037ull;
  hash = fnv1aMix(hash, static_cast<uint64_t>(std::llround(center.x() * 4.0)));
  hash = fnv1aMix(hash, static_cast<uint64_t>(std::llround(center.y() * 4.0)));
  hash = fnv1aMix(hash, static_cast<uint64_t>(std::llround(center.z() * 4.0)));
  hash = fnv1aMix(hash, static_cast<uint64_t>(std::llround(normal.x() * 1000.0)));
  hash = fnv1aMix(hash, static_cast<uint64_t>(std::llround(normal.y() * 1000.0)));
  hash = fnv1aMix(hash, static_cast<uint64_t>(std::llround(normal.z() * 1000.0)));
  hash = fnv1aMix(hash, mapSeed);
  hash = fnv1aMix(hash, static_cast<uint64_t>(rerollSalt));
  // Final avalanche
  hash ^= hash >> 33;
  hash *= 0xff51afd7ed558ccdull;
  hash ^= hash >> 33;
  hash *= 0xc4ceb9fe1a85ec53ull;
  hash ^= hash >> 33;
  return hash;
}

double hashToUnitDouble(const uint64_t hash)
{
  // Top 53 bits -> [0, 1)
  return static_cast<double>(hash >> 11) * (1.0 / 9007199254740992.0);
}

vm::vec3d canonicalizeSign(const vm::vec3d& v)
{
  constexpr double eps = 1e-6;
  if (std::abs(v.x()) > eps)
  {
    return v.x() < 0.0 ? -v : v;
  }
  if (std::abs(v.y()) > eps)
  {
    return v.y() < 0.0 ? -v : v;
  }
  return v.z() < 0.0 ? -v : v;
}

std::pair<vm::vec3d, vm::vec3d> turnedAxes(
  const vm::vec3d& eU, const vm::vec3d& eV, const int turn)
{
  switch (((turn % 4) + 4) % 4)
  {
  case 0:
    return {eU, eV};
  case 1:
    return {eV, -eU};
  case 2:
    return {-eU, -eV};
  case 3:
    return {-eV, eU};
  default:
    return {eU, eV};
  }
}

struct TurnedBounds
{
  double pUMin = 0.0;
  double pUMax = 0.0;
  double pVMin = 0.0;
  double pVMax = 0.0;
};

TurnedBounds turnedFrameBounds(const HotspotFaceFrame& b, const int turn)
{
  switch (((turn % 4) + 4) % 4)
  {
  case 0:
    return {b.uMin, b.uMax, b.vMin, b.vMax};
  case 1:
    return {b.vMin, b.vMax, -b.uMax, -b.uMin};
  case 2:
    return {-b.uMax, -b.uMin, -b.vMax, -b.vMin};
  case 3:
    return {-b.vMax, -b.vMin, b.uMin, b.uMax};
  default:
    return {b.uMin, b.uMax, b.vMin, b.vMax};
  }
}

struct HotspotFitMetrics
{
  bool feasible = false;
  double quality = 0.0;
  double violation = 0.0;
};

double safeDensity(const HotspotSheet& sheet)
{
  return (std::isfinite(sheet.density) && sheet.density > 1e-4) ? sheet.density : 1e-4;
}

double effectiveMaxStretch(const HotspotSheet& sheet)
{
  const double tol =
    std::isfinite(sheet.tolerance) ? sheet.tolerance : HotspotDefaultTolerance;
  return std::min(std::max(tol, 1.0001), HotspotMaxStretchRatio);
}

HotspotFitMetrics evaluateRatiosMetrics(
  const double rU,
  const double rV,
  const HotspotIslandKind kind,
  const double maxStretch)
{
  auto m = HotspotFitMetrics{};
  const double minCompress = HotspotMinCompressRatio;
  const double maxAspect = HotspotMaxAspectRatio;
  const double safeU = std::max(rU, 1e-6);
  const double safeV = std::max(rV, 1e-6);

  switch (kind)
  {
  case HotspotIslandKind::Island: {
    const double aspect = std::max(safeU / safeV, safeV / safeU);
    m.feasible = safeU <= maxStretch + 1e-9 && safeV <= maxStretch + 1e-9
                 && safeU >= minCompress - 1e-9 && safeV >= minCompress - 1e-9
                 && aspect <= maxAspect + 1e-9;
    const double stretchEx =
      std::max({0.0, std::log(safeU / maxStretch), std::log(safeV / maxStretch)});
    const double compressEx =
      std::max({0.0, std::log(minCompress / safeU), std::log(minCompress / safeV)});
    const double aspectEx = std::max(0.0, std::log(aspect / maxAspect));
    m.violation = stretchEx + compressEx + 1.5 * aspectEx;
    m.quality = 2.0 * std::max({0.0, std::log(safeU), std::log(safeV)})
                + 1.5 * std::abs(std::log(safeU / safeV))
                + 1.0 * std::max({0.0, -std::log(safeU), -std::log(safeV)});
    return m;
  }
  case HotspotIslandKind::TrimU: {
    m.feasible = safeV <= maxStretch + 1e-9 && safeV >= minCompress - 1e-9;
    m.violation =
      std::max({0.0, std::log(safeV / maxStretch), std::log(minCompress / safeV)});
    m.quality = 2.0 * std::max(0.0, std::log(safeV))
                + 1.0 * std::max(0.0, -std::log(safeV));
    return m;
  }
  case HotspotIslandKind::TrimV: {
    m.feasible = safeU <= maxStretch + 1e-9 && safeU >= minCompress - 1e-9;
    m.violation =
      std::max({0.0, std::log(safeU / maxStretch), std::log(minCompress / safeU)});
    m.quality = 2.0 * std::max(0.0, std::log(safeU))
                + 1.0 * std::max(0.0, -std::log(safeU));
    return m;
  }
  }
  return m;
}

HotspotFitMetrics evaluateIslandMetrics(
  const HotspotIsland& island,
  const double sheetDensity,
  const double faceW,
  const double faceH,
  const int turn,
  const double maxStretch)
{
  const auto worldSz = islandWorldSize(island, sheetDensity);
  const double iw = std::max(worldSz.x(), 1e-4);
  const double ih = std::max(worldSz.y(), 1e-4);
  const double fw = std::max((turn % 2 == 0) ? faceW : faceH, 1e-4);
  const double fh = std::max((turn % 2 == 0) ? faceH : faceW, 1e-4);
  return evaluateRatiosMetrics(fw / iw, fh / ih, island.kind, maxStretch);
}

bool isBetterMetrics(const HotspotFitMetrics& a, const HotspotFitMetrics& b)
{
  if (a.feasible != b.feasible)
  {
    return a.feasible;
  }
  if (!a.feasible && std::abs(a.violation - b.violation) > 1e-9)
  {
    return a.violation < b.violation;
  }
  return a.quality < b.quality - 1e-9;
}

void clampCoupledRatios(
  double& rU, double& rV, const double maxStretch = HotspotMaxStretchRatio)
{
  rU = std::clamp(rU, HotspotMinCompressRatio, maxStretch);
  rV = std::clamp(rV, HotspotMinCompressRatio, maxStretch);
  if (rU > HotspotMaxAspectRatio * rV)
  {
    rV = rU / HotspotMaxAspectRatio;
  }
  else if (rV > HotspotMaxAspectRatio * rU)
  {
    rU = rV / HotspotMaxAspectRatio;
  }
}

std::vector<vm::vec2d> resolveIslandTexPolygon(
  const HotspotSheet& sheet,
  const HotspotIsland& island,
  const vm::vec2f& loadedSize)
{
  const auto raw = island.effectivePolygon();
  auto out = std::vector<vm::vec2d>{};
  out.reserve(raw.size());

  if (sheet.looseMode && !island.sourceMaterial.empty())
  {
    const double iw = std::max(1.0, static_cast<double>(island.width));
    const double ih = std::max(1.0, static_cast<double>(island.height));
    const double lw = static_cast<double>(loadedSize.x());
    const double lh = static_cast<double>(loadedSize.y());
    for (const auto& v : raw)
    {
      out.emplace_back(
        (static_cast<double>(v.x() - island.x) / iw) * lw,
        (static_cast<double>(v.y() - island.y) / ih) * lh);
    }
    return out;
  }

  const double sx =
    sheet.imageWidth > 0
      ? static_cast<double>(loadedSize.x()) / static_cast<double>(sheet.imageWidth)
      : 1.0;
  const double sy =
    sheet.imageHeight > 0
      ? static_cast<double>(loadedSize.y()) / static_cast<double>(sheet.imageHeight)
      : 1.0;
  for (const auto& v : raw)
  {
    out.emplace_back(static_cast<double>(v.x()) * sx, static_cast<double>(v.y()) * sy);
  }
  return out;
}

double polySignedArea2d(std::span<const vm::vec2d> poly)
{
  if (poly.size() < 3u)
  {
    return 0.0;
  }
  double a = 0.0;
  const size_t n = poly.size();
  for (size_t i = 0; i < n; ++i)
  {
    const auto& p0 = poly[i];
    const auto& p1 = poly[(i + 1) % n];
    a += p0.x() * p1.y() - p1.x() * p0.y();
  }
  return 0.5 * a;
}

vm::vec2d polyCentroid2d(std::span<const vm::vec2d> poly)
{
  if (poly.empty())
  {
    return {0.0, 0.0};
  }
  const double area = polySignedArea2d(poly);
  if (std::abs(area) > 1e-6)
  {
    double cx = 0.0;
    double cy = 0.0;
    const size_t n = poly.size();
    for (size_t i = 0; i < n; ++i)
    {
      const auto& p0 = poly[i];
      const auto& p1 = poly[(i + 1) % n];
      const double cr = p0.x() * p1.y() - p1.x() * p0.y();
      cx += (p0.x() + p1.x()) * cr;
      cy += (p0.y() + p1.y()) * cr;
    }
    return {cx / (6.0 * area), cy / (6.0 * area)};
  }
  double sx = 0.0;
  double sy = 0.0;
  for (const auto& p : poly)
  {
    sx += p.x();
    sy += p.y();
  }
  return {sx / static_cast<double>(poly.size()), sy / static_cast<double>(poly.size())};
}

bool isConvexPoly2d(std::span<const vm::vec2d> poly)
{
  const size_t n = poly.size();
  if (n < 3u || std::abs(polySignedArea2d(poly)) <= 1e-6)
  {
    return false;
  }
  int sign = 0;
  for (size_t i = 0; i < n; ++i)
  {
    const auto& a = poly[i];
    const auto& b = poly[(i + 1) % n];
    const auto& c = poly[(i + 2) % n];
    const double cr = (b.x() - a.x()) * (c.y() - b.y()) - (b.y() - a.y()) * (c.x() - b.x());
    if (std::abs(cr) <= 1e-7)
    {
      continue;
    }
    const int s = cr > 0.0 ? 1 : -1;
    if (sign == 0)
    {
      sign = s;
    }
    else if (sign != s)
    {
      return false;
    }
  }
  return sign != 0;
}

bool pointInPoly2d(const vm::vec2d& pt, std::span<const vm::vec2d> poly)
{
  const size_t n = poly.size();
  if (n < 3u)
  {
    return false;
  }
  bool inside = false;
  for (size_t i = 0, j = n - 1; i < n; j = i++)
  {
    const double xi = poly[i].x();
    const double yi = poly[i].y();
    const double xj = poly[j].x();
    const double yj = poly[j].y();
    if (((yi > pt.y()) != (yj > pt.y()))
        && (pt.x() < (xj - xi) * (pt.y() - yi) / (yj - yi) + xi))
    {
      inside = !inside;
    }
  }
  return inside;
}

double pointToPolyEdgeDist2d(const vm::vec2d& pt, std::span<const vm::vec2d> poly)
{
  double bestSq = std::numeric_limits<double>::max();
  const size_t n = poly.size();
  for (size_t i = 0; i < n; ++i)
  {
    const auto& a = poly[i];
    const auto& b = poly[(i + 1) % n];
    const double abx = b.x() - a.x();
    const double aby = b.y() - a.y();
    const double lenSq = abx * abx + aby * aby;
    double dSq = 0.0;
    if (lenSq <= 1e-18)
    {
      const double dx = pt.x() - a.x();
      const double dy = pt.y() - a.y();
      dSq = dx * dx + dy * dy;
    }
    else
    {
      const double t =
        std::clamp(((pt.x() - a.x()) * abx + (pt.y() - a.y()) * aby) / lenSq, 0.0, 1.0);
      const double dx = pt.x() - (a.x() + t * abx);
      const double dy = pt.y() - (a.y() + t * aby);
      dSq = dx * dx + dy * dy;
    }
    bestSq = std::min(bestSq, dSq);
  }
  return std::sqrt(std::max(0.0, bestSq));
}

bool pointInPolyWithMargin2d(
  const vm::vec2d& pt, std::span<const vm::vec2d> poly, const double margin)
{
  return pointInPoly2d(pt, poly) || pointToPolyEdgeDist2d(pt, poly) <= margin;
}

std::vector<vm::vec2d> insetConvexPolygon2d(
  const std::vector<vm::vec2d>& poly, const double insetPx)
{
  if (insetPx <= 1e-6 || !isConvexPoly2d(poly))
  {
    return poly;
  }
  auto oriented = poly;
  if (polySignedArea2d(oriented) < 0.0)
  {
    std::ranges::reverse(oriented);
  }
  const size_t n = oriented.size();
  struct Line2d
  {
    vm::vec2d p;
    vm::vec2d d;
  };
  auto lines = std::vector<Line2d>{};
  lines.reserve(n);
  for (size_t i = 0; i < n; ++i)
  {
    const auto& a = oriented[i];
    const auto& b = oriented[(i + 1) % n];
    const double dx = b.x() - a.x();
    const double dy = b.y() - a.y();
    const double len = std::hypot(dx, dy);
    if (len <= 1e-9)
    {
      return poly;
    }
    // Positive signed area (+X right, +Y down) -> inward unit normal is (-dy/len, dx/len)
    const auto inward = vm::vec2d{-dy / len, dx / len};
    lines.push_back(Line2d{a + inward * insetPx, {dx / len, dy / len}});
  }

  auto result = std::vector<vm::vec2d>{};
  result.reserve(n);
  for (size_t i = 0; i < n; ++i)
  {
    const auto& l0 = lines[(i + n - 1) % n];
    const auto& l1 = lines[i];
    const double det = l0.d.x() * l1.d.y() - l0.d.y() * l1.d.x();
    if (std::abs(det) <= 1e-9)
    {
      return poly;
    }
    const double rx = l1.p.x() - l0.p.x();
    const double ry = l1.p.y() - l0.p.y();
    const double t = (rx * l1.d.y() - ry * l1.d.x()) / det;
    result.push_back(l0.p + l0.d * t);
  }

  if (polySignedArea2d(result) <= 1.0 || !isConvexPoly2d(result))
  {
    return poly;
  }
  // Ensure every inset vertex remains inside the original polygon
  for (const auto& v : result)
  {
    if (!pointInPolyWithMargin2d(v, oriented, 1e-4))
    {
      return poly;
    }
  }
  return result;
}

struct Affine2d
{
  double m00 = 1.0;
  double m01 = 0.0;
  double m10 = 0.0;
  double m11 = 1.0;
  double b0 = 0.0;
  double b1 = 0.0;

  vm::vec2d apply(const vm::vec2d& p) const
  {
    return {m00 * p.x() + m01 * p.y() + b0, m10 * p.x() + m11 * p.y() + b1};
  }
};

std::pair<double, double> jacobianSingularValues(
  const Affine2d& aff, const double idealScaleU, const double idealScaleV)
{
  // A = diag(idealScaleU, idealScaleV) * M; J = A^{-1}
  const double a00 = idealScaleU * aff.m00;
  const double a01 = idealScaleU * aff.m01;
  const double a10 = idealScaleV * aff.m10;
  const double a11 = idealScaleV * aff.m11;
  const double det = a00 * a11 - a01 * a10;
  if (std::abs(det) <= 1e-12)
  {
    return {std::numeric_limits<double>::max(), 0.0};
  }
  const double invDet = 1.0 / det;
  const double j00 = a11 * invDet;
  const double j01 = -a01 * invDet;
  const double j10 = -a10 * invDet;
  const double j11 = a00 * invDet;

  const double s00 = j00 * j00 + j10 * j10;
  const double s11 = j01 * j01 + j11 * j11;
  const double s01 = j00 * j01 + j10 * j11;
  const double tr = s00 + s11;
  const double disc = std::hypot(s00 - s11, 2.0 * s01);
  const double l1 = std::max(0.0, 0.5 * (tr + disc));
  const double l2 = std::max(0.0, 0.5 * (tr - disc));
  return {std::sqrt(l1), std::sqrt(l2)};
}

Affine2d solveSimilarity2d(
  std::span<const vm::vec2d> src,
  std::span<const vm::vec2d> dst,
  const bool mirrored)
{
  const size_t n = src.size();
  vm::vec2d cSrc{0.0, 0.0};
  vm::vec2d cDst{0.0, 0.0};
  for (size_t i = 0; i < n; ++i)
  {
    cSrc = cSrc + src[i];
    cDst = cDst + dst[i];
  }
  cSrc = cSrc / static_cast<double>(n);
  cDst = cDst / static_cast<double>(n);

  double denom = 0.0;
  double a = 0.0;
  double b = 0.0;
  for (size_t i = 0; i < n; ++i)
  {
    const double sx = src[i].x() - cSrc.x();
    const double sy = (mirrored ? -1.0 : 1.0) * (src[i].y() - cSrc.y());
    const double dx = dst[i].x() - cDst.x();
    const double dy = dst[i].y() - cDst.y();
    denom += sx * sx + sy * sy;
    a += sx * dx + sy * dy;
    b += sx * dy - sy * dx;
  }
  if (denom <= 1e-12)
  {
    return Affine2d{};
  }
  const double ca = a / denom;
  const double sa = b / denom;
  const double signY = mirrored ? -1.0 : 1.0;

  auto aff = Affine2d{};
  aff.m00 = ca;
  aff.m01 = -sa * signY;
  aff.m10 = sa;
  aff.m11 = ca * signY;
  aff.b0 = cDst.x() - (aff.m00 * cSrc.x() + aff.m01 * cSrc.y());
  aff.b1 = cDst.y() - (aff.m10 * cSrc.x() + aff.m11 * cSrc.y());
  return aff;
}

std::optional<Affine2d> solveLeastSquaresAffine2d(
  std::span<const vm::vec2d> src, std::span<const vm::vec2d> dst)
{
  const size_t n = src.size();
  if (n < 3u)
  {
    return std::nullopt;
  }
  // Solve 3x3 normal equations A^T A x = A^T y for [m0, m1, b]
  double sxx = 0.0, sxy = 0.0, sx = 0.0;
  double syy = 0.0, sy = 0.0;
  double rhsX0 = 0.0, rhsX1 = 0.0, rhsX2 = 0.0;
  double rhsY0 = 0.0, rhsY1 = 0.0, rhsY2 = 0.0;
  const double sn = static_cast<double>(n);

  for (size_t i = 0; i < n; ++i)
  {
    const double x = src[i].x();
    const double y = src[i].y();
    const double tx = dst[i].x();
    const double ty = dst[i].y();
    sxx += x * x;
    sxy += x * y;
    syy += y * y;
    sx += x;
    sy += y;
    rhsX0 += x * tx;
    rhsX1 += y * tx;
    rhsX2 += tx;
    rhsY0 += x * ty;
    rhsY1 += y * ty;
    rhsY2 += ty;
  }

  const auto solve3 = [&](const double r0, const double r1, const double r2)
    -> std::optional<std::array<double, 3>> {
    double m[3][4] = {
      {sxx, sxy, sx, r0},
      {sxy, syy, sy, r1},
      {sx, sy, sn, r2},
    };
    for (int col = 0; col < 3; ++col)
    {
      int pivot = col;
      for (int row = col + 1; row < 3; ++row)
      {
        if (std::abs(m[row][col]) > std::abs(m[pivot][col]))
        {
          pivot = row;
        }
      }
      if (std::abs(m[pivot][col]) <= 1e-12)
      {
        return std::nullopt;
      }
      if (pivot != col)
      {
        for (int k = col; k < 4; ++k)
        {
          std::swap(m[col][k], m[pivot][k]);
        }
      }
      const double diag = m[col][col];
      for (int k = col; k < 4; ++k)
      {
        m[col][k] /= diag;
      }
      for (int row = 0; row < 3; ++row)
      {
        if (row == col)
        {
          continue;
        }
        const double factor = m[row][col];
        for (int k = col; k < 4; ++k)
        {
          m[row][k] -= factor * m[col][k];
        }
      }
    }
    return std::array<double, 3>{m[0][3], m[1][3], m[2][3]};
  };

  const auto solX = solve3(rhsX0, rhsX1, rhsX2);
  const auto solY = solve3(rhsY0, rhsY1, rhsY2);
  if (!solX || !solY)
  {
    return std::nullopt;
  }
  return Affine2d{
    (*solX)[0], (*solX)[1], (*solY)[0], (*solY)[1], (*solX)[2], (*solY)[2]};
}

Affine2d shrinkAffineIntoConvexPoly(
  const Affine2d& aff,
  std::span<const vm::vec2d> srcPoly,
  std::span<const vm::vec2d> convexPoly)
{
  const auto center = polyCentroid2d(convexPoly);
  const size_t m = convexPoly.size();
  // Positive signed area (+X right, +Y down) has inward normal (-dy, dx); flip sign if reversed.
  const double orientSign = (polySignedArea2d(convexPoly) < 0.0) ? -1.0 : 1.0;

  double alpha = 1.0;
  for (const auto& sp : srcPoly)
  {
    const auto q = aff.apply(sp);
    const double vx = q.x() - center.x();
    const double vy = q.y() - center.y();
    for (size_t i = 0; i < m; ++i)
    {
      const auto& a = convexPoly[i];
      const auto& b = convexPoly[(i + 1) % m];
      const double nx = orientSign * -(b.y() - a.y());
      const double ny = orientSign * (b.x() - a.x());
      // Half-plane condition: (p - a) . n >= 0
      const double cDist = (center.x() - a.x()) * nx + (center.y() - a.y()) * ny;
      const double vDot = vx * nx + vy * ny;
      if (cDist > 1e-9 && vDot < -1e-9)
      {
        const double maxT = cDist / (-vDot);
        if (maxT < alpha)
        {
          alpha = maxT;
        }
      }
    }
  }
  alpha = std::clamp(alpha, 0.05, 1.0);
  if (alpha >= 1.0 - 1e-9)
  {
    return aff;
  }

  auto out = aff;
  out.m00 *= alpha;
  out.m01 *= alpha;
  out.m10 *= alpha;
  out.m11 *= alpha;
  out.b0 = center.x() + alpha * (aff.b0 - center.x());
  out.b1 = center.y() + alpha * (aff.b1 - center.y());
  return out;
}

std::array<vm::vec2d, 4> inscribedRotatedQuadInConvexPoly(
  std::span<const vm::vec2d> poly, const double theta, const double targetAspect)
{
  const auto center = polyCentroid2d(poly);
  const double orientSign = (polySignedArea2d(poly) < 0.0) ? -1.0 : 1.0;
  const double aspect = std::clamp(targetAspect, 0.1, 10.0);
  const double hw = std::sqrt(aspect);
  const double hh = 1.0 / hw;
  const double c = std::cos(theta);
  const double s = std::sin(theta);

  const std::array<vm::vec2d, 4> dirs = {
    vm::vec2d{(-hw) * c - (-hh) * s, (-hw) * s + (-hh) * c},
    vm::vec2d{(+hw) * c - (-hh) * s, (+hw) * s + (-hh) * c},
    vm::vec2d{(+hw) * c - (+hh) * s, (+hw) * s + (+hh) * c},
    vm::vec2d{(-hw) * c - (+hh) * s, (-hw) * s + (+hh) * c},
  };

  double maxScale = std::numeric_limits<double>::max();
  const size_t m = poly.size();
  for (const auto& d : dirs)
  {
    for (size_t i = 0; i < m; ++i)
    {
      const auto& a = poly[i];
      const auto& b = poly[(i + 1) % m];
      const double nx = orientSign * -(b.y() - a.y());
      const double ny = orientSign * (b.x() - a.x());
      const double cDist = (center.x() - a.x()) * nx + (center.y() - a.y()) * ny;
      const double dDot = d.x() * nx + d.y() * ny;
      if (cDist > 1e-9 && dDot < -1e-9)
      {
        maxScale = std::min(maxScale, cDist / (-dDot));
      }
    }
  }
  if (!std::isfinite(maxScale) || maxScale <= 1e-6)
  {
    maxScale = 1.0;
  }
  return {
    center + dirs[0] * maxScale,
    center + dirs[1] * maxScale,
    center + dirs[2] * maxScale,
    center + dirs[3] * maxScale,
  };
}

struct IslandTexRect
{
  double x = 0.0;
  double y = 0.0;
  double width = 0.0;
  double height = 0.0;
};

IslandTexRect inscribedAxisRectInPoly(std::span<const vm::vec2d> poly)
{
  if (poly.empty())
  {
    return {};
  }
  double minX = poly[0].x();
  double maxX = poly[0].x();
  double minY = poly[0].y();
  double maxY = poly[0].y();
  for (const auto& p : poly)
  {
    minX = std::min(minX, p.x());
    maxX = std::max(maxX, p.x());
    minY = std::min(minY, p.y());
    maxY = std::max(maxY, p.y());
  }

  // Convert to int coords for visual center lookup
  auto intVerts = std::vector<vm::vec2i>{};
  intVerts.reserve(poly.size());
  for (const auto& p : poly)
  {
    intVerts.emplace_back(static_cast<int>(std::llround(p.x())), static_cast<int>(std::llround(p.y())));
  }
  const auto center = hotspotPolygonVisualCenter(intVerts);

  const auto rectFits = [&](const double rx, const double ry, const double rw, const double rh) {
    if (rw <= 1.0 || rh <= 1.0)
    {
      return false;
    }
    const std::array<vm::vec2d, 5> samples = {
      vm::vec2d{rx, ry},
      vm::vec2d{rx + rw, ry},
      vm::vec2d{rx + rw, ry + rh},
      vm::vec2d{rx, ry + rh},
      vm::vec2d{rx + 0.5 * rw, ry + 0.5 * rh},
    };
    for (const auto& sp : samples)
    {
      if (!pointInPolyWithMargin2d(sp, poly, 1e-4))
      {
        return false;
      }
    }
    // Also check edge midpoints for concave polygons
    for (int k = 0; k < 4; ++k)
    {
      const auto mid = 0.5 * (samples[static_cast<size_t>(k)] + samples[static_cast<size_t>((k + 1) % 4)]);
      if (!pointInPolyWithMargin2d(mid, poly, 1e-4))
      {
        return false;
      }
    }
    return true;
  };

  // Binary search max uniform expansion around center along several aspect ratios
  auto best = IslandTexRect{center.x() - 0.5, center.y() - 0.5, 1.0, 1.0};
  double bestArea = 0.0;
  const double maxSpan = std::max(maxX - minX, maxY - minY);
  for (const double aspect : {1.0, 1.5, 0.6667, 2.0, 0.5})
  {
    double lo = 0.0;
    double hi = maxSpan;
    for (int it = 0; it < 20; ++it)
    {
      const double mid = 0.5 * (lo + hi);
      const double rw = mid * std::sqrt(aspect);
      const double rh = mid / std::sqrt(aspect);
      if (rectFits(center.x() - 0.5 * rw, center.y() - 0.5 * rh, rw, rh))
      {
        lo = mid;
      }
      else
      {
        hi = mid;
      }
    }
    const double rw = lo * std::sqrt(aspect);
    const double rh = lo / std::sqrt(aspect);
    if (rw * rh > bestArea)
    {
      bestArea = rw * rh;
      best = IslandTexRect{center.x() - 0.5 * rw, center.y() - 0.5 * rh, rw, rh};
    }
  }
  return best;
}

std::vector<vm::vec2d> extractFacePolygon2d(
  const BrushFace& face, const HotspotFaceFrame& frame)
{
  auto pts = std::vector<vm::vec2d>{};
  if (face.geometry() == nullptr)
  {
    return pts;
  }
  for (const auto* vertex : face.vertices())
  {
    const auto p = vertex->position();
    pts.emplace_back(vm::dot(p, frame.uAxis), vm::dot(p, frame.vAxis));
  }
  if (pts.size() >= 3u && polySignedArea2d(pts) < 0.0)
  {
    std::ranges::reverse(pts);
  }
  return pts;
}

struct PolygonAffineSolution
{
  Affine2d affine;
  HotspotFitMetrics metrics;
  int shift = 0;
  bool mirrored = false;
  bool valid = false;
};

PolygonAffineSolution solveFacePolygonToIsland(
  const std::vector<vm::vec2d>& facePoly,
  const std::vector<vm::vec2d>& islandTexPolyIn,
  const double idealScaleU,
  const double idealScaleV,
  const double maxStretch,
  const bool allowMirror,
  const std::optional<int>& forceShift,
  const bool randomRotation,
  const uint64_t rotHash,
  const std::optional<bool>& forceMirror = std::nullopt)
{
  auto best = PolygonAffineSolution{};
  best.metrics.violation = std::numeric_limits<double>::max();
  best.metrics.quality = std::numeric_limits<double>::max();

  const size_t k = facePoly.size();
  const size_t m = islandTexPolyIn.size();
  if (k < 3u || m < 3u)
  {
    return best;
  }

  const bool convexIsland = isConvexPoly2d(islandTexPolyIn);
  if (k == m && convexIsland)
  {
    auto orientedIsland = islandTexPolyIn;
    if (polySignedArea2d(orientedIsland) < 0.0)
    {
      std::ranges::reverse(orientedIsland);
    }

    auto validShifts = std::vector<PolygonAffineSolution>{};
    const int startShift = forceShift.has_value()
                             ? (((*forceShift % static_cast<int>(m)) + static_cast<int>(m))
                                % static_cast<int>(m))
                             : 0;
    const int endShift = forceShift.has_value() ? (startShift + 1) : static_cast<int>(m);

    const int mirStart = forceMirror.has_value() ? (*forceMirror ? 1 : 0) : 0;
    const int mirEnd = forceMirror.has_value() ? (mirStart + 1) : (allowMirror ? 2 : 1);

    for (int shift = startShift; shift < endShift; ++shift)
    {
      for (int mir = mirStart; mir < mirEnd; ++mir)
      {
        const bool mirrored = (mir == 1);
        auto dst = std::vector<vm::vec2d>{};
        dst.reserve(m);
        for (size_t i = 0; i < m; ++i)
        {
          const size_t idx = mirrored
                               ? ((static_cast<size_t>(shift) + m - i) % m)
                               : ((i + static_cast<size_t>(shift)) % m);
          dst.push_back(orientedIsland[idx]);
        }

        auto candidates = std::array<Affine2d, 2>{};
        size_t candCount = 0u;
        candidates[candCount++] = solveSimilarity2d(facePoly, dst, mirrored);
        if (auto ls = solveLeastSquaresAffine2d(facePoly, dst))
        {
          candidates[candCount++] = *ls;
        }

        for (size_t ci = 0u; ci < candCount; ++ci)
        {
          auto aff = shrinkAffineIntoConvexPoly(candidates[ci], facePoly, orientedIsland);
          const auto [sMax, sMin] = jacobianSingularValues(aff, idealScaleU, idealScaleV);
          if (!std::isfinite(sMax) || sMin <= 1e-6)
          {
            continue;
          }
          const auto metrics =
            evaluateRatiosMetrics(sMax, sMin, HotspotIslandKind::Island, maxStretch);
          const auto sol = PolygonAffineSolution{aff, metrics, shift, mirrored, true};
          if (!best.valid || isBetterMetrics(sol.metrics, best.metrics))
          {
            best = sol;
          }
          if (!mirrored && metrics.feasible)
          {
            // Keep best per-shift feasible solution for discrete random rotation
            auto it = std::ranges::find_if(
              validShifts, [&](const auto& s) { return s.shift == shift; });
            if (it == validShifts.end())
            {
              validShifts.push_back(sol);
            }
            else if (isBetterMetrics(sol.metrics, it->metrics))
            {
              *it = sol;
            }
          }
        }
      }
    }

    if (randomRotation && !forceShift.has_value() && validShifts.size() > 1u)
    {
      best = validShifts[static_cast<size_t>(rotHash % validShifts.size())];
    }
    if (best.valid)
    {
      return best;
    }
  }

  // General fallback (k != m or concave polygon): map face AABB into inscribed rect/quad
  double fMinU = facePoly[0].x(), fMaxU = facePoly[0].x();
  double fMinV = facePoly[0].y(), fMaxV = facePoly[0].y();
  for (const auto& p : facePoly)
  {
    fMinU = std::min(fMinU, p.x());
    fMaxU = std::max(fMaxU, p.x());
    fMinV = std::min(fMinV, p.y());
    fMaxV = std::max(fMaxV, p.y());
  }
  const double spanU = std::max(1e-4, fMaxU - fMinU);
  const double spanV = std::max(1e-4, fMaxV - fMinV);

  if (convexIsland && m >= 3u)
  {
    const int shift = forceShift.has_value()
                        ? (((*forceShift % static_cast<int>(m)) + static_cast<int>(m))
                           % static_cast<int>(m))
                        : (randomRotation ? static_cast<int>(rotHash % m) : 0);
    const double theta = (2.0 * vm::Cd::pi() * static_cast<double>(shift)) / static_cast<double>(m);
    const auto quad = inscribedRotatedQuadInConvexPoly(islandTexPolyIn, theta, spanU / spanV);
    const auto srcCorners = std::array<vm::vec2d, 4>{
      vm::vec2d{fMinU, fMinV},
      vm::vec2d{fMaxU, fMinV},
      vm::vec2d{fMaxU, fMaxV},
      vm::vec2d{fMinU, fMaxV}};
    const auto dstCorners = std::array<vm::vec2d, 4>{quad[0], quad[1], quad[2], quad[3]};
    if (auto ls = solveLeastSquaresAffine2d(srcCorners, dstCorners))
    {
      auto aff = shrinkAffineIntoConvexPoly(*ls, facePoly, islandTexPolyIn);
      const auto [sMax, sMin] = jacobianSingularValues(aff, idealScaleU, idealScaleV);
      if (std::isfinite(sMax) && sMin > 1e-6)
      {
        const auto metrics =
          evaluateRatiosMetrics(sMax, sMin, HotspotIslandKind::Island, maxStretch);
        return PolygonAffineSolution{aff, metrics, shift, false, true};
      }
    }
  }

  const auto inRect = inscribedAxisRectInPoly(islandTexPolyIn);
  const double effW = std::max(1.0, inRect.width);
  const double effH = std::max(1.0, inRect.height);
  double rU = (spanU / effW) / idealScaleU;
  double rV = (spanV / effH) / idealScaleV;
  const auto metrics = evaluateRatiosMetrics(rU, rV, HotspotIslandKind::Island, maxStretch);
  clampCoupledRatios(rU, rV, maxStretch);
  const double scaleU = rU * idealScaleU;
  const double scaleV = rV * idealScaleV;
  auto aff = Affine2d{};
  aff.m00 = 1.0 / scaleU;
  aff.m11 = 1.0 / scaleV;
  aff.b0 = inRect.x - fMinU / scaleU;
  aff.b1 = inRect.y - fMinV / scaleV;
  return PolygonAffineSolution{aff, metrics, 0, false, true};
}

std::string resolveIslandMaterialName(
  const HotspotSheet& sheet, const HotspotIsland& island, const std::string& fallback)
{
  if (sheet.looseMode && !island.sourceMaterial.empty())
  {
    return island.sourceMaterial;
  }
  if (!sheet.materials.empty())
  {
    return sheet.materials.front();
  }
  if (!island.sourceMaterial.empty())
  {
    return island.sourceMaterial;
  }
  return fallback;
}

const gl::Material* resolvePatchMaterialPtr(
  const BezierPatch& patch,
  const std::string& targetName,
  const gl::MaterialManager* materialManager)
{
  if (materialManager)
  {
    if (const auto* mat = materialManager->material(targetName))
    {
      return mat;
    }
  }
  if (patch.material() && kdl::ci::str_is_equal(patch.materialName(), targetName))
  {
    return patch.material();
  }
  return nullptr;
}

std::pair<double, double> resolveIdealTexelScales(
  const HotspotSheet& sheet,
  const HotspotIsland& origIsland,
  const double effW,
  const double effH,
  const double rectW,
  const double rectH)
{
  const double density = safeDensity(sheet);
  const auto worldSz = islandWorldSize(origIsland, density);
  const bool isLooseRegion = sheet.looseMode && !origIsland.sourceMaterial.empty();
  const double idealScaleU =
    (origIsland.worldWidth > 1e-6 || isLooseRegion) && effW > 0.0
      ? (worldSz.x() / effW)
      : (rectW > 0.0 ? (worldSz.x() / rectW) : (1.0 / density));
  const double idealScaleV =
    (origIsland.worldHeight > 1e-6 || isLooseRegion) && effH > 0.0
      ? (worldSz.y() / effH)
      : (rectH > 0.0 ? (worldSz.y() / rectH) : (1.0 / density));
  return {idealScaleU, idealScaleV};
}

IslandTexRect resolveIslandTexRect(
  const HotspotSheet& sheet,
  const HotspotIsland& island,
  const vm::vec2f& loadedSize,
  Logger* logger)
{
  if (sheet.looseMode && !island.sourceMaterial.empty())
  {
    // Loose-texture sheet (D28): each region points to its own standalone source texture.
    return IslandTexRect{
      0.0, 0.0, static_cast<double>(loadedSize.x()), static_cast<double>(loadedSize.y())};
  }

  const int loadedW = static_cast<int>(std::lround(loadedSize.x()));
  const int loadedH = static_cast<int>(std::lround(loadedSize.y()));
  if (
    loadedW <= 0 || loadedH <= 0 || sheet.imageWidth <= 0 || sheet.imageHeight <= 0
    || (loadedW == sheet.imageWidth && loadedH == sheet.imageHeight))
  {
    return IslandTexRect{
      static_cast<double>(island.x),
      static_cast<double>(island.y),
      static_cast<double>(island.width),
      static_cast<double>(island.height)};
  }

  if (logger != nullptr)
  {
    logger->info() << "Hotspot sheet '" << sheet.name << "' authored at "
                   << sheet.imageWidth << "x" << sheet.imageHeight
                   << " scaled to loaded editor image " << loadedW << "x" << loadedH;
  }

  const double sx = static_cast<double>(loadedW) / static_cast<double>(sheet.imageWidth);
  const double sy = static_cast<double>(loadedH) / static_cast<double>(sheet.imageHeight);
  const int rx = static_cast<int>(std::llround(static_cast<double>(island.x) * sx));
  const int ry = static_cast<int>(std::llround(static_cast<double>(island.y) * sy));
  const int rw = std::max(
    1, static_cast<int>(std::llround(static_cast<double>(island.width) * sx)));
  const int rh = std::max(
    1, static_cast<int>(std::llround(static_cast<double>(island.height) * sy)));
  return IslandTexRect{
    static_cast<double>(rx),
    static_cast<double>(ry),
    static_cast<double>(rw),
    static_cast<double>(rh)};
}

const HotspotIsland* findIslandById(const HotspotSheet& sheet, const uint32_t islandId)
{
  for (const auto& island : sheet.islands)
  {
    if (island.id == islandId)
    {
      return &island;
    }
  }
  return nullptr;
}

const gl::Material* resolveMaterialPtr(
  const BrushFace& face,
  const std::string& targetName,
  const gl::MaterialManager* materialManager)
{
  if (materialManager)
  {
    if (const auto* mat = materialManager->material(targetName))
    {
      return mat;
    }
  }
  if (face.material() && kdl::ci::str_is_equal(face.materialName(), targetName))
  {
    return face.material();
  }
  return nullptr;
}

bool faceBelongsToSheet(const BrushFace& face, const HotspotSheet& sheet)
{
  return materialBelongsToSheet(face.materialName(), sheet);
}

} // namespace

bool materialBelongsToSheet(std::string_view materialName, const HotspotSheet& sheet)
{
  if (materialName.empty())
  {
    return false;
  }
  for (const auto& matName : sheet.materials)
  {
    if (!matName.empty() && kdl::ci::str_is_equal(materialName, matName))
    {
      return true;
    }
  }
  for (const auto& island : sheet.islands)
  {
    if (!island.sourceMaterial.empty() && kdl::ci::str_is_equal(materialName, island.sourceMaterial))
    {
      return true;
    }
  }
  return false;
}

HotspotFaceFrame computeHotspotFaceFrame(const BrushFace& face)
{
  const auto n = vm::normalize(face.boundary().normal);
  auto uAxis = vm::vec3d{1.0, 0.0, 0.0};
  auto vAxis = vm::vec3d{0.0, -1.0, 0.0};

  if (std::abs(n.z()) <= WallCosThreshold)
  {
    // Wall: vAxis points down along -Z projected onto face plane; uAxis points viewer's right.
    const auto down = vm::vec3d{0.0, 0.0, -1.0};
    auto vProj = down - vm::dot(down, n) * n;
    if (vm::squared_length(vProj) > 1e-12)
    {
      vAxis = vm::normalize(vProj);
      uAxis = vm::normalize(vm::cross(n, vAxis));
    }
  }
  else
  {
    // Floor / ceiling: uAxis along the longest edge, ties broken by alignment with +X.
    auto bestDir = vm::vec3d{0.0, 0.0, 0.0};
    auto bestLenSq = -1.0;
    auto bestXScore = -2.0;

    if (face.geometry() != nullptr)
    {
      for (const auto* edge : face.edges())
      {
        const auto raw =
          edge->secondVertex()->position() - edge->firstVertex()->position();
        const auto proj = raw - vm::dot(raw, n) * n;
        const auto lenSq = vm::squared_length(proj);
        if (lenSq <= 1e-12)
        {
          continue;
        }
        const auto dir = canonicalizeSign(vm::normalize(proj));
        const auto xScore = std::abs(dir.x());
        const auto significantlyLonger = lenSq > bestLenSq + 1e-6;
        const auto tiedLength = std::abs(lenSq - bestLenSq) <= 1e-6;
        if (significantlyLonger || (tiedLength && xScore > bestXScore + 1e-6))
        {
          bestLenSq = lenSq;
          bestXScore = xScore;
          bestDir = dir;
        }
      }
    }

    if (bestLenSq <= 1e-12)
    {
      auto fallback = vm::vec3d{1.0, 0.0, 0.0} - vm::dot(vm::vec3d{1.0, 0.0, 0.0}, n) * n;
      if (vm::squared_length(fallback) <= 1e-12)
      {
        fallback = vm::vec3d{0.0, 1.0, 0.0} - vm::dot(vm::vec3d{0.0, 1.0, 0.0}, n) * n;
      }
      bestDir = canonicalizeSign(vm::normalize(fallback));
    }

    uAxis = bestDir;
    vAxis = vm::normalize(vm::cross(uAxis, n));
  }

  auto frame = HotspotFaceFrame{
    uAxis,
    vAxis,
    std::numeric_limits<double>::max(),
    std::numeric_limits<double>::lowest(),
    std::numeric_limits<double>::max(),
    std::numeric_limits<double>::lowest()};

  if (face.geometry() != nullptr)
  {
    for (const auto* vertex : face.vertices())
    {
      const auto p = vertex->position();
      const auto pu = vm::dot(p, uAxis);
      const auto pv = vm::dot(p, vAxis);
      frame.uMin = std::min(frame.uMin, pu);
      frame.uMax = std::max(frame.uMax, pu);
      frame.vMin = std::min(frame.vMin, pv);
      frame.vMax = std::max(frame.vMax, pv);
    }
  }

  if (frame.uMin > frame.uMax || frame.vMin > frame.vMax)
  {
    frame.uMin = 0.0;
    frame.uMax = 0.0;
    frame.vMin = 0.0;
    frame.vMax = 0.0;
  }

  return frame;
}

HotspotFaceFrame computeHotspotGroupFrame(
  const vm::vec3d& uAxis,
  const vm::vec3d& vAxis,
  const std::vector<vm::vec3d>& worldPoints)
{
  auto frame = HotspotFaceFrame{
    uAxis,
    vAxis,
    std::numeric_limits<double>::max(),
    std::numeric_limits<double>::lowest(),
    std::numeric_limits<double>::max(),
    std::numeric_limits<double>::lowest()};

  for (const auto& p : worldPoints)
  {
    const auto pu = vm::dot(p, uAxis);
    const auto pv = vm::dot(p, vAxis);
    frame.uMin = std::min(frame.uMin, pu);
    frame.uMax = std::max(frame.uMax, pu);
    frame.vMin = std::min(frame.vMin, pv);
    frame.vMax = std::max(frame.vMax, pv);
  }

  if (frame.uMin > frame.uMax || frame.vMin > frame.vMax)
  {
    frame.uMin = 0.0;
    frame.uMax = 0.0;
    frame.vMin = 0.0;
    frame.vMax = 0.0;
  }

  return frame;
}

bool checkHotspotMaterialUsable(
  const gl::Material* material,
  const std::string_view materialName,
  bool& isUnloaded,
  std::string& reason)
{
  isUnloaded = false;
  if (!material || !material->texture())
  {
    isUnloaded = true;
    reason = "Material '" + std::string{materialName} + "' is not loaded";
    return false;
  }

  const auto size = material->texture()->sizef();
  if (size.x() <= 1.0f || size.y() <= 1.0f)
  {
    isUnloaded = true;
    reason = "Material '" + std::string{materialName} + "' has placeholder 1x1 texture";
    return false;
  }

  if (material->hasStageTransform())
  {
    reason = "Refused: material '" + std::string{materialName}
             + "' has a stage transform (scroll/rotate/scale/shear/translate)";
    return false;
  }

  if (material->hasClampedStage())
  {
    reason = "Refused: material '" + std::string{materialName}
             + "' uses clamp/zeroclamp/alphazeroclamp";
    return false;
  }

  return true;
}

struct PolygonChooseContext
{
  const std::vector<vm::vec2d>* facePoly2d = nullptr;
  std::function<std::optional<vm::vec2f>(const HotspotIsland&)> resolveLoadedSize;
  bool collapsedPolePatch = false;
};

std::optional<HotspotFitChoice> chooseHotspotIslandInternal(
  const HotspotSheet& sheet,
  const std::string& sheetKey,
  const HotspotSessionState* sessionState,
  const double faceW,
  const double faceH,
  const vm::vec3d& faceCenter,
  const vm::vec3d& faceNormal,
  const HotspotFitOptions& options,
  const std::optional<uint32_t>& currentIslandId,
  bool& allRegionsDisabled,
  const PolygonChooseContext* polyCtx)
{
  allRegionsDisabled = false;
  if (sheet.islands.empty())
  {
    return std::nullopt;
  }

  const double density = safeDensity(sheet);
  const auto maxStretch = effectiveMaxStretch(sheet);
  const double ins = static_cast<double>(std::max(0, sheet.inset));
  const auto hash =
    hashFaceKey(faceCenter, faceNormal, options.mapSeed, options.rerollSalt);
  const uint64_t appSalt = options.applicationSalt.value_or(
    sessionState != nullptr ? sessionState->applicationCounter() : 0ull);
  const uint64_t effectiveHash = fnv1aMix(hash, appSalt);

  struct PickResult
  {
    int bestTurn = 0;
    HotspotFitMetrics metrics;
    int polyShift = 0;
    bool polyMirrored = false;
    bool hasPolySol = false;
  };

  const auto pickTurnForIsland = [&](const HotspotIsland& island,
                                     const bool useRandomRot) -> PickResult {
    const bool turnsAllowed = options.allowTurns && island.allowTurns;
    if (
      island.isPolygon() && polyCtx != nullptr && polyCtx->facePoly2d != nullptr
      && polyCtx->facePoly2d->size() >= 3u && polyCtx->resolveLoadedSize)
    {
      if (const auto loadedSize = polyCtx->resolveLoadedSize(island);
          loadedSize && loadedSize->x() > 1.0f && loadedSize->y() > 1.0f)
      {
        const auto texPoly = resolveIslandTexPolygon(sheet, island, *loadedSize);
        const auto texPolyIn = insetConvexPolygon2d(texPoly, ins);
        const auto rect = resolveIslandTexRect(sheet, island, *loadedSize, nullptr);
        const auto [idealScaleU, idealScaleV] =
          resolveIdealTexelScales(sheet, island, rect.width, rect.height, rect.width, rect.height);
        const auto rotHash = fnv1aMix(
          effectiveHash, 0x524F54415445ull ^ effectiveHotspotIslandSeed(island));
        const auto sol = solveFacePolygonToIsland(
          *polyCtx->facePoly2d,
          texPolyIn,
          idealScaleU,
          idealScaleV,
          maxStretch,
          island.allowMirror,
          std::nullopt,
          useRandomRot,
          rotHash);
        if (sol.valid)
        {
          return PickResult{0, sol.metrics, sol.shift, sol.mirrored, true};
        }
      }
    }

    const auto m0 = evaluateIslandMetrics(island, density, faceW, faceH, 0, maxStretch);
    int bestTurn = 0;
    auto bestM = m0;

    if (turnsAllowed && !island.isPolygon())
    {
      const auto m1 =
        evaluateIslandMetrics(island, density, faceW, faceH, 1, maxStretch);
      if (isBetterMetrics(m1, bestM))
      {
        bestM = m1;
        bestTurn = 1;
      }

      if (useRandomRot)
      {
        const auto rotHash = fnv1aMix(
          effectiveHash,
          0x524F54415445ull ^ effectiveHotspotIslandSeed(island));
        auto validTurns = std::array<int, 4>{};
        size_t validCount = 0u;
        for (int t = 0; t < 4; ++t)
        {
          const auto& mt = (t % 2 == 0) ? m0 : m1;
          if (bestM.feasible ? mt.feasible : (std::abs(mt.violation - bestM.violation) <= 1e-6 && std::abs(mt.quality - bestM.quality) <= 1e-6))
          {
            validTurns[validCount++] = t;
          }
        }
        if (validCount > 0u)
        {
          bestTurn = validTurns[static_cast<size_t>(rotHash % validCount)];
          bestM = (bestTurn % 2 == 0) ? m0 : m1;
        }
      }
    }

    int polyShift = 0;
    if (island.isPolygon() && useRandomRot && !island.vertices.empty())
    {
      const auto rotHash = fnv1aMix(
        effectiveHash,
        0x524F54415445ull ^ effectiveHotspotIslandSeed(island));
      polyShift = static_cast<int>(rotHash % island.vertices.size());
    }
    return PickResult{bestTurn, bestM, polyShift, false, false};
  };

  // Direct island assignment (e.g. double-click in UV editor, HS D12)
  if (options.forceIslandId.has_value())
  {
    const auto* forced = findIslandById(sheet, *options.forceIslandId);
    if (!forced)
    {
      return std::nullopt;
    }

    const bool useRandomRot =
      sessionState != nullptr && sessionState->isIslandRandomRotation(sheetKey, forced->id);
    const auto pr = pickTurnForIsland(*forced, useRandomRot);
    return HotspotFitChoice{
      forced->id, pr.bestTurn, pr.polyMirrored, false, pr.metrics.feasible, pr.metrics.quality, pr.polyShift};
  }

  // Filter enabled islands according to session state
  auto enabledIslands = std::vector<const HotspotIsland*>{};
  enabledIslands.reserve(sheet.islands.size());
  for (const auto& island : sheet.islands)
  {
    const auto enabled =
      sessionState ? sessionState->isIslandEnabled(sheetKey, island.id) : true;
    if (enabled)
    {
      enabledIslands.push_back(&island);
    }
  }

  if (enabledIslands.empty())
  {
    allRegionsDisabled = true;
    return std::nullopt;
  }

  if (!options.restrictToMaterialName.empty())
  {
    auto filtered = std::vector<const HotspotIsland*>{};
    filtered.reserve(enabledIslands.size());
    for (const auto* island : enabledIslands)
    {
      const auto matName = resolveIslandMaterialName(sheet, *island, {});
      if (kdl::ci::str_is_equal(matName, options.restrictToMaterialName))
      {
        filtered.push_back(island);
      }
    }
    if (!filtered.empty())
    {
      enabledIslands = std::move(filtered);
    }
    else if (sheet.looseMode)
    {
      return std::nullopt;
    }
  }

  // Next / Previous island cycling among enabled islands
  if (options.islandCycleDelta != 0)
  {
    size_t currentIdx = 0u;
    bool foundCurrent = false;
    if (currentIslandId.has_value())
    {
      for (size_t i = 0u; i < enabledIslands.size(); ++i)
      {
        if (enabledIslands[i]->id == *currentIslandId)
        {
          currentIdx = i;
          foundCurrent = true;
          break;
        }
      }
    }

    const auto count = static_cast<int>(enabledIslands.size());
    int nextIdx = 0;
    if (foundCurrent)
    {
      nextIdx = ((static_cast<int>(currentIdx) + options.islandCycleDelta) % count + count)
                % count;
    }
    else
    {
      nextIdx = options.islandCycleDelta < 0 ? (count - 1) : 0;
    }

    const auto* picked = enabledIslands[static_cast<size_t>(nextIdx)];
    const bool useRandomRot =
      sessionState != nullptr && sessionState->isIslandRandomRotation(sheetKey, picked->id);
    const auto pr = pickTurnForIsland(*picked, useRandomRot);

    return HotspotFitChoice{
      picked->id, pr.bestTurn, pr.polyMirrored, false, pr.metrics.feasible, pr.metrics.quality, pr.polyShift};
  }

  struct Candidate
  {
    const HotspotIsland* island = nullptr;
    int bestTurn = 0;
    int polyShift = 0;
    bool polyMirrored = false;
    bool hasPolySol = false;
    HotspotFitMetrics metrics;
    double weight = 1.0;
  };

  auto feasibleCandidates = std::vector<Candidate>{};
  feasibleCandidates.reserve(enabledIslands.size());

  auto bestFallback = Candidate{};
  bestFallback.metrics.violation = std::numeric_limits<double>::max();
  bestFallback.metrics.quality = std::numeric_limits<double>::max();

  for (const auto* island : enabledIslands)
  {
    const bool useRandomRot =
      sessionState != nullptr && sessionState->isIslandRandomRotation(sheetKey, island->id);
    const auto pr = pickTurnForIsland(*island, useRandomRot);
    const double safeWeight =
      (std::isfinite(island->weight) && island->weight > 0.001) ? island->weight : 0.001;

    const auto candidate = Candidate{
      island,
      pr.bestTurn,
      pr.polyShift,
      pr.polyMirrored,
      pr.hasPolySol,
      pr.metrics,
      safeWeight};
    if (pr.metrics.feasible)
    {
      feasibleCandidates.push_back(candidate);
    }
    if (
      bestFallback.island == nullptr || isBetterMetrics(pr.metrics, bestFallback.metrics)
      || (pr.metrics.feasible == bestFallback.metrics.feasible
          && std::abs(pr.metrics.violation - bestFallback.metrics.violation) <= 1e-9
          && std::abs(pr.metrics.quality - bestFallback.metrics.quality) <= 1e-9
          && island->id < bestFallback.island->id))
    {
      bestFallback = candidate;
    }
  }

  // On a collapsed-pole triangular patch (dome gore / fan), when feasible 3-vertex
  // triangle islands exist whose quality is competitive with the best feasible candidate,
  // filter the feasible pool to those 3-vertex triangles so rectangular AABBs don't drown
  // them out while still applying full quality/directional/sliding-weight selection.
  if (polyCtx != nullptr && polyCtx->collapsedPolePatch && !feasibleCandidates.empty())
  {
    double bestOverallQ = std::numeric_limits<double>::max();
    double bestTriQ = std::numeric_limits<double>::max();
    auto triCandidates = std::vector<Candidate>{};
    for (const auto& c : feasibleCandidates)
    {
      bestOverallQ = std::min(bestOverallQ, c.metrics.quality);
      if (c.island->isPolygon() && c.island->vertices.size() == 3u)
      {
        bestTriQ = std::min(bestTriQ, c.metrics.quality);
        triCandidates.push_back(c);
      }
    }
    if (!triCandidates.empty() && bestTriQ <= bestOverallQ + 0.15)
    {
      feasibleCandidates = std::move(triCandidates);
    }
  }
  else if (
    polyCtx != nullptr && !polyCtx->collapsedPolePatch && polyCtx->facePoly2d != nullptr
    && polyCtx->facePoly2d->size() >= 3u && !feasibleCandidates.empty())
  {
    double bestOverallQ = std::numeric_limits<double>::max();
    double bestPolyQ = std::numeric_limits<double>::max();
    auto polyCandidates = std::vector<Candidate>{};
    for (const auto& c : feasibleCandidates)
    {
      bestOverallQ = std::min(bestOverallQ, c.metrics.quality);
      if (
        c.hasPolySol && c.island->isPolygon()
        && c.island->vertices.size() == polyCtx->facePoly2d->size())
      {
        bestPolyQ = std::min(bestPolyQ, c.metrics.quality);
        polyCandidates.push_back(c);
      }
    }
    if (!polyCandidates.empty() && bestPolyQ <= bestOverallQ + 0.15)
    {
      feasibleCandidates = std::move(polyCandidates);
    }
  }

  Candidate chosen{};
  bool withinTolerance = false;
  if (!feasibleCandidates.empty())
  {
    withinTolerance = true;

    const auto worldSpan = [&](const HotspotIsland& isl) {
      return islandWorldSize(isl, density);
    };
    const auto worldArea = [&](const HotspotIsland& isl) {
      const auto s = worldSpan(isl);
      const double aabb = s.x() * s.y();
      if (!isl.isPolygon() || isl.width <= 0 || isl.height <= 0)
      {
        return aabb;
      }
      const double polyPxArea =
        0.5 * static_cast<double>(std::abs(hotspotPolygonSignedArea2(isl.vertices)));
      const double boxPxArea =
        static_cast<double>(isl.width) * static_cast<double>(isl.height);
      return aabb * (polyPxArea / std::max(1.0, boxPxArea));
    };

    // Find best feasible candidate (lowest quality; tie-break by larger area then lower ID)
    const Candidate* bestCand = &feasibleCandidates.front();
    for (const auto& c : feasibleCandidates)
    {
      const double qDiff = c.metrics.quality - bestCand->metrics.quality;
      if (
        qDiff < -1e-9
        || (std::abs(qDiff) <= 1e-9
            && (worldArea(*c.island) > worldArea(*bestCand->island) * 1.001
                || (std::abs(worldArea(*c.island) - worldArea(*bestCand->island))
                      <= worldArea(*bestCand->island) * 0.001
                    && c.island->id < bestCand->island->id))))
      {
        bestCand = &c;
      }
    }

    const double qMin = bestCand->metrics.quality;
    const auto bestSpan = worldSpan(*bestCand->island);
    const double bestArea = worldArea(*bestCand->island);

    // Canonical face-aligned footprint (uExt along faceW, vExt along faceH) accounting for
    // each candidate's own bestTurn so mixed TrimU/TrimV/Island comparisons use matching axes.
    const auto faceFootprint = [&](const Candidate& c) -> std::pair<double, double> {
      const double fw = (c.bestTurn % 2 == 0) ? faceW : faceH;
      const double fh = (c.bestTurn % 2 == 0) ? faceH : faceW;
      const auto s = worldSpan(*c.island);
      double uExt = s.x();
      double vExt = s.y();
      if (c.island->kind == HotspotIslandKind::TrimU)
      {
        uExt = fw;
      }
      else if (c.island->kind == HotspotIslandKind::TrimV)
      {
        vExt = fh;
      }
      return (c.bestTurn % 2 == 0) ? std::pair{uExt, vExt} : std::pair{vExt, uExt};
    };
    const auto [bestFaceW, bestFaceH] = faceFootprint(*bestCand);

    // Directional rule: bigger regions may sometimes supercede smaller/exact regions via
    // sliding application weights, but smaller regions NEVER supercede bigger regions.
    const auto isStrictlySmallerThanBest = [&](const Candidate& c) -> bool {
      const auto cSpan = worldSpan(*c.island);
      const auto ck = c.island->kind;
      const auto bk = bestCand->island->kind;
      if (ck == HotspotIslandKind::Island && bk == HotspotIslandKind::Island)
      {
        return worldArea(*c.island) < bestArea * 0.999;
      }
      if (ck == HotspotIslandKind::TrimU && bk == HotspotIslandKind::TrimU)
      {
        return cSpan.y() < bestSpan.y() * 0.999;
      }
      if (ck == HotspotIslandKind::TrimV && bk == HotspotIslandKind::TrimV)
      {
        return cSpan.x() < bestSpan.x() * 0.999;
      }
      const auto [cfw, cfh] = faceFootprint(c);
      return cfw < bestFaceW * 0.999 || cfh < bestFaceH * 0.999;
    };

    struct WeightedCandidate
    {
      Candidate cand;
      double effectiveWeight = 0.0;
    };
    auto pool = std::vector<WeightedCandidate>{};
    pool.reserve(feasibleCandidates.size());
    double totalWeight = 0.0;

    for (const auto& c : feasibleCandidates)
    {
      if (isStrictlySmallerThanBest(c))
      {
        continue;
      }
      const bool broadened =
        sessionState != nullptr && sessionState->isIslandRandomRotation(sheetKey, c.island->id);
      const uint64_t regionHash = fnv1aMix(
        effectiveHash, effectiveHotspotIslandSeed(*c.island) ^ 0x574549474854ull);
      const double u = hashToUnitDouble(regionHash);
      // Modest sliding weight variation is always on; broadens when Random Rotation is ON.
      const double slide = broadened ? (0.35 + 1.65 * u) : (0.65 + 0.70 * u);
      const double decay = broadened ? 1.35 : 2.60;
      const double qDiff = std::max(0.0, c.metrics.quality - qMin);
      const double fitFactor = (qDiff <= 1e-6) ? 1.0 : std::exp(-decay * qDiff);
      const double effWeight = std::max(c.weight, 0.001) * fitFactor * slide;
      pool.push_back(WeightedCandidate{c, effWeight});
      totalWeight += effWeight;
    }

    if (pool.empty() || totalWeight <= 0.0)
    {
      chosen = *bestCand;
    }
    else
    {
      const uint64_t pickHash = fnv1aMix(effectiveHash, 0x5049434B574754ull);
      double pick = hashToUnitDouble(pickHash) * totalWeight;
      chosen = pool.back().cand;
      for (const auto& wc : pool)
      {
        if (pick <= wc.effectiveWeight)
        {
          chosen = wc.cand;
          break;
        }
        pick -= wc.effectiveWeight;
      }
    }
  }
  else
  {
    withinTolerance = false;
    chosen = bestFallback;
  }

  if (!chosen.island)
  {
    return std::nullopt;
  }

  // Orientation variation: when session Random Rotation is enabled on this region,
  // pickTurnForIsland already uniformly chose among all discrete symmetry turns.
  // Otherwise keep deterministic 180-deg flip / mirror variation when allowed.
  int finalTurn = chosen.bestTurn;
  const bool useRandomRot =
    sessionState != nullptr
    && sessionState->isIslandRandomRotation(sheetKey, chosen.island->id);
  const bool turnsAllowed = options.allowTurns && chosen.island->allowTurns;
  if (!useRandomRot && turnsAllowed && !chosen.island->isPolygon()
      && ((effectiveHash >> 3) & 1u) != 0u)
  {
    finalTurn = (finalTurn + 2) % 4;
  }

  bool mirrorU = false;
  bool mirrorV = false;
  if (chosen.hasPolySol)
  {
    mirrorU = chosen.polyMirrored;
    mirrorV = false;
  }
  else if (chosen.island->allowMirror)
  {
    mirrorU = ((effectiveHash >> 5) & 1u) != 0u;
    if (turnsAllowed)
    {
      mirrorV = ((effectiveHash >> 7) & 1u) != 0u;
    }
  }

  return HotspotFitChoice{
    chosen.island->id,
    finalTurn,
    mirrorU,
    mirrorV,
    withinTolerance,
    chosen.metrics.quality,
    chosen.polyShift};
}

std::optional<HotspotFitChoice> chooseHotspotIsland(
  const HotspotSheet& sheet,
  const std::string& sheetKey,
  const HotspotSessionState* sessionState,
  const double faceW,
  const double faceH,
  const vm::vec3d& faceCenter,
  const vm::vec3d& faceNormal,
  const HotspotFitOptions& options,
  const std::optional<uint32_t>& currentIslandId,
  bool& allRegionsDisabled)
{
  return chooseHotspotIslandInternal(
    sheet,
    sheetKey,
    sessionState,
    faceW,
    faceH,
    faceCenter,
    faceNormal,
    options,
    currentIslandId,
    allRegionsDisabled,
    nullptr);
}

Result<void> applyHotspotIslandToFace(
  BrushFace& face,
  const HotspotSheet& sheet,
  const HotspotIsland& island,
  const HotspotFaceFrame& frame,
  const int turn,
  const bool mirrorU,
  const bool mirrorV,
  const gl::MaterialManager* materialManager,
  const HotspotFaceFrame* overrideBounds,
  Logger* logger,
  const int polygonShift)
{
  const auto targetMatName =
    resolveIslandMaterialName(sheet, island, face.materialName());
  const auto* mat = resolveMaterialPtr(face, targetMatName, materialManager);

  bool isUnloaded = false;
  std::string reason;
  if (!checkHotspotMaterialUsable(mat, targetMatName, isUnloaded, reason))
  {
    return Error{reason};
  }

  const auto loadedSize = mat->texture()->sizef();
  const auto wrapOffset = [](const double off, const double period) -> double {
    if (period <= 1e-6 || !std::isfinite(off))
    {
      return off;
    }
    double r = std::fmod(off, period);
    if (r < 0.0)
    {
      r += period;
    }
    return r;
  };

  // Polygonal island path: map face 2D polygon into inset island polygon via Valve 220 affine axes.
  if (island.isPolygon())
  {
    const auto texPoly = resolveIslandTexPolygon(sheet, island, loadedSize);
    const auto ins = static_cast<double>(std::max(0, sheet.inset));
    const auto texPolyIn = insetConvexPolygon2d(texPoly, ins);

    const auto& activeFrame = overrideBounds ? *overrideBounds : frame;
    auto facePoly = extractFacePolygon2d(face, activeFrame);
    if (facePoly.size() < 3u)
    {
      facePoly = {
        {activeFrame.uMin, activeFrame.vMin},
        {activeFrame.uMax, activeFrame.vMin},
        {activeFrame.uMax, activeFrame.vMax},
        {activeFrame.uMin, activeFrame.vMax},
      };
    }

    const auto rect = resolveIslandTexRect(sheet, island, loadedSize, logger);
    const auto [idealScaleU, idealScaleV] =
      resolveIdealTexelScales(sheet, island, rect.width, rect.height, rect.width, rect.height);

    const auto sol = solveFacePolygonToIsland(
      facePoly,
      texPolyIn,
      idealScaleU,
      idealScaleV,
      effectiveMaxStretch(sheet),
      island.allowMirror,
      polygonShift,
      false,
      0u,
      std::optional<bool>{island.allowMirror && (mirrorU != mirrorV)});
    if (!sol.valid)
    {
      return Error{"Could not solve polygonal hotspot UV mapping"};
    }

    const auto vecU =
      sol.affine.m00 * activeFrame.uAxis + sol.affine.m01 * activeFrame.vAxis;
    const auto vecV =
      sol.affine.m10 * activeFrame.uAxis + sol.affine.m11 * activeFrame.vAxis;
    const double lenU = vm::length(vecU);
    const double lenV = vm::length(vecV);
    if (lenU <= 1e-9 || lenV <= 1e-9)
    {
      return Error{"Degenerate polygonal hotspot UV axes"};
    }

    const auto axisU = vecU / lenU;
    const auto axisV = vecV / lenV;
    const double scaleU = 1.0 / lenU;
    const double scaleV = 1.0 / lenV;
    const double offsetU = wrapOffset(sol.affine.b0, static_cast<double>(loadedSize.x()));
    const double offsetV = wrapOffset(sol.affine.b1, static_cast<double>(loadedSize.y()));

    if (!face.uvCoordSystem().is<ParallelUvCoordSystem>())
    {
      if (auto res = face.convertToParallel(); res.is_error())
      {
        return res;
      }
    }
    if (!targetMatName.empty() && face.materialName() != targetMatName)
    {
      face.setMaterialName(targetMatName);
    }
    if (mat != nullptr && face.material() != mat)
    {
      face.setMaterial(const_cast<gl::Material*>(mat));
    }

    auto uvAttribs = face.uvAttributes();
    uvAttribs.offset =
      vm::vec2f{static_cast<float>(offsetU), static_cast<float>(offsetV)};
    uvAttribs.scale =
      vm::vec2f{static_cast<float>(scaleU), static_cast<float>(scaleV)};
    uvAttribs.rotation = 0.0f;
    return face.setParallelUvAxes(axisU, axisV, uvAttribs);
  }

  const auto rect = resolveIslandTexRect(sheet, island, loadedSize, logger);

  const auto& activeFrame = overrideBounds ? *overrideBounds : frame;
  const auto [axisU, axisV] = turnedAxes(activeFrame.uAxis, activeFrame.vAxis, turn);
  const auto tb = turnedFrameBounds(activeFrame, turn);

  const auto spanU = tb.pUMax - tb.pUMin;
  const auto spanV = tb.pVMax - tb.pVMin;
  if (spanU <= 1e-6 || spanV <= 1e-6)
  {
    return Error{"Face has degenerate dimensions for hotspot fitting"};
  }

  const auto ins = static_cast<double>(std::max(0, sheet.inset));
  const auto effInsetU = (rect.width > 2.0 * ins + 1.0) ? ins : 0.0;
  const auto effInsetV = (rect.height > 2.0 * ins + 1.0) ? ins : 0.0;

  const auto texU0 = rect.x + effInsetU;
  const auto texU1 = rect.x + rect.width - effInsetU;
  const auto effW = std::max(1.0, texU1 - texU0);

  const auto texV0 = rect.y + effInsetV;
  const auto texV1 = rect.y + rect.height - effInsetV;
  const auto effH = std::max(1.0, texV1 - texV0);

  const auto density = safeDensity(sheet);
  const auto worldSz = islandWorldSize(island, density);
  const auto [idealScaleU, idealScaleV] =
    resolveIdealTexelScales(sheet, island, effW, effH, rect.width, rect.height);

  double scaleU = 1.0;
  double offsetU = 0.0;
  double scaleV = 1.0;
  double offsetV = 0.0;

  if (island.kind == HotspotIslandKind::TrimU)
  {
    const double rawRV = (spanV / effH) / idealScaleV;
    const double rV = std::clamp(rawRV, HotspotMinCompressRatio, HotspotMaxStretchRatio);
    const double absScaleV = idealScaleV * rV;
    const auto baseScaleU =
      (rect.width > 0.0) ? (worldSz.x() / rect.width) : (1.0 / density);
    // Match V's compression/stretch ratio so TrimU keeps a clean 1.00 aspect ratio.
    const double absScaleU = baseScaleU * rV;
    scaleU = mirrorU ? -absScaleU : absScaleU;
    offsetU = (mirrorU ? (rect.x + rect.width) : rect.x) - tb.pUMin / scaleU;
    scaleV = mirrorV ? -absScaleV : absScaleV;
    offsetV = (mirrorV ? texV1 : texV0) - tb.pVMin / scaleV;
  }
  else if (island.kind == HotspotIslandKind::TrimV)
  {
    const double rawRU = (spanU / effW) / idealScaleU;
    const double rU = std::clamp(rawRU, HotspotMinCompressRatio, HotspotMaxStretchRatio);
    const double absScaleU = idealScaleU * rU;
    const auto baseScaleV =
      (rect.height > 0.0) ? (worldSz.y() / rect.height) : (1.0 / density);
    const double absScaleV = baseScaleV * rU;
    scaleU = mirrorU ? -absScaleU : absScaleU;
    offsetU = (mirrorU ? texU1 : texU0) - tb.pUMin / scaleU;
    scaleV = mirrorV ? -absScaleV : absScaleV;
    offsetV = (mirrorV ? (rect.y + rect.height) : rect.y) - tb.pVMin / scaleV;
  }
  else
  {
    // Atlas-Safe Coupled Clamp: rU, rV in [0.25, 1.10] and max(rU/rV, rV/rU) <= 1.10.
    // Raising the smaller ratio shrinks its texel span inside [tex0, tex1] (zero bleed).
    double rU = (spanU / effW) / idealScaleU;
    double rV = (spanV / effH) / idealScaleV;
    clampCoupledRatios(rU, rV, HotspotMaxStretchRatio);
    const double absScaleU = idealScaleU * rU;
    const double absScaleV = idealScaleV * rV;
    scaleU = mirrorU ? -absScaleU : absScaleU;
    offsetU = (mirrorU ? texU1 : texU0) - tb.pUMin / scaleU;
    scaleV = mirrorV ? -absScaleV : absScaleV;
    offsetV = (mirrorV ? texV1 : texV0) - tb.pVMin / scaleV;
  }

  if (!face.uvCoordSystem().is<ParallelUvCoordSystem>())
  {
    if (auto res = face.convertToParallel(); res.is_error())
    {
      return res;
    }
  }

  // Apply material name & pointer so textureSize() matches immediately.
  if (!targetMatName.empty() && face.materialName() != targetMatName)
  {
    face.setMaterialName(targetMatName);
  }
  if (mat != nullptr && face.material() != mat)
  {
    face.setMaterial(const_cast<gl::Material*>(mat));
  }

  offsetU = wrapOffset(offsetU, static_cast<double>(loadedSize.x()));
  offsetV = wrapOffset(offsetV, static_cast<double>(loadedSize.y()));

  auto uvAttribs = face.uvAttributes();
  uvAttribs.offset = vm::vec2f{static_cast<float>(offsetU), static_cast<float>(offsetV)};
  uvAttribs.scale = vm::vec2f{static_cast<float>(scaleU), static_cast<float>(scaleV)};
  uvAttribs.rotation = 0.0f; // Always 0; quarter turns are baked into uAxis/vAxis for dmap!

  return face.setParallelUvAxes(axisU, axisV, uvAttribs);
}

HotspotFitResult fitBrushFaceToHotspotSheet(
  BrushFace& face,
  const HotspotSheet& sheet,
  const std::string& sheetKey,
  const HotspotSessionState* sessionState,
  const HotspotFitOptions& options,
  const gl::MaterialManager* materialManager,
  const HotspotFaceFrame* overrideFrame,
  const vm::vec3d* overrideHashCenter,
  Logger* logger)
{
  auto result = HotspotFitResult{};
  if (sheet.islands.empty())
  {
    result.refusalReason = "Hotspot sheet has no islands";
    return result;
  }

  // If non-loose sheet, pre-validate primary material early so unloaded/clamped materials
  // report accurately even before island selection.
  if (!sheet.looseMode && !sheet.materials.empty())
  {
    const auto& primaryMatName = sheet.materials.front();
    const auto* primaryMat = resolveMaterialPtr(face, primaryMatName, materialManager);
    if (!checkHotspotMaterialUsable(
          primaryMat, primaryMatName, result.unloadedMaterial, result.refusalReason))
    {
      return result;
    }
  }

  const auto frame = computeHotspotFaceFrame(face);
  const auto& dimFrame = overrideFrame ? *overrideFrame : frame;
  const auto faceW = dimFrame.width();
  const auto faceH = dimFrame.height();

  if (faceW <= 1e-6 || faceH <= 1e-6)
  {
    result.refusalReason = "Face has degenerate dimensions";
    return result;
  }

  std::optional<uint32_t> currentIslandId = options.cycleFromIslandId;
  if (options.islandCycleDelta != 0 && !currentIslandId.has_value())
  {
    if (const auto detected = detectHotspotFit(face, sheet, materialManager, logger))
    {
      currentIslandId = detected->islandId;
    }
  }

  const auto hashCenter = overrideHashCenter ? *overrideHashCenter : face.boundsCenter();
  const bool hasAnyPolygon =
    std::ranges::any_of(sheet.islands, [](const auto& isl) { return isl.isPolygon(); });
  auto facePoly2d = std::vector<vm::vec2d>{};
  auto polyCtx = PolygonChooseContext{};
  const PolygonChooseContext* polyCtxPtr = nullptr;
  if (hasAnyPolygon && !overrideFrame)
  {
    facePoly2d = extractFacePolygon2d(face, frame);
    if (facePoly2d.size() >= 3u)
    {
      polyCtx.facePoly2d = &facePoly2d;
      polyCtx.resolveLoadedSize = [&](const HotspotIsland& island) -> std::optional<vm::vec2f> {
        const auto matName = resolveIslandMaterialName(sheet, island, face.materialName());
        const auto* mat = resolveMaterialPtr(face, matName, materialManager);
        if (!mat || !mat->texture())
        {
          return std::nullopt;
        }
        return mat->texture()->sizef();
      };
      polyCtxPtr = &polyCtx;
    }
  }

  auto choice = chooseHotspotIslandInternal(
    sheet,
    sheetKey,
    sessionState,
    faceW,
    faceH,
    hashCenter,
    face.boundary().normal,
    options,
    currentIslandId,
    result.allRegionsDisabled,
    polyCtxPtr);

  if (!choice)
  {
    if (result.allRegionsDisabled)
    {
      result.refusalReason = "All UV regions on this hotspot sheet are disabled";
    }
    else
    {
      result.refusalReason = "No matching island found";
    }
    return result;
  }

  const auto* island = findIslandById(sheet, choice->islandId);
  if (!island)
  {
    result.refusalReason = "Selected hotspot island not found";
    return result;
  }

  // Check per-island material usability (especially for loose multi-material sheets)
  const auto targetMatName =
    resolveIslandMaterialName(sheet, *island, face.materialName());
  const auto* targetMat = resolveMaterialPtr(face, targetMatName, materialManager);
  if (!checkHotspotMaterialUsable(
        targetMat, targetMatName, result.unloadedMaterial, result.refusalReason))
  {
    return result;
  }

  auto applyRes = applyHotspotIslandToFace(
    face,
    sheet,
    *island,
    frame,
    choice->turn,
    choice->mirrorU,
    choice->mirrorV,
    materialManager,
    overrideFrame,
    logger,
    choice->polygonShift);

  if (applyRes.is_error())
  {
    result.refusalReason = std::get<Error>(applyRes.error()).msg;
    return result;
  }

  result.applied = true;
  result.withinTolerance = choice->withinTolerance;
  result.choice = choice;
  result.appliedMaterialName = targetMatName;
  return result;
}

std::optional<HotspotDetectedFit> detectHotspotFit(
  const BrushFace& face,
  const HotspotSheet& sheet,
  const gl::MaterialManager* materialManager,
  Logger* /* logger */)
{
  if (sheet.islands.empty() || !faceBelongsToSheet(face, sheet))
  {
    return std::nullopt;
  }

  if (face.geometry() == nullptr)
  {
    return std::nullopt;
  }

  const auto* mat = resolveMaterialPtr(face, face.materialName(), materialManager);
  if (!mat || !mat->texture())
  {
    return std::nullopt;
  }
  const auto loadedSize = mat->texture()->sizef();
  if (loadedSize.x() <= 1.0f || loadedSize.y() <= 1.0f)
  {
    return std::nullopt;
  }

  const auto texW = static_cast<double>(loadedSize.x());
  const auto texH = static_cast<double>(loadedSize.y());

  const bool hasAnyPolygon = std::ranges::any_of(
    sheet.islands, [](const auto& is) { return is.isPolygon(); });

  double minU = std::numeric_limits<double>::max();
  double maxU = std::numeric_limits<double>::lowest();
  double minV = std::numeric_limits<double>::max();
  double maxV = std::numeric_limits<double>::lowest();
  auto faceTexVerts = std::vector<vm::vec2d>{};
  if (hasAnyPolygon)
  {
    faceTexVerts.reserve(face.vertexCount());
  }

  for (const auto* vertex : face.vertices())
  {
    const auto uv = face.uvCoords(vertex->position());
    const auto tu = static_cast<double>(uv.x()) * texW;
    const auto tv = static_cast<double>(uv.y()) * texH;
    if (hasAnyPolygon)
    {
      faceTexVerts.emplace_back(tu, tv);
    }
    minU = std::min(minU, tu);
    maxU = std::max(maxU, tu);
    minV = std::min(minV, tv);
    maxV = std::max(maxV, tv);
  }

  if (minU > maxU || minV > maxV)
  {
    return std::nullopt;
  }

  const auto centerU = 0.5 * (minU + maxU);
  const auto centerV = 0.5 * (minV + maxV);
  const auto shiftU = std::floor(centerU / texW) * texW;
  const auto shiftV = std::floor(centerV / texH) * texH;

  const auto relMinU = minU - shiftU;
  const auto relMaxU = maxU - shiftU;
  const auto relMinV = minV - shiftV;
  const auto relMaxV = maxV - shiftV;

  const auto ins = static_cast<double>(std::max(0, sheet.inset));
  const auto scale = face.uvAttributes().scale;
  const bool mirrorU = scale.x() < 0.0f;
  const bool mirrorV = scale.y() < 0.0f;

  // Precompute scaled islands once (O(N), no repeated allocations or log spam)
  const bool needsScale =
    !sheet.looseMode
    && (static_cast<int>(std::lround(loadedSize.x())) != sheet.imageWidth
        || static_cast<int>(std::lround(loadedSize.y())) != sheet.imageHeight);
  const auto scaledIslandsStorage =
    needsScale ? scaledIslandsForTextureSize(sheet, loadedSize, nullptr)
               : std::vector<HotspotIsland>{};

  const auto wrappedTexelDiff = [](const double a, const double b, const double period) {
    if (period <= 1e-6)
    {
      return a - b;
    }
    double d = std::fmod(a - b, period);
    if (d > 0.5 * period)
    {
      d -= period;
    }
    else if (d < -0.5 * period)
    {
      d += period;
    }
    return d;
  };
  const auto scaleMatchesClamp = [](const double absFaceScale, const double idealScale) {
    const auto maxS = idealScale * HotspotMaxStretchRatio;
    const auto minS = idealScale * HotspotMinCompressRatio;
    return std::abs(absFaceScale - maxS) <= 2e-3 * maxS
           || std::abs(absFaceScale - minS) <= 2e-3 * minS;
  };
  const auto absFaceScaleU = std::abs(static_cast<double>(scale.x()));
  const auto absFaceScaleV = std::abs(static_cast<double>(scale.y()));

  // Lazily compute faceFrame (and polygon vertex buffers only when sheet contains polygons).
  std::optional<HotspotFaceFrame> cachedFaceFrame;
  const auto getFaceFrame = [&]() -> const HotspotFaceFrame& {
    if (!cachedFaceFrame)
    {
      cachedFaceFrame = computeHotspotFaceFrame(face);
    }
    return *cachedFaceFrame;
  };

  auto canonicalFacePoly2d = std::vector<vm::vec2d>{};
  auto relPolyVerts = std::vector<vm::vec2d>{};
  if (hasAnyPolygon)
  {
    const auto& faceFrame = getFaceFrame();
    canonicalFacePoly2d.reserve(faceTexVerts.size());
    for (const auto* vertex : face.vertices())
    {
      const auto p = vertex->position();
      canonicalFacePoly2d.emplace_back(
        vm::dot(p, faceFrame.uAxis), vm::dot(p, faceFrame.vAxis));
    }
    const bool reverseFaceOrder =
      canonicalFacePoly2d.size() >= 3u && polySignedArea2d(canonicalFacePoly2d) < 0.0;
    if (reverseFaceOrder)
    {
      std::ranges::reverse(canonicalFacePoly2d);
    }
    relPolyVerts.reserve(faceTexVerts.size());
    for (const auto& pt : faceTexVerts)
    {
      relPolyVerts.emplace_back(pt.x() - shiftU, pt.y() - shiftV);
    }
    if (reverseFaceOrder)
    {
      std::ranges::reverse(relPolyVerts);
    }
  }

  // Pass 0: exact Island / Polygon match; Pass 1: exact TrimU/TrimV match;
  // Pass 2: clamped-stretch / compressed / aspect-clamped match.
  // Within each pass, pick the match whose idealScale best matches the face's scale so
  // repeated loose textures at different region sizes are accurately disambiguated.
  for (int pass = 0; pass < 3; ++pass)
  {
    std::optional<HotspotDetectedFit> bestPassMatch;
    double bestScaleErr = std::numeric_limits<double>::max();

    for (size_t idx = 0u; idx < sheet.islands.size(); ++idx)
    {
      const auto& origIsland = sheet.islands[idx];
      const auto& scaledIsland =
        (needsScale && idx < scaledIslandsStorage.size()) ? scaledIslandsStorage[idx]
                                                          : origIsland;
      const bool isTrim = origIsland.kind != HotspotIslandKind::Island;
      if ((pass == 0 && isTrim) || (pass == 1 && !isTrim))
      {
        continue;
      }

      if (sheet.looseMode && !origIsland.sourceMaterial.empty()
          && !kdl::ci::str_is_equal(face.materialName(), origIsland.sourceMaterial))
      {
        continue;
      }

      if (origIsland.isPolygon())
      {
        if (pass != 0)
        {
          continue;
        }
        const auto texPoly = resolveIslandTexPolygon(sheet, origIsland, loadedSize);
        const auto texPolyIn = insetConvexPolygon2d(texPoly, ins);
        const bool allInside = std::ranges::all_of(relPolyVerts, [&](const auto& pt) {
          return pointInPolyWithMargin2d(pt, texPoly, 0.5);
        });
        if (allInside && relPolyVerts.size() >= 3u)
        {
          const double faceArea = std::abs(polySignedArea2d(relPolyVerts));
          const double polyArea = std::max(1.0, std::abs(polySignedArea2d(texPolyIn)));
          if (faceArea >= 0.15 * polyArea)
          {
            auto orientedIsland = texPolyIn;
            if (polySignedArea2d(orientedIsland) < 0.0)
            {
              std::ranges::reverse(orientedIsland);
            }
            const bool detectedMirror = polySignedArea2d(relPolyVerts) < 0.0;

            const auto rectP =
              (sheet.looseMode && !origIsland.sourceMaterial.empty())
                ? IslandTexRect{0.0, 0.0, texW, texH}
                : IslandTexRect{
                    static_cast<double>(scaledIsland.x),
                    static_cast<double>(scaledIsland.y),
                    static_cast<double>(scaledIsland.width),
                    static_cast<double>(scaledIsland.height)};
            const auto [iScaleU, iScaleV] = resolveIdealTexelScales(
              sheet, origIsland, rectP.width, rectP.height, rectP.width, rectP.height);

            int detectedShift = 0;
            if (relPolyVerts.size() == orientedIsland.size())
            {
              double bestDistSq = std::numeric_limits<double>::max();
              for (size_t vi = 0; vi < orientedIsland.size(); ++vi)
              {
                const double dx = relPolyVerts[0].x() - orientedIsland[vi].x();
                const double dy = relPolyVerts[0].y() - orientedIsland[vi].y();
                const double d2 = dx * dx + dy * dy;
                if (d2 < bestDistSq)
                {
                  bestDistSq = d2;
                  detectedShift = static_cast<int>(vi);
                }
              }
            }
            else if (
              canonicalFacePoly2d.size() == relPolyVerts.size()
              && isConvexPoly2d(orientedIsland))
            {
              double bestErr = std::numeric_limits<double>::max();
              for (size_t s = 0; s < orientedIsland.size(); ++s)
              {
                const auto sol = solveFacePolygonToIsland(
                  canonicalFacePoly2d,
                  orientedIsland,
                  iScaleU,
                  iScaleV,
                  effectiveMaxStretch(sheet),
                  origIsland.allowMirror,
                  static_cast<int>(s),
                  false,
                  0u,
                  std::optional<bool>{detectedMirror});
                if (!sol.valid)
                {
                  continue;
                }
                double err = 0.0;
                for (size_t i = 0; i < canonicalFacePoly2d.size(); ++i)
                {
                  const auto mapped = sol.affine.apply(canonicalFacePoly2d[i]);
                  const double dx = mapped.x() - relPolyVerts[i].x();
                  const double dy = mapped.y() - relPolyVerts[i].y();
                  err += dx * dx + dy * dy;
                }
                if (err < bestErr)
                {
                  bestErr = err;
                  detectedShift = static_cast<int>(s);
                }
              }
            }

            const double scaleErr =
              std::abs(std::log(std::max(absFaceScaleU, 1e-6) / std::max(iScaleU, 1e-6)))
              + std::abs(std::log(std::max(absFaceScaleV, 1e-6) / std::max(iScaleV, 1e-6)));
            if (!bestPassMatch.has_value() || scaleErr < bestScaleErr - 1e-6)
            {
              bestScaleErr = scaleErr;
              bestPassMatch = HotspotDetectedFit{
                origIsland.id, 0, detectedMirror, false, false, detectedShift};
            }
          }
        }
        continue;
      }

      const auto rect =
        (sheet.looseMode && !origIsland.sourceMaterial.empty())
          ? IslandTexRect{
              0.0, 0.0, static_cast<double>(loadedSize.x()), static_cast<double>(loadedSize.y())}
          : IslandTexRect{
              static_cast<double>(scaledIsland.x),
              static_cast<double>(scaledIsland.y),
              static_cast<double>(scaledIsland.width),
              static_cast<double>(scaledIsland.height)};
      const auto effInsU = (rect.width > 2.0 * ins + 1.0) ? ins : 0.0;
      const auto effInsV = (rect.height > 2.0 * ins + 1.0) ? ins : 0.0;

      const auto u0 = rect.x + effInsU;
      const auto u1 = rect.x + rect.width - effInsU;
      const auto v0 = rect.y + effInsV;
      const auto v1 = rect.y + rect.height - effInsV;
      const auto effW = std::max(1.0, u1 - u0);
      const auto effH = std::max(1.0, v1 - v0);
      const auto [idealScaleU, idealScaleV] =
        resolveIdealTexelScales(sheet, origIsland, effW, effH, rect.width, rect.height);

      const auto matchU = std::abs(relMinU - u0) <= DetectTexelTolerance
                          && std::abs(relMaxU - u1) <= DetectTexelTolerance;
      const auto matchV = std::abs(relMinV - v0) <= DetectTexelTolerance
                          && std::abs(relMaxV - v1) <= DetectTexelTolerance;

      bool matched = false;
      if (pass < 2)
      {
        switch (origIsland.kind)
        {
        case HotspotIslandKind::Island:
          matched = matchU && matchV;
          break;
        case HotspotIslandKind::TrimU:
          matched = matchV;
          break;
        case HotspotIslandKind::TrimV:
          matched = matchU;
          break;
        }
      }
      else
      {
        const bool startAnchorU =
          std::abs(wrappedTexelDiff(mirrorU ? maxU : minU, mirrorU ? u1 : u0, texW))
          <= DetectTexelTolerance;
        const bool startAnchorV =
          std::abs(wrappedTexelDiff(mirrorV ? maxV : minV, mirrorV ? v1 : v0, texH))
          <= DetectTexelTolerance;
        const bool insideU =
          relMinU >= u0 - DetectTexelTolerance && relMaxU <= u1 + DetectTexelTolerance;
        const bool insideV =
          relMinV >= v0 - DetectTexelTolerance && relMaxV <= v1 + DetectTexelTolerance;

        const double rU = absFaceScaleU / std::max(idealScaleU, 1e-9);
        const double rV = absFaceScaleV / std::max(idealScaleV, 1e-9);
        const double aspectRatio =
          (rU > 1e-6 && rV > 1e-6) ? std::max(rU / rV, rV / rU) : 0.0;
        const bool aspectClamped =
          std::abs(aspectRatio - HotspotMaxAspectRatio) <= 5e-3
          && rU >= HotspotMinCompressRatio - 2e-3 && rU <= HotspotMaxStretchRatio + 2e-3
          && rV >= HotspotMinCompressRatio - 2e-3 && rV <= HotspotMaxStretchRatio + 2e-3;

        const auto clampedMatchU =
          matchU || (scaleMatchesClamp(absFaceScaleU, idealScaleU) && startAnchorU);
        const auto clampedMatchV =
          matchV || (scaleMatchesClamp(absFaceScaleV, idealScaleV) && startAnchorV);

        switch (origIsland.kind)
        {
        case HotspotIslandKind::Island:
          matched =
            (clampedMatchU && clampedMatchV)
            || (aspectClamped && clampedMatchU && startAnchorV && insideV)
            || (aspectClamped && clampedMatchV && startAnchorU && insideU);
          break;
        case HotspotIslandKind::TrimU:
          matched = clampedMatchV;
          break;
        case HotspotIslandKind::TrimV:
          matched = clampedMatchU;
          break;
        }
      }

      if (matched)
      {
        const double errDirect =
          std::abs(std::log(std::max(absFaceScaleU, 1e-6) / std::max(idealScaleU, 1e-6)))
          + std::abs(std::log(std::max(absFaceScaleV, 1e-6) / std::max(idealScaleV, 1e-6)));
        const double errSwap =
          std::abs(std::log(std::max(absFaceScaleU, 1e-6) / std::max(idealScaleV, 1e-6)))
          + std::abs(std::log(std::max(absFaceScaleV, 1e-6) / std::max(idealScaleU, 1e-6)));
        const double scaleErr = origIsland.allowTurns ? std::min(errDirect, errSwap) : errDirect;
        if (!bestPassMatch.has_value() || scaleErr < bestScaleErr - 1e-6)
        {
          // Determine turn relative to the canonical face frame only after an island matches.
          const auto& faceFrame = getFaceFrame();
          const auto fU = vm::normalize(face.uAxis());
          const auto fV = vm::normalize(face.vAxis());
          int detectedTurn = 0;
          double bestTurnDot = -2.0;
          for (int t = 0; t < 4; ++t)
          {
            const auto [tU, tV] = turnedAxes(faceFrame.uAxis, faceFrame.vAxis, t);
            const auto score = vm::dot(fU, tU) + vm::dot(fV, tV);
            if (score > bestTurnDot)
            {
              bestTurnDot = score;
              detectedTurn = t;
            }
          }
          bestScaleErr = scaleErr;
          bestPassMatch = HotspotDetectedFit{origIsland.id, detectedTurn, mirrorU, mirrorV, isTrim, 0};
        }
      }
    }

    if (bestPassMatch.has_value())
    {
      return bestPassMatch;
    }
  }

  return std::nullopt;
}

bool flipHotspotFittedFace(
  BrushFace& face,
  const HotspotSheet& sheet,
  const bool flipHorizontal,
  const gl::MaterialManager* materialManager,
  Logger* logger)
{
  const auto detected = detectHotspotFit(face, sheet, materialManager, logger);
  if (!detected)
  {
    return false;
  }

  const auto* island = findIslandById(sheet, detected->islandId);
  if (!island)
  {
    return false;
  }

  const auto frame = computeHotspotFaceFrame(face);
  if (island->isPolygon())
  {
    if (!island->allowMirror)
    {
      return false;
    }
    const bool newMirrorU = !detected->mirrorU;
    return applyHotspotIslandToFace(
             face,
             sheet,
             *island,
             frame,
             0,
             newMirrorU,
             false,
             materialManager,
             nullptr,
             logger,
             detected->polygonShift)
      .is_success();
  }

  bool newMirrorU = detected->mirrorU;
  bool newMirrorV = detected->mirrorV;
  // Flip along face's horizontal or vertical axis (taking quarter-turn into account)
  const bool flipIslandU =
    (detected->turn % 2 == 0) ? flipHorizontal : !flipHorizontal;
  if (flipIslandU)
  {
    newMirrorU = !newMirrorU;
  }
  else
  {
    newMirrorV = !newMirrorV;
  }

  return applyHotspotIslandToFace(
           face,
           sheet,
           *island,
           frame,
           detected->turn,
           newMirrorU,
           newMirrorV,
           materialManager,
           nullptr,
           logger,
           detected->polygonShift)
    .is_success();
}

bool rotateHotspotFittedFace(
  BrushFace& face,
  const HotspotSheet& sheet,
  const bool clockwise,
  const gl::MaterialManager* materialManager,
  Logger* logger)
{
  const auto detected = detectHotspotFit(face, sheet, materialManager, logger);
  if (!detected)
  {
    return false;
  }

  const auto* island = findIslandById(sheet, detected->islandId);
  if (!island)
  {
    return false;
  }

  const auto frame = computeHotspotFaceFrame(face);
  if (island->isPolygon())
  {
    const int m = std::max<int>(1, static_cast<int>(island->vertices.size()));
    const int delta = (clockwise != detected->mirrorU) ? (m - 1) : 1;
    const int newShift = ((detected->polygonShift + delta) % m + m) % m;
    return applyHotspotIslandToFace(
             face,
             sheet,
             *island,
             frame,
             0,
             detected->mirrorU,
             false,
             materialManager,
             nullptr,
             logger,
             newShift)
      .is_success();
  }

  const int newTurn = (detected->turn + (clockwise ? 1 : 3)) % 4;
  return applyHotspotIslandToFace(
           face,
           sheet,
           *island,
           frame,
           newTurn,
           detected->mirrorU,
           detected->mirrorV,
           materialManager,
           nullptr,
           logger,
           detected->polygonShift)
    .is_success();
}

std::vector<std::optional<HotspotFittedFaceRecord>> captureBrushHotspotFits(
  const Map& map, const Brush& brush)
{
  if (!map.editorContext().hotspotKeepFitted() || map.hotspotLibrary().entries().empty())
  {
    return {};
  }

  const auto& lib = map.hotspotLibrary();
  const auto& session = map.hotspotSessionState();
  const auto& matMgr = map.materialManager();

  const auto count = brush.faceCount();
  auto records = std::vector<std::optional<HotspotFittedFaceRecord>>{};
  bool anyFound = false;

  const auto* selectedEntry =
    !session.selectedSheetKey().empty() ? lib.entryForKey(session.selectedSheetKey()) : nullptr;
  if (selectedEntry && !selectedEntry->isValid())
  {
    selectedEntry = nullptr;
  }

  for (size_t i = 0u; i < count; ++i)
  {
    const auto& face = brush.face(i);
    const auto& matName = face.materialName();
    const auto& sheets = lib.sheetsForMaterial(matName);
    if (sheets.empty())
    {
      continue;
    }

    const HotspotEntry* matchedEntry = nullptr;
    std::optional<HotspotDetectedFit> detected;

    const auto tryEntry = [&](const HotspotEntry* entry) {
      if (!entry || !entry->isValid() || detected.has_value())
      {
        return;
      }
      if (auto fit = detectHotspotFit(face, entry->sheet, &matMgr))
      {
        matchedEntry = entry;
        detected = *fit;
      }
    };

    if (selectedEntry && faceBelongsToSheet(face, selectedEntry->sheet))
    {
      tryEntry(selectedEntry);
    }

    if (!detected.has_value())
    {
      const auto prefKey = session.lastUsedSheetForMaterial(matName);
      if (!prefKey.empty())
      {
        if (const auto* pref = lib.entryForKey(prefKey);
            pref && pref != selectedEntry && faceBelongsToSheet(face, pref->sheet))
        {
          tryEntry(pref);
        }
      }
    }

    if (!detected.has_value())
    {
      for (const auto* entry : sheets)
      {
        if (entry != selectedEntry)
        {
          tryEntry(entry);
          if (detected.has_value())
          {
            break;
          }
        }
      }
    }

    if (detected.has_value() && matchedEntry != nullptr)
    {
      if (!anyFound)
      {
        records.resize(count);
        anyFound = true;
      }
      records[i] = HotspotFittedFaceRecord{
        matchedEntry->pathKey, matName, *detected, face.boundary().normal, true};
    }
  }

  if (anyFound)
  {
    for (size_t i = 0u; i < count; ++i)
    {
      if (!records[i].has_value())
      {
        const auto& face = brush.face(i);
        records[i] = HotspotFittedFaceRecord{
          {}, face.materialName(), HotspotDetectedFit{}, face.boundary().normal, false};
      }
    }
  }

  return records;
}

bool hasAnyCapturedHotspotFits(
  const std::vector<std::optional<HotspotFittedFaceRecord>>& records)
{
  return std::ranges::any_of(
    records, [](const auto& r) { return r.has_value() && r->fitted; });
}

void refitBrushHotspotFits(
  const Map& map,
  Brush& brush,
  const std::vector<std::optional<HotspotFittedFaceRecord>>& beforeRecords,
  const bool allowIslandChange,
  const bool autoFitNewHotspotFaces,
  const bool allowSameIndexHint)
{
  if (map.hotspotLibrary().entries().empty())
  {
    return;
  }
  const bool keepFitted = map.editorContext().hotspotKeepFitted();
  if (!keepFitted || beforeRecords.empty())
  {
    return;
  }

  const auto& lib = map.hotspotLibrary();
  const auto& session = map.hotspotSessionState();
  const auto& matMgr = map.materialManager();

  auto usedRecords = std::vector<bool>(beforeRecords.size(), false);
  for (size_t i = 0u; i < brush.faceCount(); ++i)
  {
    auto& face = brush.face(i);
    const HotspotFittedFaceRecord* rec = nullptr;
    size_t matchedIdx = beforeRecords.size();

    if (keepFitted && !beforeRecords.empty())
    {
      // Prefer same-index face when its material matches and normal stayed reasonably close
      if (
        allowSameIndexHint && i < beforeRecords.size() && !usedRecords[i]
        && beforeRecords[i].has_value() && beforeRecords[i]->fitted
        && kdl::ci::str_is_equal(face.materialName(), beforeRecords[i]->materialName)
        && vm::dot(face.boundary().normal, beforeRecords[i]->normal) > 0.5)
      {
        rec = &(*beforeRecords[i]);
        matchedIdx = i;
      }
      else
      {
        // Otherwise match by closest normal with matching material (handles splits, clips, CSG)
        double bestDot = 0.85;
        for (size_t j = 0u; j < beforeRecords.size(); ++j)
        {
          const auto& candidate = beforeRecords[j];
          if (
            usedRecords[j] || !candidate.has_value() || !candidate->fitted
            || !kdl::ci::str_is_equal(face.materialName(), candidate->materialName))
          {
            continue;
          }
          const double d = vm::dot(face.boundary().normal, candidate->normal);
          if (d > bestDot)
          {
            bestDot = d;
            rec = &(*candidate);
            matchedIdx = j;
          }
        }
      }
    }

    if (!rec)
    {
      if (autoFitNewHotspotFaces && keepFitted)
      {
        const auto& matName = face.materialName();
        // Do not silently re-hotspot a pre-existing unfitted/released face from the original brush.
        const bool wasPreExistingUnfitted =
          std::ranges::any_of(beforeRecords, [&](const auto& r) {
            return r.has_value() && !r->fitted
                   && kdl::ci::str_is_equal(r->materialName, matName)
                   && vm::dot(face.boundary().normal, r->normal) > 0.85;
          });
        if (!wasPreExistingUnfitted && lib.isHotspotMaterial(matName))
        {
          const HotspotFittedFaceRecord* sourceFittedRec = nullptr;
          for (const auto& r : beforeRecords)
          {
            if (r.has_value() && r->fitted && kdl::ci::str_is_equal(r->materialName, matName))
            {
              sourceFittedRec = &(*r);
              break;
            }
          }
          if (!sourceFittedRec)
          {
            // For loose multi-material sheets, also check if any fitted record's sheet owns matName.
            for (const auto& r : beforeRecords)
            {
              if (r.has_value() && r->fitted)
              {
                if (const auto* e = lib.entryForKey(r->sheetKey);
                    e && e->isValid() && materialBelongsToSheet(matName, e->sheet))
                {
                  sourceFittedRec = &(*r);
                  break;
                }
              }
            }
          }
          if (sourceFittedRec)
          {
            const auto* entry = lib.entryForKey(sourceFittedRec->sheetKey);
            if (!entry || !entry->isValid())
            {
              entry =
                lib.defaultSheetForMaterial(matName, session.lastUsedSheetForMaterial(matName));
            }
            if (entry && entry->isValid() && !detectHotspotFit(face, entry->sheet, &matMgr))
            {
              auto opts = HotspotFitOptions{};
              opts.mapSeed = map.hotspotMapSeed();
              opts.applicationSalt = session.applicationCounter();
              fitBrushFaceToHotspotSheet(
                face, entry->sheet, entry->pathKey, &session, opts, &matMgr);
            }
          }
        }
      }
      continue;
    }
    if (matchedIdx < usedRecords.size())
    {
      usedRecords[matchedIdx] = true;
    }

    const auto* entry = lib.entryForKey(rec->sheetKey);
    if (!entry || !entry->isValid())
    {
      continue;
    }

    const auto& sheet = entry->sheet;
    const auto* prevIsland = findIslandById(sheet, rec->fit.islandId);
    const auto frame = computeHotspotFaceFrame(face);
    if (frame.width() <= 1e-6 || frame.height() <= 1e-6)
    {
      continue;
    }

    bool keepPrevious = false;
    if (prevIsland != nullptr)
    {
      if (!allowIslandChange)
      {
        // Mid-drag (HS D21): keep the same island scaled smoothly until drag release.
        keepPrevious = true;
      }
      else if (session.isIslandEnabled(rec->sheetKey, prevIsland->id))
      {
        const auto metrics = evaluateIslandMetrics(
          *prevIsland,
          safeDensity(sheet),
          frame.width(),
          frame.height(),
          rec->fit.turn,
          effectiveMaxStretch(sheet));
        if (metrics.feasible)
        {
          keepPrevious = true;
        }
      }
    }

    if (keepPrevious && prevIsland != nullptr)
    {
      applyHotspotIslandToFace(
        face,
        sheet,
        *prevIsland,
        frame,
        rec->fit.turn,
        rec->fit.mirrorU,
        rec->fit.mirrorV,
        &matMgr,
        nullptr,
        nullptr,
        rec->fit.polygonShift)
        | kdl::ignore();
    }
    else
    {
      auto opts = HotspotFitOptions{};
      opts.mapSeed = map.hotspotMapSeed();
      opts.applicationSalt = session.applicationCounter();
      fitBrushFaceToHotspotSheet(
        face, sheet, rec->sheetKey, &session, opts, &matMgr);
    }
  }
}

namespace
{

std::pair<double, double> quadraticBezierArcLengthAndHalf(
  const vm::vec3d& p0, const vm::vec3d& p1, const vm::vec3d& p2)
{
  constexpr int Steps = 8;
  double total = 0.0;
  double half = 0.0;
  auto prev = p0;
  for (int i = 1; i <= Steps; ++i)
  {
    const double t = static_cast<double>(i) / static_cast<double>(Steps);
    const double mt = 1.0 - t;
    const auto curr = (mt * mt) * p0 + (2.0 * mt * t) * p1 + (t * t) * p2;
    total += vm::length(curr - prev);
    if (i == Steps / 2)
    {
      half = total;
    }
    prev = curr;
  }
  return {total, half};
}

} // namespace

HotspotPatchFrame computePatchHotspotFrame(const BezierPatch& patch)
{
  auto frame = HotspotPatchFrame{};
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  if (rows < 3u || cols < 3u)
  {
    return frame;
  }
  const size_t sRows = patch.surfaceRowCount();
  const size_t sCols = patch.surfaceColumnCount();

  // Compute true quadratic Bezier curve arc-lengths per row (along columns) and per column (along rows)
  auto rowSegTotal = std::vector<std::vector<double>>(rows, std::vector<double>(sCols, 0.0));
  auto rowSegHalf = std::vector<std::vector<double>>(rows, std::vector<double>(sCols, 0.0));
  auto rowLengths = std::vector<double>(rows, 0.0);
  double minRowLen = std::numeric_limits<double>::max();
  double maxRowLen = 0.0;
  size_t widestRow = 0u;

  for (size_t r = 0u; r < rows; ++r)
  {
    double sum = 0.0;
    for (size_t sc = 0u; sc < sCols; ++sc)
    {
      const auto [len, half] = quadraticBezierArcLengthAndHalf(
        patch.controlPoint(r, 2u * sc).xyz(),
        patch.controlPoint(r, 2u * sc + 1u).xyz(),
        patch.controlPoint(r, 2u * sc + 2u).xyz());
      rowSegTotal[r][sc] = len;
      rowSegHalf[r][sc] = half;
      sum += len;
    }
    rowLengths[r] = sum;
    minRowLen = std::min(minRowLen, sum);
    if (sum > maxRowLen)
    {
      maxRowLen = sum;
      widestRow = r;
    }
  }

  auto colSegTotal = std::vector<std::vector<double>>(cols, std::vector<double>(sRows, 0.0));
  auto colSegHalf = std::vector<std::vector<double>>(cols, std::vector<double>(sRows, 0.0));
  auto colLengths = std::vector<double>(cols, 0.0);
  double minColLen = std::numeric_limits<double>::max();
  double maxColLen = 0.0;
  size_t widestCol = 0u;

  for (size_t c = 0u; c < cols; ++c)
  {
    double sum = 0.0;
    for (size_t sr = 0u; sr < sRows; ++sr)
    {
      const auto [len, half] = quadraticBezierArcLengthAndHalf(
        patch.controlPoint(2u * sr, c).xyz(),
        patch.controlPoint(2u * sr + 1u, c).xyz(),
        patch.controlPoint(2u * sr + 2u, c).xyz());
      colSegTotal[c][sr] = len;
      colSegHalf[c][sr] = half;
      sum += len;
    }
    colLengths[c] = sum;
    minColLen = std::min(minColLen, sum);
    if (sum > maxColLen)
    {
      maxColLen = sum;
      widestCol = c;
    }
  }

  // Pole/taper-aware representative arc-length arrays (uses widest row/col when tapered or pinched)
  auto buildNormParams = [](const size_t count,
                            const size_t segCount,
                            const std::vector<double>& lengths,
                            const std::vector<std::vector<double>>& segTotal,
                            const std::vector<std::vector<double>>& segHalf,
                            const double minLen,
                            const double maxLen,
                            const size_t widestIdx,
                            double& outSpan) {
    auto norm = std::vector<double>(count, 0.0);
    if (maxLen <= 1e-6)
    {
      outSpan = 0.0;
      for (size_t i = 0u; i < count; ++i)
      {
        norm[i] = count > 1u ? static_cast<double>(i) / static_cast<double>(count - 1u) : 0.0;
      }
      return norm;
    }

    auto repTotal = std::vector<double>(segCount, 0.0);
    auto repHalf = std::vector<double>(segCount, 0.0);
    if (minLen < 0.5 * maxLen)
    {
      for (size_t s = 0u; s < segCount; ++s)
      {
        repTotal[s] = segTotal[widestIdx][s];
        repHalf[s] = segHalf[widestIdx][s];
      }
    }
    else
    {
      for (size_t s = 0u; s < segCount; ++s)
      {
        double sumT = 0.0;
        double sumH = 0.0;
        size_t n = 0u;
        for (size_t i = 0u; i < lengths.size(); ++i)
        {
          if (lengths[i] > 1e-6)
          {
            sumT += segTotal[i][s];
            sumH += segHalf[i][s];
            ++n;
          }
        }
        repTotal[s] = n > 0u ? sumT / static_cast<double>(n) : 0.0;
        repHalf[s] = n > 0u ? sumH / static_cast<double>(n) : 0.0;
      }
    }

    double total = 0.0;
    for (const double l : repTotal)
    {
      total += l;
    }
    outSpan = total;
    if (total <= 1e-6)
    {
      for (size_t i = 0u; i < count; ++i)
      {
        norm[i] = count > 1u ? static_cast<double>(i) / static_cast<double>(count - 1u) : 0.0;
      }
      return norm;
    }

    double accum = 0.0;
    norm[0] = 0.0;
    for (size_t s = 0u; s < segCount; ++s)
    {
      const double u0 = accum / total;
      const double uMid = (accum + repHalf[s]) / total;
      accum += repTotal[s];
      const double u2 = accum / total;
      // Place quadratic off-curve control point so u(0.5) == uMid while staying strictly in [u0, u2]
      const double u1 = std::clamp(2.0 * uMid - 0.5 * (u0 + u2), u0, u2);
      norm[2u * s + 1u] = u1;
      norm[2u * s + 2u] = u2;
    }
    norm.back() = 1.0;
    return norm;
  };

  double spanCol = 0.0;
  double spanRow = 0.0;
  frame.uNorm = buildNormParams(
    cols, sCols, rowLengths, rowSegTotal, rowSegHalf, minRowLen, maxRowLen, widestRow, spanCol);
  frame.vNorm = buildNormParams(
    rows, sRows, colLengths, colSegTotal, colSegHalf, minColLen, maxColLen, widestCol, spanRow);

  // Detect closed loops (cylinders / tubes)
  if (cols >= 5u)
  {
    bool closed = true;
    for (size_t r = 0u; r < rows; ++r)
    {
      if (vm::length(patch.controlPoint(r, 0u).xyz() - patch.controlPoint(r, cols - 1u).xyz()) > 0.5)
      {
        closed = false;
        break;
      }
    }
    frame.closedU = closed;
  }
  if (rows >= 5u)
  {
    bool closed = true;
    for (size_t c = 0u; c < cols; ++c)
    {
      if (vm::length(patch.controlPoint(0u, c).xyz() - patch.controlPoint(rows - 1u, c).xyz()) > 0.5)
      {
        closed = false;
        break;
      }
    }
    frame.closedV = closed;
  }

  // Detect collapsed pole edges (dome gores / cone caps / triangular fans)
  if (maxRowLen > 1e-4)
  {
    if (rowLengths.front() < 1e-3 * maxRowLen && rowLengths.back() > 0.2 * maxRowLen)
    {
      frame.collapsedEdge = 0;
    }
    else if (rowLengths.back() < 1e-3 * maxRowLen && rowLengths.front() > 0.2 * maxRowLen)
    {
      frame.collapsedEdge = 1;
    }
  }
  if (frame.collapsedEdge < 0 && maxColLen > 1e-4)
  {
    if (colLengths.front() < 1e-3 * maxColLen && colLengths.back() > 0.2 * maxColLen)
    {
      frame.collapsedEdge = 2;
    }
    else if (colLengths.back() < 1e-3 * maxColLen && colLengths.front() > 0.2 * maxColLen)
    {
      frame.collapsedEdge = 3;
    }
  }

  // Average normal and tangents for curvature-aware canonical orientation & deterministic hashing
  auto normalSum = vm::vec3d::zero();
  auto duSum = vm::vec3d::zero();
  auto dvSum = vm::vec3d::zero();
  for (size_t sr = 0u; sr < sRows; ++sr)
  {
    for (size_t sc = 0u; sc < sCols; ++sc)
    {
      const auto c0 = patch.controlPoint(2u * sr, 2u * sc).xyz();
      const auto c1 = patch.controlPoint(2u * sr, 2u * sc + 2u).xyz();
      const auto c2 = patch.controlPoint(2u * sr + 2u, 2u * sc + 2u).xyz();
      const auto c3 = patch.controlPoint(2u * sr + 2u, 2u * sc).xyz();
      duSum = duSum + (c1 - c0) + (c2 - c3);
      dvSum = dvSum + (c3 - c0) + (c2 - c1);
      auto n = vm::cross(c3 - c0, c1 - c0);
      if (vm::length(n) <= 1e-6)
      {
        n = vm::cross(c1 - c2, c3 - c2);
      }
      normalSum = normalSum + n;
    }
  }
  frame.center = patch.bounds().center();
  frame.normal = vm::length(normalSum) > 1e-6 ? vm::normalize(normalSum)
                                              : vm::vec3d{0.0, 0.0, 1.0};

  const bool hasDu = vm::length(duSum) > 1e-5;
  const bool hasDv = vm::length(dvSum) > 1e-5;
  const auto down = vm::vec3d{0.0, 0.0, -1.0};

  if (frame.closedU && !frame.closedV && hasDv)
  {
    frame.swapCanonicalUV = false;
    frame.flipCanonicalV = vm::dot(vm::normalize(dvSum), down) < 0.0;
  }
  else if (frame.closedV && !frame.closedU && hasDu)
  {
    frame.swapCanonicalUV = true;
    frame.flipCanonicalV = vm::dot(vm::normalize(duSum), down) < 0.0;
  }
  else if (std::abs(frame.normal.z()) <= WallCosThreshold && hasDu && hasDv)
  {
    const auto uDir = vm::normalize(duSum);
    const auto vDir = vm::normalize(dvSum);
    if (std::abs(vm::dot(uDir, down)) > std::abs(vm::dot(vDir, down)) + 0.25)
    {
      frame.swapCanonicalUV = true;
      frame.flipCanonicalV = vm::dot(uDir, down) < 0.0;
      const auto canonV = frame.flipCanonicalV ? -uDir : uDir;
      const auto right = vm::cross(frame.normal, canonV);
      frame.flipCanonicalU = vm::dot(vDir, right) < 0.0;
    }
    else
    {
      frame.swapCanonicalUV = false;
      frame.flipCanonicalV = vm::dot(vDir, down) < 0.0;
      const auto canonV = frame.flipCanonicalV ? -vDir : vDir;
      const auto right = vm::cross(frame.normal, canonV);
      frame.flipCanonicalU = vm::dot(uDir, right) < 0.0;
    }
  }

  frame.width = frame.swapCanonicalUV ? spanRow : spanCol;
  frame.height = frame.swapCanonicalUV ? spanCol : spanRow;
  return frame;
}

Result<void> applyHotspotIslandToPatch(
  BezierPatch& patch,
  const HotspotSheet& sheet,
  const HotspotIsland& island,
  const HotspotPatchFrame& frame,
  const int turn,
  const bool mirrorU,
  const bool mirrorV,
  const gl::MaterialManager* materialManager,
  Logger* logger,
  const int polygonShift)
{
  const auto targetMatName =
    resolveIslandMaterialName(sheet, island, patch.materialName());
  const auto* mat = resolvePatchMaterialPtr(patch, targetMatName, materialManager);

  bool isUnloaded = false;
  std::string reason;
  if (!checkHotspotMaterialUsable(mat, targetMatName, isUnloaded, reason))
  {
    return Error{reason};
  }

  const auto loadedSize = mat->texture()->sizef();
  const double texW = static_cast<double>(loadedSize.x());
  const double texH = static_cast<double>(loadedSize.y());
  if (texW <= 1.0 || texH <= 1.0)
  {
    return Error{"Patch material texture size is invalid"};
  }

  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  if (frame.uNorm.size() != cols || frame.vNorm.size() != rows)
  {
    return Error{"Patch frame dimensions do not match patch control points"};
  }

  if (!targetMatName.empty() && patch.materialName() != targetMatName)
  {
    patch.setMaterialName(targetMatName);
  }
  if (mat != nullptr && patch.material() != mat)
  {
    patch.setMaterial(const_cast<gl::Material*>(mat));
  }

  const auto canonST = [&](const size_t r, const size_t c) -> std::pair<double, double> {
    double s = frame.swapCanonicalUV ? frame.vNorm[r] : frame.uNorm[c];
    double t = frame.swapCanonicalUV ? frame.uNorm[c] : frame.vNorm[r];
    if (frame.flipCanonicalU)
    {
      s = 1.0 - s;
    }
    if (frame.flipCanonicalV)
    {
      t = 1.0 - t;
    }
    return {s, t};
  };

  const auto orientedST = [&](const double s, const double t) -> std::pair<double, double> {
    double su = s;
    double sv = t;
    switch (((turn % 4) + 4) % 4)
    {
    case 0:
      su = s;
      sv = t;
      break;
    case 1:
      su = t;
      sv = 1.0 - s;
      break;
    case 2:
      su = 1.0 - s;
      sv = 1.0 - t;
      break;
    case 3:
      su = 1.0 - t;
      sv = s;
      break;
    }
    if (mirrorU)
    {
      su = 1.0 - su;
    }
    if (mirrorV)
    {
      sv = 1.0 - sv;
    }
    return {su, sv};
  };

  const double ins = static_cast<double>(std::max(0, sheet.inset));

  // Polygonal island on BezierPatch (convex-hull guaranteed zero-bleed)
  if (island.isPolygon())
  {
    const auto texPoly = resolveIslandTexPolygon(sheet, island, loadedSize);
    const auto texPolyIn = insetConvexPolygon2d(texPoly, ins);
    const size_t m = texPolyIn.size();
    if (m < 3u)
    {
      return Error{"Polygonal island has fewer than 3 vertices"};
    }
    const size_t shift = static_cast<size_t>(
      ((polygonShift % static_cast<int>(m)) + static_cast<int>(m)) % static_cast<int>(m));

    // Subcase A: 3-vertex triangle + collapsed-pole patch (dome gore / fan) -> exact barycentric mapping
    if (m == 3u && frame.collapsedEdge >= 0)
    {
      const auto& q0 = texPolyIn[shift];
      const auto& q1 = texPolyIn[(shift + 1u) % 3u];
      const auto& q2 = texPolyIn[(shift + 2u) % 3u];

      for (size_t r = 0u; r < rows; ++r)
      {
        for (size_t c = 0u; c < cols; ++c)
        {
          double a = 0.0;
          double b = 0.0;
          switch (frame.collapsedEdge)
          {
          case 0: // row 0 is apex
            a = frame.uNorm[c];
            b = frame.vNorm[r];
            break;
          case 1: // row R-1 is apex
            a = frame.uNorm[c];
            b = 1.0 - frame.vNorm[r];
            break;
          case 2: // col 0 is apex
            a = frame.vNorm[r];
            b = frame.uNorm[c];
            break;
          case 3: // col C-1 is apex
            a = frame.vNorm[r];
            b = 1.0 - frame.uNorm[c];
            break;
          }
          if (mirrorU)
          {
            a = 1.0 - a;
          }
          const auto basePt = (1.0 - a) * q1 + a * q2;
          const auto texPt = (1.0 - b) * q0 + b * basePt;
          auto& cp = patch.controlPoint(r, c);
          cp[3] = texPt.x() / texW;
          cp[4] = texPt.y() / texH;
        }
      }
      return kdl::void_success;
    }

    // Subcase B: 4-vertex convex quad -> bilinear mapping across the 4 corners
    if (m == 4u && isConvexPoly2d(texPolyIn))
    {
      const auto& q0 = texPolyIn[shift];
      const auto& q1 = texPolyIn[(shift + 1u) % 4u];
      const auto& q2 = texPolyIn[(shift + 2u) % 4u];
      const auto& q3 = texPolyIn[(shift + 3u) % 4u];
      for (size_t r = 0u; r < rows; ++r)
      {
        for (size_t c = 0u; c < cols; ++c)
        {
          const auto [s, t] = canonST(r, c);
          const auto [su, sv] = orientedST(s, t);
          const auto top = (1.0 - su) * q0 + su * q1;
          const auto bot = (1.0 - su) * q3 + su * q2;
          const auto texPt = (1.0 - sv) * top + sv * bot;
          auto& cp = patch.controlPoint(r, c);
          cp[3] = texPt.x() / texW;
          cp[4] = texPt.y() / texH;
        }
      }
      return kdl::void_success;
    }

    // Subcase C: General m-gon (hexagon, pentagon, triangle without collapsed edge, or concave)
    if (isConvexPoly2d(texPolyIn))
    {
      const double theta =
        (2.0 * vm::Cd::pi() * static_cast<double>(shift)) / static_cast<double>(m);
      const double aspect =
        (frame.height > 1e-4) ? (frame.width / frame.height) : 1.0;
      const auto quad = inscribedRotatedQuadInConvexPoly(texPolyIn, theta, aspect);
      for (size_t r = 0u; r < rows; ++r)
      {
        for (size_t c = 0u; c < cols; ++c)
        {
          const auto [s, t] = canonST(r, c);
          const auto [su, sv] = orientedST(s, t);
          const auto top = (1.0 - su) * quad[0] + su * quad[1];
          const auto bot = (1.0 - su) * quad[3] + su * quad[2];
          const auto texPt = (1.0 - sv) * top + sv * bot;
          auto& cp = patch.controlPoint(r, c);
          cp[3] = texPt.x() / texW;
          cp[4] = texPt.y() / texH;
        }
      }
      return kdl::void_success;
    }

    const auto inRect = inscribedAxisRectInPoly(texPolyIn);
    for (size_t r = 0u; r < rows; ++r)
    {
      for (size_t c = 0u; c < cols; ++c)
      {
        const auto [s, t] = canonST(r, c);
        const auto [su, sv] = orientedST(s, t);
        auto& cp = patch.controlPoint(r, c);
        cp[3] = (inRect.x + su * inRect.width) / texW;
        cp[4] = (inRect.y + sv * inRect.height) / texH;
      }
    }
    return kdl::void_success;
  }

  // Rectangular / Trim island path
  const auto rect = resolveIslandTexRect(sheet, island, loadedSize, logger);
  const double effInsU = (rect.width > 2.0 * ins + 1.0) ? ins : 0.0;
  const double effInsV = (rect.height > 2.0 * ins + 1.0) ? ins : 0.0;
  const double texU0 = rect.x + effInsU;
  const double texU1 = rect.x + rect.width - effInsU;
  const double effW = std::max(1.0, texU1 - texU0);
  const double texV0 = rect.y + effInsV;
  const double texV1 = rect.y + rect.height - effInsV;
  const double effH = std::max(1.0, texV1 - texV0);

  const double density = safeDensity(sheet);
  const auto worldSz = islandWorldSize(island, density);
  const auto [idealScaleU, idealScaleV] =
    resolveIdealTexelScales(sheet, island, effW, effH, rect.width, rect.height);

  const double spanU = std::max(1e-4, (turn % 2 == 0) ? frame.width : frame.height);
  const double spanV = std::max(1e-4, (turn % 2 == 0) ? frame.height : frame.width);

  const bool canonClosedU = frame.swapCanonicalUV ? frame.closedV : frame.closedU;
  const bool canonClosedV = frame.swapCanonicalUV ? frame.closedU : frame.closedV;
  const bool orientedClosedU = (turn % 2 == 0) ? canonClosedU : canonClosedV;
  const bool orientedClosedV = (turn % 2 == 0) ? canonClosedV : canonClosedU;

  double mappedU0 = texU0;
  double mappedSpanU = effW;
  double mappedV0 = texV0;
  double mappedSpanV = effH;

  if (island.kind == HotspotIslandKind::TrimU)
  {
    const double rawRV = (spanV / effH) / idealScaleV;
    const double rV = std::clamp(rawRV, HotspotMinCompressRatio, HotspotMaxStretchRatio);
    const double baseScaleU =
      (rect.width > 0.0) ? (worldSz.x() / rect.width) : (1.0 / density);
    const double rawRepeats = spanU / std::max(1e-6, baseScaleU * rV * rect.width);
    const double repeats =
      orientedClosedU ? std::max(1.0, std::round(rawRepeats)) : rawRepeats;
    mappedU0 = rect.x;
    mappedSpanU = repeats * rect.width;
    mappedV0 = texV0;
    mappedSpanV = std::min(effH, spanV / std::max(1e-6, idealScaleV * rV));
  }
  else if (island.kind == HotspotIslandKind::TrimV)
  {
    const double rawRU = (spanU / effW) / idealScaleU;
    const double rU = std::clamp(rawRU, HotspotMinCompressRatio, HotspotMaxStretchRatio);
    const double baseScaleV =
      (rect.height > 0.0) ? (worldSz.y() / rect.height) : (1.0 / density);
    const double rawRepeats = spanV / std::max(1e-6, baseScaleV * rU * rect.height);
    const double repeats =
      orientedClosedV ? std::max(1.0, std::round(rawRepeats)) : rawRepeats;
    mappedU0 = texU0;
    mappedSpanU = std::min(effW, spanU / std::max(1e-6, idealScaleU * rU));
    mappedV0 = rect.y;
    mappedSpanV = repeats * rect.height;
  }
  else
  {
    const bool isLooseStandalone = sheet.looseMode && !island.sourceMaterial.empty();
    const bool closeU = isLooseStandalone && orientedClosedU;
    const bool closeV = isLooseStandalone && orientedClosedV;
    if (closeU && !closeV)
    {
      const double rawRV = (spanV / effH) / idealScaleV;
      const double rV = std::clamp(rawRV, HotspotMinCompressRatio, HotspotMaxStretchRatio);
      const double baseScaleU =
        (rect.width > 0.0) ? (worldSz.x() / rect.width) : (1.0 / density);
      const double repeats =
        std::max(1.0, std::round(spanU / std::max(1e-6, baseScaleU * rV * rect.width)));
      mappedU0 = rect.x;
      mappedSpanU = repeats * rect.width;
      mappedV0 = texV0;
      mappedSpanV = std::min(effH, spanV / std::max(1e-6, idealScaleV * rV));
    }
    else if (!closeU && closeV)
    {
      const double rawRU = (spanU / effW) / idealScaleU;
      const double rU = std::clamp(rawRU, HotspotMinCompressRatio, HotspotMaxStretchRatio);
      const double baseScaleV =
        (rect.height > 0.0) ? (worldSz.y() / rect.height) : (1.0 / density);
      const double repeats =
        std::max(1.0, std::round(spanV / std::max(1e-6, baseScaleV * rU * rect.height)));
      mappedU0 = texU0;
      mappedSpanU = std::min(effW, spanU / std::max(1e-6, idealScaleU * rU));
      mappedV0 = rect.y;
      mappedSpanV = repeats * rect.height;
    }
    else if (closeU && closeV)
    {
      const double baseScaleU =
        (rect.width > 0.0) ? (worldSz.x() / rect.width) : (1.0 / density);
      const double baseScaleV =
        (rect.height > 0.0) ? (worldSz.y() / rect.height) : (1.0 / density);
      const double repU =
        std::max(1.0, std::round(spanU / std::max(1e-6, baseScaleU * rect.width)));
      const double repV =
        std::max(1.0, std::round(spanV / std::max(1e-6, baseScaleV * rect.height)));
      mappedU0 = rect.x;
      mappedSpanU = repU * rect.width;
      mappedV0 = rect.y;
      mappedSpanV = repV * rect.height;
    }
    else
    {
      double rU = (spanU / effW) / idealScaleU;
      double rV = (spanV / effH) / idealScaleV;
      clampCoupledRatios(rU, rV, HotspotMaxStretchRatio);
      const double rawUsedU = spanU / std::max(1e-6, idealScaleU * rU);
      const double rawUsedV = spanV / std::max(1e-6, idealScaleV * rV);
      // On packed atlases, strictly clamp inside [tex0, tex1] so convex hull never bleeds
      // into adjacent islands; on loose standalone materials, allow seamless wrap if oversized.
      mappedSpanU = isLooseStandalone ? rawUsedU : std::min(effW, rawUsedU);
      mappedSpanV = isLooseStandalone ? rawUsedV : std::min(effH, rawUsedV);
      mappedU0 = texU0;
      mappedV0 = texV0;
    }
  }

  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      const auto [s, t] = canonST(r, c);
      const auto [su, sv] = orientedST(s, t);
      auto& cp = patch.controlPoint(r, c);
      cp[3] = (mappedU0 + su * mappedSpanU) / texW;
      cp[4] = (mappedV0 + sv * mappedSpanV) / texH;
    }
  }
  return kdl::void_success;
}

HotspotFitResult fitPatchToHotspotSheet(
  BezierPatch& patch,
  const HotspotSheet& sheet,
  const std::string& sheetKey,
  const HotspotSessionState* sessionState,
  const HotspotFitOptions& options,
  const gl::MaterialManager* materialManager,
  Logger* logger)
{
  auto result = HotspotFitResult{};
  if (sheet.islands.empty())
  {
    result.refusalReason = "Hotspot sheet has no islands";
    return result;
  }

  if (!sheet.looseMode && !sheet.materials.empty())
  {
    const auto& primaryMatName = sheet.materials.front();
    const auto* primaryMat = resolvePatchMaterialPtr(patch, primaryMatName, materialManager);
    if (!checkHotspotMaterialUsable(
          primaryMat, primaryMatName, result.unloadedMaterial, result.refusalReason))
    {
      return result;
    }
  }

  const auto frame = computePatchHotspotFrame(patch);
  if (frame.width <= 1e-6 || frame.height <= 1e-6)
  {
    result.refusalReason = "Patch has degenerate dimensions";
    return result;
  }

  std::optional<uint32_t> currentIslandId = options.cycleFromIslandId;
  if (options.islandCycleDelta != 0 && !currentIslandId.has_value())
  {
    if (const auto detected = detectHotspotFit(patch, sheet, materialManager, logger))
    {
      currentIslandId = detected->islandId;
    }
  }

  auto patchPolyCtx = PolygonChooseContext{};
  patchPolyCtx.collapsedPolePatch = frame.collapsedEdge >= 0;
  auto choice = chooseHotspotIslandInternal(
    sheet,
    sheetKey,
    sessionState,
    frame.width,
    frame.height,
    frame.center,
    frame.normal,
    options,
    currentIslandId,
    result.allRegionsDisabled,
    &patchPolyCtx);

  if (!choice)
  {
    result.refusalReason = result.allRegionsDisabled
                             ? "All UV regions on this hotspot sheet are disabled"
                             : "No matching island found";
    return result;
  }

  const auto* island = findIslandById(sheet, choice->islandId);
  if (!island)
  {
    result.refusalReason = "Selected hotspot island not found";
    return result;
  }

  const auto targetMatName =
    resolveIslandMaterialName(sheet, *island, patch.materialName());
  const auto* targetMat = resolvePatchMaterialPtr(patch, targetMatName, materialManager);
  if (!checkHotspotMaterialUsable(
        targetMat, targetMatName, result.unloadedMaterial, result.refusalReason))
  {
    return result;
  }

  auto applyRes = applyHotspotIslandToPatch(
    patch,
    sheet,
    *island,
    frame,
    choice->turn,
    choice->mirrorU,
    choice->mirrorV,
    materialManager,
    logger,
    choice->polygonShift);
  if (applyRes.is_error())
  {
    result.refusalReason = std::get<Error>(applyRes.error()).msg;
    return result;
  }

  result.applied = true;
  result.withinTolerance = choice->withinTolerance;
  result.choice = choice;
  result.appliedMaterialName = targetMatName;
  return result;
}

std::optional<HotspotDetectedFit> detectHotspotFit(
  const BezierPatch& patch,
  const HotspotSheet& sheet,
  const gl::MaterialManager* materialManager,
  Logger* /* logger */)
{
  if (sheet.islands.empty() || !materialBelongsToSheet(patch.materialName(), sheet))
  {
    return std::nullopt;
  }

  const auto* mat = resolvePatchMaterialPtr(patch, patch.materialName(), materialManager);
  if (!mat || !mat->texture())
  {
    return std::nullopt;
  }
  const auto loadedSize = mat->texture()->sizef();
  if (loadedSize.x() <= 1.0f || loadedSize.y() <= 1.0f)
  {
    return std::nullopt;
  }

  const double texW = static_cast<double>(loadedSize.x());
  const double texH = static_cast<double>(loadedSize.y());
  const auto& cps = patch.controlPoints();
  if (cps.empty())
  {
    return std::nullopt;
  }

  double minU = std::numeric_limits<double>::max();
  double maxU = std::numeric_limits<double>::lowest();
  double minV = std::numeric_limits<double>::max();
  double maxV = std::numeric_limits<double>::lowest();
  for (const auto& cp : cps)
  {
    const double tu = cp[3] * texW;
    const double tv = cp[4] * texH;
    minU = std::min(minU, tu);
    maxU = std::max(maxU, tu);
    minV = std::min(minV, tv);
    maxV = std::max(maxV, tv);
  }
  if (minU > maxU || minV > maxV)
  {
    return std::nullopt;
  }

  const double shiftU = std::floor(0.5 * (minU + maxU) / texW) * texW;
  const double shiftV = std::floor(0.5 * (minV + maxV) / texH) * texH;
  const double relMinU = minU - shiftU;
  const double relMaxU = maxU - shiftU;
  const double relMinV = minV - shiftV;
  const double relMaxV = maxV - shiftV;

  const double ins = static_cast<double>(std::max(0, sheet.inset));
  const bool needsScale =
    !sheet.looseMode
    && (static_cast<int>(std::lround(loadedSize.x())) != sheet.imageWidth
        || static_cast<int>(std::lround(loadedSize.y())) != sheet.imageHeight);
  const auto scaledStorage =
    needsScale ? scaledIslandsForTextureSize(sheet, loadedSize, nullptr)
               : std::vector<HotspotIsland>{};

  const auto patchFrame = computePatchHotspotFrame(patch);
  const double patchW = std::max(1e-4, patchFrame.width);
  const double patchH = std::max(1e-4, patchFrame.height);
  const double density = safeDensity(sheet);
  const bool patchHasClosedAxis = patchFrame.closedU || patchFrame.closedV;

  for (int pass = 0; pass < 3; ++pass)
  {
    std::optional<HotspotDetectedFit> bestPassMatch;
    double bestSizeErr = std::numeric_limits<double>::max();

    for (size_t idx = 0u; idx < sheet.islands.size(); ++idx)
    {
      const auto& origIsland = sheet.islands[idx];
      const auto& scaledIsland =
        (needsScale && idx < scaledStorage.size()) ? scaledStorage[idx] : origIsland;
      const bool isTrim = origIsland.kind != HotspotIslandKind::Island;
      if ((pass == 0 && isTrim) || (pass == 1 && !isTrim))
      {
        continue;
      }
      if (sheet.looseMode && !origIsland.sourceMaterial.empty()
          && !kdl::ci::str_is_equal(patch.materialName(), origIsland.sourceMaterial))
      {
        continue;
      }

      const auto worldSz = islandWorldSize(origIsland, density);
      const double errDirect =
        std::abs(std::log(patchW / std::max(worldSz.x(), 1e-4)))
        + std::abs(std::log(patchH / std::max(worldSz.y(), 1e-4)));
      const double errSwap =
        std::abs(std::log(patchW / std::max(worldSz.y(), 1e-4)))
        + std::abs(std::log(patchH / std::max(worldSz.x(), 1e-4)));
      const double sizeErr = origIsland.allowTurns ? std::min(errDirect, errSwap) : errDirect;

      if (origIsland.isPolygon())
      {
        if (pass != 0)
        {
          continue;
        }
        const auto texPoly = resolveIslandTexPolygon(sheet, origIsland, loadedSize);
        bool allIn = true;
        for (const auto& cp : cps)
        {
          const auto pt = vm::vec2d{cp[3] * texW - shiftU, cp[4] * texH - shiftV};
          if (!pointInPolyWithMargin2d(pt, texPoly, 0.5))
          {
            allIn = false;
            break;
          }
        }
        if (allIn && (relMaxU - relMinU) > 1.0 && (relMaxV - relMinV) > 1.0)
        {
          if (!bestPassMatch.has_value() || sizeErr < bestSizeErr - 1e-6)
          {
            bestSizeErr = sizeErr;
            bestPassMatch = HotspotDetectedFit{origIsland.id, 0, false, false, false, 0};
          }
        }
        continue;
      }

      const bool isLooseStandalone = sheet.looseMode && !origIsland.sourceMaterial.empty();
      const auto rect =
        isLooseStandalone
          ? IslandTexRect{0.0, 0.0, texW, texH}
          : IslandTexRect{
              static_cast<double>(scaledIsland.x),
              static_cast<double>(scaledIsland.y),
              static_cast<double>(scaledIsland.width),
              static_cast<double>(scaledIsland.height)};
      const double effInsU = (rect.width > 2.0 * ins + 1.0) ? ins : 0.0;
      const double effInsV = (rect.height > 2.0 * ins + 1.0) ? ins : 0.0;
      const double u0 = rect.x + effInsU;
      const double u1 = rect.x + rect.width - effInsU;
      const double v0 = rect.y + effInsV;
      const double v1 = rect.y + rect.height - effInsV;

      const bool matchU = std::abs(relMinU - u0) <= DetectTexelTolerance
                          && std::abs(relMaxU - u1) <= DetectTexelTolerance;
      const bool matchV = std::abs(relMinV - v0) <= DetectTexelTolerance
                          && std::abs(relMaxV - v1) <= DetectTexelTolerance;
      const bool insideU =
        relMinU >= u0 - DetectTexelTolerance && relMaxU <= u1 + DetectTexelTolerance;
      const bool insideV =
        relMinV >= v0 - DetectTexelTolerance && relMaxV <= v1 + DetectTexelTolerance;
      const bool startU = std::abs(relMinU - u0) <= DetectTexelTolerance;
      const bool startV = std::abs(relMinV - v0) <= DetectTexelTolerance;

      bool matched = false;
      if (pass == 0)
      {
        matched = matchU && matchV;
      }
      else if (pass == 1)
      {
        matched = (origIsland.kind == HotspotIslandKind::TrimU) ? matchV : matchU;
      }
      else
      {
        // Pass 2: aspect-clamped, oversized-loose, or seamless closed-loop loose fits
        if (origIsland.kind == HotspotIslandKind::Island)
        {
          const double spanTexU = maxU - minU;
          const double spanTexV = maxV - minV;
          const bool closedLooseU =
            isLooseStandalone && patchHasClosedAxis && rect.width > 1.0
            && std::abs(minU - rect.x) <= DetectTexelTolerance
            && std::round(spanTexU / rect.width) >= 1.0
            && std::abs(spanTexU - std::round(spanTexU / rect.width) * rect.width)
                 <= DetectTexelTolerance;
          const bool closedLooseV =
            isLooseStandalone && patchHasClosedAxis && rect.height > 1.0
            && std::abs(minV - rect.y) <= DetectTexelTolerance
            && std::round(spanTexV / rect.height) >= 1.0
            && std::abs(spanTexV - std::round(spanTexV / rect.height) * rect.height)
                 <= DetectTexelTolerance;
          matched = (startU && startV && insideU && insideV && (matchU || matchV))
                    || (isLooseStandalone
                        && std::abs(minU - u0) <= DetectTexelTolerance
                        && std::abs(minV - v0) <= DetectTexelTolerance)
                    || (closedLooseU && (matchV || (startV && insideV) || closedLooseV))
                    || (closedLooseV && (matchU || (startU && insideU) || closedLooseU));
        }
        else if (origIsland.kind == HotspotIslandKind::TrimU)
        {
          matched = startV && insideV;
        }
        else
        {
          matched = startU && insideU;
        }
      }

      if (matched)
      {
        if (!bestPassMatch.has_value() || sizeErr < bestSizeErr - 1e-6)
        {
          bestSizeErr = sizeErr;
          bestPassMatch = HotspotDetectedFit{origIsland.id, 0, false, false, isTrim, 0};
        }
      }
    }

    if (bestPassMatch.has_value())
    {
      return bestPassMatch;
    }
  }

  return std::nullopt;
}

} // namespace tb::mdl
