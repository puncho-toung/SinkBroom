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

#include "mdl/QuickCompileConfig.h"

#include "base/Error.h"
#include "base/Macros.h"
#include "el/EvaluationContext.h"
#include "el/Interpolate.h"
#include "el/ParseExpression.h"
#include "el/Types.h"
#include "el/Value.h"
#include "el/VariableStore.h"
#include "mdl/CompilationTask.h"
#include "mdl/Entity.h"
#include "mdl/EntityProperties.h"
#include "mdl/GameEngineProfile.h"
#include "mdl/GameInfo.h"

#include "kd/reflection_impl.h"
#include "kd/result.h"
#include "kd/string_compare.h"
#include "kd/string_format.h"
#include "kd/string_utils.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace tb::mdl
{
namespace
{

constexpr auto DefaultFsArgs =
  R"(+set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}")";
constexpr auto EngineInstanceArgs = "+set win_allowMultipleInstances 1";

bool isUnquotedEngineArgChar(const char c)
{
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
         || c == '_' || c == '-' || c == '/' || c == '\\' || c == ':' || c == '.';
}

bool needsWindowsArgQuoting(const std::string_view arg)
{
  if (arg.empty())
  {
    return true;
  }
  const auto first = static_cast<unsigned char>(arg.front());
  if (first <= ' ' || first == '"' || first == '\'')
  {
    return true;
  }
  for (size_t i = 1u; i < arg.size(); ++i)
  {
    if (!isUnquotedEngineArgChar(arg[i]))
    {
      return true;
    }
  }
  return false;
}

std::string quoteWindowsNativeArg(const std::string_view arg)
{
  if (!needsWindowsArgQuoting(arg))
  {
    return std::string{arg};
  }

  auto out = std::string{};
  out.reserve(arg.size() + 2u);
  out.push_back('"');
  auto backslashes = size_t{0};
  for (const char c : arg)
  {
    if (c == '\\')
    {
      ++backslashes;
    }
    else if (c == '"')
    {
      out.append(backslashes * 2u + 1u, '\\');
      out.push_back('"');
      backslashes = 0u;
    }
    else
    {
      if (backslashes > 0u)
      {
        out.append(backslashes, '\\');
        backslashes = 0u;
      }
      out.push_back(c);
    }
  }
  if (backslashes > 0u)
  {
    out.append(backslashes * 2u, '\\');
  }
  out.push_back('"');
  return out;
}

std::string_view dmapRunnerName(const DmapRunner value)
{
  switch (value)
  {
  case DmapRunner::Rbdmap:
    return "rbdmap";
  case DmapRunner::InEngine:
    return "inEngine";
    switchDefault();
  }
}

std::optional<DmapRunner> parseDmapRunner(const std::string_view name)
{
  if (kdl::ci::str_is_equal(name, "rbdmap"))
  {
    return DmapRunner::Rbdmap;
  }
  if (kdl::ci::str_is_equal(name, "inEngine"))
  {
    return DmapRunner::InEngine;
  }
  return std::nullopt;
}

std::string_view dmapLightCarveModeName(const DmapLightCarveMode value)
{
  switch (value)
  {
  case DmapLightCarveMode::LightCarve:
    return "lightCarve";
  case DmapLightCarveMode::NoLightCarve:
    return "noLightCarve";
    switchDefault();
  }
}

std::optional<DmapLightCarveMode> parseDmapLightCarveMode(const std::string_view name)
{
  if (kdl::ci::str_is_equal(name, "lightCarve"))
  {
    return DmapLightCarveMode::LightCarve;
  }
  if (kdl::ci::str_is_equal(name, "noLightCarve"))
  {
    return DmapLightCarveMode::NoLightCarve;
  }
  return std::nullopt;
}

std::string_view dmapAasModeName(const DmapAasMode value)
{
  switch (value)
  {
  case DmapAasMode::NoAas:
    return "noAAS";
  case DmapAasMode::AasTypes:
    return "aasTypes";
    switchDefault();
  }
}

std::optional<DmapAasMode> parseDmapAasMode(const std::string_view name)
{
  if (kdl::ci::str_is_equal(name, "noAAS"))
  {
    return DmapAasMode::NoAas;
  }
  if (kdl::ci::str_is_equal(name, "aasTypes"))
  {
    return DmapAasMode::AasTypes;
  }
  return std::nullopt;
}

std::string_view dmapAcousticModeName(const DmapAcousticMode value)
{
  switch (value)
  {
  case DmapAcousticMode::NoAcoustic:
    return "noAcoustic";
  case DmapAcousticMode::NoAcousticBake:
    return "noAcousticBake";
  case DmapAcousticMode::AcousticFast:
    return "acousticFast";
    switchDefault();
  }
}

std::optional<DmapAcousticMode> parseDmapAcousticMode(const std::string_view name)
{
  if (kdl::ci::str_is_equal(name, "noAcoustic"))
  {
    return DmapAcousticMode::NoAcoustic;
  }
  if (kdl::ci::str_is_equal(name, "noAcousticBake"))
  {
    return DmapAcousticMode::NoAcousticBake;
  }
  if (kdl::ci::str_is_equal(name, "acousticFast"))
  {
    return DmapAcousticMode::AcousticFast;
  }
  return std::nullopt;
}

std::string_view aasCommandName(const AasCommand value)
{
  switch (value)
  {
  case AasCommand::RunAasRbdmap:
    return "runAAS_rbdmap";
  case AasCommand::RunAasInEngine:
    return "runAAS_inEngine";
  case AasCommand::RunReachInEngine:
    return "runReach_inEngine";
  case AasCommand::RouterMapRbdmap:
    return "routerMap_rbdmap";
    switchDefault();
  }
}

std::optional<AasCommand> parseAasCommand(const std::string_view name)
{
  if (kdl::ci::str_is_equal(name, "runAAS_rbdmap"))
  {
    return AasCommand::RunAasRbdmap;
  }
  if (kdl::ci::str_is_equal(name, "runAAS_inEngine"))
  {
    return AasCommand::RunAasInEngine;
  }
  if (kdl::ci::str_is_equal(name, "runReach_inEngine"))
  {
    return AasCommand::RunReachInEngine;
  }
  if (kdl::ci::str_is_equal(name, "routerMap_rbdmap"))
  {
    return AasCommand::RouterMapRbdmap;
  }
  return std::nullopt;
}

std::string_view aasTypeFilterModeName(const AasTypeFilterMode value)
{
  switch (value)
  {
  case AasTypeFilterMode::SingleType:
    return "single";
  case AasTypeFilterMode::MultipleTypes:
    return "multiple";
    switchDefault();
  }
}

std::optional<AasTypeFilterMode> parseAasTypeFilterMode(const std::string_view name)
{
  if (kdl::ci::str_is_equal(name, "single"))
  {
    return AasTypeFilterMode::SingleType;
  }
  if (kdl::ci::str_is_equal(name, "multiple"))
  {
    return AasTypeFilterMode::MultipleTypes;
  }
  return std::nullopt;
}

std::string_view lightGridBackendName(const LightGridBackend value)
{
  switch (value)
  {
  case LightGridBackend::Capture:
    return "capture";
  case LightGridBackend::Rays:
    return "rays";
    switchDefault();
  }
}

std::optional<LightGridBackend> parseLightGridBackend(const std::string_view name)
{
  if (kdl::ci::str_is_equal(name, "capture"))
  {
    return LightGridBackend::Capture;
  }
  if (kdl::ci::str_is_equal(name, "rays"))
  {
    return LightGridBackend::Rays;
  }
  return std::nullopt;
}

std::string_view lightGridProjectionName(const LightGridProjection value)
{
  switch (value)
  {
  case LightGridProjection::Harmonics:
    return "harmonics";
  case LightGridProjection::ExactSh:
    return "exactSh";
    switchDefault();
  }
}

std::optional<LightGridProjection> parseLightGridProjection(const std::string_view name)
{
  if (kdl::ci::str_is_equal(name, "harmonics"))
  {
    return LightGridProjection::Harmonics;
  }
  if (kdl::ci::str_is_equal(name, "exactSh"))
  {
    return LightGridProjection::ExactSh;
  }
  return std::nullopt;
}

std::string_view lightGridRayBackFacesName(const LightGridRayBackFaces value)
{
  switch (value)
  {
  case LightGridRayBackFaces::WorldBackFaces:
    return "worldBackFaces";
  case LightGridRayBackFaces::AllBackFaces:
    return "allBackFaces";
    switchDefault();
  }
}

std::optional<LightGridRayBackFaces> parseLightGridRayBackFaces(
  const std::string_view name)
{
  if (kdl::ci::str_is_equal(name, "worldBackFaces"))
  {
    return LightGridRayBackFaces::WorldBackFaces;
  }
  if (kdl::ci::str_is_equal(name, "allBackFaces"))
  {
    return LightGridRayBackFaces::AllBackFaces;
  }
  return std::nullopt;
}

std::string_view launchMapCommandName(const LaunchMapCommand value)
{
  switch (value)
  {
  case LaunchMapCommand::DevMap:
    return "devmap";
  case LaunchMapCommand::Map:
    return "map";
    switchDefault();
  }
}

std::optional<LaunchMapCommand> parseLaunchMapCommand(const std::string_view name)
{
  if (kdl::ci::str_is_equal(name, "devmap"))
  {
    return LaunchMapCommand::DevMap;
  }
  if (kdl::ci::str_is_equal(name, "map"))
  {
    return LaunchMapCommand::Map;
  }
  return std::nullopt;
}

int sanitizeChunkGrid(const int value)
{
  switch (value)
  {
  case 0:
  case 128:
  case 256:
  case 512:
  case 1024:
    return value;
  default:
    return 512;
  }
}

int sanitizeRayFace(const int value)
{
  switch (value)
  {
  case 32:
  case 64:
  case 128:
  case 256:
    return value;
  default:
    return 64;
  }
}

std::string formatFloat(double value)
{
  if (std::abs(value) < 1e-9)
  {
    value = 0.0;
  }
  auto formatted = fmt::format("{:.4f}", value);
  while (!formatted.empty() && formatted.back() == '0')
  {
    formatted.pop_back();
  }
  if (!formatted.empty() && formatted.back() == '.')
  {
    formatted.pop_back();
  }
  return formatted.empty() ? std::string{"0"} : formatted;
}

std::string quoteArgIfNeeded(const std::string_view raw, const bool quoteIfVariable)
{
  auto trimmed = kdl::str_trim(raw);
  if (trimmed.size() >= 2 && trimmed.front() == '"' && trimmed.back() == '"')
  {
    trimmed = trimmed.substr(1, trimmed.size() - 2);
  }

  const auto hasVariable = quoteIfVariable && trimmed.find("${") != std::string::npos;
  const auto needsQuotes = trimmed.empty() || hasVariable
                           || trimmed.find_first_of(" \t\"") != std::string::npos
                           || needsWindowsArgQuoting(trimmed);
  if (!needsQuotes)
  {
    return trimmed;
  }

  auto result = std::string{};
  result.reserve(trimmed.size() + 2);
  result.push_back('"');
  auto backslashes = size_t{0};
  for (const char c : trimmed)
  {
    if (c == '\\')
    {
      ++backslashes;
      result.push_back(c);
    }
    else if (c == '"')
    {
      // kdl::cmd_parse_args treats '"' as escaped only when preceded by an odd number of
      // backslashes, without unescaping interior backslashes in emitted tokens.
      if (backslashes % 2 == 0)
      {
        result.push_back('\\');
      }
      result.push_back('"');
      backslashes = 0;
    }
    else
    {
      result.push_back(c);
      backslashes = 0;
    }
  }
  // An odd run of trailing backslashes would escape the closing '"' in kdl::cmd_parse_args.
  if (backslashes % 2 == 1)
  {
    result.push_back('\\');
  }
  result.push_back('"');
  return result;
}

void appendToken(std::vector<std::string>& parts, std::string token)
{
  if (!token.empty())
  {
    parts.push_back(std::move(token));
  }
}

void appendExtraSwitches(std::vector<std::string>& parts, const std::string_view extra)
{
  const auto trimmed = kdl::str_trim(extra);
  if (!trimmed.empty())
  {
    parts.push_back(trimmed);
  }
}

bool isRaysActive(const LightGridBakeOptions& options)
{
  return options.useBackend && options.backend == LightGridBackend::Rays;
}

template <typename T>
Error takeError(Result<T>&& result)
{
  return std::get<Error>(std::move(result).error());
}

Result<double> readFiniteDouble(
  const el::EvaluationContext& context, const el::Value& value, const std::string_view key)
{
  const auto num = value.numberValue(context);
  if (!std::isfinite(num))
  {
    return Error{fmt::format("Quick compile option '{}' must be finite", key)};
  }
  return num;
}

el::Value toDmapValue(const DmapOptions& o)
{
  return el::Value{el::MapType{
    {"enabled", el::Value{o.enabled}},
    {"runner", el::Value{std::string{dmapRunnerName(o.runner)}}},
    {"useLightCarveMode", el::Value{o.useLightCarveMode}},
    {"lightCarveMode", el::Value{std::string{dmapLightCarveModeName(o.lightCarveMode)}}},
    {"useAasMode", el::Value{o.useAasMode}},
    {"aasMode", el::Value{std::string{dmapAasModeName(o.aasMode)}}},
    {"aasTypes", el::Value{o.aasTypes}},
    {"useAcousticMode", el::Value{o.useAcousticMode}},
    {"acousticMode", el::Value{std::string{dmapAcousticModeName(o.acousticMode)}}},
    {"useBlockSize", el::Value{o.useBlockSize}},
    {"blockSizeX", el::Value{o.blockSizeX}},
    {"blockSizeY", el::Value{o.blockSizeY}},
    {"blockSizeZ", el::Value{o.blockSizeZ}},
    {"useChunkGrid", el::Value{o.useChunkGrid}},
    {"chunkGrid", el::Value{o.chunkGrid}},
    {"useMaxSurfaceVerts", el::Value{o.useMaxSurfaceVerts}},
    {"maxSurfaceVerts", el::Value{o.maxSurfaceVerts}},
    {"noMerge", el::Value{o.noMerge}},
    {"noFlood", el::Value{o.noFlood}},
    {"noOpt", el::Value{o.noOpt}},
    {"noCurves", el::Value{o.noCurves}},
    {"noModels", el::Value{o.noModels}},
    {"noClipSides", el::Value{o.noClipSides}},
    {"noCarve", el::Value{o.noCarve}},
    {"noTjunc", el::Value{o.noTjunc}},
    {"noCm", el::Value{o.noCm}},
    {"altSplit", el::Value{o.altSplit}},
    {"glView", el::Value{o.glView}},
    {"obj", el::Value{o.obj}},
    {"asciiTree", el::Value{o.asciiTree}},
    {"verbose", el::Value{o.verbose}},
    {"verboseEntities", el::Value{o.verboseEntities}},
    {"draw", el::Value{o.draw}},
    {"phaseTimes", el::Value{o.phaseTimes}},
    {"acousticVerbose", el::Value{o.acousticVerbose}},
    {"acousticDump", el::Value{o.acousticDump}},
    {"extraSwitches", el::Value{o.extraSwitches}},
  }};
}

el::Value toAasValue(const AasOptions& o)
{
  return el::Value{el::MapType{
    {"enabled", el::Value{o.enabled}},
    {"command", el::Value{std::string{aasCommandName(o.command)}}},
    {"useTypeFilter", el::Value{o.useTypeFilter}},
    {"typeFilterMode", el::Value{std::string{aasTypeFilterModeName(o.typeFilterMode)}}},
    {"aasTypes", el::Value{o.aasTypes}},
    {"routerBake", el::Value{o.routerBake}},
    {"usePatches", el::Value{o.usePatches}},
    {"writeBrushMap", el::Value{o.writeBrushMap}},
    {"playerFlood", el::Value{o.playerFlood}},
    {"noOptimize", el::Value{o.noOptimize}},
    {"extraSwitches", el::Value{o.extraSwitches}},
  }};
}

el::Value toAcousticsValue(const AcousticsOptions& o)
{
  return el::Value{el::MapType{
    {"enabled", el::Value{o.enabled}},
    {"fast", el::Value{o.fast}},
  }};
}

el::Value toLightGridValue(const LightGridBakeOptions& o)
{
  return el::Value{el::MapType{
    {"enabled", el::Value{o.enabled}},
    {"useBackend", el::Value{o.useBackend}},
    {"backend", el::Value{std::string{lightGridBackendName(o.backend)}}},
    {"useProjection", el::Value{o.useProjection}},
    {"projection", el::Value{std::string{lightGridProjectionName(o.projection)}}},
    {"useLimit", el::Value{o.useLimit}},
    {"limit", el::Value{o.limit}},
    {"useBounce", el::Value{o.useBounce}},
    {"bounce", el::Value{o.bounce}},
    {"useBounceGain", el::Value{o.useBounceGain}},
    {"bounceGain", el::Value{o.bounceGain}},
    {"useDirGain", el::Value{o.useDirGain}},
    {"dirGain", el::Value{o.dirGain}},
    {"useGrid", el::Value{o.useGrid}},
    {"gridX", el::Value{o.gridX}},
    {"gridY", el::Value{o.gridY}},
    {"gridZ", el::Value{o.gridZ}},
    {"useThreads", el::Value{o.useThreads}},
    {"threads", el::Value{o.threads}},
    {"exactHalf", el::Value{o.exactHalf}},
    {"fastReadback", el::Value{o.fastReadback}},
    {"exactStream", el::Value{o.exactStream}},
    {"useRayFace", el::Value{o.useRayFace}},
    {"rayFace", el::Value{o.rayFace}},
    {"useRaySub", el::Value{o.useRaySub}},
    {"raySub", el::Value{o.raySub}},
    {"rayBounceBc6h", el::Value{o.rayBounceBc6h}},
    {"rayNoShortcut", el::Value{o.rayNoShortcut}},
    {"rayNoFilter", el::Value{o.rayNoFilter}},
    {"rayNoSky", el::Value{o.rayNoSky}},
    {"noLightSets", el::Value{o.noLightSets}},
    {"useLightSetWindow", el::Value{o.useLightSetWindow}},
    {"lightSetWindow", el::Value{o.lightSetWindow}},
    {"raySeeClosedPortals", el::Value{o.raySeeClosedPortals}},
    {"rayNearZero", el::Value{o.rayNearZero}},
    {"rayValid", el::Value{o.rayValid}},
    {"useRayBackFaces", el::Value{o.useRayBackFaces}},
    {"rayBackFaces", el::Value{std::string{lightGridRayBackFacesName(o.rayBackFaces)}}},
    {"useRayBatch", el::Value{o.useRayBatch}},
    {"rayBatch", el::Value{o.rayBatch}},
    {"useRayLights", el::Value{o.useRayLights}},
    {"rayLights", el::Value{o.rayLights}},
    {"extraSwitches", el::Value{o.extraSwitches}},
  }};
}

el::Value toEnvProbesValue(const EnvProbeBakeOptions& o)
{
  return el::Value{el::MapType{
    {"enabled", el::Value{o.enabled}},
    {"useThreads", el::Value{o.useThreads}},
    {"threads", el::Value{o.threads}},
    {"noBounce", el::Value{o.noBounce}},
    {"extraSwitches", el::Value{o.extraSwitches}},
  }};
}

el::Value toLaunchValue(const LaunchOptions& o)
{
  return el::Value{el::MapType{
    {"enabled", el::Value{o.enabled}},
    {"loadMap", el::Value{o.loadMap}},
    {"mapCommand", el::Value{std::string{launchMapCommandName(o.mapCommand)}}},
    {"testExportAtCamera", el::Value{o.testExportAtCamera}},
    {"runLightingBakesInLaunchSession", el::Value{o.runLightingBakesInLaunchSession}},
    {"engineProfileId", el::Value{o.engineProfileId}},
    {"extraSwitches", el::Value{o.extraSwitches}},
  }};
}

Result<DmapOptions> parseDmapOptions(
  const el::EvaluationContext& context, const el::Value& value)
{
  if (!value.hasType(el::ValueType::Map))
  {
    return Error{"Quick compile config 'dmap' must be a map"};
  }

  auto o = DmapOptions{};
  const auto hasKey = [&](const std::string& key) { return value.contains(context, key); };
  const auto readBool = [&](const std::string& key, bool& dst) {
    if (hasKey(key))
    {
      dst = value.at(context, key).booleanValue(context);
    }
  };
  const auto readStr = [&](const std::string& key, std::string& dst) {
    if (hasKey(key))
    {
      dst = value.at(context, key).stringValue(context);
    }
  };

  readBool("enabled", o.enabled);
  if (hasKey("runner"))
  {
    const auto& str = value.at(context, "runner").stringValue(context);
    const auto parsed = parseDmapRunner(str);
    if (!parsed)
    {
      return Error{fmt::format("Unknown dmap runner '{}'", str)};
    }
    o.runner = *parsed;
  }

  readBool("useLightCarveMode", o.useLightCarveMode);
  if (hasKey("lightCarveMode"))
  {
    const auto& str = value.at(context, "lightCarveMode").stringValue(context);
    const auto parsed = parseDmapLightCarveMode(str);
    if (!parsed)
    {
      return Error{fmt::format("Unknown dmap lightCarveMode '{}'", str)};
    }
    o.lightCarveMode = *parsed;
  }

  readBool("useAasMode", o.useAasMode);
  if (hasKey("aasMode"))
  {
    const auto& str = value.at(context, "aasMode").stringValue(context);
    const auto parsed = parseDmapAasMode(str);
    if (!parsed)
    {
      return Error{fmt::format("Unknown dmap aasMode '{}'", str)};
    }
    o.aasMode = *parsed;
  }
  readStr("aasTypes", o.aasTypes);

  readBool("useAcousticMode", o.useAcousticMode);
  if (hasKey("acousticMode"))
  {
    const auto& str = value.at(context, "acousticMode").stringValue(context);
    const auto parsed = parseDmapAcousticMode(str);
    if (!parsed)
    {
      return Error{fmt::format("Unknown dmap acousticMode '{}'", str)};
    }
    o.acousticMode = *parsed;
  }

  readBool("useBlockSize", o.useBlockSize);
  if (hasKey("blockSizeX"))
  {
    o.blockSizeX =
      std::max(0, static_cast<int>(value.at(context, "blockSizeX").integerValue(context)));
  }
  if (hasKey("blockSizeY"))
  {
    o.blockSizeY =
      std::max(0, static_cast<int>(value.at(context, "blockSizeY").integerValue(context)));
  }
  if (hasKey("blockSizeZ"))
  {
    o.blockSizeZ =
      std::max(0, static_cast<int>(value.at(context, "blockSizeZ").integerValue(context)));
  }

  readBool("useChunkGrid", o.useChunkGrid);
  if (hasKey("chunkGrid"))
  {
    o.chunkGrid = sanitizeChunkGrid(
      static_cast<int>(value.at(context, "chunkGrid").integerValue(context)));
  }

  readBool("useMaxSurfaceVerts", o.useMaxSurfaceVerts);
  if (hasKey("maxSurfaceVerts"))
  {
    o.maxSurfaceVerts = static_cast<int>(std::clamp(
      value.at(context, "maxSurfaceVerts").integerValue(context),
      el::IntegerType{MinDmapMaxSurfaceVerts},
      el::IntegerType{MaxDmapMaxSurfaceVerts}));
  }

  readBool("noMerge", o.noMerge);
  readBool("noFlood", o.noFlood);
  readBool("noOpt", o.noOpt);
  readBool("noCurves", o.noCurves);
  readBool("noModels", o.noModels);
  readBool("noClipSides", o.noClipSides);
  readBool("noCarve", o.noCarve);
  readBool("noTjunc", o.noTjunc);
  readBool("noCm", o.noCm);
  readBool("altSplit", o.altSplit);
  readBool("glView", o.glView);
  readBool("obj", o.obj);
  readBool("asciiTree", o.asciiTree);
  readBool("verbose", o.verbose);
  readBool("verboseEntities", o.verboseEntities);
  readBool("draw", o.draw);

  readBool("phaseTimes", o.phaseTimes);
  readBool("acousticVerbose", o.acousticVerbose);
  readBool("acousticDump", o.acousticDump);

  readStr("extraSwitches", o.extraSwitches);

  return o;
}

Result<AasOptions> parseAasOptions(
  const el::EvaluationContext& context, const el::Value& value)
{
  if (!value.hasType(el::ValueType::Map))
  {
    return Error{"Quick compile config 'aas' must be a map"};
  }

  auto o = AasOptions{};
  const auto hasKey = [&](const std::string& key) { return value.contains(context, key); };
  const auto readBool = [&](const std::string& key, bool& dst) {
    if (hasKey(key))
    {
      dst = value.at(context, key).booleanValue(context);
    }
  };
  const auto readStr = [&](const std::string& key, std::string& dst) {
    if (hasKey(key))
    {
      dst = value.at(context, key).stringValue(context);
    }
  };

  readBool("enabled", o.enabled);
  if (hasKey("command"))
  {
    const auto& str = value.at(context, "command").stringValue(context);
    const auto parsed = parseAasCommand(str);
    if (!parsed)
    {
      return Error{fmt::format("Unknown AAS command '{}'", str)};
    }
    o.command = *parsed;
  }

  readBool("useTypeFilter", o.useTypeFilter);
  if (hasKey("typeFilterMode"))
  {
    const auto& str = value.at(context, "typeFilterMode").stringValue(context);
    const auto parsed = parseAasTypeFilterMode(str);
    if (!parsed)
    {
      return Error{fmt::format("Unknown AAS typeFilterMode '{}'", str)};
    }
    o.typeFilterMode = *parsed;
  }
  readStr("aasTypes", o.aasTypes);

  readBool("routerBake", o.routerBake);
  readBool("usePatches", o.usePatches);
  readBool("writeBrushMap", o.writeBrushMap);
  readBool("playerFlood", o.playerFlood);
  readBool("noOptimize", o.noOptimize);
  readStr("extraSwitches", o.extraSwitches);

  return o;
}

Result<AcousticsOptions> parseAcousticsOptions(
  const el::EvaluationContext& context, const el::Value& value)
{
  if (!value.hasType(el::ValueType::Map))
  {
    return Error{"Quick compile config 'acoustics' must be a map"};
  }

  auto o = AcousticsOptions{};
  if (value.contains(context, "enabled"))
  {
    o.enabled = value.at(context, "enabled").booleanValue(context);
  }
  if (value.contains(context, "fast"))
  {
    o.fast = value.at(context, "fast").booleanValue(context);
  }
  // Ignore any legacy "extraSwitches" field without error; bakeAcoustics accepts only
  // [fast] <map>.
  return o;
}

Result<LightGridBakeOptions> parseLightGridOptions(
  const el::EvaluationContext& context, const el::Value& value)
{
  if (!value.hasType(el::ValueType::Map))
  {
    return Error{"Quick compile config 'lightGrid' must be a map"};
  }

  auto o = LightGridBakeOptions{};
  const auto hasKey = [&](const std::string& key) { return value.contains(context, key); };
  const auto readBool = [&](const std::string& key, bool& dst) {
    if (hasKey(key))
    {
      dst = value.at(context, key).booleanValue(context);
    }
  };
  const auto readStr = [&](const std::string& key, std::string& dst) {
    if (hasKey(key))
    {
      dst = value.at(context, key).stringValue(context);
    }
  };

  readBool("enabled", o.enabled);

  readBool("useBackend", o.useBackend);
  if (hasKey("backend"))
  {
    const auto& str = value.at(context, "backend").stringValue(context);
    const auto parsed = parseLightGridBackend(str);
    if (!parsed)
    {
      return Error{fmt::format("Unknown lightGrid backend '{}'", str)};
    }
    o.backend = *parsed;
  }

  readBool("useProjection", o.useProjection);
  if (hasKey("projection"))
  {
    const auto& str = value.at(context, "projection").stringValue(context);
    const auto parsed = parseLightGridProjection(str);
    if (!parsed)
    {
      return Error{fmt::format("Unknown lightGrid projection '{}'", str)};
    }
    o.projection = *parsed;
  }

  readBool("useLimit", o.useLimit);
  if (hasKey("limit"))
  {
    o.limit =
      std::max(1000, static_cast<int>(value.at(context, "limit").integerValue(context)));
  }

  readBool("useBounce", o.useBounce);
  if (hasKey("bounce"))
  {
    o.bounce = std::clamp(
      static_cast<int>(value.at(context, "bounce").integerValue(context)), 1, 8);
  }

  readBool("useBounceGain", o.useBounceGain);
  if (hasKey("bounceGain"))
  {
    auto parsed = readFiniteDouble(context, value.at(context, "bounceGain"), "bounceGain");
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    o.bounceGain = std::max(0.0, parsed.value());
  }

  readBool("useDirGain", o.useDirGain);
  if (hasKey("dirGain"))
  {
    auto parsed = readFiniteDouble(context, value.at(context, "dirGain"), "dirGain");
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    o.dirGain = std::max(1.0, parsed.value());
  }

  readBool("useGrid", o.useGrid);
  if (hasKey("gridX"))
  {
    o.gridX =
      std::max(1, static_cast<int>(value.at(context, "gridX").integerValue(context)));
  }
  if (hasKey("gridY"))
  {
    o.gridY =
      std::max(1, static_cast<int>(value.at(context, "gridY").integerValue(context)));
  }
  if (hasKey("gridZ"))
  {
    o.gridZ =
      std::max(1, static_cast<int>(value.at(context, "gridZ").integerValue(context)));
  }

  readBool("useThreads", o.useThreads);
  if (hasKey("threads"))
  {
    o.threads =
      std::max(1, static_cast<int>(value.at(context, "threads").integerValue(context)));
  }

  readBool("exactHalf", o.exactHalf);
  readBool("fastReadback", o.fastReadback);
  readBool("exactStream", o.exactStream);

  readBool("useRayFace", o.useRayFace);
  if (hasKey("rayFace"))
  {
    o.rayFace = sanitizeRayFace(
      static_cast<int>(value.at(context, "rayFace").integerValue(context)));
  }

  readBool("useRaySub", o.useRaySub);
  if (hasKey("raySub"))
  {
    o.raySub = std::clamp(
      static_cast<int>(value.at(context, "raySub").integerValue(context)), 1, 8);
  }

  readBool("rayBounceBc6h", o.rayBounceBc6h);
  readBool("rayNoShortcut", o.rayNoShortcut);
  readBool("rayNoFilter", o.rayNoFilter);
  readBool("rayNoSky", o.rayNoSky);
  readBool("noLightSets", o.noLightSets);

  readBool("useLightSetWindow", o.useLightSetWindow);
  if (hasKey("lightSetWindow"))
  {
    auto parsed =
      readFiniteDouble(context, value.at(context, "lightSetWindow"), "lightSetWindow");
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    o.lightSetWindow = std::clamp(parsed.value(), 0.0, 1.0);
  }

  readBool("raySeeClosedPortals", o.raySeeClosedPortals);
  readBool("rayNearZero", o.rayNearZero);
  readBool("rayValid", o.rayValid);

  readBool("useRayBackFaces", o.useRayBackFaces);
  if (hasKey("rayBackFaces"))
  {
    const auto& str = value.at(context, "rayBackFaces").stringValue(context);
    const auto parsed = parseLightGridRayBackFaces(str);
    if (!parsed)
    {
      return Error{fmt::format("Unknown lightGrid rayBackFaces '{}'", str)};
    }
    o.rayBackFaces = *parsed;
  }

  readBool("useRayBatch", o.useRayBatch);
  if (hasKey("rayBatch"))
  {
    o.rayBatch =
      std::max(1, static_cast<int>(value.at(context, "rayBatch").integerValue(context)));
  }

  readBool("useRayLights", o.useRayLights);
  readStr("rayLights", o.rayLights);
  readStr("extraSwitches", o.extraSwitches);

  return o;
}

Result<EnvProbeBakeOptions> parseEnvProbeOptions(
  const el::EvaluationContext& context, const el::Value& value)
{
  if (!value.hasType(el::ValueType::Map))
  {
    return Error{"Quick compile config 'envProbes' must be a map"};
  }

  auto o = EnvProbeBakeOptions{};
  if (value.contains(context, "enabled"))
  {
    o.enabled = value.at(context, "enabled").booleanValue(context);
  }
  if (value.contains(context, "useThreads"))
  {
    o.useThreads = value.at(context, "useThreads").booleanValue(context);
  }
  if (value.contains(context, "threads"))
  {
    o.threads =
      std::max(1, static_cast<int>(value.at(context, "threads").integerValue(context)));
  }
  if (value.contains(context, "noBounce"))
  {
    o.noBounce = value.at(context, "noBounce").booleanValue(context);
  }
  if (value.contains(context, "extraSwitches"))
  {
    o.extraSwitches = value.at(context, "extraSwitches").stringValue(context);
  }
  return o;
}

Result<LaunchOptions> parseLaunchOptions(
  const el::EvaluationContext& context, const el::Value& value)
{
  if (!value.hasType(el::ValueType::Map))
  {
    return Error{"Quick compile config 'launch' must be a map"};
  }

  auto o = LaunchOptions{};
  if (value.contains(context, "enabled"))
  {
    o.enabled = value.at(context, "enabled").booleanValue(context);
  }
  if (value.contains(context, "loadMap"))
  {
    o.loadMap = value.at(context, "loadMap").booleanValue(context);
  }
  if (value.contains(context, "mapCommand"))
  {
    const auto& str = value.at(context, "mapCommand").stringValue(context);
    const auto parsed = parseLaunchMapCommand(str);
    if (!parsed)
    {
      return Error{fmt::format("Unknown launch mapCommand '{}'", str)};
    }
    o.mapCommand = *parsed;
  }
  if (value.contains(context, "testExportAtCamera"))
  {
    o.testExportAtCamera = value.at(context, "testExportAtCamera").booleanValue(context);
  }
  if (value.contains(context, "runLightingBakesInLaunchSession"))
  {
    o.runLightingBakesInLaunchSession =
      value.at(context, "runLightingBakesInLaunchSession").booleanValue(context);
  }
  if (value.contains(context, "engineProfileId"))
  {
    o.engineProfileId = value.at(context, "engineProfileId").stringValue(context);
  }
  if (value.contains(context, "extraSwitches"))
  {
    o.extraSwitches = value.at(context, "extraSwitches").stringValue(context);
  }
  return o;
}

Result<QuickCompileConfig> toQuickCompileConfig(
  el::EvaluationContext& context, const el::ExpressionNode& expression)
{
  const auto root = expression.evaluate(context);
  if (!root.hasType(el::ValueType::Map))
  {
    return Error{"Quick compile config must be a map"};
  }

  if (const auto version = root.at(context, "version").numberValue(context);
      version != 1.0)
  {
    return Error{fmt::format("Unsupported quick compile config version {}", version)};
  }

  auto config = QuickCompileConfig{};

  if (root.contains(context, "dmap"))
  {
    auto parsed = parseDmapOptions(context, root.at(context, "dmap"));
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    config.dmap = std::move(parsed.value());
  }

  if (root.contains(context, "aas"))
  {
    auto parsed = parseAasOptions(context, root.at(context, "aas"));
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    config.aas = std::move(parsed.value());
  }

  if (root.contains(context, "acoustics"))
  {
    auto parsed = parseAcousticsOptions(context, root.at(context, "acoustics"));
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    config.acoustics = std::move(parsed.value());
  }

  if (root.contains(context, "lightGrid"))
  {
    auto parsed = parseLightGridOptions(context, root.at(context, "lightGrid"));
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    config.lightGrid = std::move(parsed.value());
  }

  if (root.contains(context, "envProbes"))
  {
    auto parsed = parseEnvProbeOptions(context, root.at(context, "envProbes"));
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    config.envProbes = std::move(parsed.value());
  }

  if (root.contains(context, "launch"))
  {
    auto parsed = parseLaunchOptions(context, root.at(context, "launch"));
    if (parsed.is_error())
    {
      return takeError(std::move(parsed));
    }
    config.launch = std::move(parsed.value());
  }

  return config;
}

std::string resolveLaunchProfileId(
  const LaunchOptions& launch, const GameInfo& gameInfo)
{
  const auto& profiles = gameInfo.gameEngineConfig.profiles;
  if (!launch.engineProfileId.empty())
  {
    const auto it = std::ranges::find_if(profiles, [&](const auto& profile) {
      return profile.id == launch.engineProfileId;
    });
    if (it != profiles.end())
    {
      return it->id;
    }
  }

  // Prefer the standard Doom 3 BFG profile if present, else the first profile with a path,
  // else the first profile overall.
  if (const auto it = std::ranges::find_if(
        profiles,
        [](const auto& profile) { return profile.id == "doom3bfg-rbdoom3bfg"; });
      it != profiles.end())
  {
    return it->id;
  }

  if (const auto it = std::ranges::find_if(
        profiles, [](const auto& profile) { return !profile.path.empty(); });
      it != profiles.end())
  {
    return it->id;
  }

  return profiles.empty() ? std::string{} : profiles.front().id;
}

bool hasCompilationTool(const GameInfo& gameInfo, const std::string_view toolName)
{
  return std::ranges::any_of(
    gameInfo.gameConfig.compilationTools, [&](const auto& tool) {
      return kdl::ci::str_is_equal(tool.name, toolName);
    });
}

} // namespace

std::ostream& operator<<(std::ostream& lhs, const DmapRunner rhs)
{
  return lhs << dmapRunnerName(rhs);
}

std::ostream& operator<<(std::ostream& lhs, const DmapLightCarveMode rhs)
{
  return lhs << dmapLightCarveModeName(rhs);
}

std::ostream& operator<<(std::ostream& lhs, const DmapAasMode rhs)
{
  return lhs << dmapAasModeName(rhs);
}

std::ostream& operator<<(std::ostream& lhs, const DmapAcousticMode rhs)
{
  return lhs << dmapAcousticModeName(rhs);
}

std::ostream& operator<<(std::ostream& lhs, const AasCommand rhs)
{
  return lhs << aasCommandName(rhs);
}

std::ostream& operator<<(std::ostream& lhs, const AasTypeFilterMode rhs)
{
  return lhs << aasTypeFilterModeName(rhs);
}

std::ostream& operator<<(std::ostream& lhs, const LightGridBackend rhs)
{
  return lhs << lightGridBackendName(rhs);
}

std::ostream& operator<<(std::ostream& lhs, const LightGridProjection rhs)
{
  return lhs << lightGridProjectionName(rhs);
}

std::ostream& operator<<(std::ostream& lhs, const LightGridRayBackFaces rhs)
{
  return lhs << lightGridRayBackFacesName(rhs);
}

std::ostream& operator<<(std::ostream& lhs, const LaunchMapCommand rhs)
{
  return lhs << launchMapCommandName(rhs);
}

kdl_reflect_impl(DmapOptions);
kdl_reflect_impl(AasOptions);
kdl_reflect_impl(AcousticsOptions);
kdl_reflect_impl(LightGridBakeOptions);
kdl_reflect_impl(EnvProbeBakeOptions);
kdl_reflect_impl(LaunchOptions);
kdl_reflect_impl(QuickCompileConfig);
kdl_reflect_impl(QuickCompileLaunchCommand);
kdl_reflect_impl(QuickCompilePlan);
kdl_reflect_impl(EngineCommandLineWordCount);

std::string buildDmapParameters(
  const DmapOptions& options,
  const bool forceNoAas,
  const std::string_view mapArg,
  const bool forceNoAcousticBake)
{
  auto parts = std::vector<std::string>{};

  if (options.runner == DmapRunner::Rbdmap)
  {
    appendToken(parts, "-nogui");
  }

  appendToken(parts, DefaultFsArgs);
  if (options.runner == DmapRunner::InEngine)
  {
    appendToken(parts, EngineInstanceArgs);
  }

  if (!options.phaseTimes)
  {
    appendToken(parts, "+set dmap_phaseTimes 0");
  }
  if (options.acousticVerbose)
  {
    appendToken(parts, "+set dmap_acousticVerbose 1");
  }
  if (options.acousticDump)
  {
    appendToken(parts, "+set dmap_acousticDump 1");
  }
  if (options.useMaxSurfaceVerts)
  {
    appendToken(
      parts,
      fmt::format(
        "+set dmap_maxSurfaceVerts {}",
        std::clamp(
          options.maxSurfaceVerts, MinDmapMaxSurfaceVerts, MaxDmapMaxSurfaceVerts)));
  }

  if (options.runner == DmapRunner::InEngine)
  {
    appendToken(parts, "+dmap");
  }

  if (options.glView)
  {
    appendToken(parts, "glview");
  }
  if (options.obj)
  {
    appendToken(parts, "obj");
  }
  if (options.asciiTree)
  {
    appendToken(parts, "asciiTree");
  }
  if (options.verbose)
  {
    appendToken(parts, "verbose");
  }
  if (options.draw)
  {
    appendToken(parts, "draw");
  }
  if (options.altSplit)
  {
    appendToken(parts, "altsplit");
  }
  if (options.useBlockSize)
  {
    appendToken(
      parts,
      fmt::format(
        "blockSize {} {} {}",
        std::max(0, options.blockSizeX),
        std::max(0, options.blockSizeY),
        std::max(0, options.blockSizeZ)));
  }
  if (options.useChunkGrid)
  {
    appendToken(parts, fmt::format("chunkGrid {}", sanitizeChunkGrid(options.chunkGrid)));
  }
  if (options.noMerge)
  {
    appendToken(parts, "noMerge");
  }
  if (options.noFlood)
  {
    appendToken(parts, "noFlood");
  }
  if (options.useLightCarveMode)
  {
    appendToken(parts, std::string{dmapLightCarveModeName(options.lightCarveMode)});
  }
  if (options.noOpt)
  {
    appendToken(parts, "noOpt");
  }
  if (options.verboseEntities)
  {
    appendToken(parts, "verboseentities");
  }
  if (options.noCurves)
  {
    appendToken(parts, "noCurves");
  }
  if (options.noModels)
  {
    appendToken(parts, "noModels");
  }
  if (options.noClipSides)
  {
    appendToken(parts, "noClipSides");
  }
  if (options.noCarve)
  {
    appendToken(parts, "noCarve");
  }
  if (options.noTjunc)
  {
    appendToken(parts, "noTjunc");
  }
  if (options.noCm)
  {
    appendToken(parts, "noCM");
  }

  if (forceNoAas)
  {
    appendToken(parts, "noAAS");
  }
  else if (options.useAasMode)
  {
    switch (options.aasMode)
    {
    case DmapAasMode::NoAas:
      appendToken(parts, "noAAS");
      break;
    case DmapAasMode::AasTypes:
      if (!kdl::str_is_blank(options.aasTypes))
      {
        const auto normalized =
          kdl::str_join(kdl::str_split(options.aasTypes, " +\t\r\n"), " ");
        if (!normalized.empty())
        {
          appendToken(parts, "aasTypes " + quoteArgIfNeeded(normalized, false));
        }
      }
      break;
      switchDefault();
    }
  }

  if (options.useAcousticMode)
  {
    appendToken(parts, std::string{dmapAcousticModeName(options.acousticMode)});
  }
  else if (forceNoAcousticBake)
  {
    appendToken(parts, "noAcousticBake");
  }

  appendExtraSwitches(parts, options.extraSwitches);

  // dmap stops parsing switches at the first unrecognized token, so the map name MUST be
  // last (immediately before +quit when running in the engine).
  appendToken(parts, quoteArgIfNeeded(mapArg, true));

  if (options.runner == DmapRunner::InEngine)
  {
    appendToken(parts, "+quit");
  }

  return kdl::str_join(parts, " ");
}

std::string buildAasParameters(const AasOptions& options, const std::string_view mapArg)
{
  auto parts = std::vector<std::string>{};

  const auto isRbdmap = options.command == AasCommand::RunAasRbdmap
                        || options.command == AasCommand::RouterMapRbdmap;
  const auto isRunAas = options.command == AasCommand::RunAasRbdmap
                        || options.command == AasCommand::RunAasInEngine;

  if (isRbdmap)
  {
    appendToken(parts, "-nogui");
  }

  appendToken(parts, DefaultFsArgs);
  if (!isRbdmap)
  {
    appendToken(parts, EngineInstanceArgs);
  }
  appendToken(
    parts, options.routerBake ? "+set aas_routerBake 1" : "+set aas_routerBake 0");

  switch (options.command)
  {
  case AasCommand::RunAasRbdmap:
    appendToken(parts, "runAAS");
    break;
  case AasCommand::RunAasInEngine:
    appendToken(parts, "+runAAS");
    break;
  case AasCommand::RunReachInEngine:
    appendToken(parts, "+runReach");
    break;
  case AasCommand::RouterMapRbdmap:
    appendToken(parts, "routerMap");
    break;
    switchDefault();
  }

  if (isRunAas && options.useTypeFilter && !kdl::str_is_blank(options.aasTypes))
  {
    const auto switchName = options.typeFilterMode == AasTypeFilterMode::SingleType
                              ? std::string{"-aasType"}
                              : std::string{"-aasTypes"};
    const auto argValue =
      options.typeFilterMode == AasTypeFilterMode::MultipleTypes
        ? kdl::str_join(kdl::str_split(options.aasTypes, " +\t\r\n"), " ")
        : kdl::str_trim(options.aasTypes);
    if (!argValue.empty())
    {
      appendToken(parts, switchName + " " + quoteArgIfNeeded(argValue, false));
    }
  }

  if (options.command != AasCommand::RouterMapRbdmap)
  {
    if (options.usePatches)
    {
      appendToken(parts, "-usePatches");
    }
    if (options.writeBrushMap)
    {
      appendToken(parts, "-writeBrushMap");
    }
    if (options.playerFlood)
    {
      appendToken(parts, "-playerFlood");
    }
    if (options.noOptimize)
    {
      appendToken(parts, "-noOptimize");
    }

    appendExtraSwitches(parts, options.extraSwitches);
  }

  appendToken(parts, quoteArgIfNeeded(mapArg, true));

  if (!isRbdmap)
  {
    appendToken(parts, "+quit");
  }

  return kdl::str_join(parts, " ");
}

std::string buildAcousticsParameters(
  const AcousticsOptions& options, const std::string_view mapArg)
{
  auto parts = std::vector<std::string>{};

  appendToken(parts, DefaultFsArgs);
  appendToken(parts, EngineInstanceArgs);
  appendToken(parts, "+bakeAcoustics");

  if (options.fast)
  {
    appendToken(parts, "fast");
  }

  appendToken(parts, quoteArgIfNeeded(mapArg, true));
  appendToken(parts, "+quit");

  return kdl::str_join(parts, " ");
}

std::string buildLightGridBakeSwitches(const LightGridBakeOptions& options)
{
  auto parts = std::vector<std::string>{};

  if (options.useBackend)
  {
    appendToken(parts, std::string{lightGridBackendName(options.backend)});
  }
  if (options.useProjection)
  {
    appendToken(parts, std::string{lightGridProjectionName(options.projection)});
  }
  if (options.useLimit)
  {
    appendToken(parts, fmt::format("limit{}", std::max(1000, options.limit)));
  }
  if (options.useBounce)
  {
    appendToken(parts, fmt::format("bounce{}", std::clamp(options.bounce, 1, 8)));
  }
  if (options.useBounceGain)
  {
    appendToken(
      parts, "bounceGain" + formatFloat(std::max(0.0, options.bounceGain)));
  }
  if (options.useDirGain)
  {
    appendToken(parts, "dirGain" + formatFloat(std::max(1.0, options.dirGain)));
  }
  if (options.useGrid)
  {
    // bakeLightGrids requires spaces around '(' and ')'.
    appendToken(
      parts,
      fmt::format(
        "grid ( {} {} {} )",
        std::max(1, options.gridX),
        std::max(1, options.gridY),
        std::max(1, options.gridZ)));
  }
  if (options.useThreads)
  {
    appendToken(parts, fmt::format("mt{}", std::max(1, options.threads)));
  }
  if (options.exactHalf)
  {
    appendToken(parts, "exactHalf");
  }
  if (options.fastReadback)
  {
    appendToken(parts, "fastReadback");
  }
  if (options.exactStream)
  {
    appendToken(parts, "exactStream");
  }

  if (isRaysActive(options))
  {
    if (options.useRayFace)
    {
      appendToken(parts, fmt::format("rayFace{}", sanitizeRayFace(options.rayFace)));
    }
    if (options.useRaySub)
    {
      appendToken(parts, fmt::format("raySub{}", std::clamp(options.raySub, 1, 8)));
    }
    if (options.rayBounceBc6h)
    {
      appendToken(parts, "rayBounceBC6H");
    }
    if (options.rayNoShortcut)
    {
      appendToken(parts, "rayNoShortcut");
    }
    if (options.rayNoFilter)
    {
      appendToken(parts, "rayNoFilter");
    }
    if (options.rayNoSky)
    {
      appendToken(parts, "rayNoSky");
    }
    if (options.noLightSets)
    {
      appendToken(parts, "noLightSets");
    }
    if (options.useLightSetWindow)
    {
      appendToken(
        parts,
        "lightSetWindow" + formatFloat(std::clamp(options.lightSetWindow, 0.0, 1.0)));
    }
    if (options.raySeeClosedPortals)
    {
      appendToken(parts, "raySeeClosedPortals");
    }
    if (options.rayNearZero)
    {
      appendToken(parts, "rayNearZero");
    }
    if (options.rayValid)
    {
      appendToken(parts, "rayValid");
    }
    if (options.useRayBackFaces)
    {
      switch (options.rayBackFaces)
      {
      case LightGridRayBackFaces::WorldBackFaces:
        appendToken(parts, "raySeeWorldBackFaces");
        break;
      case LightGridRayBackFaces::AllBackFaces:
        appendToken(parts, "rayWorldBackAll");
        break;
        switchDefault();
      }
    }
    if (options.useRayBatch)
    {
      appendToken(parts, fmt::format("rayBatch{}", std::max(1, options.rayBatch)));
    }
    if (options.useRayLights && !kdl::str_is_blank(options.rayLights))
    {
      for (const auto& token : kdl::str_split(options.rayLights, " ,\t\r\n"))
      {
        if (!token.empty())
        {
          if (kdl::ci::str_is_prefix(token, "rayLight"))
          {
            appendToken(parts, token);
          }
          else
          {
            appendToken(parts, "rayLight" + token);
          }
        }
      }
    }
  }

  appendExtraSwitches(parts, options.extraSwitches);

  return kdl::str_join(parts, " ");
}

std::string buildEnvProbeBakeSwitches(const EnvProbeBakeOptions& options)
{
  auto parts = std::vector<std::string>{};

  if (options.useThreads)
  {
    appendToken(parts, fmt::format("mt{}", std::max(1, options.threads)));
  }
  if (options.noBounce)
  {
    appendToken(parts, "noBounce");
  }

  appendExtraSwitches(parts, options.extraSwitches);

  return kdl::str_join(parts, " ");
}

std::string buildLightingBakesParameters(
  const LightGridBakeOptions& lightGrid,
  const EnvProbeBakeOptions& envProbes,
  const std::string_view mapArg)
{
  auto parts = std::vector<std::string>{};

  appendToken(parts, DefaultFsArgs);
  appendToken(parts, EngineInstanceArgs);
  appendToken(parts, "+set com_waitPerFrame 1");

  if (lightGrid.enabled && isRaysActive(lightGrid))
  {
    appendToken(parts, "+set r_bakeRayTracing 1");
  }

  appendToken(parts, "+devmap " + quoteArgIfNeeded(mapArg, true));
  // Wait after loading the map so the first rendered scene populates tr.primaryWorld and
  // tr.primaryView before any lighting bake runs.
  appendToken(parts, "+wait 120");

  if (lightGrid.enabled)
  {
    const auto switches = buildLightGridBakeSwitches(lightGrid);
    appendToken(
      parts, switches.empty() ? std::string{"+bakeLightGrids"} : "+bakeLightGrids " + switches);
    appendToken(parts, "+wait 60");
  }

  if (envProbes.enabled)
  {
    const auto switches = buildEnvProbeBakeSwitches(envProbes);
    appendToken(
      parts,
      switches.empty() ? std::string{"+bakeEnvironmentProbes"}
                       : "+bakeEnvironmentProbes " + switches);
    appendToken(parts, "+wait 60");
  }

  appendToken(parts, "+wait 10");
  appendToken(parts, "+quit");

  return kdl::str_join(parts, " ");
}

std::string buildLaunchParameters(
  const QuickCompileConfig& config, const std::string_view mapArg)
{
  auto parts = std::vector<std::string>{};

  appendToken(parts, DefaultFsArgs);
  appendToken(parts, EngineInstanceArgs);

  const auto hasLightingBakes = config.lightGrid.enabled || config.envProbes.enabled;
  const auto inlineLightingBakes =
    config.launch.runLightingBakesInLaunchSession && hasLightingBakes;

  if (inlineLightingBakes)
  {
    appendToken(parts, "+set com_waitPerFrame 1");
  }
  if (inlineLightingBakes && config.lightGrid.enabled && isRaysActive(config.lightGrid))
  {
    appendToken(parts, "+set r_bakeRayTracing 1");
  }

  if (config.launch.loadMap || inlineLightingBakes)
  {
    const auto command =
      config.launch.loadMap && config.launch.mapCommand == LaunchMapCommand::Map
        ? std::string{"+map"}
        : std::string{"+devmap"};
    appendToken(parts, command + " " + quoteArgIfNeeded(mapArg, true));
  }

  if (inlineLightingBakes)
  {
    appendToken(parts, "+wait 120");
    if (config.lightGrid.enabled)
    {
      const auto switches = buildLightGridBakeSwitches(config.lightGrid);
      appendToken(
        parts,
        switches.empty() ? std::string{"+bakeLightGrids"} : "+bakeLightGrids " + switches);
      appendToken(parts, "+wait 60");
    }
    if (config.envProbes.enabled)
    {
      const auto switches = buildEnvProbeBakeSwitches(config.envProbes);
      appendToken(
        parts,
        switches.empty() ? std::string{"+bakeEnvironmentProbes"}
                         : "+bakeEnvironmentProbes " + switches);
      appendToken(parts, "+wait 60");
    }
  }

  appendExtraSwitches(parts, config.launch.extraSwitches);

  return kdl::str_join(parts, " ");
}

QuickCompilePlan buildQuickCompilePlan(
  const QuickCompileConfig& config, const GameInfo& gameInfo)
{
  const auto testExport =
    config.dmap.enabled && config.launch.enabled && config.launch.testExportAtCamera;
  const auto mapArg =
    testExport ? std::string{"_test/${MAP_REL_NAME}"} : std::string{"${MAP_REL_NAME}"};
  const auto exportTarget =
    testExport
      ? std::string{"${GAME_DIR_PATH}/${MODS[-1]}/maps/_test/${MAP_REL_NAME}.map"}
      : std::string{"${GAME_DIR_PATH}/${MODS[-1]}/maps/${MAP_REL_NAME}.map"};

  const auto hasLightingBakes = config.lightGrid.enabled || config.envProbes.enabled;
  const auto inlineLightingBakes =
    config.launch.enabled && config.launch.runLightingBakesInLaunchSession
    && hasLightingBakes;
  const auto hasBlockingLightingBakes = hasLightingBakes && !inlineLightingBakes;

  const auto needsExport = config.dmap.enabled || config.aas.enabled
                           || config.acoustics.enabled || hasLightingBakes || testExport;

  auto tasks = std::vector<CompilationTask>{};

  if (needsExport)
  {
    auto stripEntityPattern =
      testExport ? std::optional<std::string>{"info_player_start"} : std::nullopt;
    auto entityToAdd =
      testExport
        ? std::optional<Entity>{Entity{{{EntityPropertyKeys::Classname, "info_player_start"}}}}
        : std::nullopt;

    tasks.emplace_back(CompilationExportMap{
      true,
      false,
      std::move(stripEntityPattern),
      std::move(entityToAdd),
      exportTarget,
    });
  }

  if (config.dmap.enabled)
  {
    const auto toolSpec = config.dmap.runner == DmapRunner::Rbdmap
                            ? std::string{"${rbdmap}"}
                            : std::string{"${rbdoom3bfg}"};
    const auto forceNoAas = config.aas.enabled;
    const auto forceNoAcousticBake =
      config.acoustics.enabled && !config.dmap.useAcousticMode;
    tasks.emplace_back(CompilationRunTool{
      true,
      toolSpec,
      buildDmapParameters(config.dmap, forceNoAas, mapArg, forceNoAcousticBake),
      true,
    });
  }

  if (config.aas.enabled)
  {
    const auto isRbdmap = config.aas.command == AasCommand::RunAasRbdmap
                          || config.aas.command == AasCommand::RouterMapRbdmap;
    const auto toolSpec =
      isRbdmap ? std::string{"${rbdmap}"} : std::string{"${rbdoom3bfg}"};
    tasks.emplace_back(CompilationRunTool{
      true,
      toolSpec,
      buildAasParameters(config.aas, mapArg),
      true,
    });
  }

  if (config.acoustics.enabled)
  {
    tasks.emplace_back(CompilationRunTool{
      true,
      "${rbdoom3bfg}",
      buildAcousticsParameters(config.acoustics, mapArg),
      true,
    });
  }

  if (hasBlockingLightingBakes)
  {
    tasks.emplace_back(CompilationRunTool{
      true,
      "${rbdoom3bfg}",
      buildLightingBakesParameters(config.lightGrid, config.envProbes, mapArg),
      true,
    });
  }

  auto launchCmd = std::optional<QuickCompileLaunchCommand>{};
  if (config.launch.enabled)
  {
    launchCmd = QuickCompileLaunchCommand{
      resolveLaunchProfileId(config.launch, gameInfo),
      hasCompilationTool(gameInfo, "rbdoom3bfg") ? std::string{"${rbdoom3bfg}"}
                                                 : std::string{},
      buildLaunchParameters(config, mapArg),
    };
  }

  return QuickCompilePlan{
    CompilationProfile{
      "Compile and Launch",
      "${GAME_DIR_PATH}",
      std::move(tasks),
    },
    std::move(launchCmd),
  };
}

std::string sanitizeGameDirPath(const std::string_view path)
{
  auto result = std::string{path};
  while (!result.empty() && result.back() == '\\')
  {
    result.pop_back();
  }
  // Keep a Windows drive root like "W:\" as "W:/" so it remains a root directory without
  // ending in a backslash that escapes the closing quote in kdl::cmd_parse_args.
  if (result.size() == 2u && result[1] == ':')
  {
    result.push_back('/');
  }
  return result;
}

std::string formatWindowsNativeArguments(const std::vector<std::string>& args)
{
  auto quoted = std::vector<std::string>{};
  quoted.reserve(args.size());
  for (const auto& arg : args)
  {
    quoted.push_back(quoteWindowsNativeArg(arg));
  }
  return kdl::str_join(quoted, " ");
}

size_t countEngineCommandLineWords(const std::string_view commandLine)
{
  auto count = size_t{0};
  auto i = size_t{0};
  const auto n = commandLine.size();
  const auto skipDoubleQuoted = [&]() {
    ++i;
    auto backslashes = size_t{0};
    while (i < n)
    {
      const char c = commandLine[i];
      if (c == '\\')
      {
        ++backslashes;
        ++i;
      }
      else if (c == '"' && backslashes % 2 == 0)
      {
        ++i;
        break;
      }
      else
      {
        backslashes = 0;
        ++i;
      }
    }
  };
  const auto skipSingleQuoted = [&]() {
    ++i;
    while (i < n && commandLine[i] != '\'')
    {
      ++i;
    }
    if (i < n)
    {
      ++i;
    }
  };

  while (i < n)
  {
    while (i < n && static_cast<unsigned char>(commandLine[i]) <= ' ')
    {
      ++i;
    }
    if (i >= n)
    {
      break;
    }

    ++count;
    if (commandLine[i] == '"')
    {
      skipDoubleQuoted();
    }
    else if (commandLine[i] == '\'')
    {
      skipSingleQuoted();
    }
    else
    {
      // Mirror idLexer::ReadName under LEXFL_ONLYSTRINGS | LEXFL_ALLOWPATHNAMES:
      // consume the leading character unconditionally, then continue only across
      // characters allowed inside an unquoted name/path token.
      ++i;
      while (i < n && isUnquotedEngineArgChar(commandLine[i]))
      {
        ++i;
      }
    }
  }
  return count;
}

std::vector<EngineCommandLineWordCount> findOverlongEngineCommandLines(
  const QuickCompileConfig& config,
  const el::VariableStore& variables,
  const size_t maxWords)
{
  auto overlong = std::vector<EngineCommandLineWordCount>{};

  auto sanitizedVars = std::unique_ptr<el::VariableStore>{};
  const auto* activeVariables = &variables;
  if (const auto gameDir = el::interpolate(variables, "${GAME_DIR_PATH}");
      gameDir.is_success() && !gameDir.value().empty() && gameDir.value().back() == '\\')
  {
    sanitizedVars.reset(variables.clone());
    sanitizedVars->set(
      "GAME_DIR_PATH", el::Value{sanitizeGameDirPath(gameDir.value())});
    activeVariables = sanitizedVars.get();
  }

  const auto hasMapRelName =
    el::interpolate(*activeVariables, "${MAP_REL_NAME}").is_success();
  const auto mapVar =
    hasMapRelName ? std::string{"${MAP_REL_NAME}"} : std::string{"${MAP_BASE_NAME}"};
  const auto testExport =
    config.dmap.enabled && config.launch.enabled && config.launch.testExportAtCamera;
  const auto mapArg = testExport ? "_test/" + mapVar : mapVar;

  const auto hasLightingBakes = config.lightGrid.enabled || config.envProbes.enabled;
  const auto inlineLightingBakes =
    config.launch.enabled && config.launch.runLightingBakesInLaunchSession
    && hasLightingBakes;
  const auto hasBlockingLightingBakes = hasLightingBakes && !inlineLightingBakes;

  const auto checkStep = [&](std::string stepName, const std::string& parameterSpec) {
    const auto interpolated = el::interpolate(*activeVariables, parameterSpec);
    const auto effectiveLine =
      interpolated.is_success() ? std::string_view{interpolated.value()}
                                : std::string_view{parameterSpec};
    const auto wordCount = countEngineCommandLineWords(effectiveLine);
    if (wordCount > maxWords)
    {
      overlong.push_back(EngineCommandLineWordCount{std::move(stepName), wordCount});
    }
  };

  if (config.dmap.enabled && config.dmap.runner == DmapRunner::InEngine)
  {
    const auto forceNoAas = config.aas.enabled;
    const auto forceNoAcousticBake =
      config.acoustics.enabled && !config.dmap.useAcousticMode;
    checkStep(
      "Map compile (dmap)",
      buildDmapParameters(config.dmap, forceNoAas, mapArg, forceNoAcousticBake));
  }

  if (
    config.aas.enabled
    && (config.aas.command == AasCommand::RunAasInEngine
        || config.aas.command == AasCommand::RunReachInEngine))
  {
    const auto stepName = config.aas.command == AasCommand::RunAasInEngine
                            ? std::string{"AAS (runAAS)"}
                            : std::string{"AAS (runReach)"};
    checkStep(stepName, buildAasParameters(config.aas, mapArg));
  }

  if (config.acoustics.enabled)
  {
    checkStep(
      "Acoustics (bakeAcoustics)", buildAcousticsParameters(config.acoustics, mapArg));
  }

  if (hasBlockingLightingBakes)
  {
    checkStep(
      "Lighting bakes",
      buildLightingBakesParameters(config.lightGrid, config.envProbes, mapArg));
  }

  if (config.launch.enabled)
  {
    checkStep("Launch", buildLaunchParameters(config, mapArg));
  }

  return overlong;
}

el::Value toValue(const QuickCompileConfig& config)
{
  return el::Value{el::MapType{
    {"version", el::Value{1.0}},
    {"dmap", toDmapValue(config.dmap)},
    {"aas", toAasValue(config.aas)},
    {"acoustics", toAcousticsValue(config.acoustics)},
    {"lightGrid", toLightGridValue(config.lightGrid)},
    {"envProbes", toEnvProbesValue(config.envProbes)},
    {"launch", toLaunchValue(config.launch)},
  }};
}

Result<QuickCompileConfig> parseQuickCompileConfig(const std::string_view str)
{
  return el::parseExpression(el::ParseMode::Strict, str)
         | kdl::and_then([&](const auto& expression) {
             return el::withEvaluationContext(
               [&](auto& context) { return toQuickCompileConfig(context, expression); });
           });
}

} // namespace tb::mdl
