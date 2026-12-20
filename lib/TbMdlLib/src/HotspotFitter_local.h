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

#pragma once

#include "mdl/HotspotFitter.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace tb::mdl::hotspot_detail
{

inline constexpr double WallCosThreshold = 0.70710678118654752440; // cos(45 deg)
inline constexpr double DetectTexelTolerance = 1.0 / 16.0;

struct TurnedBounds
{
  double pUMin = 0.0;
  double pUMax = 0.0;
  double pVMin = 0.0;
  double pVMax = 0.0;
};

struct HotspotFitMetrics
{
  bool feasible = false;
  double quality = 0.0;
  double violation = 0.0;
};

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

struct IslandTexRect
{
  double x = 0.0;
  double y = 0.0;
  double width = 0.0;
  double height = 0.0;
};

struct PolygonAffineSolution
{
  Affine2d affine;
  HotspotFitMetrics metrics;
  int shift = 0;
  bool mirrored = false;
  bool valid = false;
};

struct PolygonChooseContext
{
  const std::vector<vm::vec2d>* facePoly2d = nullptr;
  std::function<std::optional<vm::vec2f>(const HotspotIsland&)> resolveLoadedSize;
  bool collapsedPolePatch = false;
};

std::pair<vm::vec3d, vm::vec3d> turnedAxes(
  const vm::vec3d& eU, const vm::vec3d& eV, int turn);

TurnedBounds turnedFrameBounds(const HotspotFaceFrame& b, int turn);

double safeDensity(const HotspotSheet& sheet);

double effectiveMaxStretch(const HotspotSheet& sheet);

HotspotFitMetrics evaluateRatiosMetrics(
  double rU, double rV, HotspotIslandKind kind, double maxStretch);

HotspotFitMetrics evaluateIslandMetrics(
  const HotspotIsland& island,
  double sheetDensity,
  double faceW,
  double faceH,
  int turn,
  double maxStretch);

bool isBetterMetrics(const HotspotFitMetrics& a, const HotspotFitMetrics& b);

void clampCoupledRatios(
  double& rU, double& rV, double maxStretch = HotspotMaxStretchRatio);

std::string resolveIslandMaterialName(
  const HotspotSheet& sheet, const HotspotIsland& island, const std::string& fallback);

const gl::Material* resolvePatchMaterialPtr(
  const BezierPatch& patch,
  const std::string& targetName,
  const gl::MaterialManager* materialManager);

std::pair<double, double> resolveIdealTexelScales(
  const HotspotSheet& sheet,
  const HotspotIsland& origIsland,
  double effW,
  double effH,
  double rectW,
  double rectH);

IslandTexRect resolveIslandTexRect(
  const HotspotSheet& sheet,
  const HotspotIsland& island,
  const vm::vec2f& loadedSize,
  Logger* logger);

const HotspotIsland* findIslandById(const HotspotSheet& sheet, uint32_t islandId);

const gl::Material* resolveMaterialPtr(
  const BrushFace& face,
  const std::string& targetName,
  const gl::MaterialManager* materialManager);

bool faceBelongsToSheet(const BrushFace& face, const HotspotSheet& sheet);

std::optional<HotspotFitChoice> chooseHotspotIslandInternal(
  const HotspotSheet& sheet,
  const std::string& sheetKey,
  const HotspotSessionState* sessionState,
  double faceW,
  double faceH,
  const vm::vec3d& faceCenter,
  const vm::vec3d& faceNormal,
  const HotspotFitOptions& options,
  const std::optional<uint32_t>& currentIslandId,
  bool& allRegionsDisabled,
  const PolygonChooseContext* polyCtx);

std::vector<vm::vec2d> resolveIslandTexPolygon(
  const HotspotSheet& sheet,
  const HotspotIsland& island,
  const vm::vec2f& loadedSize);

double polySignedArea2d(std::span<const vm::vec2d> poly);

bool isConvexPoly2d(std::span<const vm::vec2d> poly);

bool pointInPolyWithMargin2d(
  const vm::vec2d& pt, std::span<const vm::vec2d> poly, double margin);

std::vector<vm::vec2d> insetConvexPolygon2d(
  const std::vector<vm::vec2d>& poly, double insetPx);

std::array<vm::vec2d, 4> inscribedRotatedQuadInConvexPoly(
  std::span<const vm::vec2d> poly, double theta, double targetAspect);

IslandTexRect inscribedAxisRectInPoly(std::span<const vm::vec2d> poly);

std::vector<vm::vec2d> extractFacePolygon2d(
  const BrushFace& face, const HotspotFaceFrame& frame);

PolygonAffineSolution solveFacePolygonToIsland(
  const std::vector<vm::vec2d>& facePoly,
  const std::vector<vm::vec2d>& islandTexPolyIn,
  double idealScaleU,
  double idealScaleV,
  double maxStretch,
  bool allowMirror,
  const std::optional<int>& forceShift,
  bool randomRotation,
  uint64_t rotHash,
  const std::optional<bool>& forceMirror = std::nullopt);

} // namespace tb::mdl::hotspot_detail
