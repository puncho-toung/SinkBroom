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

#include "vm/vec.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <vector>

namespace tb::mdl
{
using namespace arch_detail;

namespace
{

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

} // namespace

namespace arch_detail
{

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

Chain scallop(
  const Chain& base,
  const vm::vec2d& center,
  const size_t lobes,
  const double depthShare,
  const size_t perTurn,
  const bool clampEndsToCenterY)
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

} // namespace arch_detail
} // namespace tb::mdl
