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

#include "vm/scalar.h"
#include "vm/vec.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <ranges>

namespace tb::mdl
{
using namespace hotspot_detail;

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

} // namespace tb::mdl
