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

#include "HotspotFitter_local.h"

#include "base/Logger.h"
#include "gl/Material.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "mdl/BezierPatch.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"

#include "kd/string_compare.h"

#include "vm/scalar.h"
#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace tb::mdl
{
using namespace hotspot_detail;

namespace
{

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

} // namespace

namespace hotspot_detail
{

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
  double& rU, double& rV, const double maxStretch)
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

} // namespace hotspot_detail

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

} // namespace tb::mdl
