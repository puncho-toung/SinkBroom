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

#include "gl/Material.h"
#include "gl/Texture.h"
#include "mdl/BezierPatch.h"

#include "kd/result.h"
#include "kd/string_compare.h"

#include "vm/constants.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace tb::mdl
{
using namespace hotspot_detail;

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
