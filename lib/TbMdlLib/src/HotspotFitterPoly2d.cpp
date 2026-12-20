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

#include "HotspotFitter_local.h"

#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"

#include "vm/constants.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <ranges>
#include <span>

namespace tb::mdl
{
using namespace hotspot_detail;

namespace
{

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

} // namespace

namespace hotspot_detail
{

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
  const std::optional<bool>& forceMirror)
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

} // namespace hotspot_detail

} // namespace tb::mdl
