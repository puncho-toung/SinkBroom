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

#include "mdl/PatchUv.h"

#include "base/Macros.h"
#include "gl/Material.h"
#include "gl/Texture.h"
#include "mdl/BezierPatch.h"
#include "mdl/BrushFace.h"
#include "mdl/ParaxialUvCoordSystem.h"
#include "mdl/UvAttributes.h"

#include "kd/result.h"

#include "vm/constants.h"
#include "vm/plane.h"
#include "vm/quat.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>
#include <vector>

namespace tb::mdl
{
namespace
{

vm::vec2f effectiveResetTextureSize(const BezierPatch& patch)
{
  if (const auto* texture = gl::getTexture(patch.material()))
  {
    return vm::max(texture->sizef(), vm::vec2f{1.0f, 1.0f});
  }
  return vm::vec2f{64.0f, 64.0f};
}

vm::vec2f sanitizeScale(const vm::vec2f& scale)
{
  return vm::vec2f{
    (!vm::is_finite(scale.x()) || vm::is_zero(scale.x(), vm::Cf::almost_zero()))
      ? 1.0f
      : scale.x(),
    (!vm::is_finite(scale.y()) || vm::is_zero(scale.y(), vm::Cf::almost_zero()))
      ? 1.0f
      : scale.y(),
  };
}

float clampNonZeroScale(const float s)
{
  if (!std::isfinite(s))
  {
    return 1.0f;
  }
  if (std::abs(s) < 1e-4f)
  {
    return s < 0.0f ? -1e-4f : 1e-4f;
  }
  return s;
}

struct UvBounds
{
  double minU = 0.0;
  double maxU = 0.0;
  double minV = 0.0;
  double maxV = 0.0;

  double centerU() const { return 0.5 * (minU + maxU); }
  double centerV() const { return 0.5 * (minV + maxV); }
};

UvBounds computeUvBounds(const BezierPatch& patch)
{
  const auto& cps = patch.controlPoints();
  if (cps.empty())
  {
    return {};
  }

  auto bounds = UvBounds{
    cps.front()[3],
    cps.front()[3],
    cps.front()[4],
    cps.front()[4],
  };
  for (const auto& cp : cps)
  {
    bounds.minU = std::min(bounds.minU, cp[3]);
    bounds.maxU = std::max(bounds.maxU, cp[3]);
    bounds.minV = std::min(bounds.minV, cp[4]);
    bounds.maxV = std::max(bounds.maxV, cp[4]);
  }
  return bounds;
}

std::vector<vm::vec3d> computeSubSurfaceNormals(const BezierPatch& patch)
{
  const size_t sRows = patch.surfaceRowCount();
  const size_t sCols = patch.surfaceColumnCount();

  auto normals = std::vector<vm::vec3d>{};
  normals.reserve(sRows * sCols);

  for (size_t sr = 0u; sr < sRows; ++sr)
  {
    for (size_t sc = 0u; sc < sCols; ++sc)
    {
      const auto c0 = patch.controlPoint(2u * sr, 2u * sc).xyz();
      const auto c1 = patch.controlPoint(2u * sr, 2u * sc + 2u).xyz();
      const auto c2 = patch.controlPoint(2u * sr + 2u, 2u * sc + 2u).xyz();
      const auto c3 = patch.controlPoint(2u * sr + 2u, 2u * sc).xyz();

      auto n = vm::cross(c3 - c0, c1 - c0);
      if (vm::length(n) <= 1e-6)
      {
        n = vm::cross(c1 - c2, c3 - c2);
      }
      if (vm::length(n) > 1e-6)
      {
        normals.push_back(vm::normalize(n));
      }
    }
  }
  return normals;
}

vm::vec3d computeAveragePatchNormal(const BezierPatch& patch)
{
  const size_t sRows = patch.surfaceRowCount();
  const size_t sCols = patch.surfaceColumnCount();

  auto sum = vm::vec3d::zero();
  for (size_t sr = 0u; sr < sRows; ++sr)
  {
    for (size_t sc = 0u; sc < sCols; ++sc)
    {
      const auto c0 = patch.controlPoint(2u * sr, 2u * sc).xyz();
      const auto c1 = patch.controlPoint(2u * sr, 2u * sc + 2u).xyz();
      const auto c2 = patch.controlPoint(2u * sr + 2u, 2u * sc + 2u).xyz();
      const auto c3 = patch.controlPoint(2u * sr + 2u, 2u * sc).xyz();

      auto n = vm::cross(c3 - c0, c1 - c0);
      if (vm::length(n) <= 1e-6)
      {
        n = vm::cross(c1 - c2, c3 - c2);
      }
      if (vm::length(n) > 1e-6)
      {
        sum = sum + n;
      }
    }
  }

  return vm::length(sum) > 1e-6 ? vm::normalize(sum) : vm::vec3d{0.0, 0.0, 1.0};
}

std::pair<std::vector<double>, std::vector<double>> computePatchArcLengths(
  const BezierPatch& patch)
{
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();

  auto rowLengths = std::vector<double>(rows, 0.0);
  double minRowLen = std::numeric_limits<double>::max();
  double maxRowLen = 0.0;
  size_t widestRow = 0u;

  for (size_t r = 0u; r < rows; ++r)
  {
    double len = 0.0;
    for (size_t c = 0u; c + 1u < cols; ++c)
    {
      len += vm::length(
        patch.controlPoint(r, c + 1u).xyz() - patch.controlPoint(r, c).xyz());
    }
    rowLengths[r] = len;
    minRowLen = std::min(minRowLen, len);
    if (len > maxRowLen)
    {
      maxRowLen = len;
      widestRow = r;
    }
  }

  auto arcCol = std::vector<double>(cols, 0.0);
  if (maxRowLen > 1e-6)
  {
    if (minRowLen < 0.5 * maxRowLen)
    {
      for (size_t c = 0u; c + 1u < cols; ++c)
      {
        arcCol[c + 1u] = arcCol[c]
                         + vm::length(
                           patch.controlPoint(widestRow, c + 1u).xyz()
                           - patch.controlPoint(widestRow, c).xyz());
      }
    }
    else
    {
      for (size_t c = 0u; c + 1u < cols; ++c)
      {
        double sumEdge = 0.0;
        size_t count = 0u;
        for (size_t r = 0u; r < rows; ++r)
        {
          if (rowLengths[r] > 1e-6)
          {
            sumEdge += vm::length(
              patch.controlPoint(r, c + 1u).xyz() - patch.controlPoint(r, c).xyz());
            ++count;
          }
        }
        arcCol[c + 1u] =
          arcCol[c] + (count > 0u ? sumEdge / static_cast<double>(count) : 0.0);
      }
    }
  }

  auto colLengths = std::vector<double>(cols, 0.0);
  double minColLen = std::numeric_limits<double>::max();
  double maxColLen = 0.0;
  size_t widestCol = 0u;

  for (size_t c = 0u; c < cols; ++c)
  {
    double len = 0.0;
    for (size_t r = 0u; r + 1u < rows; ++r)
    {
      len += vm::length(
        patch.controlPoint(r + 1u, c).xyz() - patch.controlPoint(r, c).xyz());
    }
    colLengths[c] = len;
    minColLen = std::min(minColLen, len);
    if (len > maxColLen)
    {
      maxColLen = len;
      widestCol = c;
    }
  }

  auto arcRow = std::vector<double>(rows, 0.0);
  if (maxColLen > 1e-6)
  {
    if (minColLen < 0.5 * maxColLen)
    {
      for (size_t r = 0u; r + 1u < rows; ++r)
      {
        arcRow[r + 1u] = arcRow[r]
                         + vm::length(
                           patch.controlPoint(r + 1u, widestCol).xyz()
                           - patch.controlPoint(r, widestCol).xyz());
      }
    }
    else
    {
      for (size_t r = 0u; r + 1u < rows; ++r)
      {
        double sumEdge = 0.0;
        size_t count = 0u;
        for (size_t c = 0u; c < cols; ++c)
        {
          if (colLengths[c] > 1e-6)
          {
            sumEdge += vm::length(
              patch.controlPoint(r + 1u, c).xyz() - patch.controlPoint(r, c).xyz());
            ++count;
          }
        }
        arcRow[r + 1u] =
          arcRow[r] + (count > 0u ? sumEdge / static_cast<double>(count) : 0.0);
      }
    }
  }

  return {std::move(arcCol), std::move(arcRow)};
}

std::pair<vm::vec2d, vm::vec2d> computePatchRates(
  const BezierPatch& patch, const vm::vec2f& texSize)
{
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  const double texW = static_cast<double>(texSize.x());
  const double texH = static_cast<double>(texSize.y());

  const auto texPoint = [&](const size_t r, const size_t c) {
    const auto& cp = patch.controlPoint(r, c);
    return vm::vec2d{cp[3] * texW, cp[4] * texH};
  };

  auto rowWorldLens = std::vector<double>(rows, 0.0);
  auto rowTexDeltas = std::vector<vm::vec2d>(rows, vm::vec2d::zero());
  double minRowLen = std::numeric_limits<double>::max();
  double maxRowLen = 0.0;
  size_t widestRow = 0u;

  const auto quadraticArcLength =
    [](const vm::vec3d& p0, const vm::vec3d& p1, const vm::vec3d& p2) {
      constexpr int steps = 4;
      auto prev = p0;
      double total = 0.0;
      for (int i = 1; i <= steps; ++i)
      {
        const double t = static_cast<double>(i) / static_cast<double>(steps);
        const double u = 1.0 - t;
        const auto cur = (u * u) * p0 + (2.0 * u * t) * p1 + (t * t) * p2;
        total += vm::length(cur - prev);
        prev = cur;
      }
      return total;
    };

  for (size_t r = 0u; r < rows; ++r)
  {
    double wLen = 0.0;
    auto tDelta = vm::vec2d::zero();
    for (size_t c = 0u; c + 2u < cols; c += 2u)
    {
      const double segLen = quadraticArcLength(
        patch.controlPoint(r, c).xyz(),
        patch.controlPoint(r, c + 1u).xyz(),
        patch.controlPoint(r, c + 2u).xyz());
      if (segLen > 1e-6)
      {
        wLen += segLen;
        tDelta = tDelta + (texPoint(r, c + 2u) - texPoint(r, c));
      }
    }
    rowWorldLens[r] = wLen;
    rowTexDeltas[r] = tDelta;
    minRowLen = std::min(minRowLen, wLen);
    if (wLen > maxRowLen)
    {
      maxRowLen = wLen;
      widestRow = r;
    }
  }

  auto colRate = vm::vec2d::zero();
  if (maxRowLen > 1e-6)
  {
    if (minRowLen < 0.5 * maxRowLen)
    {
      colRate = rowTexDeltas[widestRow] / rowWorldLens[widestRow];
    }
    else
    {
      double totalWorld = 0.0;
      auto totalTex = vm::vec2d::zero();
      for (size_t r = 0u; r < rows; ++r)
      {
        if (rowWorldLens[r] > 1e-6)
        {
          totalWorld += rowWorldLens[r];
          totalTex = totalTex + rowTexDeltas[r];
        }
      }
      if (totalWorld > 1e-6)
      {
        colRate = totalTex / totalWorld;
      }
    }
  }

  auto colWorldLens = std::vector<double>(cols, 0.0);
  auto colTexDeltas = std::vector<vm::vec2d>(cols, vm::vec2d::zero());
  double minColLen = std::numeric_limits<double>::max();
  double maxColLen = 0.0;
  size_t widestCol = 0u;

  for (size_t c = 0u; c < cols; ++c)
  {
    double wLen = 0.0;
    auto tDelta = vm::vec2d::zero();
    for (size_t r = 0u; r + 2u < rows; r += 2u)
    {
      const double segLen = quadraticArcLength(
        patch.controlPoint(r, c).xyz(),
        patch.controlPoint(r + 1u, c).xyz(),
        patch.controlPoint(r + 2u, c).xyz());
      if (segLen > 1e-6)
      {
        wLen += segLen;
        tDelta = tDelta + (texPoint(r + 2u, c) - texPoint(r, c));
      }
    }
    colWorldLens[c] = wLen;
    colTexDeltas[c] = tDelta;
    minColLen = std::min(minColLen, wLen);
    if (wLen > maxColLen)
    {
      maxColLen = wLen;
      widestCol = c;
    }
  }

  auto rowRate = vm::vec2d::zero();
  if (maxColLen > 1e-6)
  {
    if (minColLen < 0.5 * maxColLen)
    {
      rowRate = colTexDeltas[widestCol] / colWorldLens[widestCol];
    }
    else
    {
      double totalWorld = 0.0;
      auto totalTex = vm::vec2d::zero();
      for (size_t c = 0u; c < cols; ++c)
      {
        if (colWorldLens[c] > 1e-6)
        {
          totalWorld += colWorldLens[c];
          totalTex = totalTex + colTexDeltas[c];
        }
      }
      if (totalWorld > 1e-6)
      {
        rowRate = totalTex / totalWorld;
      }
    }
  }

  return {colRate, rowRate};
}

std::optional<std::pair<vm::vec3d, vm::vec2d>> localColStep(
  const BezierPatch& patch, const size_t r, const size_t c)
{
  const size_t cols = patch.pointColumnCount();
  const auto tryPair = [&](const size_t cA, const size_t cB)
    -> std::optional<std::pair<vm::vec3d, vm::vec2d>> {
    const auto& pA = patch.controlPoint(r, cA);
    const auto& pB = patch.controlPoint(r, cB);
    const auto dPos = pB.xyz() - pA.xyz();
    if (vm::length(dPos) > 1e-6)
    {
      return std::pair{dPos, vm::vec2d{pB[3] - pA[3], pB[4] - pA[4]}};
    }
    return std::nullopt;
  };

  if (c > 0u && c + 1u < cols)
  {
    if (const auto res = tryPair(c - 1u, c + 1u))
    {
      return res;
    }
  }
  if (c + 1u < cols)
  {
    if (const auto res = tryPair(c, c + 1u))
    {
      return res;
    }
  }
  if (c > 0u)
  {
    if (const auto res = tryPair(c - 1u, c))
    {
      return res;
    }
  }
  return std::nullopt;
}

std::optional<std::pair<vm::vec3d, vm::vec2d>> localRowStep(
  const BezierPatch& patch, const size_t r, const size_t c)
{
  const size_t rows = patch.pointRowCount();
  const auto tryPair = [&](const size_t rA, const size_t rB)
    -> std::optional<std::pair<vm::vec3d, vm::vec2d>> {
    const auto& pA = patch.controlPoint(rA, c);
    const auto& pB = patch.controlPoint(rB, c);
    const auto dPos = pB.xyz() - pA.xyz();
    if (vm::length(dPos) > 1e-6)
    {
      return std::pair{dPos, vm::vec2d{pB[3] - pA[3], pB[4] - pA[4]}};
    }
    return std::nullopt;
  };

  if (r > 0u && r + 1u < rows)
  {
    if (const auto res = tryPair(r - 1u, r + 1u))
    {
      return res;
    }
  }
  if (r + 1u < rows)
  {
    if (const auto res = tryPair(r, r + 1u))
    {
      return res;
    }
  }
  if (r > 0u)
  {
    if (const auto res = tryPair(r - 1u, r))
    {
      return res;
    }
  }
  return std::nullopt;
}

vm::vec3d computeGridTangentCol(
  const BezierPatch& patch, const size_t anchorRow, const size_t anchorCol)
{
  if (const auto step = localColStep(patch, anchorRow, anchorCol))
  {
    return vm::normalize(step->first);
  }

  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();

  for (size_t offset = 0u; offset < rows; ++offset)
  {
    const auto tryRow = [&](const size_t r) -> std::optional<vm::vec3d> {
      if (const auto step = localColStep(patch, r, anchorCol))
      {
        return vm::normalize(step->first);
      }
      for (size_t cOff = 1u; cOff < cols; ++cOff)
      {
        if (anchorCol + cOff < cols)
        {
          if (const auto step = localColStep(patch, r, anchorCol + cOff))
          {
            return vm::normalize(step->first);
          }
        }
        if (cOff <= anchorCol)
        {
          if (const auto step = localColStep(patch, r, anchorCol - cOff))
          {
            return vm::normalize(step->first);
          }
        }
      }
      return std::nullopt;
    };

    if (anchorRow + offset < rows)
    {
      if (const auto res = tryRow(anchorRow + offset))
      {
        return *res;
      }
    }
    if (offset > 0u && offset <= anchorRow)
    {
      if (const auto res = tryRow(anchorRow - offset))
      {
        return *res;
      }
    }
  }

  return vm::vec3d{1.0, 0.0, 0.0};
}

vm::vec3d computeGridTangentRow(
  const BezierPatch& patch, const size_t anchorRow, const size_t anchorCol)
{
  if (const auto step = localRowStep(patch, anchorRow, anchorCol))
  {
    return vm::normalize(step->first);
  }

  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();

  for (size_t offset = 0u; offset < cols; ++offset)
  {
    const auto tryCol = [&](const size_t c) -> std::optional<vm::vec3d> {
      if (const auto step = localRowStep(patch, anchorRow, c))
      {
        return vm::normalize(step->first);
      }
      for (size_t rOff = 1u; rOff < rows; ++rOff)
      {
        if (anchorRow + rOff < rows)
        {
          if (const auto step = localRowStep(patch, anchorRow + rOff, c))
          {
            return vm::normalize(step->first);
          }
        }
        if (rOff <= anchorRow)
        {
          if (const auto step = localRowStep(patch, anchorRow - rOff, c))
          {
            return vm::normalize(step->first);
          }
        }
      }
      return std::nullopt;
    };

    if (anchorCol + offset < cols)
    {
      if (const auto res = tryCol(anchorCol + offset))
      {
        return *res;
      }
    }
    if (offset > 0u && offset <= anchorCol)
    {
      if (const auto res = tryCol(anchorCol - offset))
      {
        return *res;
      }
    }
  }

  return vm::vec3d{0.0, 1.0, 0.0};
}

struct SourceSurfaceFrame
{
  vm::vec3d gradU;
  vm::vec3d gradV;
  vm::vec3d uAxis;
  vm::vec3d vAxis;
  vm::vec3d normal;
  vm::vec3d anchorPos;
  vm::vec2d anchorUv;
};

std::optional<SourceSurfaceFrame> extractFrameAtGridPoint(
  const BezierPatch& patch, const size_t r, const size_t c)
{
  const auto stepCol = localColStep(patch, r, c);
  const auto stepRow = localRowStep(patch, r, c);
  if (!stepCol || !stepRow)
  {
    return std::nullopt;
  }

  const auto& [p1, dUv1] = *stepCol;
  const auto& [p2, dUv2] = *stepRow;
  const auto crossVec = vm::cross(p2, p1);
  const double area = vm::length(crossVec);
  if (area <= 1e-6)
  {
    return std::nullopt;
  }

  const auto normal = crossVec / area;
  const auto dual1 = vm::cross(normal, p2) / area;
  const auto dual2 = vm::cross(p1, normal) / area;

  const auto gradU = dUv1.x() * dual1 + dUv2.x() * dual2;
  const auto gradV = dUv1.y() * dual1 + dUv2.y() * dual2;
  const double gradULen = vm::length(gradU);
  const double gradVLen = vm::length(gradV);

  if (gradULen <= 1e-6 || gradVLen <= 1e-6 || vm::is_zero(vm::cross(gradU, gradV), 1e-12))
  {
    return std::nullopt;
  }

  const auto& cp = patch.controlPoint(r, c);
  return SourceSurfaceFrame{
    gradU,
    gradV,
    gradU / gradULen,
    gradV / gradVLen,
    normal,
    cp.xyz(),
    vm::vec2d{cp[3], cp[4]},
  };
}

std::optional<SourceSurfaceFrame> extractPatchSourceFrame(
  const BezierPatch& sourcePatch, const vm::vec3d& targetPoint)
{
  const size_t rows = sourcePatch.pointRowCount();
  const size_t cols = sourcePatch.pointColumnCount();

  size_t bestRow = 0u;
  size_t bestCol = 0u;
  double bestDistSq = std::numeric_limits<double>::max();

  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      const double dSq =
        vm::squared_distance(sourcePatch.controlPoint(r, c).xyz(), targetPoint);
      if (dSq < bestDistSq)
      {
        bestDistSq = dSq;
        bestRow = r;
        bestCol = c;
      }
    }
  }

  const auto& anchorCp = sourcePatch.controlPoint(bestRow, bestCol);

  if (const auto direct = extractFrameAtGridPoint(sourcePatch, bestRow, bestCol))
  {
    return direct;
  }

  std::optional<SourceSurfaceFrame> nearestFrame;
  double nearestGridDistSq = std::numeric_limits<double>::max();

  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      if (auto frame = extractFrameAtGridPoint(sourcePatch, r, c))
      {
        const double dr = static_cast<double>(r) - static_cast<double>(bestRow);
        const double dc = static_cast<double>(c) - static_cast<double>(bestCol);
        const double gridDistSq = dr * dr + dc * dc;
        if (gridDistSq < nearestGridDistSq)
        {
          nearestGridDistSq = gridDistSq;
          nearestFrame = std::move(frame);
        }
      }
    }
  }

  if (nearestFrame)
  {
    nearestFrame->anchorPos = anchorCp.xyz();
    nearestFrame->anchorUv = vm::vec2d{anchorCp[3], anchorCp[4]};
  }
  return nearestFrame;
}

std::optional<SourceSurfaceFrame> extractCameraFacingPatchFrame(
  const BezierPatch& patch, const vm::vec3d& cameraUp, const vm::vec3d& cameraRight)
{
  const auto viewNormal = vm::cross(cameraRight, cameraUp);
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();

  std::optional<SourceSurfaceFrame> bestFrame;
  double bestDot = -std::numeric_limits<double>::max();

  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      if (auto frame = extractFrameAtGridPoint(patch, r, c))
      {
        const double d = vm::dot(frame->normal, viewNormal);
        if (d > bestDot)
        {
          bestDot = d;
          bestFrame = std::move(frame);
        }
      }
    }
  }
  return bestFrame;
}

void wrapPatchArcLengthFromFrame(
  BezierPatch& patch,
  const vm::vec3d& sourceNormal,
  const vm::vec3d& gradU,
  const vm::vec3d& gradV,
  const size_t anchorRow,
  const size_t anchorCol,
  const vm::vec2d& anchorUv)
{
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();

  const double uLen = vm::length(gradU);
  const double vLen = vm::length(gradV);
  if (uLen <= 1e-12 || vLen <= 1e-12)
  {
    return;
  }

  const auto uDir = gradU / uLen;
  const auto vDir = gradV / vLen;

  const auto dCol = computeGridTangentCol(patch, anchorRow, anchorCol);
  const auto dRow = computeGridTangentRow(patch, anchorRow, anchorCol);

  const double dotColU = vm::dot(dCol, uDir);
  const double dotColV = vm::dot(dCol, vDir);
  const double dotRowU = vm::dot(dRow, uDir);
  const double dotRowV = vm::dot(dRow, vDir);

  const double directScore = std::abs(dotColU) + std::abs(dotRowV);
  const double swappedScore = std::abs(dotColV) + std::abs(dotRowU);

  const bool colIsU = directScore >= swappedScore;
  const double chosenColDot = colIsU ? dotColU : dotColV;
  const double chosenRowDot = colIsU ? dotRowV : dotRowU;

  auto resolveSign = [&](const double primaryDot, const vm::vec3d& gridTangent, const vm::vec3d& uvDir) {
    if (std::abs(primaryDot) >= 1e-4)
    {
      return primaryDot >= 0.0 ? 1.0 : -1.0;
    }
    const auto crossPatch = vm::cross(dRow, dCol);
    if (vm::length(crossPatch) > 1e-6)
    {
      const auto patchNormal = vm::normalize(crossPatch);
      const auto crossN = vm::cross(sourceNormal, patchNormal);
      if (!vm::is_zero(crossN, vm::Cd::almost_zero()))
      {
        const auto rotAxis = vm::normalize(crossN);
        const double angle = vm::measure_angle(patchNormal, sourceNormal, rotAxis);
        const auto rotatedDir = vm::quatd{rotAxis, angle} * uvDir;
        const double rotDot = vm::dot(gridTangent, rotatedDir);
        if (std::abs(rotDot) >= 1e-4)
        {
          return rotDot >= 0.0 ? 1.0 : -1.0;
        }
      }
    }
    return primaryDot >= 0.0 ? 1.0 : -1.0;
  };

  const double signCol = resolveSign(chosenColDot, dCol, colIsU ? uDir : vDir);
  const double signRow = resolveSign(chosenRowDot, dRow, colIsU ? vDir : uDir);
  const double rateCol = colIsU ? uLen : vLen;
  const double rateRow = colIsU ? vLen : uLen;

  const auto [arcCol, arcRow] = computePatchArcLengths(patch);

  for (size_t r = 0u; r < rows; ++r)
  {
    const double dArcRow = arcRow[r] - arcRow[anchorRow];
    for (size_t c = 0u; c < cols; ++c)
    {
      const double dArcCol = arcCol[c] - arcCol[anchorCol];
      double u = anchorUv.x();
      double v = anchorUv.y();
      if (colIsU)
      {
        u += signCol * rateCol * dArcCol;
        v += signRow * rateRow * dArcRow;
      }
      else
      {
        u += signRow * rateRow * dArcRow;
        v += signCol * rateCol * dArcCol;
      }
      auto& cp = patch.controlPoint(r, c);
      cp[3] = u;
      cp[4] = v;
    }
  }
}

std::pair<size_t, size_t> pickAnchorByPlaneOrHit(
  const BezierPatch& patch,
  const vm::plane3d& refPlane,
  const vm::vec3d& refCenter,
  const std::optional<vm::vec3d>& hitPoint)
{
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();

  size_t bestRow = 0u;
  size_t bestCol = 0u;

  if (hitPoint)
  {
    double bestDistSq = std::numeric_limits<double>::max();
    for (size_t r = 0u; r < rows; ++r)
    {
      for (size_t c = 0u; c < cols; ++c)
      {
        const double dSq = vm::squared_distance(patch.controlPoint(r, c).xyz(), *hitPoint);
        if (dSq < bestDistSq)
        {
          bestDistSq = dSq;
          bestRow = r;
          bestCol = c;
        }
      }
    }
  }
  else
  {
    double bestPlaneDist = std::numeric_limits<double>::max();
    double bestCenterDistSq = std::numeric_limits<double>::max();
    for (size_t r = 0u; r < rows; ++r)
    {
      for (size_t c = 0u; c < cols; ++c)
      {
        const auto pos = patch.controlPoint(r, c).xyz();
        const double planeDist = std::abs(refPlane.point_distance(pos));
        const double centerDistSq = vm::squared_distance(pos, refCenter);
        if (
          planeDist + 1e-6 < bestPlaneDist
          || (std::abs(planeDist - bestPlaneDist) <= 1e-6 && centerDistSq < bestCenterDistSq))
        {
          bestPlaneDist = planeDist;
          bestCenterDistSq = centerDistSq;
          bestRow = r;
          bestCol = c;
        }
      }
    }
  }

  return {bestRow, bestCol};
}

bool shouldUsePlanarProjection(
  const BezierPatch& patch, const vm::vec3d& sourceNormal, const WrapStyle wrapStyle)
{
  if (wrapStyle != WrapStyle::Projection)
  {
    return false;
  }
  const auto subNormals = computeSubSurfaceNormals(patch);
  if (subNormals.empty())
  {
    return true;
  }
  double minDot = std::numeric_limits<double>::max();
  double maxDot = std::numeric_limits<double>::lowest();
  const auto& refNormal = subNormals.front();
  for (const auto& n : subNormals)
  {
    if (vm::dot(n, refNormal) < 0.35)
    {
      return false;
    }
    const double d = vm::dot(n, sourceNormal);
    minDot = std::min(minDot, d);
    maxDot = std::max(maxDot, d);
  }
  return minDot >= 0.35 || maxDot <= -0.35;
}

template <typename T>
T findNextScaleFactor(const T f, const UvPolicy uvPolicy)
{
  if (vm::is_zero(f, T(vm::Cf::almost_zero())))
  {
    return T(1);
  }

  const auto sign = f < T(0) ? T(-1) : T(1);
  const auto magnitude = vm::abs(f);

  const auto nextMagnitude = [&]() -> T {
    switch (uvPolicy)
    {
    case UvPolicy::best:
      return magnitude >= T(1) ? vm::round(magnitude)
                               : T(1) / vm::round(T(1) / magnitude);
    case UvPolicy::next:
      return magnitude >= T(1) ? vm::next_integer(magnitude)
                               : T(1) / vm::prev_integer(T(1) / magnitude);
    case UvPolicy::prev:
      if (vm::is_equal(magnitude, T(1), T(vm::Cf::almost_zero())))
      {
        return T(0.5);
      }
      return magnitude > T(1) ? vm::prev_integer(magnitude)
                              : T(1) / vm::next_integer(T(1) / magnitude);
      switchDefault();
    }
  }();

  return sign * nextMagnitude;
}

double wrapToZeroTwoPi(double angle)
{
  angle = std::fmod(angle, vm::Cd::two_pi());
  if (angle < 0.0)
  {
    angle += vm::Cd::two_pi();
  }
  return angle;
}

double wrapToMinusPiToPi(double angle)
{
  angle = std::fmod(angle + vm::Cd::pi(), vm::Cd::two_pi());
  if (angle < 0.0)
  {
    angle += vm::Cd::two_pi();
  }
  return angle - vm::Cd::pi();
}

std::tuple<vm::vec3d, vm::vec3d, vm::vec3d> buildOrthonormalFrame(const vm::vec3d& axisIn)
{
  auto axis = vm::is_zero(axisIn, 1e-6) ? vm::vec3d{0.0, 0.0, 1.0} : vm::normalize(axisIn);
  if (vm::is_equal(axis, vm::vec3d{0.0, 0.0, 1.0}, 1e-6))
  {
    return {vm::vec3d{0.0, 0.0, 1.0}, vm::vec3d{1.0, 0.0, 0.0}, vm::vec3d{0.0, 1.0, 0.0}};
  }
  if (vm::is_equal(axis, vm::vec3d{1.0, 0.0, 0.0}, 1e-6))
  {
    return {vm::vec3d{1.0, 0.0, 0.0}, vm::vec3d{0.0, 1.0, 0.0}, vm::vec3d{0.0, 0.0, 1.0}};
  }
  if (vm::is_equal(axis, vm::vec3d{0.0, 1.0, 0.0}, 1e-6))
  {
    return {vm::vec3d{0.0, 1.0, 0.0}, vm::vec3d{0.0, 0.0, 1.0}, vm::vec3d{1.0, 0.0, 0.0}};
  }

  const double ax = std::abs(axis.x());
  const double ay = std::abs(axis.y());
  const double az = std::abs(axis.z());
  const auto ref = (ax <= ay && ax <= az) ? vm::vec3d{1.0, 0.0, 0.0}
                 : (ay <= az)             ? vm::vec3d{0.0, 1.0, 0.0}
                                          : vm::vec3d{0.0, 0.0, 1.0};

  const auto tangent1 = vm::normalize(vm::cross(ref, axis));
  const auto tangent2 = vm::normalize(vm::cross(axis, tangent1));
  return {axis, tangent1, tangent2};
}

std::vector<double> computeUnwrappedTheta(
  const BezierPatch& patch,
  const vm::vec3d& center,
  const vm::vec3d& axis,
  const vm::vec3d& tangent1,
  const vm::vec3d& tangent2)
{
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  const size_t total = rows * cols;

  auto rawTheta = std::vector<double>(total, 0.0);
  auto hasValidTheta = std::vector<bool>(total, false);

  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      const auto rel = patch.controlPoint(r, c).xyz() - center;
      const auto perp = rel - vm::dot(rel, axis) * axis;
      if (vm::length(perp) >= 1e-6)
      {
        rawTheta[r * cols + c] =
          std::atan2(vm::dot(perp, tangent2), vm::dot(perp, tangent1));
        hasValidTheta[r * cols + c] = true;
      }
    }
  }

  // Fill collapsed pole/apex points along the same column or row from nearest valid point
  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      if (hasValidTheta[r * cols + c])
      {
        continue;
      }
      bool filled = false;
      for (size_t d = 1u; d < std::max(rows, cols) && !filled; ++d)
      {
        if (r + d < rows && hasValidTheta[(r + d) * cols + c])
        {
          rawTheta[r * cols + c] = rawTheta[(r + d) * cols + c];
          filled = true;
        }
        else if (d <= r && hasValidTheta[(r - d) * cols + c])
        {
          rawTheta[r * cols + c] = rawTheta[(r - d) * cols + c];
          filled = true;
        }
        else if (c + d < cols && hasValidTheta[r * cols + (c + d)])
        {
          rawTheta[r * cols + c] = rawTheta[r * cols + (c + d)];
          filled = true;
        }
        else if (d <= c && hasValidTheta[r * cols + (c - d)])
        {
          rawTheta[r * cols + c] = rawTheta[r * cols + (c - d)];
          filled = true;
        }
      }
      hasValidTheta[r * cols + c] = true;
    }
  }

  auto theta = std::vector<double>(total, 0.0);
  theta[0] = wrapToZeroTwoPi(rawTheta[0]);
  for (size_t c = 1u; c < cols; ++c)
  {
    theta[c] = theta[c - 1u] + wrapToMinusPiToPi(rawTheta[c] - rawTheta[c - 1u]);
  }
  for (size_t r = 1u; r < rows; ++r)
  {
    theta[r * cols] = theta[(r - 1u) * cols]
                      + wrapToMinusPiToPi(rawTheta[r * cols] - rawTheta[(r - 1u) * cols]);
    for (size_t c = 1u; c < cols; ++c)
    {
      theta[r * cols + c] =
        theta[r * cols + c - 1u]
        + wrapToMinusPiToPi(rawTheta[r * cols + c] - rawTheta[r * cols + c - 1u]);
    }
  }

  return theta;
}

std::pair<double, double> computeWorldUnitsPerTile(const BezierPatch& patch)
{
  const auto texSize = patchTextureSize(patch);
  const auto [colRate, rowRate] = computePatchRates(patch, texSize);
  const double uRate = vm::length(colRate);
  const double vRate = vm::length(rowRate);

  const bool hasTex = gl::getTexture(patch.material()) != nullptr;
  const double fallback = 64.0;

  double unitsU = fallback;
  if (uRate > 1e-6)
  {
    unitsU = static_cast<double>(texSize.x()) / uRate;
  }
  else if (hasTex)
  {
    unitsU = static_cast<double>(texSize.x());
  }

  double unitsV = fallback;
  if (vRate > 1e-6)
  {
    unitsV = static_cast<double>(texSize.y()) / vRate;
  }
  else if (hasTex)
  {
    unitsV = static_cast<double>(texSize.y());
  }

  return {std::max(unitsU, 1e-4), std::max(unitsV, 1e-4)};
}

} // namespace

vm::vec2f patchTextureSize(const BezierPatch& patch)
{
  if (const auto* texture = gl::getTexture(patch.material()))
  {
    return vm::max(texture->sizef(), vm::vec2f{1.0f, 1.0f});
  }
  return vm::vec2f{64.0f, 64.0f};
}

PatchUvSummary computePatchUvSummary(const BezierPatch& patch)
{
  const auto texSize = patchTextureSize(patch);
  const double texW = static_cast<double>(texSize.x());
  const double texH = static_cast<double>(texSize.y());
  const auto& cp00 = patch.controlPoint(0u, 0u);

  auto summary = PatchUvSummary{};
  summary.offset = vm::vec2f{
    static_cast<float>(cp00[3] * texW),
    static_cast<float>(cp00[4] * texH),
  };

  const auto [colRate, rowRate] = computePatchRates(patch, texSize);
  const double uRate = vm::length(colRate);
  const double vRate = vm::length(rowRate);

  const float absScaleX = (uRate > 1e-6) ? static_cast<float>(1.0 / uRate) : 1.0f;
  const float absScaleY = (vRate > 1e-6) ? static_cast<float>(1.0 / vRate) : 1.0f;

  float signX = 1.0f;
  float signY = 1.0f;
  if (uRate > 1e-6 && vRate > 1e-6)
  {
    const double det = colRate.x() * rowRate.y() - colRate.y() * rowRate.x();
    if (det < -1e-9)
    {
      if (std::abs(colRate.x()) >= std::abs(colRate.y()))
      {
        if (colRate.x() < 0.0)
        {
          signX = -1.0f;
        }
        else
        {
          signY = -1.0f;
        }
      }
      else
      {
        if (colRate.y() < 0.0)
        {
          signX = -1.0f;
        }
        else
        {
          signY = -1.0f;
        }
      }
    }
  }
  else if (uRate > 1e-6)
  {
    const double domU =
      std::abs(colRate.x()) >= std::abs(rowRate.x()) ? colRate.x() : rowRate.x();
    signX = domU < 0.0 ? -1.0f : 1.0f;
  }
  else if (vRate > 1e-6)
  {
    const double domV =
      std::abs(rowRate.y()) >= std::abs(colRate.y()) ? rowRate.y() : colRate.y();
    signY = domV < 0.0 ? -1.0f : 1.0f;
  }

  summary.scale = vm::vec2f{signX * absScaleX, signY * absScaleY};

  const double colRateLen = vm::length(colRate);
  if (colRateLen > 1e-6)
  {
    const double deg = vm::to_degrees(std::atan2(colRate.y(), colRate.x()));
    auto normDeg = vm::correct(vm::normalize_degrees(static_cast<float>(deg)), 4);
    if (normDeg >= 360.0f || normDeg < 0.0f)
    {
      normDeg = 0.0f;
    }
    summary.rotation = normDeg;
  }

  return summary;
}

void applyFaceToPatch(
  BezierPatch& patch,
  const BrushFace& sourceFace,
  const WrapStyle wrapStyle,
  const std::optional<vm::vec3d>& hitPoint,
  const bool materialOnly)
{
  patch.setMaterialName(sourceFace.materialName());
  if (materialOnly)
  {
    return;
  }

  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();

  if (shouldUsePlanarProjection(patch, sourceFace.normal(), wrapStyle))
  {
    for (size_t r = 0u; r < rows; ++r)
    {
      for (size_t c = 0u; c < cols; ++c)
      {
        auto& cp = patch.controlPoint(r, c);
        const auto uv = vm::vec2d{sourceFace.uvCoords(cp.xyz())};
        cp[3] = uv.x();
        cp[4] = uv.y();
      }
    }
    return;
  }

  const auto [anchorRow, anchorCol] =
    pickAnchorByPlaneOrHit(patch, sourceFace.boundary(), sourceFace.center(), hitPoint);

  const auto texSize = vm::vec2d{sourceFace.textureSize()};
  const auto faceScale = sanitizeScale(sourceFace.uvAttributes().scale);
  const auto gradU =
    sourceFace.uAxis() / (static_cast<double>(faceScale.x()) * texSize.x());
  const auto gradV =
    sourceFace.vAxis() / (static_cast<double>(faceScale.y()) * texSize.y());

  const auto anchorUv =
    vm::vec2d{sourceFace.uvCoords(patch.controlPoint(anchorRow, anchorCol).xyz())};

  wrapPatchArcLengthFromFrame(
    patch, sourceFace.normal(), gradU, gradV, anchorRow, anchorCol, anchorUv);
}

void applyPatchToPatch(
  BezierPatch& targetPatch,
  const BezierPatch& sourcePatch,
  const WrapStyle wrapStyle,
  const std::optional<vm::vec3d>& hitPoint,
  const bool materialOnly)
{
  targetPatch.setMaterialName(sourcePatch.materialName());
  if (materialOnly)
  {
    return;
  }

  const auto targetRef = hitPoint.value_or(targetPatch.bounds().center());
  const auto srcFrame = extractPatchSourceFrame(sourcePatch, targetRef);
  if (!srcFrame)
  {
    return;
  }

  const size_t rows = targetPatch.pointRowCount();
  const size_t cols = targetPatch.pointColumnCount();

  if (shouldUsePlanarProjection(targetPatch, srcFrame->normal, wrapStyle))
  {
    for (size_t r = 0u; r < rows; ++r)
    {
      for (size_t c = 0u; c < cols; ++c)
      {
        auto& cp = targetPatch.controlPoint(r, c);
        const auto delta = cp.xyz() - srcFrame->anchorPos;
        cp[3] = srcFrame->anchorUv.x() + vm::dot(delta, srcFrame->gradU);
        cp[4] = srcFrame->anchorUv.y() + vm::dot(delta, srcFrame->gradV);
      }
    }
    return;
  }

  const auto srcPlane = vm::plane3d{srcFrame->anchorPos, srcFrame->normal};
  const auto [anchorRow, anchorCol] = pickAnchorByPlaneOrHit(
    targetPatch, srcPlane, sourcePatch.bounds().center(), hitPoint);

  const auto anchorPos = targetPatch.controlPoint(anchorRow, anchorCol).xyz();
  const auto delta = anchorPos - srcFrame->anchorPos;
  const auto anchorUv = vm::vec2d{
    srcFrame->anchorUv.x() + vm::dot(delta, srcFrame->gradU),
    srcFrame->anchorUv.y() + vm::dot(delta, srcFrame->gradV),
  };

  wrapPatchArcLengthFromFrame(
    targetPatch,
    srcFrame->normal,
    srcFrame->gradU,
    srcFrame->gradV,
    anchorRow,
    anchorCol,
    anchorUv);
}

void applyPatchToFace(
  BrushFace& targetFace,
  const BezierPatch& sourcePatch,
  const WrapStyle wrapStyle,
  const bool materialOnly)
{
  targetFace.setMaterialName(sourcePatch.materialName());
  if (materialOnly || !targetFace.uvCoordSystem().is<ParallelUvCoordSystem>())
  {
    return;
  }

  const auto srcFrame = extractPatchSourceFrame(sourcePatch, targetFace.center());
  if (!srcFrame)
  {
    return;
  }

  auto targetU = srcFrame->uAxis;
  auto targetV = srcFrame->vAxis;
  const auto& targetNormal = targetFace.normal();

  if (wrapStyle == WrapStyle::Rotation)
  {
    const auto crossN = vm::cross(srcFrame->normal, targetNormal);
    if (!vm::is_zero(crossN, vm::Cd::almost_zero()))
    {
      const auto rotAxis = vm::normalize(crossN);
      const double angle = vm::measure_angle(targetNormal, srcFrame->normal, rotAxis);
      const auto rot = vm::quatd{rotAxis, angle};
      targetU = rot * targetU;
      targetV = rot * targetV;
    }
  }
  else
  {
    const auto uvCross = vm::cross(targetU, targetV);
    if (vm::length(uvCross) > 1e-6)
    {
      const auto uvNormal = vm::normalize(uvCross);
      if (std::abs(vm::dot(uvNormal, targetNormal)) <= 0.35)
      {
        const auto normU = vm::normalize(targetU);
        const auto normV = vm::normalize(targetV);
        const auto candidates = std::array<std::pair<vm::vec3d, vm::vec3d>, 4>{{
          {vm::quatd{normU, vm::to_radians(90.0)} * targetU,
           vm::quatd{normU, vm::to_radians(90.0)} * targetV},
          {vm::quatd{normU, vm::to_radians(-90.0)} * targetU,
           vm::quatd{normU, vm::to_radians(-90.0)} * targetV},
          {vm::quatd{normV, vm::to_radians(90.0)} * targetU,
           vm::quatd{normV, vm::to_radians(90.0)} * targetV},
          {vm::quatd{normV, vm::to_radians(-90.0)} * targetU,
           vm::quatd{normV, vm::to_radians(-90.0)} * targetV},
        }};

        double bestDot = -std::numeric_limits<double>::max();
        for (const auto& [candU, candV] : candidates)
        {
          const auto candCross = vm::cross(candU, candV);
          if (vm::length(candCross) > 1e-6)
          {
            const double d = vm::dot(vm::normalize(candCross), targetNormal);
            if (d > bestDot)
            {
              bestDot = d;
              targetU = candU;
              targetV = candV;
            }
          }
        }
      }
    }
  }

  const auto targetTexSize = vm::vec2d{targetFace.textureSize()};
  const double gradULen = vm::length(srcFrame->gradU);
  const double gradVLen = vm::length(srcFrame->gradV);
  if (gradULen <= 1e-12 || gradVLen <= 1e-12)
  {
    return;
  }

  const float scaleX = static_cast<float>(1.0 / (gradULen * targetTexSize.x()));
  const float scaleY = static_cast<float>(1.0 / (gradVLen * targetTexSize.y()));

  const float offsetX = static_cast<float>(
    srcFrame->anchorUv.x() * targetTexSize.x()
    - vm::dot(srcFrame->anchorPos, targetU) / static_cast<double>(scaleX));
  const float offsetY = static_cast<float>(
    srcFrame->anchorUv.y() * targetTexSize.y()
    - vm::dot(srcFrame->anchorPos, targetV) / static_cast<double>(scaleY));

  targetFace.setParallelUvAxes(
    targetU,
    targetV,
    UvAttributes{
      .offset = vm::vec2f{offsetX, offsetY},
      .scale = vm::vec2f{scaleX, scaleY},
      .rotation = 0.0f,
    })
    | kdl::ignore();
}

void setPatchUvOffset(
  BezierPatch& patch, const std::optional<float> xOffset, const std::optional<float> yOffset)
{
  if ((xOffset && !std::isfinite(*xOffset)) || (yOffset && !std::isfinite(*yOffset)))
  {
    return;
  }

  const auto texSize = patchTextureSize(patch);
  const auto& cp00 = patch.controlPoint(0u, 0u);

  const double deltaU =
    xOffset ? (static_cast<double>(*xOffset) / static_cast<double>(texSize.x()) - cp00[3])
            : 0.0;
  const double deltaV =
    yOffset ? (static_cast<double>(*yOffset) / static_cast<double>(texSize.y()) - cp00[4])
            : 0.0;

  if (deltaU == 0.0 && deltaV == 0.0)
  {
    return;
  }

  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      auto& cp = patch.controlPoint(r, c);
      cp[3] += deltaU;
      cp[4] += deltaV;
    }
  }
}

void setPatchUvScale(
  BezierPatch& patch, const std::optional<float> xScale, const std::optional<float> yScale)
{
  if (!xScale && !yScale)
  {
    return;
  }
  if (
    (xScale && (!std::isfinite(*xScale) || std::abs(*xScale) < 1e-4f))
    || (yScale && (!std::isfinite(*yScale) || std::abs(*yScale) < 1e-4f)))
  {
    return;
  }

  const auto texSize = patchTextureSize(patch);
  const double texW = static_cast<double>(texSize.x());
  const double texH = static_cast<double>(texSize.y());

  const auto summary = computePatchUvSummary(patch);
  const auto& cp00 = patch.controlPoint(0u, 0u);
  const double pivotTexU = cp00[3] * texW;
  const double pivotTexV = cp00[4] * texH;

  const double oldX =
    std::abs(summary.scale.x()) < 1e-6f ? 1.0 : static_cast<double>(summary.scale.x());
  const double oldY =
    std::abs(summary.scale.y()) < 1e-6f ? 1.0 : static_cast<double>(summary.scale.y());

  const double factorU = xScale ? (oldX / static_cast<double>(*xScale)) : 1.0;
  const double factorV = yScale ? (oldY / static_cast<double>(*yScale)) : 1.0;

  // Apply non-uniform scale in the patch's un-rotated local UV basis about cp(0,0) so
  // scaling X or Y on a rotated patch does not shear the texture or shift the offset.
  const double rad = vm::to_radians(static_cast<double>(summary.rotation));
  const double cosA = std::cos(rad);
  const double sinA = std::sin(rad);

  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      auto& cp = patch.controlPoint(r, c);
      const double dx = cp[3] * texW - pivotTexU;
      const double dy = cp[4] * texH - pivotTexV;
      const double localX = (cosA * dx + sinA * dy) * factorU;
      const double localY = (-sinA * dx + cosA * dy) * factorV;
      const double outX = cosA * localX - sinA * localY + pivotTexU;
      const double outY = sinA * localX + cosA * localY + pivotTexV;
      cp[3] = outX / texW;
      cp[4] = outY / texH;
    }
  }
}

void setPatchUvRotation(BezierPatch& patch, const float newAngleDegrees)
{
  const float currentAngle = computePatchUvSummary(patch).rotation;
  rotatePatchUv(patch, newAngleDegrees - currentAngle);
}

void rotatePatchUv(BezierPatch& patch, const float angleDeltaDegrees)
{
  const auto texSize = patchTextureSize(patch);
  const auto& cp00 = patch.controlPoint(0u, 0u);
  const auto pivotTexels = vm::vec2f{
    static_cast<float>(cp00[3] * static_cast<double>(texSize.x())),
    static_cast<float>(cp00[4] * static_cast<double>(texSize.y())),
  };
  rotatePatchUvAbout(patch, angleDeltaDegrees, pivotTexels);
}

void translatePatchUvInUvSpace(BezierPatch& patch, const vm::vec2f& deltaTexels)
{
  if (
    !std::isfinite(deltaTexels.x()) || !std::isfinite(deltaTexels.y())
    || (deltaTexels.x() == 0.0f && deltaTexels.y() == 0.0f))
  {
    return;
  }

  const auto texSize = patchTextureSize(patch);
  const double du = static_cast<double>(deltaTexels.x()) / static_cast<double>(texSize.x());
  const double dv = static_cast<double>(deltaTexels.y()) / static_cast<double>(texSize.y());

  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      auto& cp = patch.controlPoint(r, c);
      cp[3] += du;
      cp[4] += dv;
    }
  }
}

void rotatePatchUvAbout(
  BezierPatch& patch, const float angleDeltaDegrees, const vm::vec2f& pivotTexels)
{
  if (
    !std::isfinite(angleDeltaDegrees) || std::abs(angleDeltaDegrees) < 1e-6f
    || !std::isfinite(pivotTexels.x()) || !std::isfinite(pivotTexels.y()))
  {
    return;
  }

  const auto texSize = patchTextureSize(patch);
  const double texW = static_cast<double>(texSize.x());
  const double texH = static_cast<double>(texSize.y());
  const double pivotTexU = static_cast<double>(pivotTexels.x());
  const double pivotTexV = static_cast<double>(pivotTexels.y());

  const double rad = vm::to_radians(static_cast<double>(angleDeltaDegrees));
  const double cosA = std::cos(rad);
  const double sinA = std::sin(rad);

  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      auto& cp = patch.controlPoint(r, c);
      const double dx = cp[3] * texW - pivotTexU;
      const double dy = cp[4] * texH - pivotTexV;
      const double rx = cosA * dx - sinA * dy + pivotTexU;
      const double ry = sinA * dx + cosA * dy + pivotTexV;
      cp[3] = rx / texW;
      cp[4] = ry / texH;
    }
  }
}

void scalePatchUvAbout(
  BezierPatch& patch, const vm::vec2f& factor, const vm::vec2f& pivotTexels)
{
  if (
    !std::isfinite(factor.x()) || !std::isfinite(factor.y())
    || !std::isfinite(pivotTexels.x()) || !std::isfinite(pivotTexels.y())
    || std::abs(factor.x()) < 1e-5f || std::abs(factor.y()) < 1e-5f)
  {
    return;
  }

  const auto texSize = patchTextureSize(patch);
  const double texW = static_cast<double>(texSize.x());
  const double texH = static_cast<double>(texSize.y());
  const double pivotTexU = static_cast<double>(pivotTexels.x());
  const double pivotTexV = static_cast<double>(pivotTexels.y());
  const double fx = static_cast<double>(factor.x());
  const double fy = static_cast<double>(factor.y());

  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      auto& cp = patch.controlPoint(r, c);
      const double dx = cp[3] * texW - pivotTexU;
      const double dy = cp[4] * texH - pivotTexV;
      cp[3] = (pivotTexU + dx * fx) / texW;
      cp[4] = (pivotTexV + dy * fy) / texH;
    }
  }
}

void flipPatchUv(BezierPatch& patch, const bool flipU, const bool flipV)
{
  if (!flipU && !flipV)
  {
    return;
  }

  const auto bounds = computeUvBounds(patch);
  const double sumU = bounds.minU + bounds.maxU;
  const double sumV = bounds.minV + bounds.maxV;

  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      auto& cp = patch.controlPoint(r, c);
      if (flipU)
      {
        cp[3] = sumU - cp[3];
      }
      if (flipV)
      {
        cp[4] = sumV - cp[4];
      }
    }
  }
}

void flipPatchUvCameraRelative(
  BezierPatch& patch,
  const vm::vec3d& cameraUp,
  const vm::vec3d& cameraRight,
  const vm::direction direction)
{
  bool flipUAxis =
    (direction == vm::direction::left || direction == vm::direction::right);

  if (const auto frame = extractCameraFacingPatchFrame(patch, cameraUp, cameraRight))
  {
    const double uAxisCosAngle =
      vm::max(vm::dot(frame->uAxis, cameraRight), vm::dot(-frame->uAxis, cameraRight));
    const double vAxisCosAngle =
      vm::max(vm::dot(frame->vAxis, cameraRight), vm::dot(-frame->vAxis, cameraRight));
    if (vAxisCosAngle > uAxisCosAngle)
    {
      flipUAxis = !flipUAxis;
    }
  }

  flipPatchUv(patch, flipUAxis, !flipUAxis);
}

void translatePatchUv(
  BezierPatch& patch,
  const vm::vec3d& cameraUp,
  const vm::vec3d& cameraRight,
  const vm::vec2f& deltaTexels)
{
  const auto texSize = patchTextureSize(patch);
  const double texW = static_cast<double>(texSize.x());
  const double texH = static_cast<double>(texSize.y());

  double deltaU = 0.0;
  double deltaV = 0.0;

  if (const auto frame = extractCameraFacingPatchFrame(patch, cameraUp, cameraRight))
  {
    const auto& uDir = frame->uAxis;
    const auto& vDir = frame->vAxis;

    auto horizontalAxis = vm::vec3d{};
    auto verticalAxis = vm::vec3d{};
    bool horizontalIsU = true;

    const double uRight = std::abs(vm::dot(uDir, cameraRight));
    const double vRight = std::abs(vm::dot(vDir, cameraRight));
    const double uUp = std::abs(vm::dot(uDir, cameraUp));
    const double vUp = std::abs(vm::dot(vDir, cameraUp));

    if (uRight > vRight + 1e-6)
    {
      horizontalAxis = uDir;
      verticalAxis = vDir;
      horizontalIsU = true;
    }
    else if (vRight > uRight + 1e-6)
    {
      horizontalAxis = vDir;
      verticalAxis = uDir;
      horizontalIsU = false;
    }
    else if (uUp > vUp + 1e-6)
    {
      horizontalAxis = vDir;
      verticalAxis = uDir;
      horizontalIsU = false;
    }
    else if (vUp > uUp + 1e-6)
    {
      horizontalAxis = uDir;
      verticalAxis = vDir;
      horizontalIsU = true;
    }
    else if (uRight > 1e-6 || uUp > 1e-6)
    {
      horizontalAxis = uDir;
      verticalAxis = vDir;
      horizontalIsU = true;
    }
    else
    {
      return;
    }

    const double hShift =
      (vm::dot(cameraRight, horizontalAxis) >= 0.0 ? -1.0 : 1.0)
      * static_cast<double>(deltaTexels.x());
    const double vShift =
      (vm::dot(cameraUp, verticalAxis) >= 0.0 ? -1.0 : 1.0)
      * static_cast<double>(deltaTexels.y());

    if (horizontalIsU)
    {
      deltaU = hShift / texW;
      deltaV = vShift / texH;
    }
    else
    {
      deltaV = hShift / texH;
      deltaU = vShift / texW;
    }
  }
  else
  {
    deltaU = -static_cast<double>(deltaTexels.x()) / texW;
    deltaV = static_cast<double>(deltaTexels.y()) / texH;
  }

  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      auto& cp = patch.controlPoint(r, c);
      cp[3] += deltaU;
      cp[4] += deltaV;
    }
  }
}

void resetPatchUv(BezierPatch& patch, const UvAttributes& defaultUvAttributes)
{
  const auto texSize = effectiveResetTextureSize(patch);
  const auto scale = sanitizeScale(defaultUvAttributes.scale);

  const double denomU = static_cast<double>(scale.x()) * static_cast<double>(texSize.x());
  const double denomV = static_cast<double>(scale.y()) * static_cast<double>(texSize.y());

  const auto [arcCol, arcRow] = computePatchArcLengths(patch);

  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  for (size_t r = 0u; r < rows; ++r)
  {
    const double v = arcRow[r] / denomV;
    for (size_t c = 0u; c < cols; ++c)
    {
      auto& cp = patch.controlPoint(r, c);
      cp[3] = arcCol[c] / denomU;
      cp[4] = v;
    }
  }
}

void resetPatchUvToWorld(BezierPatch& patch, const UvAttributes& defaultUvAttributes)
{
  const auto texSize = effectiveResetTextureSize(patch);
  const auto scale = sanitizeScale(defaultUvAttributes.scale);

  const double denomU = static_cast<double>(scale.x()) * static_cast<double>(texSize.x());
  const double denomV = static_cast<double>(scale.y()) * static_cast<double>(texSize.y());

  const auto avgNormal = computeAveragePatchNormal(patch);
  const auto normalIdx = ParaxialUvCoordSystem::planeNormalIndex(avgNormal);
  const auto [uAxis, vAxis, pAxis] = ParaxialUvCoordSystem::axes(normalIdx);
  (void)pAxis;

  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      auto& cp = patch.controlPoint(r, c);
      const auto pos = cp.xyz();
      cp[3] = vm::dot(pos, uAxis) / denomU;
      cp[4] = vm::dot(pos, vAxis) / denomV;
    }
  }
}

void alignPatchUv(BezierPatch& patch, const UvPolicy policy)
{
  const float currentAngle = computePatchUvSummary(patch).rotation;
  const int nearestIdx =
    static_cast<int>(std::lround(currentAngle / 90.0f)) % 4;
  const float nearestAngle = static_cast<float>(nearestIdx * 90);
  const float rawDiff = std::abs(currentAngle - nearestAngle);
  const float wrappedDiff = std::min(rawDiff, 360.0f - rawDiff);
  const bool isExactMatch = wrappedDiff < 0.05f;

  float targetAngle = nearestAngle;
  switch (policy)
  {
  case UvPolicy::best:
    targetAngle = nearestAngle;
    break;
  case UvPolicy::next:
    targetAngle = isExactMatch ? static_cast<float>(((nearestIdx + 1) % 4) * 90)
                               : nearestAngle;
    break;
  case UvPolicy::prev:
    targetAngle = isExactMatch ? static_cast<float>(((nearestIdx + 3) % 4) * 90)
                               : nearestAngle;
    break;
  }

  rotatePatchUv(patch, targetAngle - currentAngle);
}

void justifyPatchUv(
  BezierPatch& patch, const UvJustifyDirection direction, const UvPolicy policy)
{
  const auto bounds = computeUvBounds(patch);
  const bool isU =
    (direction == UvJustifyDirection::Left || direction == UvJustifyDirection::Right);
  const bool isMinSide =
    (direction == UvJustifyDirection::Left || direction == UvJustifyDirection::Up);

  const double minVal = isU ? bounds.minU : bounds.minV;
  const double maxVal = isU ? bounds.maxU : bounds.maxV;
  const double span = maxVal - minVal;

  double targetMin = minVal;
  if (span <= 1e-6)
  {
    targetMin = isMinSide ? 0.0 : (1.0 - span);
  }
  else
  {
    const double invSpan = 1.0 / span;
    const double roundedDiv = std::round(invSpan);
    const size_t numSubDivisions =
      (roundedDiv >= 2.0 && std::abs(invSpan - roundedDiv) < 1e-3)
        ? static_cast<size_t>(roundedDiv)
        : 1u;

    if (numSubDivisions > 1u && policy != UvPolicy::best)
    {
      const double subStep = 1.0 / static_cast<double>(numSubDivisions);
      auto candidates = std::vector<double>{};
      candidates.reserve(numSubDivisions);
      for (size_t div = 0u; div < numSubDivisions; ++div)
      {
        const double rawMin = isMinSide
                                ? static_cast<double>(div) * subStep
                                : (1.0 - span) - static_cast<double>(div) * subStep;
        double normMin = std::fmod(rawMin, 1.0);
        if (normMin < 0.0)
        {
          normMin += 1.0;
        }
        candidates.push_back(normMin);
      }

      double curNormMin = std::fmod(minVal, 1.0);
      if (curNormMin < 0.0)
      {
        curNormMin += 1.0;
      }

      size_t bestIdx = 0u;
      double bestDiff = std::numeric_limits<double>::max();
      for (size_t i = 0u; i < candidates.size(); ++i)
      {
        const double diff = std::abs(candidates[i] - curNormMin);
        const double wrapDiff = std::min(diff, 1.0 - diff);
        if (wrapDiff < bestDiff)
        {
          bestDiff = wrapDiff;
          bestIdx = i;
        }
      }

      const bool isExact = bestDiff < 1e-4;
      if (isExact)
      {
        const size_t nextIdx = (policy == UvPolicy::next)
                                 ? (bestIdx + 1u) % numSubDivisions
                                 : (bestIdx + numSubDivisions - 1u) % numSubDivisions;
        targetMin = candidates[nextIdx];
      }
      else
      {
        targetMin = candidates.front();
      }
    }
    else
    {
      if (isMinSide)
      {
        targetMin = 0.0;
      }
      else
      {
        const double targetMax = std::max(1.0, std::ceil(span - 1e-6));
        targetMin = targetMax - span;
      }
    }
  }

  const double shift = targetMin - minVal;
  const size_t coordIdx = isU ? 3u : 4u;
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      patch.controlPoint(r, c)[coordIdx] += shift;
    }
  }
}

void fitPatchUv(
  BezierPatch& patch,
  const UvFitDirection direction,
  const UvPolicy policy,
  const UvFitMode fitMode)
{
  const auto bounds = computeUvBounds(patch);
  const bool isHorizontal = (direction == UvFitDirection::Horizontal);
  const double minVal = isHorizontal ? bounds.minU : bounds.minV;
  const double maxVal = isHorizontal ? bounds.maxU : bounds.maxV;
  const double span = maxVal - minVal;

  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();
  const size_t coordIdx = isHorizontal ? 3u : 4u;

  if (span <= 1e-6)
  {
    for (size_t r = 0u; r < rows; ++r)
    {
      for (size_t c = 0u; c < cols; ++c)
      {
        const double frac =
          isHorizontal
            ? (cols > 1u ? static_cast<double>(c) / static_cast<double>(cols - 1u) : 0.0)
            : (rows > 1u ? static_cast<double>(r) / static_cast<double>(rows - 1u) : 0.0);
        patch.controlPoint(r, c)[coordIdx] = frac;
      }
    }
    return;
  }

  double repeats = 1.0;
  if (fitMode == UvFitMode::fitToFace && span < 1.0)
  {
    repeats = 1.0;
  }
  else
  {
    const double currentFactor = 1.0 / span;
    const double nextFactor = findNextScaleFactor(currentFactor, policy);
    repeats = 1.0 / std::max(std::abs(nextFactor), 1e-4);
  }

  for (size_t r = 0u; r < rows; ++r)
  {
    for (size_t c = 0u; c < cols; ++c)
    {
      auto& cp = patch.controlPoint(r, c);
      cp[coordIdx] = ((cp[coordIdx] - minVal) / span) * repeats;
    }
  }
}

void autoFitPatchUv(BezierPatch& patch)
{
  const auto bounds = computeUvBounds(patch);
  const double spanU = bounds.maxU - bounds.minU;
  const double spanV = bounds.maxV - bounds.minV;

  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();

  for (size_t r = 0u; r < rows; ++r)
  {
    const double vFrac =
      rows > 1u ? static_cast<double>(r) / static_cast<double>(rows - 1u) : 0.0;
    for (size_t c = 0u; c < cols; ++c)
    {
      const double uFrac =
        cols > 1u ? static_cast<double>(c) / static_cast<double>(cols - 1u) : 0.0;
      auto& cp = patch.controlPoint(r, c);
      cp[3] = (spanU > 1e-6) ? ((cp[3] - bounds.minU) / spanU) : uFrac;
      cp[4] = (spanV > 1e-6) ? ((cp[4] - bounds.minV) / spanV) : vFrac;
    }
  }
}

void wrapPatchUv(
  BezierPatch& patch,
  const vm::bbox3d& selectionBounds,
  const vm::vec3d& symmetryAxis,
  const UvWrapMode mode,
  const bool seamlessFit)
{
  const size_t rows = patch.pointRowCount();
  const size_t cols = patch.pointColumnCount();

  const auto bounds = selectionBounds.is_empty() ? patch.bounds() : selectionBounds;
  const auto center = bounds.center();
  const auto [axis, tangent1, tangent2] = buildOrthonormalFrame(symmetryAxis);
  const auto [unitsU, unitsV] = computeWorldUnitsPerTile(patch);

  switch (mode)
  {
  case UvWrapMode::Cylindrical: {
    const auto subNormals = computeSubSurfaceNormals(patch);
    double minAbsDot = 1.0;
    for (const auto& n : subNormals)
    {
      minAbsDot = std::min(minAbsDot, std::abs(vm::dot(n, axis)));
    }

    double minAxial = std::numeric_limits<double>::max();
    double maxAxial = std::numeric_limits<double>::lowest();
    double maxRadius = 0.0;
    for (size_t r = 0u; r < rows; ++r)
    {
      for (size_t c = 0u; c < cols; ++c)
      {
        const auto rel = patch.controlPoint(r, c).xyz() - center;
        const double axial = vm::dot(rel, axis);
        minAxial = std::min(minAxial, axial);
        maxAxial = std::max(maxAxial, axial);
        if (r % 2u == 0u && c % 2u == 0u)
        {
          const double rDist = vm::length(rel - axial * axis);
          maxRadius = std::max(maxRadius, rDist);
        }
      }
    }

    if (!subNormals.empty() && minAbsDot > 0.96 && (maxAxial - minAxial) < 1e-2)
    {
      for (size_t r = 0u; r < rows; ++r)
      {
        for (size_t c = 0u; c < cols; ++c)
        {
          auto& cp = patch.controlPoint(r, c);
          const auto rel = cp.xyz() - center;
          cp[3] = vm::dot(rel, tangent1) / unitsU;
          cp[4] = vm::dot(rel, -tangent2) / unitsV;
        }
      }
      return;
    }

    if (maxRadius <= 1e-6)
    {
      for (const auto& cp : patch.controlPoints())
      {
        const auto rel = cp.xyz() - center;
        const double axial = vm::dot(rel, axis);
        maxRadius = std::max(maxRadius, vm::length(rel - axial * axis));
      }
    }
    const double radius = std::max(maxRadius, 1.0);
    const double circ = vm::Cd::two_pi() * radius;
    const double repeats =
      seamlessFit ? std::max(1.0, std::round(circ / unitsU)) : (circ / unitsU);

    const auto theta = computeUnwrappedTheta(patch, center, axis, tangent1, tangent2);
    const auto [arcCol, arcRow] = computePatchArcLengths(patch);

    double rowAxialSpan = 0.0;
    if (rows >= 2u)
    {
      double sumA0 = 0.0;
      double sumA1 = 0.0;
      for (size_t c = 0u; c < cols; ++c)
      {
        sumA0 += vm::dot(patch.controlPoint(0u, c).xyz() - center, axis);
        sumA1 += vm::dot(patch.controlPoint(rows - 1u, c).xyz() - center, axis);
      }
      rowAxialSpan = std::abs(sumA0 - sumA1) / static_cast<double>(cols);
    }

    double colAxialSpan = 0.0;
    if (cols >= 2u)
    {
      double sumA0 = 0.0;
      double sumA1 = 0.0;
      for (size_t r = 0u; r < rows; ++r)
      {
        sumA0 += vm::dot(patch.controlPoint(r, 0u).xyz() - center, axis);
        sumA1 += vm::dot(patch.controlPoint(r, cols - 1u).xyz() - center, axis);
      }
      colAxialSpan = std::abs(sumA0 - sumA1) / static_cast<double>(rows);
    }

    const double boundsMaxAxial =
      0.5 * vm::dot(bounds.size(), vm::abs(axis));
    const double zTop = std::max(boundsMaxAxial, maxAxial);

    if (rowAxialSpan >= colAxialSpan)
    {
      double avgTopAxial = 0.0;
      double avgBotAxial = 0.0;
      for (size_t c = 0u; c < cols; ++c)
      {
        avgTopAxial += vm::dot(patch.controlPoint(0u, c).xyz() - center, axis);
        avgBotAxial += vm::dot(patch.controlPoint(rows - 1u, c).xyz() - center, axis);
      }
      avgTopAxial /= static_cast<double>(cols);
      avgBotAxial /= static_cast<double>(cols);

      const bool row0AtTop = avgTopAxial >= avgBotAxial;
      const double totalSlant = arcRow.back();
      const double startOffset = row0AtTop ? (zTop - avgTopAxial) : (zTop - avgBotAxial);

      for (size_t r = 0u; r < rows; ++r)
      {
        const double slantDist =
          startOffset + (row0AtTop ? arcRow[r] : (totalSlant - arcRow[r]));
        const double v = slantDist / unitsV;
        for (size_t c = 0u; c < cols; ++c)
        {
          auto& cp = patch.controlPoint(r, c);
          cp[3] = (theta[r * cols + c] / vm::Cd::two_pi()) * repeats;
          cp[4] = v;
        }
      }
    }
    else
    {
      double avgFirstAxial = 0.0;
      double avgLastAxial = 0.0;
      for (size_t r = 0u; r < rows; ++r)
      {
        avgFirstAxial += vm::dot(patch.controlPoint(r, 0u).xyz() - center, axis);
        avgLastAxial += vm::dot(patch.controlPoint(r, cols - 1u).xyz() - center, axis);
      }
      avgFirstAxial /= static_cast<double>(rows);
      avgLastAxial /= static_cast<double>(rows);

      const bool col0AtTop = avgFirstAxial >= avgLastAxial;
      const double totalSlant = arcCol.back();
      const double startOffset = col0AtTop ? (zTop - avgFirstAxial) : (zTop - avgLastAxial);

      for (size_t r = 0u; r < rows; ++r)
      {
        for (size_t c = 0u; c < cols; ++c)
        {
          const double slantDist =
            startOffset + (col0AtTop ? arcCol[c] : (totalSlant - arcCol[c]));
          auto& cp = patch.controlPoint(r, c);
          cp[3] = (theta[r * cols + c] / vm::Cd::two_pi()) * repeats;
          cp[4] = slantDist / unitsV;
        }
      }
    }
    break;
  }
  case UvWrapMode::Spherical: {
    double radSum = 0.0;
    size_t radCount = 0u;
    for (size_t r = 0u; r < rows; r += 2u)
    {
      for (size_t c = 0u; c < cols; c += 2u)
      {
        radSum += vm::length(patch.controlPoint(r, c).xyz() - center);
        ++radCount;
      }
    }
    const double sphereRadius =
      std::max(radCount > 0u ? (radSum / static_cast<double>(radCount)) : 1.0, 1.0);
    const double circ = vm::Cd::two_pi() * sphereRadius;
    const double repeats =
      seamlessFit ? std::max(1.0, std::round(circ / unitsU)) : (circ / unitsU);

    const auto theta = computeUnwrappedTheta(patch, center, axis, tangent1, tangent2);

    for (size_t r = 0u; r < rows; ++r)
    {
      for (size_t c = 0u; c < cols; ++c)
      {
        auto& cp = patch.controlPoint(r, c);
        const auto rel = cp.xyz() - center;
        const double axial = vm::dot(rel, axis);
        const double perpLen = vm::length(rel - axial * axis);
        const double phi = std::atan2(perpLen, axial);

        cp[3] = (theta[r * cols + c] / vm::Cd::two_pi()) * repeats;
        cp[4] = (phi * sphereRadius) / unitsV;
      }
    }
    break;
  }
  case UvWrapMode::Planar: {
    const auto projN = computeAveragePatchNormal(patch);
    const auto ref =
      std::abs(projN.z()) < 0.99 ? vm::vec3d{0.0, 0.0, 1.0} : vm::vec3d{0.0, 1.0, 0.0};
    const auto projU = vm::normalize(vm::cross(ref, projN));
    const auto projV = vm::normalize(vm::cross(projN, projU));

    for (size_t r = 0u; r < rows; ++r)
    {
      for (size_t c = 0u; c < cols; ++c)
      {
        auto& cp = patch.controlPoint(r, c);
        const auto rel = cp.xyz() - center;
        cp[3] = vm::dot(rel, projU) / unitsU;
        cp[4] = vm::dot(rel, projV) / unitsV;
      }
    }
    break;
  }
  case UvWrapMode::Box: {
    const auto patchN = computeAveragePatchNormal(patch);
    const auto uAxis =
      std::abs(patchN.z()) > 0.70710678
        ? vm::normalize(vm::vec3d{1.0, 0.0, 0.0} - patchN.x() * patchN)
        : vm::normalize(vm::cross(vm::vec3d{0.0, 0.0, 1.0}, patchN));
    const auto vAxis = vm::normalize(vm::cross(uAxis, patchN));

    for (size_t r = 0u; r < rows; ++r)
    {
      for (size_t c = 0u; c < cols; ++c)
      {
        auto& cp = patch.controlPoint(r, c);
        const auto rel = cp.xyz() - bounds.min;
        cp[3] = vm::dot(rel, uAxis) / unitsU;
        cp[4] = vm::dot(rel, vAxis) / unitsV;
      }
    }
    break;
  }
    switchDefault();
  }
}

} // namespace tb::mdl
