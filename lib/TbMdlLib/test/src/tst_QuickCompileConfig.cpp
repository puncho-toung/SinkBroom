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

#include "base/Preference.h"
#include "el/Interpolate.h"
#include "el/Value.h"
#include "el/VariableStore.h"
#include "mdl/CatchConfig.h"
#include "mdl/CompilationTask.h"
#include "mdl/Entity.h"
#include "mdl/EntityProperties.h"
#include "mdl/GameConfig.h"
#include "mdl/GameConfigFixture.h"
#include "mdl/GameEngineProfile.h"
#include "mdl/GameInfo.h"
#include "mdl/QuickCompileConfig.h"

#include "kd/cmd_utils.h"

#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{
namespace
{

GameInfo makeDoom3InfoForTest()
{
  auto info = Doom3BFGGameInfo;
  info.gameConfig.compilationTools = {
    CompilationTool{
      "rbdmap",
      std::nullopt,
      Preference<std::filesystem::path>{"Games/Doom 3 BFG/Tool Path/rbdmap", {}}},
    CompilationTool{
      "rbdoom3bfg",
      std::nullopt,
      Preference<std::filesystem::path>{"Games/Doom 3 BFG/Tool Path/rbdoom3bfg", {}}},
    CompilationTool{
      "aasrouterbake",
      std::nullopt,
      Preference<std::filesystem::path>{"Games/Doom 3 BFG/Tool Path/aasrouterbake", {}}},
  };
  info.gameEngineConfig.profiles = {
    GameEngineProfile{
      .id = "doom3bfg-rbdoom3bfg",
      .name = "RBDoom3BFG",
      .path = "/games/doom3/RBDoom3BFG",
      .parameterSpec = "",
    },
  };
  return info;
}

} // namespace

TEST_CASE("QuickCompileConfig")
{
  SECTION("buildDmapParameters")
  {
    SECTION("default rbdmap puts -nogui first and map name last")
    {
      const auto opts = DmapOptions{};
      const auto params = buildDmapParameters(opts, false, "test_box");

      CHECK(
        params
        == R"(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" test_box)");
    }

    SECTION("in-engine dmap omits -nogui and ends with map then +quit")
    {
      auto opts = DmapOptions{};
      opts.runner = DmapRunner::InEngine;
      opts.verbose = true;
      opts.extraSwitches = "customFlag";

      const auto params = buildDmapParameters(opts, false, "test_box");

      CHECK(
        params
        == R"(+set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set win_allowMultipleInstances 1 +dmap verbose customFlag test_box +quit)");
    }

    SECTION("quotes map names with spaces, EL variables, and multi-token aasTypes")
    {
      auto opts = DmapOptions{};
      opts.useAasMode = true;
      opts.aasMode = DmapAasMode::AasTypes;
      opts.aasTypes = "aas48 aas96";

      const auto params = buildDmapParameters(opts, false, "my cool map");
      CHECK(
        params
        == R"(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" aasTypes "aas48 aas96" "my cool map")");

      // Verify kdl::cmd_parse_args yields aas48 aas96 and my cool map as single tokens.
      const auto argv = kdl::cmd_parse_args(params);
      REQUIRE(argv.size() == 10u);
      CHECK(argv[0] == "-nogui");
      CHECK(argv[7] == "aasTypes");
      CHECK(argv[8] == "aas48 aas96");
      CHECK(argv[9] == "my cool map");

      // EL variable mapArg is quoted so spaces after interpolation stay intact.
      const auto elParams = buildDmapParameters(DmapOptions{}, false, "${MAP_BASE_NAME}");
      CHECK(
        elParams
        == R"(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" "${MAP_BASE_NAME}")");

      // '+'-separated aasTypes normalizes to space-separated and quoted; map names with
      // idLexer punctuation outside [A-Za-z0-9_-/:.\ ] are quoted too (A5-3).
      opts.aasTypes = "aas48+aas96";
      const auto expectedRoomParams = std::string{
        R"raw(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" aasTypes "aas48 aas96" "room(1)")raw"};
      CHECK(buildDmapParameters(opts, false, "room(1)") == expectedRoomParams);
      const auto expectedApostropheParams = std::string{
        R"raw(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" "bob's_crypt")raw"};
      CHECK(
        buildDmapParameters(DmapOptions{}, false, "bob's_crypt")
        == expectedApostropheParams);
    }

    SECTION("preserves single backslashes in subfolder map names and sanitizes trailing backslash on game path")
    {
      const auto rawGamePath = std::string{R"(W:\Doom3BFG\)"};
      const auto expectedGamePath = std::string{R"(W:\Doom3BFG)"};
      const auto driveRootPath = std::string{R"(W:\)"};
      const auto expectedDriveRoot = std::string{R"(W:/)"};
      const auto spacedGamePath = std::string{R"(W:\My Games\Doom3BFG\)"};
      const auto expectedSpacedGamePath = std::string{R"(W:\My Games\Doom3BFG)"};

      CHECK(sanitizeGameDirPath(rawGamePath) == expectedGamePath);
      CHECK(sanitizeGameDirPath(driveRootPath) == expectedDriveRoot);
      CHECK(sanitizeGameDirPath(spacedGamePath) == expectedSpacedGamePath);

      auto vars = el::VariableTable{};
      vars.set("GAME_DIR_PATH", el::Value{sanitizeGameDirPath(rawGamePath)});
      vars.set("MODS", el::Value{el::ArrayType{el::Value{"base"}}});
      vars.set("MAP_BASE_NAME", el::Value{"my arena"});

      // Subfolder map with space: quoted without doubling interior backslashes.
      const auto subSpacedMap = std::string{R"(sub\my map)"};
      const auto subSpacedParams = buildDmapParameters(DmapOptions{}, false, subSpacedMap);
      const auto expectedSubSpacedSpec =
        std::string{R"(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" "sub\my map")"};
      CHECK(subSpacedParams == expectedSubSpacedSpec);

      const auto interpolatedSpaced = el::interpolate(vars, subSpacedParams);
      REQUIRE(interpolatedSpaced.is_success());
      const auto spacedArgv = kdl::cmd_parse_args(interpolatedSpaced.value());
      const auto expectedSpacedArgv = std::vector<std::string>{
        "-nogui", "+set", "fs_basepath", expectedGamePath, "+set", "fs_game", "base",
        subSpacedMap};
      CHECK(spacedArgv == expectedSpacedArgv);

      // Subfolder map without space: unquoted, single backslash preserved.
      const auto subPlainMap = std::string{R"(sub\arena)"};
      const auto subPlainParams = buildDmapParameters(DmapOptions{}, false, subPlainMap);
      const auto interpolatedPlain = el::interpolate(vars, subPlainParams);
      REQUIRE(interpolatedPlain.is_success());
      const auto plainArgv = kdl::cmd_parse_args(interpolatedPlain.value());
      const auto expectedPlainArgv = std::vector<std::string>{
        "-nogui", "+set", "fs_basepath", expectedGamePath, "+set", "fs_game", "base",
        subPlainMap};
      CHECK(plainArgv == expectedPlainArgv);

      // Subfolder map containing an EL variable: quoted without doubling '\'.
      const auto subVarMap = std::string{R"(sub\${MAP_BASE_NAME})"};
      const auto subVarParams = buildDmapParameters(DmapOptions{}, false, subVarMap);
      const auto expectedSubVarSpec =
        std::string{R"(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" "sub\${MAP_BASE_NAME}")"};
      CHECK(subVarParams == expectedSubVarSpec);

      const auto interpolatedVar = el::interpolate(vars, subVarParams);
      REQUIRE(interpolatedVar.is_success());
      const auto varArgv = kdl::cmd_parse_args(interpolatedVar.value());
      const auto expectedVarMap = std::string{R"(sub\my arena)"};
      const auto expectedVarArgv = std::vector<std::string>{
        "-nogui", "+set", "fs_basepath", expectedGamePath, "+set", "fs_game", "base",
        expectedVarMap};
      CHECK(varArgv == expectedVarArgv);
    }

    SECTION("exclusive groups emit only the selected choice and obey forceNoAas")
    {
      auto opts = DmapOptions{};
      opts.useLightCarveMode = true;
      opts.lightCarveMode = DmapLightCarveMode::LightCarve;
      opts.useAasMode = true;
      opts.aasMode = DmapAasMode::AasTypes;
      opts.aasTypes = "aas48";
      opts.useAcousticMode = true;
      opts.acousticMode = DmapAcousticMode::AcousticFast;

      CHECK(
        buildDmapParameters(opts, false, "arena")
        == R"(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" lightCarve aasTypes aas48 acousticFast arena)");

      // Switching exclusive choices emits the alternate token.
      opts.lightCarveMode = DmapLightCarveMode::NoLightCarve;
      opts.acousticMode = DmapAcousticMode::NoAcousticBake;
      CHECK(
        buildDmapParameters(opts, true, "arena")
        == R"(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" noLightCarve noAAS noAcousticBake arena)");
    }

    SECTION("value options, cvars, and switches precede extra switches and map name")
    {
      auto opts = DmapOptions{};
      opts.phaseTimes = false;
      opts.acousticVerbose = true;
      opts.acousticDump = true;
      opts.useMaxSurfaceVerts = true;
      opts.maxSurfaceVerts = 32768;
      opts.glView = true;
      opts.altSplit = true;
      opts.useBlockSize = true;
      opts.blockSizeX = 512;
      opts.blockSizeY = 512;
      opts.blockSizeZ = 256;
      opts.useChunkGrid = true;
      opts.chunkGrid = 256;
      opts.noMerge = true;
      opts.noTjunc = true;
      opts.noCm = true;
      opts.extraSwitches = "myExtra";

      CHECK(
        buildDmapParameters(opts, false, "demo")
        == R"(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set dmap_phaseTimes 0 +set dmap_acousticVerbose 1 +set dmap_acousticDump 1 +set dmap_maxSurfaceVerts 32768 glview altsplit blockSize 512 512 256 chunkGrid 256 noMerge noTjunc noCM myExtra demo)");
    }

    SECTION("clamps maxSurfaceVerts to 3..65535")
    {
      auto opts = DmapOptions{};
      opts.useMaxSurfaceVerts = true;

      opts.maxSurfaceVerts = 1;
      CHECK(
        buildDmapParameters(opts, false, "demo")
        == R"(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set dmap_maxSurfaceVerts 3 demo)");

      opts.maxSurfaceVerts = 100000;
      CHECK(
        buildDmapParameters(opts, false, "demo")
        == R"(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set dmap_maxSurfaceVerts 65535 demo)");
    }

    SECTION("passes noAcousticBake when forced and dmap acoustics mode is unticked")
    {
      auto opts = DmapOptions{};
      opts.useAcousticMode = false;
      CHECK(
        buildDmapParameters(opts, false, "demo", true)
        == R"(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" noAcousticBake demo)");

      // Explicit dmap acoustic mode wins over forceNoAcousticBake.
      opts.useAcousticMode = true;
      opts.acousticMode = DmapAcousticMode::AcousticFast;
      CHECK(
        buildDmapParameters(opts, false, "demo", true)
        == R"(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" acousticFast demo)");
    }
  }

  SECTION("buildAasParameters")
  {
    SECTION("runAAS with rbdmap")
    {
      auto opts = AasOptions{};
      opts.enabled = true;
      opts.command = AasCommand::RunAasRbdmap;
      opts.routerBake = false;
      opts.useTypeFilter = true;
      opts.typeFilterMode = AasTypeFilterMode::SingleType;
      opts.aasTypes = "aas48";
      opts.usePatches = true;
      opts.playerFlood = true;
      opts.extraSwitches = "-extra";

      CHECK(
        buildAasParameters(opts, "e1m1")
        == R"(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set aas_routerBake 0 runAAS -aasType aas48 -usePatches -playerFlood -extra e1m1)");
    }

    SECTION("runAAS in engine with multiple types quoted")
    {
      auto opts = AasOptions{};
      opts.command = AasCommand::RunAasInEngine;
      opts.useTypeFilter = true;
      opts.typeFilterMode = AasTypeFilterMode::MultipleTypes;
      opts.aasTypes = "aas48 aas96";
      opts.noOptimize = true;

      CHECK(
        buildAasParameters(opts, "my map")
        == R"(+set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set win_allowMultipleInstances 1 +set aas_routerBake 1 +runAAS -aasTypes "aas48 aas96" -noOptimize "my map" +quit)");

      opts.aasTypes = "aas48+aas96";
      CHECK(
        buildAasParameters(opts, "my map")
        == R"(+set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set win_allowMultipleInstances 1 +set aas_routerBake 1 +runAAS -aasTypes "aas48 aas96" -noOptimize "my map" +quit)");
    }

    SECTION("runReach in engine omits type filter and ends with +quit")
    {
      auto opts = AasOptions{};
      opts.command = AasCommand::RunReachInEngine;
      opts.useTypeFilter = true;
      opts.aasTypes = "aas48";
      opts.writeBrushMap = true;

      CHECK(
        buildAasParameters(opts, "e1m1")
        == R"(+set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set win_allowMultipleInstances 1 +set aas_routerBake 1 +runReach -writeBrushMap e1m1 +quit)");
    }

    SECTION("routerMap with rbdmap uses -nogui and omits runAAS-only and extra switches")
    {
      auto opts = AasOptions{};
      opts.command = AasCommand::RouterMapRbdmap;
      opts.usePatches = true;
      opts.useTypeFilter = true;
      opts.aasTypes = "aas48";
      opts.extraSwitches = "-x";

      CHECK(
        buildAasParameters(opts, "e1m1")
        == R"(-nogui +set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set aas_routerBake 1 routerMap e1m1)");
    }
  }

  SECTION("buildAcousticsParameters")
  {
    auto opts = AcousticsOptions{};
    opts.enabled = true;
    CHECK(
      buildAcousticsParameters(opts, "hall")
      == R"(+set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set win_allowMultipleInstances 1 +bakeAcoustics hall +quit)");

    opts.fast = true;
    CHECK(
      buildAcousticsParameters(opts, "big hall")
      == R"(+set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set win_allowMultipleInstances 1 +bakeAcoustics fast "big hall" +quit)");
  }

  SECTION("buildLightGridBakeSwitches and buildEnvProbeBakeSwitches")
  {
    SECTION("capture mode omits ray-only switches and formats grid with spaces")
    {
      auto lg = LightGridBakeOptions{};
      lg.enabled = true;
      lg.useBackend = true;
      lg.backend = LightGridBackend::Capture;
      lg.useProjection = true;
      lg.projection = LightGridProjection::Harmonics;
      lg.useLimit = true;
      lg.limit = 4000;
      lg.useBounce = true;
      lg.bounce = 4;
      lg.useBounceGain = true;
      lg.bounceGain = 1.25;
      lg.useDirGain = true;
      lg.dirGain = 2.0;
      lg.useGrid = true;
      lg.gridX = 32;
      lg.gridY = 32;
      lg.gridZ = 64;
      lg.useThreads = true;
      lg.threads = 8;
      lg.exactHalf = true;
      // Ray-only flags must be ignored when backend != Rays.
      lg.useRayFace = true;
      lg.rayFace = 256;
      lg.rayBounceBc6h = true;

      CHECK(
        buildLightGridBakeSwitches(lg)
        == "capture harmonics limit4000 bounce4 bounceGain1.25 dirGain2 grid ( 32 32 64 ) mt8 exactHalf");
    }

    SECTION("rays mode enables ray-only switches and r_bakeRayTracing")
    {
      auto lg = LightGridBakeOptions{};
      lg.enabled = true;
      lg.useBackend = true;
      lg.backend = LightGridBackend::Rays;
      lg.useProjection = true;
      lg.projection = LightGridProjection::ExactSh;
      lg.useRayFace = true;
      lg.rayFace = 256;
      lg.useRaySub = true;
      lg.raySub = 2;
      lg.rayBounceBc6h = true;
      lg.useLightSetWindow = true;
      lg.lightSetWindow = 0.25;
      lg.useRayBackFaces = true;
      lg.rayBackFaces = LightGridRayBackFaces::WorldBackFaces;
      lg.useRayBatch = true;
      lg.rayBatch = 128;
      lg.useRayLights = true;
      lg.rayLights = "0 5, 12";
      lg.extraSwitches = "extraLg";

      CHECK(
        buildLightGridBakeSwitches(lg)
        == "rays exactSh rayFace256 raySub2 rayBounceBC6H lightSetWindow0.25 raySeeWorldBackFaces rayBatch128 rayLight0 rayLight5 rayLight12 extraLg");

      auto env = EnvProbeBakeOptions{};
      env.enabled = true;
      env.useThreads = true;
      env.threads = 6;
      env.noBounce = true;
      env.extraSwitches = "exactGgx";

      CHECK(buildEnvProbeBakeSwitches(env) == "mt6 noBounce exactGgx");

      CHECK(
        buildLightingBakesParameters(lg, env, "sanctum")
        == R"(+set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set win_allowMultipleInstances 1 +set com_waitPerFrame 1 +set r_bakeRayTracing 1 +devmap sanctum +wait 120 +bakeLightGrids rays exactSh rayFace256 raySub2 rayBounceBC6H lightSetWindow0.25 raySeeWorldBackFaces rayBatch128 rayLight0 rayLight5 rayLight12 extraLg +wait 60 +bakeEnvironmentProbes mt6 noBounce exactGgx +wait 60 +wait 10 +quit)");

      // Single-bake variants emit +set com_waitPerFrame 1 before +devmap, +wait 120 after
      // +devmap, +wait 60 after the enabled bake, and +wait 10 before +quit.
      auto lgOnly = LightGridBakeOptions{};
      lgOnly.enabled = true;
      const auto envOff = EnvProbeBakeOptions{};
      CHECK(
        buildLightingBakesParameters(lgOnly, envOff, "sanctum")
        == R"(+set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set win_allowMultipleInstances 1 +set com_waitPerFrame 1 +devmap sanctum +wait 120 +bakeLightGrids +wait 60 +wait 10 +quit)");

      const auto lgOff = LightGridBakeOptions{};
      auto envOnly = EnvProbeBakeOptions{};
      envOnly.enabled = true;
      envOnly.noBounce = true;
      CHECK(
        buildLightingBakesParameters(lgOff, envOnly, "sanctum")
        == R"(+set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set win_allowMultipleInstances 1 +set com_waitPerFrame 1 +devmap sanctum +wait 120 +bakeEnvironmentProbes noBounce +wait 60 +wait 10 +quit)");
    }
  }

  SECTION("buildLaunchParameters")
  {
    auto cfg = QuickCompileConfig{};
    cfg.launch.enabled = true;
    cfg.launch.loadMap = true;
    cfg.launch.mapCommand = LaunchMapCommand::Map;
    cfg.launch.extraSwitches = "+set r_fullscreen 0";

    CHECK(
      buildLaunchParameters(cfg, "arena")
      == R"(+set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set win_allowMultipleInstances 1 +map arena +set r_fullscreen 0)");

    // Folding lighting bakes into the launch session adds com_waitPerFrame,
    // r_bakeRayTracing, +wait 120 after the map command, and +wait 60 after each bake
    // command, with no +quit.
    cfg.lightGrid.enabled = true;
    cfg.lightGrid.useBackend = true;
    cfg.lightGrid.backend = LightGridBackend::Rays;
    cfg.envProbes.enabled = true;
    cfg.envProbes.noBounce = true;
    cfg.launch.runLightingBakesInLaunchSession = true;
    cfg.launch.mapCommand = LaunchMapCommand::DevMap;

    CHECK(
      buildLaunchParameters(cfg, "arena")
      == R"(+set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set win_allowMultipleInstances 1 +set com_waitPerFrame 1 +set r_bakeRayTracing 1 +devmap arena +wait 120 +bakeLightGrids rays +wait 60 +bakeEnvironmentProbes noBounce +wait 60 +set r_fullscreen 0)");

    // With +map and only one bake enabled.
    cfg.lightGrid = LightGridBakeOptions{};
    cfg.lightGrid.enabled = true;
    cfg.envProbes = EnvProbeBakeOptions{};
    cfg.launch.mapCommand = LaunchMapCommand::Map;
    cfg.launch.extraSwitches.clear();
    CHECK(
      buildLaunchParameters(cfg, "arena")
      == R"(+set fs_basepath "${GAME_DIR_PATH}" +set fs_game "${MODS[-1]}" +set win_allowMultipleInstances 1 +set com_waitPerFrame 1 +map arena +wait 120 +bakeLightGrids +wait 60)");
  }

  SECTION("buildQuickCompilePlan")
  {
    const auto gameInfo = makeDoom3InfoForTest();

    SECTION("orders export, dmap, AAS, acoustics, blocking lighting bakes, and launch")
    {
      auto cfg = QuickCompileConfig{};
      cfg.dmap.enabled = true;
      cfg.aas.enabled = true;
      cfg.acoustics.enabled = true;
      cfg.acoustics.fast = true;
      cfg.lightGrid.enabled = true;
      cfg.envProbes.enabled = true;
      cfg.launch.enabled = true;
      cfg.launch.runLightingBakesInLaunchSession = false;

      const auto plan = buildQuickCompilePlan(cfg, gameInfo);

      REQUIRE(plan.profile.tasks.size() == 5u);
      CHECK(std::holds_alternative<CompilationExportMap>(plan.profile.tasks[0]));

      const auto* dmapTask = std::get_if<CompilationRunTool>(&plan.profile.tasks[1]);
      REQUIRE(dmapTask != nullptr);
      CHECK(dmapTask->toolSpec == "${rbdmap}");
      CHECK(dmapTask->treatNonZeroResultCodeAsError);
      // Because AAS and Acoustics tabs are enabled, dmap automatically passes noAAS and
      // noAcousticBake (avoiding a double acoustic bake).
      CHECK(dmapTask->parameterSpec.find(" noAAS ") != std::string::npos);
      CHECK(dmapTask->parameterSpec.find(" noAcousticBake ") != std::string::npos);

      const auto* aasTask = std::get_if<CompilationRunTool>(&plan.profile.tasks[2]);
      REQUIRE(aasTask != nullptr);
      CHECK(aasTask->toolSpec == "${rbdmap}");
      CHECK(aasTask->treatNonZeroResultCodeAsError);

      const auto* acTask = std::get_if<CompilationRunTool>(&plan.profile.tasks[3]);
      REQUIRE(acTask != nullptr);
      CHECK(acTask->toolSpec == "${rbdoom3bfg}");
      CHECK(acTask->treatNonZeroResultCodeAsError);

      const auto* lightTask = std::get_if<CompilationRunTool>(&plan.profile.tasks[4]);
      REQUIRE(lightTask != nullptr);
      CHECK(lightTask->toolSpec == "${rbdoom3bfg}");
      CHECK(lightTask->treatNonZeroResultCodeAsError);
      CHECK(lightTask->parameterSpec.find("+bakeLightGrids") != std::string::npos);
      CHECK(lightTask->parameterSpec.find("+bakeEnvironmentProbes") != std::string::npos);
      CHECK(lightTask->parameterSpec.ends_with("+quit"));

      REQUIRE(plan.launch.has_value());
      CHECK(plan.launch->engineProfileId == "doom3bfg-rbdoom3bfg");
      CHECK(plan.launch->parameterSpec.find("+bakeLightGrids") == std::string::npos);
    }

    SECTION("in-session lighting bakes omit separate blocking bake step when launching")
    {
      auto cfg = QuickCompileConfig{};
      cfg.dmap.enabled = true;
      cfg.lightGrid.enabled = true;
      cfg.launch.enabled = true;
      cfg.launch.runLightingBakesInLaunchSession = true;

      const auto plan = buildQuickCompilePlan(cfg, gameInfo);
      REQUIRE(plan.profile.tasks.size() == 2u); // export + dmap only
      REQUIRE(plan.launch.has_value());
      CHECK(plan.launch->parameterSpec.find("+bakeLightGrids") != std::string::npos);
    }

    SECTION("in-session bake flag still runs blocking bake when launch is disabled")
    {
      auto cfg = QuickCompileConfig{};
      cfg.dmap.enabled = false;
      cfg.lightGrid.enabled = true;
      cfg.launch.enabled = false;
      cfg.launch.runLightingBakesInLaunchSession = true;

      const auto plan = buildQuickCompilePlan(cfg, gameInfo);
      REQUIRE(plan.profile.tasks.size() == 2u); // export + blocking lighting bake
      CHECK_FALSE(plan.launch.has_value());
    }

    SECTION("test export at camera configures _test path and info_player_start")
    {
      auto cfg = QuickCompileConfig{};
      cfg.dmap.enabled = true;
      cfg.launch.enabled = true;
      cfg.launch.testExportAtCamera = true;

      const auto plan = buildQuickCompilePlan(cfg, gameInfo);
      REQUIRE(plan.profile.tasks.size() == 2u);

      const auto* exportTask = std::get_if<CompilationExportMap>(&plan.profile.tasks[0]);
      REQUIRE(exportTask != nullptr);
      CHECK(
        exportTask->targetSpec
        == "${GAME_DIR_PATH}/${MODS[-1]}/maps/_test/${MAP_REL_NAME}.map");
      CHECK(exportTask->stripEntityPattern == "info_player_start");
      CHECK(
        exportTask->entityToAdd
        == Entity{{{EntityPropertyKeys::Classname, "info_player_start"}}});

      const auto* dmapTask = std::get_if<CompilationRunTool>(&plan.profile.tasks[1]);
      REQUIRE(dmapTask != nullptr);
      CHECK(dmapTask->parameterSpec.ends_with(R"("_test/${MAP_REL_NAME}")"));
      REQUIRE(plan.launch.has_value());
      CHECK(
        plan.launch->parameterSpec.find(R"(+devmap "_test/${MAP_REL_NAME}")")
        != std::string::npos);
    }

    SECTION("test export at camera is ignored when launch or dmap is disabled")
    {
      auto cfg = QuickCompileConfig{};
      cfg.dmap.enabled = true;
      cfg.launch.enabled = false;
      cfg.launch.testExportAtCamera = true;

      const auto plan = buildQuickCompilePlan(cfg, gameInfo);
      REQUIRE(plan.profile.tasks.size() == 2u);
      CHECK_FALSE(plan.launch.has_value());

      const auto* exportTask = std::get_if<CompilationExportMap>(&plan.profile.tasks[0]);
      REQUIRE(exportTask != nullptr);
      CHECK(
        exportTask->targetSpec
        == "${GAME_DIR_PATH}/${MODS[-1]}/maps/${MAP_REL_NAME}.map");
      CHECK_FALSE(exportTask->stripEntityPattern.has_value());
      CHECK_FALSE(exportTask->entityToAdd.has_value());

      const auto* dmapTask = std::get_if<CompilationRunTool>(&plan.profile.tasks[1]);
      REQUIRE(dmapTask != nullptr);
      CHECK(dmapTask->parameterSpec.ends_with(R"("${MAP_REL_NAME}")"));
      CHECK(dmapTask->parameterSpec.find("_test/") == std::string::npos);

      // With compile steps also off, testExportAtCamera alone does not trigger an export.
      cfg.dmap.enabled = false;
      const auto emptyPlan = buildQuickCompilePlan(cfg, gameInfo);
      CHECK(emptyPlan.profile.tasks.empty());
      CHECK_FALSE(emptyPlan.launch.has_value());

      // With launch enabled but dmap disabled, testExportAtCamera is ignored so an
      // uncompiled _test/<map>.map is never exported or launched (A5-6).
      cfg.launch.enabled = true;
      const auto launchOnlyPlan = buildQuickCompilePlan(cfg, gameInfo);
      CHECK(launchOnlyPlan.profile.tasks.empty());
      REQUIRE(launchOnlyPlan.launch.has_value());
      CHECK(launchOnlyPlan.launch->parameterSpec.find("_test/") == std::string::npos);
      CHECK(
        launchOnlyPlan.launch->parameterSpec.find(R"(+devmap "${MAP_REL_NAME}")")
        != std::string::npos);
    }

    SECTION("explicit dmap acoustic mode is preserved when Acoustics tab is enabled")
    {
      auto cfg = QuickCompileConfig{};
      cfg.dmap.enabled = true;
      cfg.dmap.useAcousticMode = true;
      cfg.dmap.acousticMode = DmapAcousticMode::AcousticFast;
      cfg.acoustics.enabled = true;
      cfg.launch.enabled = false;

      const auto plan = buildQuickCompilePlan(cfg, gameInfo);
      REQUIRE(plan.profile.tasks.size() == 3u);

      const auto* dmapTask = std::get_if<CompilationRunTool>(&plan.profile.tasks[1]);
      REQUIRE(dmapTask != nullptr);
      CHECK(dmapTask->parameterSpec.find(" acousticFast ") != std::string::npos);
      CHECK(dmapTask->parameterSpec.find("noAcousticBake") == std::string::npos);
    }
  }

  SECTION("countEngineCommandLineWords and findOverlongEngineCommandLines")
  {
    CHECK(countEngineCommandLineWords("") == 0u);
    CHECK(countEngineCommandLineWords("   \t\r\n  ") == 0u);
    // raw strings with quotes and backslashes are kept out of the CHECK macro: MSVC
    // cannot turn them into the text of the expression
    const auto quotedPath = std::string{R"(+set fs_basepath "C:\Program Files\Doom 3 BFG")"};
    const auto escapedTrailingBackslash =
      std::string{R"(+set fs_basepath "C:\Games\Doom 3\\" +quit)"};
    const auto escapedInnerQuotes =
      std::string{R"(+set title "hello \"world\" today" +quit)"};
    const auto emptyAndSpaces = std::string{R"(+set a "" +devmap "my cool map" +quit)"};
    CHECK(countEngineCommandLineWords(quotedPath) == 3u);
    CHECK(countEngineCommandLineWords(escapedTrailingBackslash) == 4u);
    CHECK(countEngineCommandLineWords(escapedInnerQuotes) == 4u);
    CHECK(countEngineCommandLineWords(emptyAndSpaces) == 6u);

    // Unquoted punctuation outside idLexer::ReadName's [A-Za-z0-9_-/:.\ ] splits tokens;
    // quoted forms stay a single word (A5-3).
    CHECK(countEngineCommandLineWords("aas48+aas96") == 2u);
    CHECK(countEngineCommandLineWords("room(1)") == 3u);
    const auto quotedPunctuation = std::string{R"raw("aas48+aas96" "room(1)")raw"};
    CHECK(countEngineCommandLineWords(quotedPunctuation) == 2u);
    const auto winArgs = std::vector<std::string>{
      "+set",
      "fs_basepath",
      R"raw(W:\Games\Doom3(BFG))raw",
      "aas48+aas96",
      "bob's_crypt",
      "(",
      "32",
      ")",
      "plain_map",
    };
    const auto expectedWinArgs = std::string{
      R"raw(+set fs_basepath "W:\Games\Doom3(BFG)" "aas48+aas96" "bob's_crypt" ( 32 ) plain_map)raw"};
    CHECK(formatWindowsNativeArguments(winArgs) == expectedWinArgs);

    auto vars = el::VariableTable{};
    vars.set("GAME_DIR_PATH", el::Value{R"(C:\Program Files\Doom 3 BFG)"});
    vars.set("MODS", el::Value{el::ArrayType{el::Value{"base"}}});
    vars.set("MAP_BASE_NAME", el::Value{"my cool map"});

    SECTION("allows steps at or below 64 words and ignores standalone rbdmap")
    {
      auto cfg = QuickCompileConfig{};
      cfg.dmap.enabled = true;
      cfg.dmap.runner = DmapRunner::Rbdmap;
      // Standalone rbdmap does not hit the game engine's 64-word limit.
      auto seventyWords = std::string{};
      for (int i = 0; i < 70; ++i)
      {
        seventyWords += " w" + std::to_string(i);
      }
      cfg.dmap.extraSwitches = seventyWords;
      cfg.launch.enabled = true;

      CHECK(findOverlongEngineCommandLines(cfg, vars).empty());
    }

    SECTION("enforces exact 64-word boundary on engine steps with interpolated variables")
    {
      auto cfg = QuickCompileConfig{};
      cfg.dmap.enabled = false;
      cfg.launch.enabled = true;
      cfg.launch.loadMap = true;
      // Base launch line has 11 words:
      // +set fs_basepath "C:\Program Files\Doom 3 BFG" +set fs_game "base"
      // +set win_allowMultipleInstances 1 +devmap "my cool map"
      REQUIRE(
        countEngineCommandLineWords(
          R"(+set fs_basepath "C:\Program Files\Doom 3 BFG" +set fs_game "base" +set win_allowMultipleInstances 1 +devmap "my cool map")")
        == 11u);

      auto extra53 = std::string{};
      for (int i = 0; i < 53; ++i)
      {
        extra53 += " a" + std::to_string(i);
      }
      cfg.launch.extraSwitches = extra53;
      CHECK(findOverlongEngineCommandLines(cfg, vars).empty());

      // Adding 1 more word (via an interpolated EL variable) crosses 64 -> 65.
      vars.set("EXTRA_FLAG", el::Value{"oneMore"});
      cfg.launch.extraSwitches = extra53 + " ${EXTRA_FLAG}";
      const auto overlong = findOverlongEngineCommandLines(cfg, vars);
      REQUIRE(overlong.size() == 1u);
      CHECK(overlong[0].stepName == "Launch");
      CHECK(overlong[0].wordCount == 65u);
    }

    SECTION("reports overlong blocking lighting bake and in-engine dmap steps")
    {
      auto cfg = QuickCompileConfig{};
      cfg.dmap.enabled = true;
      cfg.dmap.runner = DmapRunner::InEngine;
      cfg.lightGrid.enabled = true;
      cfg.launch.enabled = false;

      auto sixtyWords = std::string{};
      for (int i = 0; i < 60; ++i)
      {
        sixtyWords += " f" + std::to_string(i);
      }
      cfg.dmap.extraSwitches = sixtyWords;
      cfg.lightGrid.extraSwitches = sixtyWords;

      const auto overlong = findOverlongEngineCommandLines(cfg, vars);
      REQUIRE(overlong.size() == 2u);
      CHECK(overlong[0].stepName == "Map compile (dmap)");
      CHECK(overlong[0].wordCount == 72u);
      CHECK(overlong[1].stepName == "Lighting bakes");
      CHECK(overlong[1].wordCount == 82u);
    }

    SECTION("counts lighting bake +wait words in inline launch and handles trailing backslash on GAME_DIR_PATH")
    {
      auto trailingVars = el::VariableTable{};
      trailingVars.set("GAME_DIR_PATH", el::Value{R"(W:\Doom3BFG\)"});
      trailingVars.set("MODS", el::Value{el::ArrayType{el::Value{"base"}}});
      trailingVars.set("MAP_BASE_NAME", el::Value{"my cool map"});

      auto cfg = QuickCompileConfig{};
      cfg.dmap.enabled = false;
      cfg.lightGrid.enabled = true;
      cfg.envProbes.enabled = true;
      cfg.launch.enabled = true;
      cfg.launch.loadMap = true;
      cfg.launch.runLightingBakesInLaunchSession = true;

      // Inline launch with both bakes has 22 base words (including
      // win_allowMultipleInstances, com_waitPerFrame, +wait 120, +wait 60, +wait 60);
      // adding 50 extras gives 72 words (> 64).
      for (int i = 0; i < 50; ++i)
      {
        cfg.launch.extraSwitches += " e" + std::to_string(i);
      }

      const auto overlong = findOverlongEngineCommandLines(cfg, trailingVars);
      REQUIRE(overlong.size() == 1u);
      CHECK(overlong[0].stepName == "Launch");
      CHECK(overlong[0].wordCount == 72u);
    }
  }

  SECTION("serialization round-trip and parse errors")
  {
    auto original = QuickCompileConfig{};
    original.dmap.enabled = true;
    original.dmap.runner = DmapRunner::InEngine;
    original.dmap.useLightCarveMode = true;
    original.dmap.lightCarveMode = DmapLightCarveMode::LightCarve;
    original.dmap.useAasMode = true;
    original.dmap.aasMode = DmapAasMode::AasTypes;
    original.dmap.aasTypes = "aas48 aas96";
    original.dmap.useAcousticMode = true;
    original.dmap.acousticMode = DmapAcousticMode::AcousticFast;
    original.dmap.useBlockSize = true;
    original.dmap.blockSizeX = 512;
    original.dmap.blockSizeY = 512;
    original.dmap.blockSizeZ = 256;
    original.dmap.useChunkGrid = true;
    original.dmap.chunkGrid = 1024;
    original.dmap.noTjunc = true;
    original.dmap.phaseTimes = false;
    original.dmap.extraSwitches = "extraDmap";
    original.aas.enabled = true;
    original.aas.command = AasCommand::RunReachInEngine;
    original.aas.routerBake = false;
    original.aas.usePatches = true;
    original.acoustics.enabled = true;
    original.acoustics.fast = true;
    original.lightGrid.enabled = true;
    original.lightGrid.useBackend = true;
    original.lightGrid.backend = LightGridBackend::Rays;
    original.lightGrid.useProjection = true;
    original.lightGrid.projection = LightGridProjection::ExactSh;
    original.lightGrid.useBounceGain = true;
    original.lightGrid.bounceGain = 1.5;
    original.lightGrid.useRayFace = true;
    original.lightGrid.rayFace = 256;
    original.lightGrid.useRayBackFaces = true;
    original.lightGrid.rayBackFaces = LightGridRayBackFaces::AllBackFaces;
    original.lightGrid.useRayLights = true;
    original.lightGrid.rayLights = "1 4";
    original.envProbes.enabled = true;
    original.envProbes.useThreads = true;
    original.envProbes.threads = 12;
    original.envProbes.noBounce = true;
    original.launch.enabled = true;
    original.launch.mapCommand = LaunchMapCommand::Map;
    original.launch.testExportAtCamera = true;
    original.launch.runLightingBakesInLaunchSession = true;
    original.launch.engineProfileId = "doom3bfg-rbdoom3bfg";
    original.launch.extraSwitches = "+set r_fullscreen 0";

    auto stream = std::stringstream{};
    stream << toValue(original);

    const auto parsed = parseQuickCompileConfig(stream.str());
    REQUIRE(parsed.is_success());
    CHECK(parsed.value() == original);

    // Clamps out-of-range maxSurfaceVerts on load and ignores legacy acoustics
    // extraSwitches without error.
    const auto clampedLow = parseQuickCompileConfig(
      R"({"version": 1, "dmap": {"maxSurfaceVerts": 1}, "acoustics": {"enabled": true, "fast": true, "extraSwitches": "-v"} })");
    REQUIRE(clampedLow.is_success());
    CHECK(clampedLow.value().dmap.maxSurfaceVerts == 3);
    CHECK(clampedLow.value().acoustics.enabled);
    CHECK(clampedLow.value().acoustics.fast);

    const auto clampedHigh = parseQuickCompileConfig(
      R"({"version": 1, "dmap": {"maxSurfaceVerts": 100000} })");
    REQUIRE(clampedHigh.is_success());
    CHECK(clampedHigh.value().dmap.maxSurfaceVerts == 65535);

    CHECK(parseQuickCompileConfig("").is_error());
    CHECK(parseQuickCompileConfig("{}").is_error());
    CHECK(parseQuickCompileConfig(R"({"version": 2})").is_error());
    CHECK(parseQuickCompileConfig(R"({"version": 1, "dmap": {"runner": "bogus"} })")
            .is_error());
  }
}

} // namespace tb::mdl
