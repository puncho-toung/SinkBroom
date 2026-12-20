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

#include "ArchShapes_local.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace tb::mdl
{
using namespace arch_detail;

namespace
{

double computeKeystoneRise(
  const ArchProfile& profile, const double height, const double t)
{
  if (!profile.keystone || height < 4.0)
  {
    return 0.0;
  }
  const auto kFrac = std::clamp(profile.keystoneSize, 5.0, 40.0) / 40.0;
  const auto maxRise = std::min(std::max(2.0, t * 0.6), height * 0.25);
  return std::clamp(height * (0.06 + 0.14 * kFrac), std::min(2.0, maxRise), maxRise);
}

/*
 * Builds an upper arch band (from angle Pi to 0 about center) with an optional
 * independent proud central keystone brush and cleanly split spandrels.
 */
void buildUpperBandWithOptionalKeystone(
  ArchShapePieces& result,
  const AngledChain& inner,
  const AngledChain& outer,
  const AngledChain& outerBox,
  const vm::bbox2d& box,
  const vm::vec2d& center,
  const bool spandrel,
  const ArchProfile& profile,
  const bool useKeystone)
{
  if (!useKeystone)
  {
    for (auto& p : radialPieces(inner, outer, center, result.dropped))
    {
      result.arch.push_back(std::move(p));
    }
    if (spandrel)
    {
      for (auto& p : radialPieces(outer, outerBox, center, result.dropped, true))
      {
        result.spandrel.push_back(std::move(p));
      }
    }
    return;
  }

  const auto topDy = box.max.y() - center.y();
  const auto halfWidth = box.size().x() * 0.5;
  if (topDy < MinEdge * 2.0 || halfWidth < MinEdge * 2.0)
  {
    for (auto& p : radialPieces(inner, outer, center, result.dropped))
    {
      result.arch.push_back(std::move(p));
    }
    if (spandrel)
    {
      for (auto& p : radialPieces(outer, outerBox, center, result.dropped, true))
      {
        result.spandrel.push_back(std::move(p));
      }
    }
    return;
  }

  // Clamp halfAngle so rays from center reach y = box.max.y() strictly inside the box.
  const auto maxBoxHalfAngle =
    std::atan2(std::max(MinEdge, halfWidth - MinEdge), topDy);
  const auto halfAngle = std::min(
    std::clamp(radians(profile.keystoneSize * 0.5), 0.06, 0.35),
    std::min(maxBoxHalfAngle, HalfPi - 0.15));

  if (halfAngle <= 0.02 || 2.0 * topDy * std::tan(halfAngle) < MinEdge)
  {
    for (auto& p : radialPieces(inner, outer, center, result.dropped))
    {
      result.arch.push_back(std::move(p));
    }
    if (spandrel)
    {
      for (auto& p : radialPieces(outer, outerBox, center, result.dropped, true))
      {
        result.spandrel.push_back(std::move(p));
      }
    }
    return;
  }

  const auto thetaL = HalfPi + halfAngle;
  const auto thetaR = HalfPi - halfAngle;

  // Left wing [Pi, thetaL]
  const auto leftInner = sliceAngledChain(inner, center, Pi, thetaL);
  const auto leftOuter = sliceAngledChain(outer, center, Pi, thetaL);
  for (auto& p : radialPieces(leftInner, leftOuter, center, result.dropped))
  {
    result.arch.push_back(std::move(p));
  }

  // Right wing [thetaR, 0]
  const auto rightInner = sliceAngledChain(inner, center, thetaR, 0.0);
  const auto rightOuter = sliceAngledChain(outer, center, thetaR, 0.0);
  for (auto& p : radialPieces(rightInner, rightOuter, center, result.dropped))
  {
    result.arch.push_back(std::move(p));
  }

  // Independent central proud keystone brush [thetaL, thetaR]
  const auto dirL = vm::vec2d{std::cos(thetaL), std::sin(thetaL)};
  const auto dirR = vm::vec2d{std::cos(thetaR), std::sin(thetaR)};
  const auto pTopL = center + dirL * (topDy / dirL.y());
  const auto pTopR = center + dirR * (topDy / dirR.y());

  auto keystonePoly = Polygon{};
  if (inner.points.size() == 1)
  {
    keystonePoly = Polygon{center, pTopR, pTopL};
  }
  else
  {
    const auto pIL = evalChainAtAngle(inner, center, thetaL);
    const auto pIR = evalChainAtAngle(inner, center, thetaR);
    keystonePoly = Polygon{pIL, pIR, pTopR, pTopL};
  }
  if (auto kPiece = finalizeSinglePiece(std::move(keystonePoly), result.dropped))
  {
    result.arch.push_back(std::move(*kPiece));
  }

  // Split spandrels [Pi, thetaL] and [thetaR, 0]
  if (spandrel)
  {
    const auto leftBox = sliceAngledChain(outerBox, center, Pi, thetaL);
    const auto rightBox = sliceAngledChain(outerBox, center, thetaR, 0.0);
    for (auto& p : radialPieces(leftOuter, leftBox, center, result.dropped, true))
    {
      result.spandrel.push_back(std::move(p));
    }
    for (auto& p : radialPieces(rightOuter, rightBox, center, result.dropped, true))
    {
      result.spandrel.push_back(std::move(p));
    }
  }
}

std::pair<AngledChain, AngledChain> splitClosedChain(
  const Chain& closed, const vm::vec2d& center)
{
  struct Vertex
  {
    vm::vec2d point;
    double angle;
  };

  auto vertices = std::vector<Vertex>{};
  for (const auto& p : closed)
  {
    auto angle = std::atan2(p.y() - center.y(), p.x() - center.x());
    if (angle <= -Pi + 1e-12)
    {
      angle = Pi;
    }
    vertices.push_back({p, angle});
  }
  std::ranges::sort(
    vertices, [](const auto& a, const auto& b) { return a.angle > b.angle; });

  auto unique = std::vector<Vertex>{};
  for (const auto& v : vertices)
  {
    if (unique.empty() || unique.back().angle - v.angle > 1e-12)
    {
      unique.push_back(v);
    }
  }

  const auto n = unique.size();
  const auto at = [&](const double angle) {
    for (size_t k = 0; k < n; ++k)
    {
      if (std::abs(unique[k].angle - angle) <= 1e-12)
      {
        return unique[k].point;
      }
    }
    if (angle >= Pi - 1e-12)
    {
      return rayHit(center, Pi, unique.front().point, unique.back().point);
    }
    for (size_t k = 0; k + 1 < n; ++k)
    {
      if (unique[k].angle > angle && angle > unique[k + 1].angle)
      {
        return rayHit(center, angle, unique[k].point, unique[k + 1].point);
      }
    }
    return rayHit(center, angle, unique.back().point, unique.front().point);
  };

  auto upper = AngledChain{{at(Pi)}, {Pi}};
  auto lower = AngledChain{{at(0.0)}, {0.0}};
  for (const auto& v : unique)
  {
    if (v.angle > 1e-12 && v.angle < Pi - 1e-12)
    {
      upper.points.push_back(v.point);
      upper.angles.push_back(v.angle);
    }
    else if (v.angle < -1e-12)
    {
      lower.points.push_back(v.point);
      lower.angles.push_back(v.angle);
    }
  }
  upper.points.push_back(at(0.0));
  upper.angles.push_back(0.0);
  lower.points.push_back(at(Pi));
  lower.angles.push_back(-Pi);

  return {cleanChain(upper), cleanChain(lower)};
}

/*
 * Builds a closed CCW ellipse clipped flat from below at y = clipY, using aligned phase
 * phi = 2*pi*k / n so outer and inner rings share exact ray angles.
 */
Chain clippedEllipse(
  const vm::vec2d& center,
  const double rx,
  const double ry,
  const double clipY,
  const size_t n)
{
  const auto q = (center.y() - clipY) / ry;
  if (q >= 1.0 - 1e-9)
  {
    // Entire ellipse lies above clipY
    auto chain = Chain{};
    chain.reserve(n);
    for (size_t k = 0; k < n; ++k)
    {
      const auto phi = TwoPi * double(k) / double(n);
      chain.emplace_back(center.x() + rx * std::cos(phi), center.y() + ry * std::sin(phi));
    }
    return chain;
  }

  const auto alpha = std::asin(std::clamp(q, -0.999, 0.999));
  const auto rightFoot = vm::vec2d{center.x() + rx * std::cos(alpha), clipY};
  const auto leftFoot = vm::vec2d{center.x() - rx * std::cos(alpha), clipY};

  auto chain = Chain{rightFoot};
  for (size_t k = 0; k < n; ++k)
  {
    const auto phi = TwoPi * double(k) / double(n);
    const auto y = center.y() + ry * std::sin(phi);
    if (y > clipY + 1e-6)
    {
      chain.emplace_back(center.x() + rx * std::cos(phi), y);
    }
  }
  chain.push_back(leftFoot);
  return chain;
}

} // namespace

namespace arch_detail
{

bool flatUsesSplayedVoussoirs(const ArchProfile& profile)
{
  return profile.baseCurve == ArchBaseCurve::Flat && profile.lobes < 3
         && std::abs(profile.shoulders) <= 1e-6 && std::abs(profile.draping) <= 1e-6
         && std::abs(profile.keel) <= 1e-6 && std::abs(profile.ogee) <= 1e-6
         && std::abs(profile.rampant) <= 1e-6 && std::abs(profile.florentine) <= 1e-6;
}

/*
 * Flat arch with true radiating splayed masonry voussoirs, splayed skewbacks, and
 * vertical jambs grounded on box.min.y(). Supports optional proud trapezoidal keystone.
 */
ArchShapePieces flatArchPieces(
  const vm::bbox2d& box,
  const double thickness,
  const size_t perTurn,
  const bool spandrel,
  const ArchProfile& profile)
{
  auto result = ArchShapePieces{};
  const auto width = box.size().x();
  const auto height = box.size().y();
  const auto halfWidth = width * 0.5;
  const auto cx = box.min.x() + halfWidth;
  const auto vMin = box.min.y();
  const auto vMax = box.max.y();
  const auto t = std::max(0.0, thickness);

  const auto kRise = computeKeystoneRise(profile, height, t);
  const auto hasKeystone = kRise >= MinEdge && width >= 4.0 && (height - kRise) >= 1.0;
  const auto beamTopY = hasKeystone ? vMax - kRise : vMax;
  const auto effH = beamTopY - vMin;

  const auto beamBottomY = std::max(vMin, beamTopY - t);
  const auto solid = (halfWidth - t < 1.0) || (beamBottomY <= vMin + MinEdge);
  const auto jambW = solid ? 0.0 : std::min(t, halfWidth - 0.5);
  const auto soffitY = solid ? vMin : beamBottomY;
  const auto spanMinX = box.min.x() + jambW;
  const auto spanMaxX = box.max.x() - jambW;
  const auto spanW = spanMaxX - spanMinX;

  const auto addPiece = [&](Polygon poly, const bool toSpandrel = false) {
    if (auto p = finalizeSinglePiece(std::move(poly), result.dropped))
    {
      if (toSpandrel)
      {
        result.spandrel.push_back(std::move(*p));
      }
      else
      {
        result.arch.push_back(std::move(*p));
      }
    }
  };

  // Vertical jambs below soffit
  if (!solid)
  {
    addPiece(
      {vm::vec2d{box.min.x(), vMin},
       vm::vec2d{spanMinX, vMin},
       vm::vec2d{spanMinX, soffitY},
       vm::vec2d{box.min.x(), soffitY}});
    addPiece(
      {vm::vec2d{spanMaxX, vMin},
       vm::vec2d{box.max.x(), vMin},
       vm::vec2d{box.max.x(), soffitY},
       vm::vec2d{spanMaxX, soffitY}});
  }

  // Radiating splayed voussoirs from virtual centre below soffit
  auto nVous = std::clamp(perTurn / 2, size_t{3}, size_t{32});
  if (nVous % 2 == 0)
  {
    ++nVous;
  }
  while (nVous > 1 && spanW / double(nVous) < MinEdge * 1.5)
  {
    nVous = nVous > 3 ? nVous - 2 : size_t{1};
  }

  auto botX = std::vector<double>{};
  if (hasKeystone && nVous >= 3)
  {
    const auto kFrac = std::clamp(profile.keystoneSize, 5.0, 40.0) / 100.0;
    const auto kBotW = std::clamp(spanW * kFrac, MinEdge * 1.5, spanW * 0.45);
    const auto sideCount = (nVous - 1) / 2;
    const auto leftSpan = (cx - kBotW * 0.5) - spanMinX;
    for (size_t i = 0; i <= sideCount; ++i)
    {
      botX.push_back(spanMinX + leftSpan * double(i) / double(sideCount));
    }
    const auto rightStart = cx + kBotW * 0.5;
    const auto rightSpan = spanMaxX - rightStart;
    for (size_t i = 0; i <= sideCount; ++i)
    {
      botX.push_back(rightStart + rightSpan * double(i) / double(sideCount));
    }
  }
  else
  {
    for (size_t i = 0; i <= nVous; ++i)
    {
      botX.push_back(spanMinX + spanW * double(i) / double(nVous));
    }
  }

  const auto vcY = soffitY - std::max(halfWidth, effH) * 1.6;
  const auto rawScale = (beamTopY - vcY) / std::max(1e-6, soffitY - vcY);
  const auto maxScale = solid ? 1.0 : (halfWidth / std::max(1e-6, halfWidth - jambW));
  const auto effScale = std::min(rawScale, maxScale);

  auto topX = std::vector<double>{};
  topX.reserve(botX.size());
  for (size_t i = 0; i < botX.size(); ++i)
  {
    auto tx = cx + (botX[i] - cx) * effScale;
    if (solid && i == 0)
    {
      tx = box.min.x();
    }
    else if (solid && i + 1 == botX.size())
    {
      tx = box.max.x();
    }
    topX.push_back(std::clamp(tx, box.min.x(), box.max.x()));
  }

  // Snap nearly-touching outer skewbacks cleanly to box corners
  if (!solid && topX.front() - box.min.x() < MinEdge)
  {
    topX.front() = box.min.x();
  }
  if (!solid && box.max.x() - topX.back() < MinEdge)
  {
    topX.back() = box.max.x();
  }

  // Left skewback
  if (!solid)
  {
    addPiece(
      {vm::vec2d{box.min.x(), soffitY},
       vm::vec2d{botX.front(), soffitY},
       vm::vec2d{topX.front(), beamTopY},
       vm::vec2d{box.min.x(), beamTopY}});
  }

  const auto keyIdx = nVous / 2;
  const auto keyScaleFactor =
    hasKeystone ? (vMax - soffitY) / std::max(1e-6, beamTopY - soffitY) : 1.0;

  for (size_t k = 0; k < nVous; ++k)
  {
    if (hasKeystone && k == keyIdx)
    {
      const auto kTopL = std::clamp(
        botX[k] + (topX[k] - botX[k]) * keyScaleFactor, box.min.x(), box.max.x());
      const auto kTopR = std::clamp(
        botX[k + 1] + (topX[k + 1] - botX[k + 1]) * keyScaleFactor,
        box.min.x(),
        box.max.x());

      addPiece(
        {vm::vec2d{botX[k], soffitY},
         vm::vec2d{botX[k + 1], soffitY},
         vm::vec2d{kTopR, vMax},
         vm::vec2d{kTopL, vMax}});

      if (spandrel)
      {
        addPiece(
          {vm::vec2d{box.min.x(), beamTopY},
           vm::vec2d{topX[k], beamTopY},
           vm::vec2d{kTopL, vMax},
           vm::vec2d{box.min.x(), vMax}},
          true);
        addPiece(
          {vm::vec2d{topX[k + 1], beamTopY},
           vm::vec2d{box.max.x(), beamTopY},
           vm::vec2d{box.max.x(), vMax},
           vm::vec2d{kTopR, vMax}},
          true);
      }
      continue;
    }

    addPiece(
      {vm::vec2d{botX[k], soffitY},
       vm::vec2d{botX[k + 1], soffitY},
       vm::vec2d{topX[k + 1], beamTopY},
       vm::vec2d{topX[k], beamTopY}});
  }

  // Right skewback
  if (!solid)
  {
    addPiece(
      {vm::vec2d{botX.back(), soffitY},
       vm::vec2d{box.max.x(), soffitY},
       vm::vec2d{box.max.x(), beamTopY},
       vm::vec2d{topX.back(), beamTopY}});
  }

  return result;
}

ArchShapePieces bandPieces(
  const vm::bbox2d& box,
  const double thickness,
  const size_t perTurn,
  const bool spandrel,
  const ArchProfile& profile)
{
  const auto half = buildUnitHalf(profile, perTurn);
  if (half.size() < 2)
  {
    return {};
  }

  const auto halfWidth = box.size().x() / 2.0;
  const auto height = box.size().y();
  const auto cx = box.min.x() + halfWidth;
  const auto vMin = box.min.y();
  const auto center = vm::vec2d{cx, vMin};
  const auto t = std::max(0.0, thickness);

  const auto kRise = computeKeystoneRise(profile, height, t);
  const auto useKeystone =
    kRise >= MinEdge && box.size().x() >= 4.0 && (height - kRise) >= 1.0;
  const auto archHeight = useKeystone ? height - kRise : height;

  const auto rampantShare = std::clamp(profile.rampant, -50.0, 50.0) / 100.0;
  const auto leftLift = rampantShare > 0.0 ? rampantShare * archHeight : 0.0;
  const auto rightLift = rampantShare < 0.0 ? -rampantShare * archHeight : 0.0;

  const auto fl = std::clamp(profile.florentine, 0.0, 100.0) / 100.0;
  const auto effectiveClosingDeg =
    (profile.shoulders > 1e-6 || std::abs(profile.rampant) > 1e-6)
      ? 0.0
      : std::clamp(profile.closing, 0.0, 60.0);
  const auto outerClipBox =
    vm::bbox2d{box.min, vm::vec2d{box.max.x(), vMin + archHeight}};

  const auto makeOuterAngled = [&](const Chain& unitHalf) {
    const auto apexIdx = unitHalf.size() - 1;
    auto raw = fitProfile(unitHalf, cx, vMin, halfWidth, archHeight);
    raw = applyRampant(raw, cx, vMin, halfWidth, archHeight, leftLift, rightLift);
    const auto snapped = snapToBox(std::move(raw), outerClipBox);
    const auto prot =
      (leftLift <= 1e-6 && rightLift <= 1e-6 && apexIdx < snapped.size())
        ? std::optional<vm::vec2d>{snapped[apexIdx]}
        : std::nullopt;
    return cleanChain(angledArchChain(snapped, center), prot);
  };

  auto outer = makeOuterAngled(half);
  if (fl > 1e-6)
  {
    const auto flHalf = pointedHalf(
      1.0 + 1.5 * fl,
      std::min(radians(effectiveClosingDeg), maxClosingAngle(1.0 + 1.5 * fl)),
      perTurn);
    const auto flOuter = makeOuterAngled(flHalf);
    if (!flOuter.points.empty() && !outer.points.empty())
    {
      auto mergedAngles = std::vector<double>{};
      mergedAngles.reserve(outer.angles.size() + flOuter.angles.size());
      mergedAngles.insert(mergedAngles.end(), outer.angles.begin(), outer.angles.end());
      mergedAngles.insert(
        mergedAngles.end(), flOuter.angles.begin(), flOuter.angles.end());
      std::ranges::sort(mergedAngles, std::greater<>{});
      auto envChain = Chain{};
      envChain.reserve(mergedAngles.size());
      for (const auto a : mergedAngles)
      {
        if (
          !envChain.empty()
          && std::abs(std::atan2(envChain.back().y() - center.y(), envChain.back().x() - center.x()) - a)
               <= AngleEpsilon)
        {
          continue;
        }
        const auto pA = evalChainAtAngle(outer, center, a);
        const auto pB = evalChainAtAngle(flOuter, center, a);
        envChain.push_back(distance2(pB, center) > distance2(pA, center) ? pB : pA);
      }
      const auto envSnapped = snapToBox(std::move(envChain), outerClipBox);
      const auto envProt =
        (leftLift <= 1e-6 && rightLift <= 1e-6)
          ? std::optional<vm::vec2d>{evalChainAtAngle(flOuter, center, HalfPi)}
          : std::nullopt;
      outer = cleanChain(angledArchChain(envSnapped, center), envProt);
    }
  }

  const auto innerHalfWidth = halfWidth - t;
  const auto rawInnerHeight = archHeight - t;
  const auto innerHeight =
    fl > 1e-6 ? rawInnerHeight * (1.0 - 0.22 * fl) : rawInnerHeight;

  auto inner = pointChain(center);
  if (innerHalfWidth >= 1.0 && innerHeight >= 1.0)
  {
    const auto innerLeftLift = std::min(leftLift, innerHeight * 0.5);
    const auto innerRightLift = std::min(rightLift, innerHeight * 0.5);

    if (profile.lobes >= 3)
    {
      const auto dense = buildUnitHalf(profile, 720);
      auto base = fitProfile(dense, cx, vMin, innerHalfWidth, innerHeight);
      base =
        applyRampant(base, cx, vMin, innerHalfWidth, innerHeight, innerLeftLift, innerRightLift);
      auto lobed = scallop(
        base,
        center,
        std::clamp(profile.lobes, size_t{3}, size_t{24}),
        std::clamp(profile.lobeDepth, 10.0, 100.0) / 100.0,
        perTurn);
      if (lobed.empty())
      {
        auto fallback = fitProfile(half, cx, vMin, innerHalfWidth, innerHeight);
        fallback = applyRampant(
          fallback, cx, vMin, innerHalfWidth, innerHeight, innerLeftLift, innerRightLift);
        inner = cleanChain(angledArchChain(fallback, center));
      }
      else
      {
        inner = cleanChain(angledArchChain(std::move(lobed), center));
      }
    }
    else
    {
      const auto innerApexIndex = half.size() - 1;
      auto innerChain = fitProfile(half, cx, vMin, innerHalfWidth, innerHeight);
      innerChain = applyRampant(
        innerChain, cx, vMin, innerHalfWidth, innerHeight, innerLeftLift, innerRightLift);
      const auto innerProtected =
        (innerLeftLift <= 1e-6 && innerRightLift <= 1e-6
         && innerApexIndex < innerChain.size())
          ? std::optional<vm::vec2d>{innerChain[innerApexIndex]}
          : std::nullopt;
      inner = cleanChain(angledArchChain(innerChain, center), innerProtected);
    }

    // Guarantee inner stays strictly inside outer along every ray (e.g. wide flat
    // horseshoe/keyhole boxes or thin Florentine arches).
    const auto minClearance = std::min(t, std::max(MinEdge, 0.25 * t));
    if (minClearance > 1e-6 && outer.points.size() >= 2 && inner.points.size() >= 2)
    {
      for (size_t k = 0; k < inner.points.size(); ++k)
      {
        const auto angle = inner.angles[k];
        const auto outPt = evalChainAtAngle(outer, center, angle);
        const auto outDist = vm::length(outPt - center);
        const auto inVec = inner.points[k] - center;
        const auto inDist = vm::length(inVec);
        const auto maxInDist = std::max(0.0, outDist - minClearance);
        if (inDist > maxInDist && inDist > 1e-9)
        {
          inner.points[k] = center + inVec * (maxInDist / inDist);
        }
      }
    }
  }

  auto result = ArchShapePieces{};
  buildUpperBandWithOptionalKeystone(
    result,
    inner,
    outer,
    angledArchChain(boxChain(box), center),
    box,
    center,
    spandrel,
    profile,
    useKeystone);
  return result;
}

/*
 * Keyhole arch: >220 deg circular horseshoe head above neckY sitting cleanly atop
 * narrower vertical lower jamb blocks down to box.min.y().
 */
ArchShapePieces keyholePieces(
  const vm::bbox2d& box,
  const double thickness,
  const size_t perTurn,
  const bool spandrel,
  const ArchProfile& profile)
{
  const auto width = box.size().x();
  const auto height = box.size().y();
  const auto halfWidth = width * 0.5;
  const auto cx = box.min.x() + halfWidth;
  const auto vMin = box.min.y();
  const auto t = std::max(0.0, thickness);

  const auto closingDeg = std::clamp(profile.closing, 20.0, 60.0);
  const auto c = std::min(radians(closingDeg), maxClosingAngle(1.0));

  const auto jambH =
    std::clamp(height * 0.28, 0.0, std::max(0.0, height - std::max(2.0, t)));

  auto headProfile = profile;
  headProfile.baseCurve = ArchBaseCurve::Round;
  headProfile.closing = closingDeg;
  headProfile.batteredJambs = false;
  headProfile.rampant = 0.0;

  if (jambH < MinEdge)
  {
    return bandPieces(box, thickness, perTurn, spandrel, headProfile);
  }

  const auto neckY = vMin + jambH;
  const auto upperBox = vm::bbox2d{vm::vec2d{box.min.x(), neckY}, box.max};
  auto result = bandPieces(upperBox, thickness, perTurn, spandrel, headProfile);

  const auto upperHeight = upperBox.size().y();
  const auto upperKRise = computeKeystoneRise(headProfile, upperHeight, t);
  const auto upperUseKeystone =
    upperKRise >= MinEdge && upperBox.size().x() >= 4.0 && (upperHeight - upperKRise) >= 1.0;
  const auto upperArchHeight = upperUseKeystone ? upperHeight - upperKRise : upperHeight;
  const auto fl = std::clamp(headProfile.florentine, 0.0, 100.0) / 100.0;
  const auto rawUpperInnerH = upperArchHeight - t;
  const auto upperInnerH =
    fl > 1e-6 ? rawUpperInnerH * (1.0 - 0.22 * fl) : rawUpperInnerH;
  const auto innerHalfW = halfWidth - t;
  const auto cosC = std::cos(c);

  const auto addLowerRect = [&](const double x0, const double x1, const bool toSpandrel) {
    if (x1 - x0 < MinEdge || neckY - vMin < MinEdge)
    {
      return;
    }
    auto poly = Polygon{
      vm::vec2d{x0, vMin},
      vm::vec2d{x1, vMin},
      vm::vec2d{x1, neckY},
      vm::vec2d{x0, neckY}};
    if (auto p = finalizeSinglePiece(std::move(poly), result.dropped))
    {
      if (toSpandrel)
      {
        result.spandrel.push_back(std::move(*p));
      }
      else
      {
        result.arch.push_back(std::move(*p));
      }
    }
  };

  // Align lower jamb bounds directly to the actual feet of bandPieces(upperBox) at y = neckY
  double leftMinX = std::numeric_limits<double>::max();
  double leftMaxX = std::numeric_limits<double>::lowest();
  double rightMinX = std::numeric_limits<double>::max();
  double rightMaxX = std::numeric_limits<double>::lowest();
  for (const auto& poly : result.arch)
  {
    for (const auto& pt : poly)
    {
      if (std::abs(pt.y() - neckY) <= 1e-3)
      {
        if (pt.x() <= cx + 1e-6)
        {
          leftMinX = std::min(leftMinX, pt.x());
          leftMaxX = std::max(leftMaxX, pt.x());
        }
        if (pt.x() >= cx - 1e-6)
        {
          rightMinX = std::min(rightMinX, pt.x());
          rightMaxX = std::max(rightMaxX, pt.x());
        }
      }
    }
  }

  const auto outerFootL =
    leftMinX < leftMaxX ? std::clamp(leftMinX, box.min.x(), cx) : (cx - halfWidth * cosC);
  const auto outerFootR =
    rightMinX < rightMaxX ? std::clamp(rightMaxX, cx, box.max.x()) : (cx + halfWidth * cosC);

  if (innerHalfW < 1.0 || upperInnerH < 1.0)
  {
    // Solid keyhole
    addLowerRect(outerFootL, outerFootR, false);
    if (spandrel)
    {
      addLowerRect(box.min.x(), outerFootL, true);
      addLowerRect(outerFootR, box.max.x(), true);
    }
    return result;
  }

  const auto innerFootL =
    (leftMinX < leftMaxX && leftMaxX < cx - MinEdge * 0.5)
      ? leftMaxX
      : (cx - innerHalfW * cosC);
  const auto innerFootR =
    (rightMinX < rightMaxX && rightMinX > cx + MinEdge * 0.5)
      ? rightMinX
      : (cx + innerHalfW * cosC);
  const auto jambOuterL = std::max(box.min.x(), std::min(outerFootL, innerFootL - MinEdge));
  const auto jambOuterR = std::min(box.max.x(), std::max(outerFootR, innerFootR + MinEdge));

  addLowerRect(jambOuterL, innerFootL, false);
  addLowerRect(innerFootR, jambOuterR, false);

  if (spandrel)
  {
    addLowerRect(box.min.x(), jambOuterL, true);
    addLowerRect(jambOuterR, box.max.x(), true);
  }

  return result;
}

/*
 * Redesigned Moon Gate: flat-bottomed circular portal sitting flat on box.min.y().
 * sillHeight == 0 gives a flush walk-through opening right down to the floor;
 * sillHeight > 0 adds a raised flat curb step; Spandrel fills the rectangular wall frame.
 */
ArchShapePieces moonGatePieces(
  const vm::bbox2d& box,
  const double thickness,
  const size_t perTurn,
  const bool spandrel,
  const ArchProfile& profile)
{
  const auto halfWidth = box.size().x() * 0.5;
  const auto height = box.size().y();
  const auto cx = box.min.x() + halfWidth;
  const auto vMin = box.min.y();
  const auto n = std::max(size_t{4}, perTurn);
  const auto t = std::max(0.0, thickness);

  const auto kRise = computeKeystoneRise(profile, height, t);
  const auto useKeystone =
    kRise >= MinEdge && box.size().x() >= 4.0 && (height - kRise) >= 1.0;
  const auto effH = useKeystone ? height - kRise : height;

  const auto rx = halfWidth;
  const auto ry =
    std::clamp(0.56 * effH + 0.5 * std::min(t, 0.25 * effH), 0.52 * effH, 0.65 * effH);
  const auto cy = vMin + effH - ry;
  const auto center = vm::vec2d{cx, cy};

  const auto outerClipBox =
    vm::bbox2d{box.min, vm::vec2d{box.max.x(), vMin + effH}};
  const auto outer = splitClosedChain(
    snapClosedToBox(clippedEllipse(center, rx, ry, vMin, n), outerClipBox), center);

  const auto rxIn = rx - t;
  const auto ryIn = ry - t;
  const auto maxSill = std::max(0.0, std::min(0.45 * effH, (cy - vMin) - 1.0));
  const auto sillH = std::clamp(profile.sillHeight, 0.0, maxSill);
  const auto sillY = vMin + sillH;

  auto innerUpper = pointChain(center);
  auto innerLower = pointChain(center);
  if (rxIn >= 1.0 && ryIn >= 1.0 && (cy + ryIn) > sillY + 1.0)
  {
    auto opening = clippedEllipse(center, rxIn, ryIn, sillY, n);
    if (profile.lobes >= 3)
    {
      // Scallop the circular arc from left foot over top to right foot
      auto denseArc = clippedEllipse(center, rxIn, ryIn, sillY, 720);
      // denseArc starts at rightFoot, goes CCW to leftFoot; reverse for left->right
      std::reverse(denseArc.begin(), denseArc.end());
      auto lobed = scallop(
        denseArc,
        center,
        std::clamp(profile.lobes, size_t{3}, size_t{24}),
        std::clamp(profile.lobeDepth, 10.0, 100.0) / 100.0,
        perTurn,
        false);
      if (!lobed.empty())
      {
        std::reverse(lobed.begin(), lobed.end());
        opening = std::move(lobed);
      }
    }
    std::tie(innerUpper, innerLower) = splitClosedChain(opening, center);
  }

  const auto bounds = splitClosedChain(
    {box.min,
     vm::vec2d{box.max.x(), box.min.y()},
     box.max,
     vm::vec2d{box.min.x(), box.max.y()}},
    center);

  auto result = ArchShapePieces{};
  buildUpperBandWithOptionalKeystone(
    result,
    innerUpper,
    outer.first,
    bounds.first,
    box,
    center,
    spandrel,
    profile,
    useKeystone);

  for (auto& piece : radialPieces(innerLower, outer.second, center, result.dropped))
  {
    result.arch.push_back(std::move(piece));
  }

  if (spandrel)
  {
    for (auto& piece :
         radialPieces(outer.second, bounds.second, center, result.dropped, true))
    {
      result.spandrel.push_back(std::move(piece));
    }
  }
  return result;
}

/*
 * Redesigned Flared Lintel: full Torii / Paifang post-and-lintel gateway strictly inside
 * box. thickness controls both beam depth and supporting post width. Beam segments are
 * split at the exact post boundaries so each post shares an exact edge with the underside
 * of the lintel beam (zero gap, zero overlap).
 */
ArchShapePieces lintelPieces(
  const vm::bbox2d& box,
  const double thickness,
  const size_t perTurn,
  const ArchProfile& profile)
{
  auto result = ArchShapePieces{};
  const auto width = box.size().x();
  const auto height = box.size().y();
  const auto cx = box.center().x();
  const auto vMin = box.min.y();
  const auto vMax = box.max.y();

  auto beamDepth =
    height >= 3.0 ? std::clamp(thickness, MinEdge, std::max(MinEdge, height * 0.35))
                  : std::clamp(thickness, MinEdge, height);
  if (height - beamDepth < MinEdge)
  {
    beamDepth = height;
  }
  auto postWidth = std::clamp(thickness, MinEdge, std::max(MinEdge, width * 0.25));

  auto flareLen = std::clamp(profile.flareLength, 0.0, width * 0.32);
  if (flareLen < 1.0)
  {
    flareLen = 0.0;
  }

  const auto maxSlope =
    std::sqrt(std::max(0.0, (beamDepth / MinEdge) * (beamDepth / MinEdge) - 1.0));
  const auto maxFlareH = std::max(0.0, height - beamDepth - std::min(4.0, height * 0.25));
  const auto flareH =
    flareLen > 0.0
      ? std::clamp(
          profile.flareHeight,
          0.0,
          std::min({maxFlareH, 2.0 * flareLen, 0.5 * flareLen * maxSlope}))
      : 0.0;

  // Optional central keystone plaque
  const auto hasKeystone =
    profile.keystone && width >= 4.0 && height >= 4.0 && (height - beamDepth) >= 1.0;
  const auto extraKeyRise =
    hasKeystone && flareH < MinEdge ? computeKeystoneRise(profile, height, beamDepth) : 0.0;
  const auto topMid = vMax - std::max(flareH, extraKeyRise);

  // Position supporting posts inset from outer eave tips so flared eaves overhang cleanly
  auto postInset = std::clamp(flareLen * 0.7, 0.0, width * 0.28);
  const auto minOpening = width >= 4.0 ? std::max(2.0, width * 0.20) : width * 0.25;
  if (2.0 * (postInset + postWidth) > width - minOpening)
  {
    postInset = std::max(0.0, 0.5 * (width - minOpening) - postWidth);
  }
  if (2.0 * postWidth > width - minOpening)
  {
    postWidth = std::max(MinEdge, 0.5 * (width - minOpening));
  }
  if (postInset > 0.0 && postInset < MinEdge)
  {
    postInset = 0.0;
  }

  const auto xL0 = box.min.x() + postInset;
  const auto xL1 = xL0 + postWidth;
  const auto xR1 = box.max.x() - postInset;
  const auto xR0 = xR1 - postWidth;

  const auto beamTop = [&](const double x) {
    if (flareLen > 0.0 && flareH > 0.0)
    {
      if (x < box.min.x() + flareLen)
      {
        const auto u = (box.min.x() + flareLen - x) / flareLen;
        return topMid + flareH * u * u;
      }
      if (x > box.max.x() - flareLen)
      {
        const auto u = (x - (box.max.x() - flareLen)) / flareLen;
        return topMid + flareH * u * u;
      }
    }
    return topMid;
  };
  const auto beamBottom = [&](const double x) { return beamTop(x) - beamDepth; };

  const auto clearOpening = xR0 - xL1;
  const auto kHalfW =
    hasKeystone && clearOpening >= MinEdge * 3.0
      ? std::clamp(
          clearOpening * (profile.keystoneSize / 200.0),
          MinEdge * 0.75,
          clearOpening * 0.35)
      : 0.0;
  const auto xK0 = cx - kHalfW;
  const auto xK1 = cx + kHalfW;
  const auto useKeyPlaque = kHalfW >= MinEdge * 0.5 && (xK0 - xL1) >= MinEdge
                            && (xR0 - xK1) >= MinEdge && (vMax - topMid) >= MinEdge;

  // Build mandatory split X coordinates (box ends, posts, optional keystone plaque)
  auto requiredXs = std::vector<double>{box.min.x(), box.max.x()};
  if (xL1 - xL0 >= MinEdge && xR1 - xR0 >= MinEdge && xR0 - xL1 >= MinEdge)
  {
    requiredXs.push_back(xL0);
    requiredXs.push_back(xL1);
    requiredXs.push_back(xR0);
    requiredXs.push_back(xR1);
  }
  if (useKeyPlaque)
  {
    requiredXs.push_back(xK0);
    requiredXs.push_back(xK1);
  }
  std::ranges::sort(requiredXs);
  {
    auto dedup = std::vector<double>{};
    for (const auto x : requiredXs)
    {
      if (dedup.empty() || x - dedup.back() > 1e-6)
      {
        dedup.push_back(x);
      }
    }
    requiredXs = std::move(dedup);
  }

  // Add parabolic flare sample points outside the post top spans [xL0, xL1] and [xR0, xR1]
  // so each post meets one single beam segment along an exact shared edge.
  auto allXs = requiredXs;
  const auto nearRequired = [&](const double x) {
    for (const auto rx : requiredXs)
    {
      if (std::abs(x - rx) < MinEdge)
      {
        return true;
      }
    }
    return false;
  };
  const auto insidePostSpan = [&](const double x) {
    return (x > xL0 + 1e-6 && x < xL1 - 1e-6) || (x > xR0 + 1e-6 && x < xR1 - 1e-6);
  };

  if (flareLen > 0.0 && flareH > 0.0)
  {
    const auto segs = std::max(
      size_t{1},
      std::min(std::clamp((perTurn + 3) / 4, size_t{2}, size_t{32}), size_t(flareLen)));
    for (size_t j = 0; j <= segs; ++j)
    {
      const auto dx = flareLen * double(j) / double(segs);
      const auto xLeft = box.min.x() + dx;
      const auto xRight = box.max.x() - dx;
      if (!nearRequired(xLeft) && !insidePostSpan(xLeft))
      {
        allXs.push_back(xLeft);
      }
      if (!nearRequired(xRight) && !insidePostSpan(xRight))
      {
        allXs.push_back(xRight);
      }
    }
  }
  std::ranges::sort(allXs);

  auto xs = std::vector<double>{};
  for (const auto x : allXs)
  {
    if (xs.empty())
    {
      xs.push_back(x);
      continue;
    }
    const auto isReq = std::ranges::any_of(
      requiredXs, [&](const double r) { return std::abs(r - x) < 1e-6; });
    if (x - xs.back() >= MinEdge - 1e-9)
    {
      xs.push_back(x);
    }
    else if (isReq)
    {
      // Replace non-required sample that came too close to a required split
      const auto prevReq = std::ranges::any_of(
        requiredXs, [&](const double r) { return std::abs(r - xs.back()) < 1e-6; });
      if (!prevReq)
      {
        xs.back() = x;
      }
    }
  }

  // Emit lintel beam quads
  auto beamPieces = std::vector<Polygon>{};
  auto plaquePiece = std::optional<Polygon>{};
  for (size_t k = 0; k + 1 < xs.size(); ++k)
  {
    const auto x0 = xs[k];
    const auto x1 = xs[k + 1];
    if (x1 - x0 < MinEdge - 1e-9)
    {
      continue;
    }
    const auto isPlaque =
      useKeyPlaque && std::abs(x0 - xK0) < 1e-6 && std::abs(x1 - xK1) < 1e-6;
    const auto t0 = isPlaque ? vMax : beamTop(x0);
    const auto t1 = isPlaque ? vMax : beamTop(x1);
    const auto b0 = beamBottom(x0);
    const auto b1 = beamBottom(x1);
    auto quad = Polygon{
      vm::vec2d{x0, b0},
      vm::vec2d{x1, b1},
      vm::vec2d{x1, t1},
      vm::vec2d{x0, t0}};
    if (isPlaque)
    {
      plaquePiece = finalizeSinglePiece(std::move(quad), result.dropped);
    }
    else
    {
      beamPieces.push_back(std::move(quad));
    }
  }

  result.arch = finishPieces(std::move(beamPieces), result.dropped);
  if (plaquePiece)
  {
    result.arch.push_back(std::move(*plaquePiece));
  }

  // Emit supporting posts (Left & Right) grounded on box.min.y() and sharing exact edges
  // with the beam segments directly above [xL0, xL1] and [xR0, xR1].
  const auto addPost = [&](const double px0, const double px1) {
    const auto top0 = beamBottom(px0);
    const auto top1 = beamBottom(px1);
    if (
      px1 - px0 < MinEdge - 1e-9 || top0 - vMin < MinEdge - 1e-9
      || top1 - vMin < MinEdge - 1e-9)
    {
      return;
    }
    auto post = Polygon{
      vm::vec2d{px0, vMin},
      vm::vec2d{px1, vMin},
      vm::vec2d{px1, top1},
      vm::vec2d{px0, top0}};
    if (auto p = finalizeSinglePiece(std::move(post), result.dropped))
    {
      result.arch.push_back(std::move(*p));
    }
  };

  if (xL1 - xL0 >= MinEdge && xR1 - xR0 >= MinEdge && xR0 - xL1 >= MinEdge)
  {
    addPost(xL0, xL1);
    addPost(xR0, xR1);
  }
  else if (beamBottom(xL0) - vMin >= MinEdge || beamBottom(xR0) - vMin >= MinEdge)
  {
    result.dropped += 2;
  }

  return result;
}

} // namespace arch_detail
} // namespace tb::mdl
