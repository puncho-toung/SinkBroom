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

#include "mdl/ArchShapes.h"

#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"

#include "kd/overload.h"

#include "vm/constants.h"
#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <limits>
#include <optional>
#include <tuple>
#include <utility>
#include <variant>

namespace tb::mdl
{
namespace
{

/*
 * How the styled arches are built
 *
 * Standard arches are bands between an inner and outer curve that are star-shaped about
 * a centre point C: each ray from C meets each curve once. The band is cut along rays
 * from C through every vertex of both curves so every piece is convex and pairwise
 * disjoint. When a proud keystone is enabled, the upper sector is split into three
 * disjoint angular sectors (left wing, independent central keystone brush, right wing),
 * with spandrels split cleanly around the keystone. Flat arches with no curve modifiers
 * radiate splayed voussoirs from a virtual centre below the soffit atop vertical jambs.
 * Keyhole arches compose a circular horseshoe above vertical lower jamb blocks. Moon
 * gates sit flat on the floor with aligned inner/outer angular sampling and an optional
 * raised sill curb. Flared lintels build a full Torii/Paifang post-and-lintel gateway
 * with two supporting posts sharing exact edges with the underside of the flared beam.
 */

using Chain = std::vector<vm::vec2d>;
using Polygon = std::vector<vm::vec2d>;

constexpr double MinEdge = 0.5;
constexpr double Pi = vm::Cd::pi();
constexpr double HalfPi = vm::Cd::half_pi();
constexpr double TwoPi = vm::Cd::two_pi();
constexpr double AngleEpsilon = 1e-9;

double cross2(const vm::vec2d& a, const vm::vec2d& b)
{
  return a.x() * b.y() - a.y() * b.x();
}

double distance2(const vm::vec2d& a, const vm::vec2d& b)
{
  return vm::length(b - a);
}

double radians(const double degrees)
{
  return degrees * Pi / 180.0;
}

vm::vec2d polar(const vm::vec2d& center, const double radius, const double angle)
{
  return vm::vec2d{
    center.x() + radius * std::cos(angle), center.y() + radius * std::sin(angle)};
}

size_t arcSegments(const double sweep, const double radius, const size_t perTurn)
{
  const auto turns = std::abs(sweep) * std::max(1.0, radius) / TwoPi;
  return std::max(size_t{1}, size_t(std::ceil(turns * double(perTurn) - 1e-6)));
}

void appendArc(
  Chain& chain,
  const vm::vec2d& center,
  const double radius,
  const double from,
  const double to,
  const size_t perTurn)
{
  const auto n = arcSegments(to - from, radius, perTurn);
  for (size_t i = 1; i <= n; ++i)
  {
    chain.push_back(polar(center, radius, from + (to - from) * double(i) / double(n)));
  }
}

void appendSegment(
  Chain& chain, const vm::vec2d& to, const size_t subdivisions = size_t{1})
{
  if (chain.empty())
  {
    chain.push_back(to);
    return;
  }
  const auto from = chain.back();
  const auto n = std::max(size_t{1}, subdivisions);
  for (size_t i = 1; i <= n; ++i)
  {
    chain.push_back(from + (to - from) * (double(i) / double(n)));
  }
}

vm::vec2d withX(const vm::vec2d& p, const double x)
{
  return vm::vec2d{x, p.y()};
}

vm::vec2d withY(const vm::vec2d& p, const double y)
{
  return vm::vec2d{p.x(), y};
}

// The largest closing angle that keeps the feet of a two-centred arch of the given
// radius a quarter of the half-width away from the middle.
double maxClosingAngle(const double radius)
{
  return std::acos(std::clamp((radius - 0.75) / radius, -1.0, 1.0));
}

/*
 * The left half of a two-centred arch, from its foot to the apex at x = 0. Each side is
 * an arc of radius R whose widest point lies at x = -1. R = 1 is a half circle, larger
 * radii give a pointed arch. The arc continues closingAngle below its widest point.
 */
Chain pointedHalf(const double radius, const double closingAngle, const size_t perTurn)
{
  const auto center = vm::vec2d{radius - 1.0, radius * std::sin(closingAngle)};
  const auto footAngle = Pi + closingAngle;
  const auto apexAngle = std::acos(std::clamp(-(radius - 1.0) / radius, -1.0, 1.0));

  auto chain = Chain{withY(polar(center, radius, footAngle), 0.0)};
  if (footAngle > Pi + 1e-9 && apexAngle < Pi - 1e-9)
  {
    appendArc(chain, center, radius, footAngle, Pi, perTurn);
    chain.back() = vm::vec2d{-1.0, center.y()};
    appendArc(chain, center, radius, Pi, apexAngle, perTurn);
  }
  else
  {
    appendArc(chain, center, radius, footAngle, apexAngle, perTurn);
  }
  chain.back() = withX(chain.back(), 0.0);
  return chain;
}

/*
 * Regular Horseshoe: circular horseshoe upper curve whose lower flanks transition into
 * straight inward-battered jambs down to y = 0.
 */
Chain batteredHorseshoeHalf(const double closingAngle, const size_t perTurn)
{
  const auto c = std::min(closingAngle, maxClosingAngle(1.0));
  if (c <= 1e-6)
  {
    return pointedHalf(1.0, 0.0, perTurn);
  }

  const auto center = vm::vec2d{0.0, std::sin(c)};
  const auto midAngle = Pi + 0.45 * c;
  const auto pMid = polar(center, 1.0, midAngle);
  const auto footX = -std::clamp(std::cos(c) * 0.85, 0.25, 0.95);

  auto chain = Chain{vm::vec2d{footX, 0.0}};
  appendSegment(chain, pMid, perTurn >= 720 ? size_t{16} : size_t{1});
  if (midAngle > Pi + 1e-9)
  {
    appendArc(chain, center, 1.0, midAngle, Pi, perTurn);
    chain.back() = vm::vec2d{-1.0, center.y()};
    appendArc(chain, center, 1.0, Pi, HalfPi, perTurn);
  }
  else
  {
    appendArc(chain, center, 1.0, midAngle, HalfPi, perTurn);
  }
  chain.back() = withX(chain.back(), 0.0);
  return chain;
}

Chain flatUnitHalf(const size_t perTurn)
{
  const auto subs = perTurn >= 720 ? size_t{64} : size_t{1};
  auto chain = Chain{vm::vec2d{-1.0, 0.0}};
  appendSegment(chain, vm::vec2d{-1.0, 1.0}, subs);
  appendSegment(chain, vm::vec2d{0.0, 1.0}, subs);
  return chain;
}

/*
 * Shallow circular segmental arch sitting atop vertical jambs so the arch grounds
 * cleanly on box.min.y(). flatness (0..1) lowers the sagitta and raises the jambs.
 */
Chain segmentalHalf(const double flatness, const size_t perTurn)
{
  const auto sag = 0.20 + 0.55 * (1.0 - std::clamp(flatness, 0.0, 1.0));
  const auto jambH = 1.0 - sag;
  const auto radius = (1.0 + sag * sag) / (2.0 * sag);
  const auto center = vm::vec2d{0.0, 1.0 - radius};
  const auto startAngle = std::atan2(jambH - center.y(), -1.0 - center.x());

  auto chain = Chain{vm::vec2d{-1.0, 0.0}};
  appendSegment(chain, vm::vec2d{-1.0, jambH}, perTurn >= 720 ? size_t{24} : size_t{1});
  appendArc(chain, center, radius, startAngle, HalfPi, perTurn);
  chain.back() = vm::vec2d{0.0, 1.0};
  return chain;
}

/*
 * Pointed segmental arch: shallow two-centred pointed head sitting atop vertical jambs.
 */
Chain pointedSegmentalHalf(
  const double sharpness, const double flatness, const size_t perTurn)
{
  const auto jambH = std::clamp(0.55 * flatness, 0.05, 0.70);
  const auto start = vm::vec2d{-1.0, jambH};
  const auto apex = vm::vec2d{0.0, 1.0};
  const auto chord = apex - start;
  const auto chordLen = vm::length(chord);
  const auto mid = (start + apex) * 0.5;
  const auto inwardNormal = vm::vec2d{chord.y() / chordLen, -chord.x() / chordLen};

  const auto maxBulge =
    chord.y() > 1e-6
      ? std::max(0.01, 0.98 * (chordLen * chordLen - chordLen) / (2.0 * chord.y()))
      : 0.40 * chordLen;
  const auto bulge = std::clamp(
    0.18 / std::clamp(sharpness, 0.5, 4.0), std::min(0.04, maxBulge), maxBulge);
  const auto radius = (chordLen * chordLen * 0.25 + bulge * bulge) / (2.0 * bulge);
  const auto center = mid + inwardNormal * (radius - bulge);
  auto startAngle = std::atan2(start.y() - center.y(), start.x() - center.x());
  const auto endAngle = std::atan2(apex.y() - center.y(), apex.x() - center.x());
  if (startAngle < endAngle)
  {
    startAngle += TwoPi;
  }

  auto chain = Chain{vm::vec2d{-1.0, 0.0}};
  appendSegment(chain, start, perTurn >= 720 ? size_t{24} : size_t{1});
  appendArc(chain, center, radius, startAngle, endAngle, perTurn);
  chain.back() = apex;
  return chain;
}

/*
 * Three-centred (Basket) arch and Pseudo Three-Centered arch (flatness high -> rounded
 * corner fillets meeting a flat horizontal crown).
 */
Chain basketHalf(const double flatness, const size_t perTurn)
{
  const auto f = std::clamp(flatness, 0.0, 1.0);
  if (f >= 0.78)
  {
    const auto stilt = 0.20 + 0.15 * (f - 0.78) / 0.22;
    const auto r = 0.36 - 0.08 * (f - 0.78) / 0.22;
    const auto c = vm::vec2d{-1.0 + r, stilt};
    const auto topY = stilt + r;

    auto chain = Chain{vm::vec2d{-1.0, 0.0}};
    appendSegment(chain, vm::vec2d{-1.0, stilt}, perTurn >= 720 ? size_t{16} : size_t{1});
    appendArc(chain, c, r, Pi, HalfPi, perTurn);
    appendSegment(chain, vm::vec2d{0.0, topY}, perTurn >= 720 ? size_t{32} : size_t{1});
    return chain;
  }

  const auto r1 = 0.42 - 0.14 * f;
  const auto alpha = radians(55.0 + 30.0 * f);
  const auto c1 = vm::vec2d{-1.0 + r1, 0.0};
  auto chain = Chain{vm::vec2d{-1.0, 0.0}};
  appendArc(chain, c1, r1, Pi, Pi - alpha, perTurn);

  const auto p = chain.back();
  const auto r2 = -p.x() / std::cos(alpha);
  const auto c2 = vm::vec2d{0.0, p.y() - r2 * std::sin(alpha)};
  appendArc(chain, c2, r2, Pi - alpha, HalfPi, perTurn);
  chain.back() = withX(chain.back(), 0.0);
  return chain;
}

/*
 * The left half of an ogee: a convex arc of radius r1 from the foot that turns
 * shoulderAngle, then a reverse (concave) arc of radius r2 that ends at the apex with a
 * vertical tangent, so that the two halves meet in a point.
 */
Chain ogeeHalf(
  const double swellAngle,
  const double shoulderAngle,
  const double tipShare,
  const size_t perTurn)
{
  const auto g = shoulderAngle;
  const auto sum = 1.0 / (1.0 - std::cos(g));
  const auto sb = std::sin(swellAngle);
  const auto sg = std::sin(g);
  const auto r2 = tipShare * sum * (sb + sg) / (sg + tipShare * sb);
  const auto r1 = sum - r2;

  const auto c1 = vm::vec2d{-1.0 + r1, r1 * sb};
  const auto c2 = c1 + (r1 + r2) * vm::vec2d{-std::cos(g), std::sin(g)};

  auto chain = Chain{withY(polar(c1, r1, Pi + swellAngle), 0.0)};
  if (swellAngle > 1e-9)
  {
    appendArc(chain, c1, r1, Pi + swellAngle, Pi, perTurn);
    chain.back() = vm::vec2d{-1.0, c1.y()};
    appendArc(chain, c1, r1, Pi, Pi - g, perTurn);
  }
  else
  {
    appendArc(chain, c1, r1, Pi + swellAngle, Pi - g, perTurn);
  }
  appendArc(chain, c2, r2, -g, 0.0, perTurn);
  chain.back() = withX(chain.back(), 0.0);
  return chain;
}

double onionFootX(
  const double swellAngle, const double shoulderAngle, const double tipShare)
{
  return ogeeHalf(swellAngle, shoulderAngle, tipShare, 4).front().x();
}

/*
 * Reverse Ogee: concave lower haunches sweeping smoothly upward into a convex rounded
 * crown with horizontal tangent at the apex.
 */
Chain reverseOgeeHalf(const double strength, const size_t perTurn)
{
  const auto s = std::clamp(strength, 0.01, 1.0);
  const auto g = radians(35.0 + 35.0 * s);
  const auto sinG = std::sin(g);
  const auto cosG = std::cos(g);
  const auto shift = 0.28 + 0.34 * s;
  const auto r1 = shift / sinG;
  const auto c1 = vm::vec2d{-1.0, r1};

  auto chain = Chain{vm::vec2d{-1.0, 0.0}};
  appendArc(chain, c1, r1, -HalfPi, -HalfPi + g, perTurn);

  const auto p = chain.back();
  const auto r2 = -p.x() / sinG;
  const auto c2 = vm::vec2d{0.0, p.y() - r2 * cosG};
  appendArc(chain, c2, r2, HalfPi + g, HalfPi, perTurn);
  chain.back() = withX(chain.back(), 0.0);
  return chain;
}

/*
 * Keel arch: convex lower circular haunch transitioning tangentially into straight
 * converging keel slopes meeting at a sharp peak.
 */
Chain keelHalf(const double closingAngle, const double strength, const size_t perTurn)
{
  const auto k = std::clamp(strength, 0.01, 1.0);
  const auto r = 1.0 - 0.50 * k;
  const auto beta = radians(85.0 - 40.0 * k);
  const auto maxC = std::acos(std::clamp((r - 0.75) / r, -1.0, 1.0));
  const auto c = std::min(closingAngle, std::min(radians(60.0), maxC));

  const auto center = vm::vec2d{-1.0 + r, r * std::sin(c)};
  auto chain = Chain{withY(polar(center, r, Pi + c), 0.0)};
  appendArc(chain, center, r, Pi + c, Pi - beta, perTurn);

  const auto p = chain.back();
  const auto apexY = p.y() + (-p.x()) / std::tan(beta);
  appendSegment(chain, vm::vec2d{0.0, apexY}, perTurn >= 720 ? size_t{48} : size_t{1});
  chain.back() = withX(chain.back(), 0.0);
  return chain;
}

/*
 * Four-centred (Tudor) and Pseudo Four-Centered arch.
 */
Chain tudorHalf(const double flatness, const size_t perTurn)
{
  const auto r1 = 0.45;
  const auto haunch = radians(60.0 + 28.0 * flatness);
  const auto c1 = vm::vec2d{-1.0 + r1, 0.0};
  const auto r2min = r1 + (1.0 - r1) / std::cos(haunch);
  const auto r2 = 1.5 * r2min;

  auto chain = Chain{vm::vec2d{-1.0, 0.0}};
  appendArc(chain, c1, r1, Pi, Pi - haunch, perTurn);

  const auto p = chain.back();
  const auto c2 = p - r2 * vm::vec2d{std::cos(Pi - haunch), std::sin(Pi - haunch)};
  const auto endAngle = std::acos(std::clamp(-c2.x() / r2, -1.0, 1.0));
  appendArc(chain, c2, r2, Pi - haunch, endAngle, perTurn);
  chain.back() = withX(chain.back(), 0.0);
  return chain;
}

Chain parabolicHalf(const size_t perTurn)
{
  const auto n = std::max(size_t{2}, (perTurn + 3) / 4);
  auto chain = Chain{};
  chain.reserve(n + 1);
  for (size_t i = 0; i <= n; ++i)
  {
    const auto a = HalfPi * double(i) / double(n);
    const auto x = i == 0 ? -1.0 : (i == n ? 0.0 : -std::cos(a));
    chain.emplace_back(x, 1.0 - x * x);
  }
  return chain;
}

Chain triangularHalf(const size_t perTurn)
{
  auto chain = Chain{vm::vec2d{-1.0, 0.0}};
  appendSegment(chain, vm::vec2d{0.0, 1.0}, perTurn >= 720 ? size_t{64} : size_t{1});
  return chain;
}

Chain inflexedHalf(const size_t perTurn)
{
  const auto center = vm::vec2d{-1.0, 1.0};
  auto chain = Chain{vm::vec2d{-1.0, 0.0}};
  appendArc(chain, center, 1.0, -HalfPi, 0.0, perTurn);
  chain.back() = vm::vec2d{0.0, 1.0};
  return chain;
}

Chain normalizeUnitHalf(Chain half)
{
  if (half.size() < 2)
  {
    return half;
  }
  const auto h = half.back().y();
  if (h > 1e-9)
  {
    for (auto& p : half)
    {
      p = vm::vec2d{p.x(), p.y() / h};
    }
  }
  half.front() = withY(half.front(), 0.0);
  half.back() = vm::vec2d{0.0, 1.0};
  return half;
}

/*
 * Applies 1..3 concave curtain drapes along the flank. Preserves strictly increasing x
 * and y (hence strictly decreasing polar angle about (0, 0)).
 */
Chain applyDraping(
  const Chain& base,
  const bool isFlat,
  const double strength,
  const size_t steps,
  const size_t perTurn)
{
  const auto d = std::clamp(strength, 0.0, 1.0);
  const auto nSteps = std::clamp(steps, size_t{1}, size_t{3});
  const auto segsPerStep = std::max(size_t{3}, (perTurn + 3) / (4 * nSteps));
  const auto power = 1.0 + 1.35 * d;

  if (isFlat)
  {
    const auto lintelW = 0.14 + 0.26 * (1.0 - d);
    auto chain = Chain{vm::vec2d{-1.0, 0.0}};
    for (size_t k = 0; k < nSteps; ++k)
    {
      const auto ax = -1.0 + (1.0 - lintelW) * double(k) / double(nSteps);
      const auto ay = double(k) / double(nSteps);
      const auto bx = -1.0 + (1.0 - lintelW) * double(k + 1) / double(nSteps);
      const auto by = double(k + 1) / double(nSteps);

      for (size_t i = 1; i <= segsPerStep; ++i)
      {
        const auto u = double(i) / double(segsPerStep);
        const auto x = ax + (bx - ax) * (1.0 - std::pow(1.0 - u, power));
        const auto y = ay + (by - ay) * std::pow(u, power);
        chain.emplace_back(x, y);
      }
    }
    appendSegment(chain, vm::vec2d{0.0, 1.0}, perTurn >= 720 ? size_t{24} : size_t{1});
    return chain;
  }

  const auto norm = normalizeUnitHalf(base);
  auto chain = Chain{norm.front()};
  const auto sampleBase = [&](const double t) {
    const auto idxF = std::clamp(t, 0.0, 1.0) * double(norm.size() - 1);
    const auto i0 = size_t(std::floor(idxF));
    const auto i1 = std::min(norm.size() - 1, i0 + 1);
    const auto frac = idxF - double(i0);
    return norm[i0] + (norm[i1] - norm[i0]) * frac;
  };

  for (size_t k = 0; k < nSteps; ++k)
  {
    const auto t0 = double(k) / double(nSteps);
    const auto t1 = double(k + 1) / double(nSteps);
    const auto a = sampleBase(t0);
    const auto b = sampleBase(t1);
    for (size_t i = 1; i <= segsPerStep; ++i)
    {
      const auto u = double(i) / double(segsPerStep);
      const auto pBase = sampleBase(t0 + (t1 - t0) * u);
      const auto dx = b.x() - a.x();
      const auto dy = b.y() - a.y();
      const auto pDrape = vm::vec2d{
        a.x() + dx * (1.0 - std::pow(1.0 - u, power)),
        a.y() + dy * std::pow(u, power)};
      const auto p = pBase + (pDrape - pBase) * (0.85 * d);
      chain.push_back(p);
    }
  }
  chain.front() = withY(chain.front(), 0.0);
  chain.back() = vm::vec2d{0.0, 1.0};
  return chain;
}

/*
 * Adds inward corbel/rounded shoulder brackets at the base. On Flat, creates the
 * Caernarvon Shouldered Arch (vertical jamb -> concave corbel -> flat lintel).
 */
Chain applyShoulders(
  const Chain& base, const bool isFlat, const double strength, const size_t perTurn)
{
  const auto s = std::clamp(strength, 0.0, 1.0);
  const auto wS = 0.10 + 0.25 * s;
  const auto segs = std::max(size_t{2}, (perTurn + 7) / 8);

  if (isFlat)
  {
    const auto corbelH = 0.18 + 0.30 * s;
    const auto stilt = 1.0 - corbelH;
    auto chain = Chain{vm::vec2d{-1.0, 0.0}};
    appendSegment(chain, vm::vec2d{-1.0, stilt}, perTurn >= 720 ? size_t{24} : size_t{1});
    // Concave quarter-ellipse corbel sweeping inward and upward from (-1, stilt) to (-1 + wS, 1.0)
    for (size_t i = 1; i <= segs; ++i)
    {
      const auto phi = HalfPi * double(i) / double(segs);
      const auto x = -1.0 + wS * std::sin(phi);
      const auto y = stilt + corbelH * (1.0 - std::cos(phi));
      chain.emplace_back(x, y);
    }
    chain.back() = vm::vec2d{-1.0 + wS, 1.0};
    appendSegment(chain, vm::vec2d{0.0, 1.0}, perTurn >= 720 ? size_t{24} : size_t{1});
    return chain;
  }

  const auto hS = 0.12 + 0.26 * s;
  const auto stilt = 0.35 * hS;
  const auto ry = hS - stilt;

  auto chain = Chain{vm::vec2d{-1.0, 0.0}};
  appendSegment(chain, vm::vec2d{-1.0, stilt}, perTurn >= 720 ? size_t{12} : size_t{1});
  for (size_t i = 1; i <= segs; ++i)
  {
    const auto a = Pi - HalfPi * double(i) / double(segs);
    chain.emplace_back(-1.0 + wS + wS * std::cos(a), stilt + ry * std::sin(a));
  }
  chain.back() = vm::vec2d{-1.0 + wS, hS};

  const auto head = normalizeUnitHalf(base);
  for (size_t i = 0; i < head.size(); ++i)
  {
    const auto mapped =
      vm::vec2d{(1.0 - wS) * head[i].x(), hS + (1.0 - hS) * head[i].y()};
    if (distance2(chain.back(), mapped) > 1e-9)
    {
      chain.push_back(mapped);
    }
  }
  chain.back() = vm::vec2d{0.0, 1.0};
  return chain;
}

// Stretches a unit half profile over the given half-width and height and mirrors it into
// a full chain from the left foot over the apex to the right foot.
Chain fitProfile(
  const Chain& half,
  const double cx,
  const double vMin,
  const double halfWidth,
  const double height)
{
  const auto h = half.back().y();
  const auto map = [&](const vm::vec2d& p, const double sign) {
    return vm::vec2d{cx + sign * halfWidth * p.x(), vMin + height * p.y() / h};
  };

  auto chain = Chain{};
  chain.reserve(half.size() * 2);
  for (const auto& p : half)
  {
    chain.push_back(map(p, 1.0));
  }
  chain.front() = withY(chain.front(), vMin);
  chain.back() = withX(chain.back(), cx);

  for (size_t i = half.size() - 1; i > 0; --i)
  {
    chain.push_back(map(half[i - 1], -1.0));
  }
  chain.back() = withY(chain.back(), vMin);
  return chain;
}

/*
 * Applies asymmetric left/right springing elevation (rampant) to a fitted chain,
 * extending a vertical jamb leg down to vMin on the raised side so both feet ground
 * cleanly on box.min.y().
 */
Chain applyRampant(
  const Chain& sym,
  const double cx,
  const double vMin,
  const double halfWidth,
  const double height,
  const double leftLift,
  const double rightLift)
{
  if (leftLift <= 1e-6 && rightLift <= 1e-6)
  {
    return sym;
  }
  if (sym.size() < 2 || height <= 1e-9 || halfWidth <= 1e-9)
  {
    return sym;
  }

  const auto minX = cx - halfWidth;
  const auto span = 2.0 * halfWidth;

  auto result = Chain{};
  result.reserve(sym.size() + 2);
  if (leftLift > 1e-6)
  {
    result.emplace_back(sym.front().x(), vMin);
  }
  for (const auto& p : sym)
  {
    const auto tx = std::clamp((p.x() - minX) / span, 0.0, 1.0);
    const auto yn = std::clamp((p.y() - vMin) / height, 0.0, 1.0);
    const auto baseY = vMin + (1.0 - tx) * leftLift + tx * rightLift;
    const auto y = baseY + (vMin + height - baseY) * yn;
    result.emplace_back(p.x(), std::clamp(y, vMin, vMin + height));
  }
  if (rightLift > 1e-6)
  {
    result.emplace_back(sym.back().x(), vMin);
  }
  result.front() = withY(result.front(), vMin);
  result.back() = withY(result.back(), vMin);
  return result;
}

// A chain together with the angle of each of its points about the decomposition centre;
// the angles fall strictly from the first point to the last.
struct AngledChain
{
  Chain points;
  std::vector<double> angles;
};

// Drops the points that lie closer than half a unit to the point before them. The ends
// and the given protected point are kept and win over a neighbour that is not protected.
AngledChain cleanChain(
  const AngledChain& chain, const std::optional<vm::vec2d> protectedPoint = std::nullopt)
{
  const auto n = chain.points.size();
  if (n < 2)
  {
    return chain;
  }

  auto result = AngledChain{};
  auto keptProtected = std::vector<bool>{};
  for (size_t i = 0; i < n; ++i)
  {
    const auto& p = chain.points[i];
    const auto isProtected = i == 0 || i == n - 1 || protectedPoint == p;

    if (!result.points.empty() && distance2(result.points.back(), p) < MinEdge)
    {
      if (!isProtected)
      {
        continue;
      }
      while (!result.points.empty() && !keptProtected.back()
             && distance2(result.points.back(), p) < MinEdge)
      {
        result.points.pop_back();
        result.angles.pop_back();
        keptProtected.pop_back();
      }
    }

    result.points.push_back(p);
    result.angles.push_back(chain.angles[i]);
    keptProtected.push_back(isProtected);
  }
  return result;
}

// Measures the angles of an arch chain about the middle of its springing line, keeping
// only points whose angle falls strictly (a guard against curves that turn back).
AngledChain angledArchChain(const Chain& chain, const vm::vec2d& center)
{
  auto result = AngledChain{};
  const auto n = chain.size();
  for (size_t i = 0; i < n; ++i)
  {
    const auto& p = chain[i];
    const auto angle =
      i == 0       ? Pi
      : i == n - 1 ? 0.0
                   : std::atan2(std::max(0.0, p.y() - center.y()), p.x() - center.x());

    if (i > 0 && i < n - 1)
    {
      if (angle >= result.angles.back() - AngleEpsilon || angle <= AngleEpsilon)
      {
        continue;
      }
    }
    result.points.push_back(p);
    result.angles.push_back(angle);
  }
  return result;
}

AngledChain pointChain(const vm::vec2d& point)
{
  return AngledChain{{point}, {0.0}};
}

// The point where the ray from center at the given angle meets the segment a-b.
vm::vec2d rayHit(
  const vm::vec2d& center, const double angle, const vm::vec2d& a, const vm::vec2d& b)
{
  const auto dir = vm::vec2d{std::cos(angle), std::sin(angle)};
  const auto den = cross2(dir, b - a);
  if (std::abs(den) < 1e-15)
  {
    return a;
  }
  const auto s = std::clamp(-cross2(dir, a - center) / den, 0.0, 1.0);
  return a + (b - a) * s;
}

vm::vec2d evalChainAtAngle(
  const AngledChain& chain, const vm::vec2d& center, const double angle)
{
  if (chain.points.size() == 1)
  {
    return chain.points.front();
  }
  if (angle >= chain.angles.front() - AngleEpsilon)
  {
    return chain.points.front();
  }
  if (angle <= chain.angles.back() + AngleEpsilon)
  {
    return chain.points.back();
  }
  for (size_t k = 0; k + 1 < chain.points.size(); ++k)
  {
    if (std::abs(chain.angles[k] - angle) <= AngleEpsilon)
    {
      return chain.points[k];
    }
    if (chain.angles[k] > angle && angle > chain.angles[k + 1])
    {
      return rayHit(center, angle, chain.points[k], chain.points[k + 1]);
    }
  }
  return chain.points.back();
}

// Extracts the sub-chain covering [aStart, aEnd] (with aStart > aEnd).
AngledChain sliceAngledChain(
  const AngledChain& chain,
  const vm::vec2d& center,
  const double aStart,
  const double aEnd)
{
  if (chain.points.size() == 1)
  {
    return chain;
  }

  auto result = AngledChain{};
  result.points.push_back(evalChainAtAngle(chain, center, aStart));
  result.angles.push_back(aStart);

  for (size_t k = 0; k < chain.points.size(); ++k)
  {
    if (chain.angles[k] < aStart - AngleEpsilon && chain.angles[k] > aEnd + AngleEpsilon)
    {
      result.points.push_back(chain.points[k]);
      result.angles.push_back(chain.angles[k]);
    }
  }

  result.points.push_back(evalChainAtAngle(chain, center, aEnd));
  result.angles.push_back(aEnd);
  return cleanChain(result);
}

enum class End
{
  Vertex,
  Free,
  Fixed,
};

struct Rung
{
  vm::vec2d inner;
  vm::vec2d outer;
  End innerEnd;
  End outerEnd;
};

std::vector<Rung> makeRungs(
  const AngledChain& inner, const AngledChain& outer, const vm::vec2d& center)
{
  auto rungs = std::vector<Rung>{};

  if (inner.points.size() == 1)
  {
    for (const auto& o : outer.points)
    {
      rungs.push_back({inner.points.front(), o, End::Vertex, End::Vertex});
    }
    return rungs;
  }

  const auto nI = inner.points.size();
  const auto nO = outer.points.size();
  size_t i = 0;
  size_t o = 0;
  while (i < nI && o < nO)
  {
    const auto ai = inner.angles[i];
    const auto ao = outer.angles[o];
    if (
      std::abs(ai - ao) <= AngleEpsilon || (i == 0 && o == 0)
      || (i == nI - 1 && o == nO - 1))
    {
      rungs.push_back({inner.points[i], outer.points[o], End::Vertex, End::Vertex});
      ++i;
      ++o;
    }
    else if (ai > ao)
    {
      rungs.push_back(
        {inner.points[i],
         rayHit(center, ai, outer.points[o - 1], outer.points[o]),
         End::Vertex,
         End::Free});
      ++i;
    }
    else
    {
      rungs.push_back(
        {rayHit(center, ao, inner.points[i - 1], inner.points[i]),
         outer.points[o],
         End::Free,
         End::Vertex});
      ++o;
    }
  }
  return rungs;
}

std::vector<Rung> tidyRungs(
  std::vector<Rung> rungs, const vm::vec2d& center, const bool keepOuterOnRay = false)
{
  const auto collapse = [&](Rung& r) {
    const auto d = distance2(r.inner, r.outer);
    if (d < 1e-9)
    {
      r.inner = r.outer;
      r.innerEnd = End::Vertex;
      r.outerEnd = End::Vertex;
    }
    else if (d < MinEdge || vm::length(r.inner - center) > vm::length(r.outer - center))
    {
      r.inner = r.outer;
      r.innerEnd = End::Fixed;
      r.outerEnd = End::Fixed;
    }
  };

  const auto join = [](vm::vec2d& pPos, End& pEnd, vm::vec2d& rPos, End& rEnd) {
    if (rEnd == End::Free && pEnd != End::Fixed)
    {
      rPos = pPos;
      rEnd = pEnd;
      return true;
    }
    if (pEnd == End::Free && rEnd == End::Vertex)
    {
      pPos = rPos;
      pEnd = rEnd;
      return true;
    }
    return false;
  };

  for (auto& r : rungs)
  {
    collapse(r);
  }

  auto result = std::vector<Rung>{};
  for (auto r : rungs)
  {
    if (result.empty())
    {
      result.push_back(r);
      continue;
    }

    auto& p = result.back();
    const auto closeInner = distance2(p.inner, r.inner) < MinEdge;
    const auto closeOuter = distance2(p.outer, r.outer) < MinEdge;
    const auto joinedInner =
      closeInner && join(p.inner, p.innerEnd, r.inner, r.innerEnd);
    const auto joinedOuter =
      (!keepOuterOnRay || joinedInner) && closeOuter
      && join(p.outer, p.outerEnd, r.outer, r.outerEnd);

    if (joinedInner && joinedOuter)
    {
      continue;
    }
    result.push_back(r);
  }

  for (auto& r : result)
  {
    collapse(r);
  }
  return result;
}

double signedArea(const Polygon& polygon)
{
  auto area = 0.0;
  for (size_t i = 0; i < polygon.size(); ++i)
  {
    area += cross2(polygon[i], polygon[(i + 1) % polygon.size()]);
  }
  return area / 2.0;
}

double triangleArea(const vm::vec2d& a, const vm::vec2d& b, const vm::vec2d& c)
{
  return std::abs(cross2(b - a, c - a)) / 2.0;
}

Polygon cleanPolygon(Polygon polygon)
{
  auto changed = true;
  while (changed && polygon.size() >= 3)
  {
    changed = false;
    for (size_t i = 0; i < polygon.size() && polygon.size() >= 3; ++i)
    {
      const auto n = polygon.size();
      const auto& prev = polygon[(i + n - 1) % n];
      const auto& cur = polygon[i];
      const auto& next = polygon[(i + 1) % n];
      const auto e1 = cur - prev;
      const auto e2 = next - cur;
      const auto l1 = vm::length(e1);
      const auto l2 = vm::length(e2);
      if (l1 < 1e-9 || l2 < 1e-9 || std::abs(cross2(e1, e2)) <= 1e-9 * l1 * l2)
      {
        polygon.erase(polygon.begin() + std::ptrdiff_t(i));
        changed = true;
        break;
      }
    }
  }
  if (polygon.size() < 3)
  {
    return {};
  }
  return polygon;
}

bool isConvex(const Polygon& polygon)
{
  const auto n = polygon.size();
  for (size_t i = 0; i < n; ++i)
  {
    const auto e1 = polygon[(i + 1) % n] - polygon[i];
    const auto e2 = polygon[(i + 2) % n] - polygon[(i + 1) % n];
    if (cross2(e1, e2) < -1e-9 * vm::length(e1) * vm::length(e2))
    {
      return false;
    }
  }
  return true;
}

double minEdgeLength(const Polygon& polygon)
{
  auto result = std::numeric_limits<double>::max();
  for (size_t i = 0; i < polygon.size(); ++i)
  {
    result = std::min(result, distance2(polygon[i], polygon[(i + 1) % polygon.size()]));
  }
  return result;
}

double polygonThickness(const Polygon& polygon)
{
  auto result = std::numeric_limits<double>::max();
  const auto n = polygon.size();
  for (size_t i = 0; i < n; ++i)
  {
    const auto& a = polygon[i];
    const auto edge = polygon[(i + 1) % n] - a;
    const auto length = vm::length(edge);
    if (length < 1e-12)
    {
      continue;
    }
    auto width = 0.0;
    for (const auto& p : polygon)
    {
      width = std::max(width, std::abs(cross2(edge, p - a)) / length);
    }
    result = std::min(result, width);
  }
  return result;
}

std::optional<Polygon> mergeConvex(const Polygon& a, const Polygon& b)
{
  const auto na = a.size();
  const auto nb = b.size();
  for (size_t i = 0; i < na; ++i)
  {
    const auto& u = a[i];
    const auto& v = a[(i + 1) % na];
    for (size_t j = 0; j < nb; ++j)
    {
      if (b[j] == v && b[(j + 1) % nb] == u)
      {
        auto merged = Polygon{};
        for (size_t k = 0; k < na; ++k)
        {
          merged.push_back(a[(i + 1 + k) % na]);
        }
        for (size_t k = 2; k < nb; ++k)
        {
          merged.push_back(b[(j + k) % nb]);
        }
        merged = cleanPolygon(std::move(merged));
        if (merged.size() >= 3 && isConvex(merged) && signedArea(merged) > 0.0)
        {
          return merged;
        }
        return std::nullopt;
      }
    }
  }
  return std::nullopt;
}

Polygon removeShortEdges(Polygon polygon)
{
  polygon = cleanPolygon(std::move(polygon));
  while (polygon.size() >= 3)
  {
    const auto n = polygon.size();
    auto shortest = std::numeric_limits<double>::max();
    auto shortestIndex = size_t{0};
    for (size_t i = 0; i < n; ++i)
    {
      const auto length = distance2(polygon[i], polygon[(i + 1) % n]);
      if (length < shortest)
      {
        shortest = length;
        shortestIndex = i;
      }
    }
    if (shortest >= MinEdge - 1e-9)
    {
      break;
    }

    const auto i = shortestIndex;
    const auto j = (i + 1) % n;
    const auto lossI = triangleArea(polygon[(i + n - 1) % n], polygon[i], polygon[j]);
    const auto lossJ = triangleArea(polygon[i], polygon[j], polygon[(j + 1) % n]);
    polygon.erase(polygon.begin() + std::ptrdiff_t(lossI <= lossJ ? i : j));
    polygon = cleanPolygon(std::move(polygon));
  }
  return polygon;
}

std::optional<Polygon> finalizeSinglePiece(Polygon piece, size_t& dropped)
{
  if (signedArea(piece) < 0.0)
  {
    std::reverse(piece.begin(), piece.end());
  }
  piece = cleanPolygon(std::move(piece));
  if (piece.size() < 3)
  {
    return std::nullopt;
  }
  piece = removeShortEdges(std::move(piece));
  if (
    piece.size() < 3 || !isConvex(piece) || signedArea(piece) <= 0.0
    || polygonThickness(piece) < MinEdge)
  {
    ++dropped;
    return std::nullopt;
  }
  return piece;
}

std::vector<Polygon> finishPieces(std::vector<Polygon> pieces, size_t& dropped)
{
  constexpr size_t MaxMergedVertices = 16;

  auto merged = std::vector<Polygon>{};
  for (size_t i = 0; i < pieces.size(); ++i)
  {
    auto& piece = pieces[i];
    if (!merged.empty())
    {
      if (auto m = mergeConvex(merged.back(), piece))
      {
        const auto isolatedSliver =
          polygonThickness(piece) < MinEdge
          && (i + 1 == pieces.size() || !mergeConvex(piece, pieces[i + 1]));
        if (
          m->size() <= MaxMergedVertices || polygonThickness(merged.back()) < MinEdge
          || isolatedSliver)
        {
          merged.back() = std::move(*m);
          continue;
        }
      }
    }
    merged.push_back(std::move(piece));
  }

  auto result = std::vector<Polygon>{};
  for (auto& piece : merged)
  {
    piece = cleanPolygon(std::move(piece));
    if (piece.size() < 3)
    {
      continue;
    }
    piece = removeShortEdges(std::move(piece));
    if (piece.size() < 3 || signedArea(piece) <= 0.0 || polygonThickness(piece) < MinEdge)
    {
      ++dropped;
      continue;
    }
    result.push_back(std::move(piece));
  }
  return result;
}

Polygon simplifyForBrush(Polygon polygon, const double depth)
{
  if (polygon.size() < 3)
  {
    return {};
  }
  if (signedArea(polygon) < 0.0)
  {
    std::reverse(polygon.begin(), polygon.end());
  }

  auto bounds = vm::bbox2d{polygon.front(), polygon.front()};
  for (const auto& p : polygon)
  {
    bounds = vm::merge(bounds, p);
  }
  const auto maxExtent = std::max({bounds.size().x(), bounds.size().y(), depth});
  const auto hullTol =
    std::max(vm::constants<double>::point_status_epsilon(), maxExtent / 100000.0);
  const auto chordTol = 4.0 * hullTol;
  const auto thinTol = std::max(MinEdge, 1.5 * hullTol);

  if (depth < thinTol - 1e-9)
  {
    return {};
  }

  constexpr double ShallowTurnCos = 0.7071067811865475;

  for (auto changed = true; changed && polygon.size() >= 3;)
  {
    changed = false;

    while (polygon.size() >= 3)
    {
      const auto n = polygon.size();
      auto minDist = std::numeric_limits<double>::max();
      auto minIndex = size_t{0};
      auto found = false;

      for (size_t i = 0; i < n; ++i)
      {
        const auto& prev = polygon[(i + n - 1) % n];
        const auto& cur = polygon[i];
        const auto& next = polygon[(i + 1) % n];
        const auto e1 = cur - prev;
        const auto e2 = next - cur;
        const auto l1 = vm::length(e1);
        const auto l2 = vm::length(e2);
        const auto chord = next - prev;
        const auto base = vm::length(chord);

        if (
          l1 < 1e-9 || l2 < 1e-9 || base < 1e-9
          || std::abs(cross2(e1, e2)) <= 1e-9 * l1 * l2)
        {
          minDist = 0.0;
          minIndex = i;
          found = true;
          break;
        }

        const auto dot12 = vm::dot(e1, e2);
        if (n <= 3 || dot12 <= 0.0)
        {
          continue;
        }

        const auto dist = std::abs(cross2(chord, cur - prev)) / base;
        const auto cornerTol = dot12 > ShallowTurnCos * l1 * l2 ? chordTol : hullTol;
        if (dist >= cornerTol)
        {
          continue;
        }

        auto otherSide = 0.0;
        for (size_t k = 0; k < n; ++k)
        {
          if (k != i)
          {
            otherSide = std::max(otherSide, cross2(chord, polygon[k] - prev) / base);
          }
        }
        if (dist < 0.5 * otherSide && dist < minDist)
        {
          minDist = dist;
          minIndex = i;
          found = true;
        }
      }

      if (!found)
      {
        break;
      }
      polygon.erase(polygon.begin() + std::ptrdiff_t(minIndex));
      changed = true;
    }

    if (polygon.size() >= 3 && minEdgeLength(polygon) < MinEdge - 1e-9)
    {
      const auto before = polygon.size();
      polygon = removeShortEdges(std::move(polygon));
      if (polygon.size() < before)
      {
        changed = true;
      }
    }
  }

  if (
    polygon.size() < 3 || signedArea(polygon) <= 0.0
    || minEdgeLength(polygon) < MinEdge - 1e-9 || polygonThickness(polygon) < thinTol)
  {
    return {};
  }
  return polygon;
}

std::vector<Polygon> radialPieces(
  const AngledChain& inner,
  const AngledChain& outer,
  const vm::vec2d& center,
  size_t& dropped,
  const bool keepOuterOnRay = false)
{
  if (outer.points.size() < 2 || inner.points.empty())
  {
    return {};
  }

  const auto rungs = tidyRungs(makeRungs(inner, outer, center), center, keepOuterOnRay);

  auto pieces = std::vector<Polygon>{};
  for (size_t k = 0; k + 1 < rungs.size(); ++k)
  {
    auto polygon = cleanPolygon(
      {rungs[k].inner, rungs[k + 1].inner, rungs[k + 1].outer, rungs[k].outer});
    if (polygon.size() < 3 || signedArea(polygon) <= 1e-9)
    {
      continue;
    }

    if (isConvex(polygon))
    {
      pieces.push_back(std::move(polygon));
      continue;
    }

    const auto n = polygon.size();
    for (size_t r = 0; r < n; ++r)
    {
      const auto e1 = polygon[r] - polygon[(r + n - 1) % n];
      const auto e2 = polygon[(r + 1) % n] - polygon[r];
      if (cross2(e1, e2) < 0.0)
      {
        for (size_t t = 1; t + 1 < n; ++t)
        {
          auto triangle =
            Polygon{polygon[r], polygon[(r + t) % n], polygon[(r + t + 1) % n]};
          if (signedArea(triangle) > 1e-9)
          {
            pieces.push_back(std::move(triangle));
          }
        }
        break;
      }
    }
  }

  return finishPieces(std::move(pieces), dropped);
}

Chain snapToBox(Chain chain, const vm::bbox2d& box)
{
  for (size_t i = 1; i + 1 < chain.size(); ++i)
  {
    auto p = chain[i];
    if (box.max.y() - p.y() < MinEdge)
    {
      p = withY(p, box.max.y());
    }
    if (p.x() - box.min.x() < MinEdge)
    {
      p = withX(p, box.min.x());
    }
    if (box.max.x() - p.x() < MinEdge)
    {
      p = withX(p, box.max.x());
    }
    chain[i] = p;
  }
  return chain;
}

Chain snapClosedToBox(Chain chain, const vm::bbox2d& box)
{
  for (auto& p : chain)
  {
    if (p.x() - box.min.x() < MinEdge)
    {
      p = withX(p, box.min.x());
    }
    else if (box.max.x() - p.x() < MinEdge)
    {
      p = withX(p, box.max.x());
    }
    if (p.y() - box.min.y() < MinEdge)
    {
      p = withY(p, box.min.y());
    }
    else if (box.max.y() - p.y() < MinEdge)
    {
      p = withY(p, box.max.y());
    }
  }
  return chain;
}

Chain boxChain(const vm::bbox2d& box)
{
  return {
    box.min,
    vm::vec2d{box.min.x(), box.max.y()},
    box.max,
    vm::vec2d{box.max.x(), box.min.y()},
  };
}

struct ChainWalker
{
  const Chain& chain;
  std::vector<double> lengths;

  explicit ChainWalker(const Chain& c)
    : chain{c}
  {
    lengths.push_back(0.0);
    for (size_t i = 1; i < chain.size(); ++i)
    {
      lengths.push_back(lengths.back() + distance2(chain[i - 1], chain[i]));
    }
  }

  double length() const { return lengths.back(); }

  vm::vec2d at(const double s) const
  {
    if (s <= 0.0)
    {
      return chain.front();
    }
    if (s >= length())
    {
      return chain.back();
    }
    const auto it = std::upper_bound(lengths.begin(), lengths.end(), s);
    const auto i = size_t(std::distance(lengths.begin(), it));
    const auto segment = lengths[i] - lengths[i - 1];
    const auto t = segment > 0.0 ? (s - lengths[i - 1]) / segment : 0.0;
    return chain[i - 1] + (chain[i] - chain[i - 1]) * t;
  }
};

Chain scallop(
  const Chain& base,
  const vm::vec2d& center,
  const size_t lobes,
  const double depthShare,
  const size_t perTurn,
  const bool clampEndsToCenterY = true)
{
  const auto walker = ChainWalker{base};
  const auto lobeLength = walker.length() / double(lobes);
  const auto half = lobeLength / 2.0;
  const auto depth = std::clamp(depthShare, 0.0, 1.0) * half;
  const auto segments =
    std::min(std::clamp(perTurn / 4, size_t{3}, size_t{16}), size_t(lobeLength / 1.5));

  if (lobes < 2 || depth < 1.0 || segments < 2)
  {
    return {};
  }

  const auto radius = (half * half + depth * depth) / (2.0 * depth);
  const auto maxAngle = std::asin(std::min(1.0, half / radius));

  auto chain = Chain{};
  for (size_t i = 0; i < lobes; ++i)
  {
    for (size_t j = i == 0 ? 0 : 1; j <= segments; ++j)
    {
      const auto angle = -maxAngle + 2.0 * maxAngle * double(j) / double(segments);
      const auto x = radius * std::sin(angle);
      const auto s = double(i) * lobeLength + half + x;
      const auto p = walker.at(s);
      const auto r = vm::length(center - p);
      const auto delta = std::clamp(radius - radius * std::cos(angle), 0.0, r - 1.0);
      chain.push_back(r > 0.0 ? p + (center - p) * (delta / r) : p);
    }
  }
  if (clampEndsToCenterY)
  {
    chain.front() = withY(chain.front(), center.y());
    chain.back() = withY(chain.back(), center.y());
  }
  else
  {
    chain.front() = base.front();
    chain.back() = base.back();
  }
  return chain;
}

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

Chain buildUnitHalf(const ArchProfile& profile, const size_t perTurn)
{
  const auto closingDeg =
    (profile.shoulders > 1e-6 || std::abs(profile.rampant) > 1e-6)
      ? 0.0
      : std::clamp(profile.closing, 0.0, 60.0);
  const auto sharpness = std::clamp(profile.sharpness, 0.5, 4.0);
  const auto flatness = std::clamp(profile.flatness, 0.0, 100.0) / 100.0;

  auto half = Chain{};
  switch (profile.baseCurve)
  {
  case ArchBaseCurve::Round:
    if (closingDeg > 1e-6 && profile.batteredJambs)
    {
      half = batteredHorseshoeHalf(radians(closingDeg), perTurn);
    }
    else
    {
      half = pointedHalf(
        1.0, std::min(radians(closingDeg), maxClosingAngle(1.0)), perTurn);
    }
    break;
  case ArchBaseCurve::Flat:
    half = flatUnitHalf(perTurn);
    break;
  case ArchBaseCurve::Segmental:
    half = segmentalHalf(flatness, perTurn);
    break;
  case ArchBaseCurve::Basket:
    half = basketHalf(flatness, perTurn);
    break;
  case ArchBaseCurve::Pointed: {
    const auto pointedRadius = 2.0 * sharpness;
    if (closingDeg > 1e-6)
    {
      half = pointedHalf(
        pointedRadius,
        std::min(radians(closingDeg), maxClosingAngle(pointedRadius)),
        perTurn);
    }
    else if (flatness > 1e-3)
    {
      half = pointedSegmentalHalf(sharpness, flatness, perTurn);
    }
    else
    {
      half = pointedHalf(pointedRadius, 0.0, perTurn);
    }
    break;
  }
  case ArchBaseCurve::Tudor:
    half = tudorHalf(flatness, perTurn);
    break;
  case ArchBaseCurve::Parabolic:
    half = parabolicHalf(perTurn);
    break;
  case ArchBaseCurve::Triangular:
    half = triangularHalf(perTurn);
    break;
  case ArchBaseCurve::Inflexed:
    half = inflexedHalf(perTurn);
    break;
  case ArchBaseCurve::Keyhole:
  case ArchBaseCurve::MoonGate:
  case ArchBaseCurve::FlaredLintel:
    half = pointedHalf(1.0, 0.0, perTurn);
    break;
  }

  // Composable curve modifiers
  if (profile.keel > 1e-6)
  {
    half = keelHalf(radians(closingDeg), profile.keel / 100.0, perTurn);
  }
  if (profile.ogee > 1e-6)
  {
    const auto og = std::clamp(profile.ogee, 0.0, 100.0) / 100.0;
    const auto shoulder = radians(25.0 + 55.0 * og);
    const auto tipShare =
      profile.baseCurve == ArchBaseCurve::Tudor
        ? std::clamp(0.35 + 0.30 * og - 0.20 * flatness, 0.15, 0.85)
        : std::clamp(0.25 + 0.40 * og, 0.15, 0.85);
    auto swell = radians(closingDeg);
    while (swell > 0.0 && onionFootX(swell, shoulder, tipShare) > -0.25)
    {
      swell = std::max(0.0, swell - radians(1.0));
    }
    half = ogeeHalf(swell, shoulder, tipShare, perTurn);
  }
  else if (profile.ogee < -1e-6)
  {
    half = reverseOgeeHalf(-profile.ogee / 100.0, perTurn);
  }

  const bool flatForDraping =
    profile.baseCurve == ArchBaseCurve::Flat && profile.keel <= 1e-6
    && std::abs(profile.ogee) <= 1e-6;
  if (profile.draping > 1e-6)
  {
    half = applyDraping(
      half, flatForDraping, profile.draping / 100.0, profile.drapeSteps, perTurn);
  }
  if (profile.shoulders > 1e-6)
  {
    half = applyShoulders(
      half,
      flatForDraping && profile.draping <= 1e-6,
      profile.shoulders / 100.0,
      perTurn);
  }

  return half;
}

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

struct ArchAxes
{
  size_t tunnel;
  size_t span;
  size_t vertical;
};

ArchAxes archAxes(const vm::axis::type axis)
{
  switch (axis)
  {
  case vm::axis::x:
    return {vm::axis::x, vm::axis::y, vm::axis::z};
  case vm::axis::y:
    return {vm::axis::y, vm::axis::x, vm::axis::z};
  default: // vm::axis::z
    return {vm::axis::z, vm::axis::x, vm::axis::y};
  }
}

vm::vec3d archPoint(const ArchAxes& axes, const vm::vec2d& p, const double w)
{
  auto result = vm::vec3d{};
  result[axes.span] = p.x();
  result[axes.vertical] = p.y();
  result[axes.tunnel] = w;
  return result;
}

constexpr auto AllArchPresets = std::array{
  ArchPreset::RoundSemicircular,
  ArchPreset::RoundFlat,
  ArchPreset::RoundSegmental,
  ArchPreset::RoundThreeCentered,
  ArchPreset::RoundPseudoThreeCentered,
  ArchPreset::RoundFlorentine,
  ArchPreset::RoundParabolic,
  ArchPreset::RoundRampant,
  ArchPreset::RoundTriangular,
  ArchPreset::RoundShouldered,
  ArchPreset::ArabicRoundedHorseshoe,
  ArchPreset::ArabicRegularHorseshoe,
  ArchPreset::ArabicPointedHorseshoe,
  ArchPreset::ArabicKeyhole,
  ArchPreset::ArabicKeel,
  ArchPreset::ArabicMultifoil,
  ArchPreset::ArabicCinquefoil,
  ArchPreset::GothicPointed,
  ArchPreset::GothicAcute,
  ArchPreset::GothicDepressed,
  ArchPreset::GothicPointedSegmental,
  ArchPreset::GothicTudor,
  ArchPreset::GothicPseudoFourCentered,
  ArchPreset::GothicOgee,
  ArchPreset::GothicOgeeFourCentered,
  ArchPreset::GothicReverseOgee,
  ArchPreset::GothicInflexed,
  ArchPreset::GothicDraped,
  ArchPreset::GothicSteppedDraped,
  ArchPreset::GothicRoundTrefoil,
  ArchPreset::GothicPointedTrefoil,
  ArchPreset::GothicPointedCinquefoil,
  ArchPreset::OrientalArch,
  ArchPreset::OrientalOnion,
  ArchPreset::OrientalCusped,
  ArchPreset::OrientalMoonGate,
  ArchPreset::OrientalFlaredLintel,
};

} // namespace

std::span<const ArchPreset> allArchPresets()
{
  return AllArchPresets;
}

std::string_view archPresetDisplayName(const ArchPreset preset)
{
  switch (preset)
  {
  case ArchPreset::RoundSemicircular:
    return "Round: Semicircular";
  case ArchPreset::RoundFlat:
    return "Round: Flat";
  case ArchPreset::RoundSegmental:
    return "Round: Segmental";
  case ArchPreset::RoundThreeCentered:
    return "Round: Three-Centered (Basket)";
  case ArchPreset::RoundPseudoThreeCentered:
    return "Round: Pseudo Three-Centered";
  case ArchPreset::RoundFlorentine:
    return "Round: Florentine";
  case ArchPreset::RoundParabolic:
    return "Round: Parabolic";
  case ArchPreset::RoundRampant:
    return "Round: Rampant";
  case ArchPreset::RoundTriangular:
    return "Round: Triangular";
  case ArchPreset::RoundShouldered:
    return "Round: Shouldered";
  case ArchPreset::ArabicRoundedHorseshoe:
    return "Arabic: Horseshoe (Rounded)";
  case ArchPreset::ArabicRegularHorseshoe:
    return "Arabic: Regular Horseshoe";
  case ArchPreset::ArabicPointedHorseshoe:
    return "Arabic: Pointed Horseshoe";
  case ArchPreset::ArabicKeyhole:
    return "Arabic: Keyhole";
  case ArchPreset::ArabicKeel:
    return "Arabic: Keel";
  case ArchPreset::ArabicMultifoil:
    return "Arabic: Multifoil";
  case ArchPreset::ArabicCinquefoil:
    return "Arabic: Cinquefoil";
  case ArchPreset::GothicPointed:
    return "Gothic: Pointed (Equilateral)";
  case ArchPreset::GothicAcute:
    return "Gothic: Acute (Lancet)";
  case ArchPreset::GothicDepressed:
    return "Gothic: Depressed (Drop)";
  case ArchPreset::GothicPointedSegmental:
    return "Gothic: Pointed Segmental";
  case ArchPreset::GothicTudor:
    return "Gothic: Four-Centered (Tudor)";
  case ArchPreset::GothicPseudoFourCentered:
    return "Gothic: Pseudo Four-Centered";
  case ArchPreset::GothicOgee:
    return "Gothic: Ogee (Three-Centered)";
  case ArchPreset::GothicOgeeFourCentered:
    return "Gothic: Ogee (Four-Centered)";
  case ArchPreset::GothicReverseOgee:
    return "Gothic: Reverse Ogee";
  case ArchPreset::GothicInflexed:
    return "Gothic: Inflexed";
  case ArchPreset::GothicDraped:
    return "Gothic: Draped";
  case ArchPreset::GothicSteppedDraped:
    return "Gothic: Stepped Draped";
  case ArchPreset::GothicRoundTrefoil:
    return "Gothic: Round Trefoil";
  case ArchPreset::GothicPointedTrefoil:
    return "Gothic: Pointed Trefoil";
  case ArchPreset::GothicPointedCinquefoil:
    return "Gothic: Pointed Cinquefoil";
  case ArchPreset::OrientalArch:
    return "Oriental: Arch";
  case ArchPreset::OrientalOnion:
    return "Oriental: Onion";
  case ArchPreset::OrientalCusped:
    return "Oriental: Cusped";
  case ArchPreset::OrientalMoonGate:
    return "Oriental: Moon Gate";
  case ArchPreset::OrientalFlaredLintel:
    return "Oriental: Flared Lintel";
  }
  return "Round: Semicircular";
}

ArchProfile makeArchPresetProfile(const ArchPreset preset)
{
  auto profile = ArchProfile{};
  profile.preset = preset;

  switch (preset)
  {
  case ArchPreset::RoundSemicircular:
    profile.baseCurve = ArchBaseCurve::Round;
    break;
  case ArchPreset::RoundFlat:
    profile.baseCurve = ArchBaseCurve::Flat;
    break;
  case ArchPreset::RoundSegmental:
    profile.baseCurve = ArchBaseCurve::Segmental;
    profile.flatness = 60.0;
    break;
  case ArchPreset::RoundThreeCentered:
    profile.baseCurve = ArchBaseCurve::Basket;
    profile.flatness = 25.0;
    break;
  case ArchPreset::RoundPseudoThreeCentered:
    profile.baseCurve = ArchBaseCurve::Basket;
    profile.flatness = 85.0;
    break;
  case ArchPreset::RoundFlorentine:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.florentine = 60.0;
    break;
  case ArchPreset::RoundParabolic:
    profile.baseCurve = ArchBaseCurve::Parabolic;
    break;
  case ArchPreset::RoundRampant:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.rampant = 35.0;
    break;
  case ArchPreset::RoundTriangular:
    profile.baseCurve = ArchBaseCurve::Triangular;
    break;
  case ArchPreset::RoundShouldered:
    profile.baseCurve = ArchBaseCurve::Flat;
    profile.shoulders = 55.0;
    break;
  case ArchPreset::ArabicRoundedHorseshoe:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.closing = 35.0;
    profile.batteredJambs = false;
    break;
  case ArchPreset::ArabicRegularHorseshoe:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.closing = 35.0;
    profile.batteredJambs = true;
    break;
  case ArchPreset::ArabicPointedHorseshoe:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.closing = 30.0;
    profile.sharpness = 1.25;
    profile.flatness = 0.0;
    break;
  case ArchPreset::ArabicKeyhole:
    profile.baseCurve = ArchBaseCurve::Keyhole;
    profile.closing = 45.0;
    break;
  case ArchPreset::ArabicKeel:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.keel = 75.0;
    break;
  case ArchPreset::ArabicMultifoil:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.lobes = 7;
    profile.lobeDepth = 65.0;
    break;
  case ArchPreset::ArabicCinquefoil:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.lobes = 5;
    profile.lobeDepth = 65.0;
    break;
  case ArchPreset::GothicPointed:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.sharpness = 1.0;
    profile.flatness = 0.0;
    break;
  case ArchPreset::GothicAcute:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.sharpness = 2.0;
    profile.flatness = 0.0;
    break;
  case ArchPreset::GothicDepressed:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.sharpness = 0.65;
    profile.flatness = 0.0;
    break;
  case ArchPreset::GothicPointedSegmental:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.sharpness = 1.2;
    profile.flatness = 55.0;
    break;
  case ArchPreset::GothicTudor:
    profile.baseCurve = ArchBaseCurve::Tudor;
    profile.flatness = 35.0;
    break;
  case ArchPreset::GothicPseudoFourCentered:
    profile.baseCurve = ArchBaseCurve::Tudor;
    profile.flatness = 90.0;
    break;
  case ArchPreset::GothicOgee:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.ogee = 65.0;
    profile.flatness = 25.0;
    break;
  case ArchPreset::GothicOgeeFourCentered:
    profile.baseCurve = ArchBaseCurve::Tudor;
    profile.ogee = 75.0;
    profile.flatness = 55.0;
    break;
  case ArchPreset::GothicReverseOgee:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.ogee = -65.0;
    break;
  case ArchPreset::GothicInflexed:
    profile.baseCurve = ArchBaseCurve::Inflexed;
    break;
  case ArchPreset::GothicDraped:
    profile.baseCurve = ArchBaseCurve::Flat;
    profile.draping = 65.0;
    profile.drapeSteps = 1;
    break;
  case ArchPreset::GothicSteppedDraped:
    profile.baseCurve = ArchBaseCurve::Flat;
    profile.draping = 65.0;
    profile.drapeSteps = 2;
    break;
  case ArchPreset::GothicRoundTrefoil:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.lobes = 3;
    profile.lobeDepth = 65.0;
    break;
  case ArchPreset::GothicPointedTrefoil:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.sharpness = 1.0;
    profile.flatness = 0.0;
    profile.lobes = 3;
    profile.lobeDepth = 65.0;
    break;
  case ArchPreset::GothicPointedCinquefoil:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.sharpness = 1.0;
    profile.flatness = 0.0;
    profile.lobes = 5;
    profile.lobeDepth = 65.0;
    break;
  case ArchPreset::OrientalArch:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.keel = 65.0;
    profile.closing = 15.0;
    profile.flatness = 0.0;
    break;
  case ArchPreset::OrientalOnion:
    profile.baseCurve = ArchBaseCurve::Round;
    profile.ogee = 75.0;
    profile.closing = 35.0;
    break;
  case ArchPreset::OrientalCusped:
    profile.baseCurve = ArchBaseCurve::Pointed;
    profile.sharpness = 1.0;
    profile.flatness = 0.0;
    profile.lobes = 9;
    profile.lobeDepth = 50.0;
    break;
  case ArchPreset::OrientalMoonGate:
    profile.baseCurve = ArchBaseCurve::MoonGate;
    profile.sillHeight = 0.0;
    break;
  case ArchPreset::OrientalFlaredLintel:
    profile.baseCurve = ArchBaseCurve::FlaredLintel;
    profile.flareHeight = 16.0;
    profile.flareLength = 48.0;
    break;
  }

  return profile;
}

bool archProfileUsesLegacyRoundFastPath(const ArchProfile& profile)
{
  return profile.baseCurve == ArchBaseCurve::Round && profile.lobes < 3
         && std::abs(profile.shoulders) <= 1e-6 && std::abs(profile.draping) <= 1e-6
         && std::abs(profile.keel) <= 1e-6 && std::abs(profile.ogee) <= 1e-6
         && !profile.keystone && std::abs(profile.closing) <= 1e-6
         && std::abs(profile.rampant) <= 1e-6 && std::abs(profile.florentine) <= 1e-6;
}

bool archProfileUsesSpandrel(const ArchProfile& profile)
{
  return profile.baseCurve != ArchBaseCurve::FlaredLintel;
}

bool archProfileUsesThickness(const ArchProfile&)
{
  return true;
}

bool archProfileUsesClosing(const ArchProfile& profile)
{
  if (
    profile.baseCurve == ArchBaseCurve::MoonGate
    || profile.baseCurve == ArchBaseCurve::FlaredLintel)
  {
    return false;
  }
  if (profile.shoulders > 1e-6 || std::abs(profile.rampant) > 1e-6)
  {
    return false;
  }
  if (profile.ogee < -1e-6)
  {
    return false;
  }
  return profile.baseCurve == ArchBaseCurve::Round
         || profile.baseCurve == ArchBaseCurve::Pointed
         || profile.baseCurve == ArchBaseCurve::Keyhole || profile.keel > 1e-6
         || profile.ogee > 1e-6;
}

bool archProfileUsesBatteredJambs(const ArchProfile& profile)
{
  return profile.baseCurve == ArchBaseCurve::Round && profile.closing > 1e-6
         && profile.keel <= 1e-6 && std::abs(profile.ogee) <= 1e-6
         && profile.shoulders <= 1e-6 && std::abs(profile.rampant) <= 1e-6;
}

bool archProfileUsesSharpness(const ArchProfile& profile)
{
  return profile.baseCurve == ArchBaseCurve::Pointed && profile.keel <= 1e-6
         && std::abs(profile.ogee) <= 1e-6;
}

bool archProfileUsesFlatness(const ArchProfile& profile)
{
  if (profile.keel > 1e-6 || profile.ogee < -1e-6)
  {
    return false;
  }
  if (profile.ogee > 1e-6)
  {
    return profile.baseCurve == ArchBaseCurve::Tudor;
  }
  return profile.baseCurve == ArchBaseCurve::Segmental
         || profile.baseCurve == ArchBaseCurve::Basket
         || profile.baseCurve == ArchBaseCurve::Tudor
         || (profile.baseCurve == ArchBaseCurve::Pointed && profile.closing <= 1e-6);
}

size_t archSegmentsPerTurn(const CircleShape& circleShape)
{
  return std::visit(
    kdl::overload(
      [](const EdgeAlignedCircle& c) { return std::max(size_t{3}, c.numSides); },
      [](const VertexAlignedCircle& c) { return std::max(size_t{3}, c.numSides); },
      [](const ScalableCircle& c) {
        return size_t{12} << std::min(c.precision, size_t{3});
      }),
    circleShape);
}

ArchShapePieces makeArchShapePieces(
  const vm::bbox2d& box,
  const double thickness,
  const size_t segmentsPerTurn,
  const bool spandrel,
  const ArchProfile& profile)
{
  // The bounds are often degenerate mid-drag; emit nothing rather than erroring.
  if (box.size().x() < 1.0 || box.size().y() < 1.0)
  {
    return {};
  }

  const auto perTurn = std::clamp(segmentsPerTurn, size_t{3}, size_t{256});
  switch (profile.baseCurve)
  {
  case ArchBaseCurve::MoonGate:
    return moonGatePieces(box, thickness, perTurn, spandrel, profile);
  case ArchBaseCurve::FlaredLintel:
    return lintelPieces(box, thickness, perTurn, profile);
  case ArchBaseCurve::Keyhole:
    return keyholePieces(box, thickness, perTurn, spandrel, profile);
  case ArchBaseCurve::Flat:
    if (flatUsesSplayedVoussoirs(profile))
    {
      return flatArchPieces(box, thickness, perTurn, spandrel, profile);
    }
    break;
  case ArchBaseCurve::Round:
  case ArchBaseCurve::Segmental:
  case ArchBaseCurve::Basket:
  case ArchBaseCurve::Pointed:
  case ArchBaseCurve::Tudor:
  case ArchBaseCurve::Parabolic:
  case ArchBaseCurve::Triangular:
  case ArchBaseCurve::Inflexed:
    break;
  }
  return bandPieces(box, thickness, perTurn, spandrel, profile);
}

std::vector<std::vector<vm::vec3d>> makeArchShapeBrushPoints(
  const vm::bbox3d& bounds,
  const double thickness,
  const CircleShape& circleShape,
  const vm::axis::type axis,
  const bool spandrel,
  const ArchProfile& profile,
  size_t* dropped)
{
  const auto axes = archAxes(axis);
  const auto wMin = bounds.min[axes.tunnel];
  const auto wMax = bounds.max[axes.tunnel];
  const auto depth = wMax - wMin;
  if (depth < MinEdge)
  {
    if (dropped)
    {
      *dropped = 0u;
    }
    return {};
  }

  const auto box = vm::bbox2d{
    {bounds.min[axes.span], bounds.min[axes.vertical]},
    {bounds.max[axes.span], bounds.max[axes.vertical]}};
  const auto pieces = makeArchShapePieces(
    box, thickness, archSegmentsPerTurn(circleShape), spandrel, profile);

  auto result = std::vector<std::vector<vm::vec3d>>{};
  auto droppedCount = pieces.dropped;
  const auto extrude = [&](const auto& polygons) {
    for (const auto& rawPolygon : polygons)
    {
      const auto polygon = simplifyForBrush(rawPolygon, depth);
      if (polygon.empty())
      {
        ++droppedCount;
        continue;
      }
      auto points = std::vector<vm::vec3d>{};
      points.reserve(polygon.size() * 2);
      for (const auto& p : polygon)
      {
        points.push_back(archPoint(axes, p, wMin));
        points.push_back(archPoint(axes, p, wMax));
      }
      result.push_back(std::move(points));
    }
  };
  extrude(pieces.arch);
  extrude(pieces.spandrel);
  if (dropped)
  {
    *dropped = droppedCount;
  }
  return result;
}

Result<std::vector<Brush>> createArchShapeBrushes(
  const BrushBuilder& builder,
  const vm::bbox3d& bounds,
  const double thickness,
  const CircleShape& circleShape,
  const vm::axis::type axis,
  const bool spandrel,
  const ArchProfile& profile,
  const std::string& materialName,
  size_t* dropped)
{
  auto brushes = std::vector<Brush>{};
  for (const auto& points : makeArchShapeBrushPoints(
         bounds, thickness, circleShape, axis, spandrel, profile, dropped))
  {
    if (auto brush = builder.createBrush(points, materialName); brush.is_success())
    {
      brushes.push_back(std::move(brush.value()));
    }
    else if (dropped)
    {
      ++(*dropped);
    }
  }
  return Result<std::vector<Brush>>{std::move(brushes)};
}

} // namespace tb::mdl
