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

#include "base/Result.h"
#include "el/Forward.h" // IWYU pragma: keep
#include "el/Value.h"
#include "mdl/CompilationProfile.h"

#include "kd/reflection_decl.h"

#include <cstddef>
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tb::mdl
{
struct GameInfo;

inline constexpr int MinDmapMaxSurfaceVerts = 3;
inline constexpr int MaxDmapMaxSurfaceVerts = 65535;
inline constexpr size_t EngineCommandLineWordLimit = 64u;

enum class DmapRunner
{
  Rbdmap,
  InEngine,
};

std::ostream& operator<<(std::ostream& lhs, DmapRunner rhs);

enum class DmapLightCarveMode
{
  LightCarve,
  NoLightCarve,
};

std::ostream& operator<<(std::ostream& lhs, DmapLightCarveMode rhs);

enum class DmapAasMode
{
  NoAas,
  AasTypes,
};

std::ostream& operator<<(std::ostream& lhs, DmapAasMode rhs);

enum class DmapAcousticMode
{
  NoAcoustic,
  NoAcousticBake,
  AcousticFast,
};

std::ostream& operator<<(std::ostream& lhs, DmapAcousticMode rhs);

struct DmapOptions
{
  bool enabled = true;
  DmapRunner runner = DmapRunner::Rbdmap;

  bool useLightCarveMode = false;
  DmapLightCarveMode lightCarveMode = DmapLightCarveMode::LightCarve;

  bool useAasMode = false;
  DmapAasMode aasMode = DmapAasMode::NoAas;
  std::string aasTypes = {};

  bool useAcousticMode = false;
  DmapAcousticMode acousticMode = DmapAcousticMode::NoAcousticBake;

  bool useBlockSize = false;
  int blockSizeX = 1024;
  int blockSizeY = 1024;
  int blockSizeZ = 1024;

  bool useChunkGrid = false;
  int chunkGrid = 512;

  bool useMaxSurfaceVerts = false;
  int maxSurfaceVerts = 65535;

  bool noMerge = false;
  bool noFlood = false;
  bool noOpt = false;
  bool noCurves = false;
  bool noModels = false;
  bool noClipSides = false;
  bool noCarve = false;
  bool noTjunc = false;
  bool noCm = false;
  bool altSplit = false;
  bool glView = false;
  bool obj = false;
  bool asciiTree = false;
  bool verbose = false;
  bool verboseEntities = false;
  bool draw = false;

  bool phaseTimes = true;
  bool acousticVerbose = false;
  bool acousticDump = false;

  std::string extraSwitches = {};

  kdl_reflect_decl(
    DmapOptions,
    enabled,
    runner,
    useLightCarveMode,
    lightCarveMode,
    useAasMode,
    aasMode,
    aasTypes,
    useAcousticMode,
    acousticMode,
    useBlockSize,
    blockSizeX,
    blockSizeY,
    blockSizeZ,
    useChunkGrid,
    chunkGrid,
    useMaxSurfaceVerts,
    maxSurfaceVerts,
    noMerge,
    noFlood,
    noOpt,
    noCurves,
    noModels,
    noClipSides,
    noCarve,
    noTjunc,
    noCm,
    altSplit,
    glView,
    obj,
    asciiTree,
    verbose,
    verboseEntities,
    draw,
    phaseTimes,
    acousticVerbose,
    acousticDump,
    extraSwitches);
};

enum class AasCommand
{
  RunAasRbdmap,
  RunAasInEngine,
  RunReachInEngine,
  RouterMapRbdmap,
};

std::ostream& operator<<(std::ostream& lhs, AasCommand rhs);

enum class AasTypeFilterMode
{
  SingleType,
  MultipleTypes,
};

std::ostream& operator<<(std::ostream& lhs, AasTypeFilterMode rhs);

struct AasOptions
{
  bool enabled = false;
  AasCommand command = AasCommand::RunAasRbdmap;

  bool useTypeFilter = false;
  AasTypeFilterMode typeFilterMode = AasTypeFilterMode::SingleType;
  std::string aasTypes = {};

  bool routerBake = true;
  bool usePatches = false;
  bool writeBrushMap = false;
  bool playerFlood = false;
  bool noOptimize = false;

  std::string extraSwitches = {};

  kdl_reflect_decl(
    AasOptions,
    enabled,
    command,
    useTypeFilter,
    typeFilterMode,
    aasTypes,
    routerBake,
    usePatches,
    writeBrushMap,
    playerFlood,
    noOptimize,
    extraSwitches);
};

struct AcousticsOptions
{
  bool enabled = false;
  bool fast = false;

  kdl_reflect_decl(AcousticsOptions, enabled, fast);
};

enum class LightGridBackend
{
  Capture,
  Rays,
};

std::ostream& operator<<(std::ostream& lhs, LightGridBackend rhs);

enum class LightGridProjection
{
  Harmonics,
  ExactSh,
};

std::ostream& operator<<(std::ostream& lhs, LightGridProjection rhs);

enum class LightGridRayBackFaces
{
  WorldBackFaces,
  AllBackFaces,
};

std::ostream& operator<<(std::ostream& lhs, LightGridRayBackFaces rhs);

struct LightGridBakeOptions
{
  bool enabled = false;

  bool useBackend = false;
  LightGridBackend backend = LightGridBackend::Capture;

  bool useProjection = false;
  LightGridProjection projection = LightGridProjection::Harmonics;

  bool useLimit = false;
  int limit = 1000;

  bool useBounce = false;
  int bounce = 3;

  bool useBounceGain = false;
  double bounceGain = 1.0;

  bool useDirGain = false;
  double dirGain = 1.5;

  bool useGrid = false;
  int gridX = 64;
  int gridY = 64;
  int gridZ = 128;

  bool useThreads = false;
  int threads = 4;

  bool exactHalf = false;
  bool fastReadback = false;
  bool exactStream = false;

  // Ray-only options (applied only when useBackend && backend == LightGridBackend::Rays)
  bool useRayFace = false;
  int rayFace = 64;

  bool useRaySub = false;
  int raySub = 4;

  bool rayBounceBc6h = false;
  bool rayNoShortcut = false;
  bool rayNoFilter = false;
  bool rayNoSky = false;
  bool noLightSets = false;

  bool useLightSetWindow = false;
  double lightSetWindow = 0.5;

  bool raySeeClosedPortals = false;
  bool rayNearZero = false;
  bool rayValid = false;

  bool useRayBackFaces = false;
  LightGridRayBackFaces rayBackFaces = LightGridRayBackFaces::WorldBackFaces;

  bool useRayBatch = false;
  int rayBatch = 64;

  bool useRayLights = false;
  std::string rayLights = {};

  std::string extraSwitches = {};

  kdl_reflect_decl(
    LightGridBakeOptions,
    enabled,
    useBackend,
    backend,
    useProjection,
    projection,
    useLimit,
    limit,
    useBounce,
    bounce,
    useBounceGain,
    bounceGain,
    useDirGain,
    dirGain,
    useGrid,
    gridX,
    gridY,
    gridZ,
    useThreads,
    threads,
    exactHalf,
    fastReadback,
    exactStream,
    useRayFace,
    rayFace,
    useRaySub,
    raySub,
    rayBounceBc6h,
    rayNoShortcut,
    rayNoFilter,
    rayNoSky,
    noLightSets,
    useLightSetWindow,
    lightSetWindow,
    raySeeClosedPortals,
    rayNearZero,
    rayValid,
    useRayBackFaces,
    rayBackFaces,
    useRayBatch,
    rayBatch,
    useRayLights,
    rayLights,
    extraSwitches);
};

struct EnvProbeBakeOptions
{
  bool enabled = false;
  bool useThreads = false;
  int threads = 4;
  bool noBounce = false;
  std::string extraSwitches = {};

  kdl_reflect_decl(EnvProbeBakeOptions, enabled, useThreads, threads, noBounce, extraSwitches);
};

enum class LaunchMapCommand
{
  DevMap,
  Map,
};

std::ostream& operator<<(std::ostream& lhs, LaunchMapCommand rhs);

struct LaunchOptions
{
  bool enabled = true;
  bool loadMap = true;
  LaunchMapCommand mapCommand = LaunchMapCommand::DevMap;
  bool testExportAtCamera = false;
  bool runLightingBakesInLaunchSession = false;
  std::string engineProfileId = {};
  std::string extraSwitches = {};

  kdl_reflect_decl(
    LaunchOptions,
    enabled,
    loadMap,
    mapCommand,
    testExportAtCamera,
    runLightingBakesInLaunchSession,
    engineProfileId,
    extraSwitches);
};

struct QuickCompileConfig
{
  DmapOptions dmap = {};
  AasOptions aas = {};
  AcousticsOptions acoustics = {};
  LightGridBakeOptions lightGrid = {};
  EnvProbeBakeOptions envProbes = {};
  LaunchOptions launch = {};

  kdl_reflect_decl(
    QuickCompileConfig, dmap, aas, acoustics, lightGrid, envProbes, launch);
};

struct QuickCompileLaunchCommand
{
  std::string engineProfileId;
  std::string fallbackToolSpec;
  std::string parameterSpec;

  kdl_reflect_decl(
    QuickCompileLaunchCommand, engineProfileId, fallbackToolSpec, parameterSpec);
};

struct QuickCompilePlan
{
  CompilationProfile profile;
  std::optional<QuickCompileLaunchCommand> launch;

  kdl_reflect_decl(QuickCompilePlan, profile, launch);
};

struct EngineCommandLineWordCount
{
  std::string stepName;
  size_t wordCount;

  kdl_reflect_decl(EngineCommandLineWordCount, stepName, wordCount);
};

std::string buildDmapParameters(
  const DmapOptions& options,
  bool forceNoAas,
  std::string_view mapArg,
  bool forceNoAcousticBake = false);

std::string buildAasParameters(const AasOptions& options, std::string_view mapArg);

std::string buildAcousticsParameters(
  const AcousticsOptions& options, std::string_view mapArg);

std::string buildLightGridBakeSwitches(const LightGridBakeOptions& options);

std::string buildEnvProbeBakeSwitches(const EnvProbeBakeOptions& options);

std::string buildLightingBakesParameters(
  const LightGridBakeOptions& lightGrid,
  const EnvProbeBakeOptions& envProbes,
  std::string_view mapArg);

std::string buildLaunchParameters(
  const QuickCompileConfig& config, std::string_view mapArg);

QuickCompilePlan buildQuickCompilePlan(
  const QuickCompileConfig& config, const GameInfo& gameInfo);

std::string sanitizeGameDirPath(std::string_view path);

std::string formatWindowsNativeArguments(const std::vector<std::string>& args);

size_t countEngineCommandLineWords(std::string_view commandLine);

std::vector<EngineCommandLineWordCount> findOverlongEngineCommandLines(
  const QuickCompileConfig& config,
  const el::VariableStore& variables,
  size_t maxWords = EngineCommandLineWordLimit);

el::Value toValue(const QuickCompileConfig& config);
Result<QuickCompileConfig> parseQuickCompileConfig(std::string_view str);

} // namespace tb::mdl
