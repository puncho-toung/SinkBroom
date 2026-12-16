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

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTextDocument>
#include <QTextEdit>
#include <QtTest/QSignalSpy>

#include "CmdTool.h"
#include "base/Logger.h"
#include "base/NotifierConnection.h"
#include "base/PreferenceManager.h"
#include "el/Interpolate.h"
#include "fs/TestEnvironment.h"
#include "gl/GlManager.h"
#include "gl/PerspectiveCamera.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/GameManager.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/QuickCompileConfig.h"
#include "ui/AppControllerFixture.h"
#include "ui/CatchConfig.h"
#include "ui/CompilationVariables.h"
#include "ui/GameToolAutoDetect.h"
#include "ui/MapDocument.h"
#include "ui/QuickCompileDialog.h"

#include "kd/cmd_utils.h"
#include "kd/invoke.h"
#include "kd/result.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

namespace tb::ui
{
namespace
{

constexpr auto Doom3DialogGameConfig = R"json({
    "version": 9,
    "name": "Doom 3 BFG",
    "icon": "Icon.png",
    "fileformats": [
        { "format": "Doom3 (Valve)" }
    ],
    "filesystem": {
        "searchpath": "base",
        "packageformat": { "extension": ".pk4", "format": "zip" }
    },
    "materials": {
        "root": "textures",
        "extensions": [".tga"],
        "shaderSearchPath": "materials",
        "shaderExtensions": [".mtr"]
    },
    "entities": {
        "definitions": [],
        "defaultcolor": "0.6 0.6 0.6 1.0"
    },
    "tags": {
        "brush": [],
        "brushface": []
    },
    "compilationTools": [
        { "name": "rbdmap" },
        { "name": "rbdoom3bfg" },
        { "name": "aasrouterbake" }
    ]
})json";

const mdl::CompilationTool& findToolRef(
  const mdl::GameInfo& info, const std::string_view name)
{
  const auto it = std::ranges::find_if(
    info.gameConfig.compilationTools,
    [&](const auto& tool) { return tool.name == name; });
  REQUIRE(it != info.gameConfig.compilationTools.end());
  return *it;
}

} // namespace

TEST_CASE("QuickCompileDialog")
{
  using namespace Catch::Matchers;
  using namespace std::chrono_literals;

  auto appControllerFixture = AppControllerFixture{[](const auto& writeGameConfig) {
    writeGameConfig("Doom3BFG", Doom3DialogGameConfig, std::nullopt, std::nullopt);
  }};
  auto& appController = appControllerFixture.appController();
  const auto* gameInfo = appController.gameManager().gameInfo("Doom 3 BFG");
  REQUIRE(gameInfo != nullptr);

  auto& prefs = PreferenceManager::instance();
  const auto& gamePathPref = gameInfo->gamePathPreference;
  const auto& rbdmapPref = findToolRef(*gameInfo, "rbdmap").pathPreference;
  const auto& enginePref = findToolRef(*gameInfo, "rbdoom3bfg").pathPreference;
  const auto& routerPref = findToolRef(*gameInfo, "aasrouterbake").pathPreference;

  const auto resetPrefs = kdl::invoke_later{[&]() {
    prefs.set(gamePathPref, std::filesystem::path{});
    prefs.set(rbdmapPref, std::filesystem::path{});
    prefs.set(enginePref, std::filesystem::path{});
    prefs.set(routerPref, std::filesystem::path{});
    prefs.saveChanges();
  }};

  auto document = MapDocument::createDocument(
                    appController.environmentConfig(),
                    *gameInfo,
                    mdl::MapFormat::Doom3_Valve,
                    vm::bbox3d{8192.0},
                    appController.taskManager(),
                    appController.glManager().resourceManager())
                  | kdl::value();
  auto camera = gl::PerspectiveCamera{};
  const auto cameraProvider = [&]() -> const gl::PerspectiveCamera& { return camera; };

  SECTION("creates the five required tabs and persists edits per game")
  {
    auto dialog = QuickCompileDialog{appController, *document, cameraProvider};

    auto* tabs = dialog.findChild<QTabWidget*>("QuickCompileDialog_Tabs");
    REQUIRE(tabs != nullptr);
    REQUIRE(tabs->count() == 5);
    CHECK(tabs->tabText(0) == "Map compile");
    CHECK(tabs->tabText(1) == "AAS");
    CHECK(tabs->tabText(2) == "Acoustics");
    CHECK(tabs->tabText(3) == "Lighting bakes");
    CHECK(tabs->tabText(4) == "Launch");

    // Acoustics tab has no Extra switches field (m3), Launch tab explains profile params
    // (m9), and max surface verts spin box is clamped to 3..65535 without keyboard
    // tracking (m5, m7).
    CHECK(dialog.findChild<QLineEdit*>("QuickCompileDialog_AcousticsExtraSwitches") == nullptr);

    auto* profileNote =
      dialog.findChild<QLabel*>("QuickCompileDialog_LaunchProfileParamsNote");
    REQUIRE(profileNote != nullptr);
    CHECK(
      profileNote->text()
      == "The profile's own parameters are not used here: the line is built from this "
         "window. Add what you need under Extra switches.");

    auto* useMaxVerts =
      dialog.findChild<QCheckBox*>("QuickCompileDialog_DmapUseMaxSurfaceVerts");
    auto* maxVertsSpin =
      dialog.findChild<QSpinBox*>("QuickCompileDialog_DmapMaxSurfaceVerts");
    REQUIRE(useMaxVerts != nullptr);
    REQUIRE(maxVertsSpin != nullptr);
    CHECK(maxVertsSpin->minimum() == 3);
    CHECK(maxVertsSpin->maximum() == 65535);
    CHECK_FALSE(maxVertsSpin->keyboardTracking());
    useMaxVerts->setChecked(true);
    CHECK(maxVertsSpin->isEnabled());

    // Exclusive dropdown stays disabled until its group checkbox is ticked.
    auto* useLightCarve = dialog.findChild<QCheckBox*>("QuickCompileDialog_DmapUseLightCarve");
    auto* lightCarveCombo = dialog.findChild<QComboBox*>("QuickCompileDialog_DmapLightCarveMode");
    REQUIRE(useLightCarve != nullptr);
    REQUIRE(lightCarveCombo != nullptr);
    CHECK_FALSE(useLightCarve->isChecked());
    CHECK_FALSE(lightCarveCombo->isEnabled());

    useLightCarve->setChecked(true);
    CHECK(lightCarveCombo->isEnabled());

    auto* acousticsEnabled =
      dialog.findChild<QCheckBox*>("QuickCompileDialog_AcousticsEnabled");
    auto* acousticsFast = dialog.findChild<QCheckBox*>("QuickCompileDialog_AcousticsFast");
    auto* launchExtra =
      dialog.findChild<QLineEdit*>("QuickCompileDialog_LaunchExtraSwitches");
    REQUIRE(acousticsEnabled != nullptr);
    REQUIRE(acousticsFast != nullptr);
    REQUIRE(launchExtra != nullptr);

    acousticsEnabled->setChecked(true);
    acousticsFast->setChecked(true);

    // Line edit writes only when editing finishes, not per keystroke (m7).
    auto saveCount = 0;
    auto saveConn = NotifierConnection{};
    saveConn += appController.gameManager().quickCompileConfigDidChangeNotifier.connect(
      [&](const mdl::GameInfo&) { ++saveCount; });

    launchExtra->setText("+set r_fullscreen 0");
    CHECK(saveCount == 0);
    CHECK(gameInfo->quickCompileConfig.launch.extraSwitches.empty());

    emit launchExtra->editingFinished();
    CHECK(saveCount == 1);

    // Stepping a spin box does not write to disk on each step; finishing the edit writes
    // once.
    maxVertsSpin->stepDown();
    maxVertsSpin->stepDown();
    CHECK(saveCount == 1);
    emit maxVertsSpin->editingFinished();
    CHECK(saveCount == 2);
    CHECK(gameInfo->quickCompileConfig.dmap.maxSurfaceVerts == maxVertsSpin->value());

    // Verify per-game persistence via GameManager.
    CHECK(gameInfo->quickCompileConfig.dmap.useLightCarveMode);
    CHECK(gameInfo->quickCompileConfig.acoustics.enabled);
    CHECK(gameInfo->quickCompileConfig.acoustics.fast);
    CHECK(gameInfo->quickCompileConfig.launch.extraSwitches == "+set r_fullscreen 0");

    // A second dialog instance loads the persisted choices.
    auto reloaded = QuickCompileDialog{appController, *document, cameraProvider};
    CHECK(
      reloaded.findChild<QCheckBox*>("QuickCompileDialog_DmapUseLightCarve")->isChecked());
    CHECK(
      reloaded.findChild<QCheckBox*>("QuickCompileDialog_AcousticsFast")->isChecked());
    CHECK(
      reloaded.findChild<QLineEdit*>("QuickCompileDialog_LaunchExtraSwitches")->text()
      == "+set r_fullscreen 0");
  }

  SECTION("disables AAS Extra switches with a tooltip while routerMap is chosen")
  {
    auto dialog = QuickCompileDialog{appController, *document, cameraProvider};

    auto* aasEnabled = dialog.findChild<QCheckBox*>("QuickCompileDialog_AasEnabled");
    auto* aasCommand = dialog.findChild<QComboBox*>("QuickCompileDialog_AasCommand");
    auto* aasExtra = dialog.findChild<QLineEdit*>("QuickCompileDialog_AasExtraSwitches");
    REQUIRE(aasEnabled != nullptr);
    REQUIRE(aasCommand != nullptr);
    REQUIRE(aasExtra != nullptr);

    aasEnabled->setChecked(true);
    CHECK(aasExtra->isEnabled());

    const auto routerIdx =
      aasCommand->findData(static_cast<int>(mdl::AasCommand::RouterMapRbdmap));
    REQUIRE(routerIdx >= 0);
    aasCommand->setCurrentIndex(routerIdx);

    CHECK_FALSE(aasExtra->isEnabled());
    CHECK_THAT(aasExtra->toolTip().toStdString(), ContainsSubstring("routerMap"));

    const auto runAasIdx =
      aasCommand->findData(static_cast<int>(mdl::AasCommand::RunAasRbdmap));
    REQUIRE(runAasIdx >= 0);
    aasCommand->setCurrentIndex(runAasIdx);
    CHECK(aasExtra->isEnabled());
  }

  SECTION("syncs options across two open dialogs for the same game")
  {
    auto dialog1 = QuickCompileDialog{appController, *document, cameraProvider};
    auto dialog2 = QuickCompileDialog{appController, *document, cameraProvider};

    auto* useLightCarve1 =
      dialog1.findChild<QCheckBox*>("QuickCompileDialog_DmapUseLightCarve");
    auto* useLightCarve2 =
      dialog2.findChild<QCheckBox*>("QuickCompileDialog_DmapUseLightCarve");
    auto* acousticsFast1 =
      dialog1.findChild<QCheckBox*>("QuickCompileDialog_AcousticsFast");
    auto* acousticsFast2 =
      dialog2.findChild<QCheckBox*>("QuickCompileDialog_AcousticsFast");
    REQUIRE(useLightCarve1 != nullptr);
    REQUIRE(useLightCarve2 != nullptr);
    REQUIRE(acousticsFast1 != nullptr);
    REQUIRE(acousticsFast2 != nullptr);

    useLightCarve1->setChecked(true);
    CHECK(useLightCarve2->isChecked());

    // Editing in dialog2 preserves dialog1's edit instead of writing stale options.
    acousticsFast2->setChecked(true);
    CHECK(acousticsFast1->isChecked());
    CHECK(gameInfo->quickCompileConfig.dmap.useLightCarveMode);
    CHECK(gameInfo->quickCompileConfig.acoustics.fast);
  }

  SECTION("offers switching to in-engine compile when rbdmap is missing and game is set")
  {
    auto env = fs::TestEnvironment{};
    prefs.set(gamePathPref, env.dir());
    prefs.set(rbdmapPref, std::filesystem::path{});
    prefs.set(enginePref, std::filesystem::path{CMD_TOOL_PATH});
    prefs.saveChanges();

    auto dialog = QuickCompileDialog{appController, *document, cameraProvider};

    auto* banner = dialog.findChild<QFrame*>("QuickCompileDialog_WarningBanner");
    auto* useInEngineBtn =
      dialog.findChild<QPushButton*>("QuickCompileDialog_UseInEngineButton");
    REQUIRE(banner != nullptr);
    REQUIRE(useInEngineBtn != nullptr);

    CHECK_FALSE(banner->isHidden());
    CHECK_FALSE(useInEngineBtn->isHidden());

    useInEngineBtn->click();

    CHECK(gameInfo->quickCompileConfig.dmap.runner == mdl::DmapRunner::InEngine);
    CHECK(banner->isHidden());
  }

  SECTION("keeps routerMap on rbdmap and warns when switching compile steps to in-engine")
  {
    auto env = fs::TestEnvironment{};
    prefs.set(gamePathPref, env.dir());
    prefs.set(rbdmapPref, std::filesystem::path{});
    prefs.set(enginePref, std::filesystem::path{CMD_TOOL_PATH});
    prefs.saveChanges();

    auto cfg = mdl::QuickCompileConfig{};
    cfg.dmap.enabled = true;
    cfg.dmap.runner = mdl::DmapRunner::Rbdmap;
    cfg.aas.enabled = true;
    cfg.aas.command = mdl::AasCommand::RouterMapRbdmap;
    cfg.aas.routerBake = false;
    auto logger = NullLogger{};
    REQUIRE(
      appController.gameManager()
        .updateQuickCompileConfig("Doom 3 BFG", cfg, logger)
        .is_success());

    auto dialog = QuickCompileDialog{appController, *document, cameraProvider};

    auto* banner = dialog.findChild<QFrame*>("QuickCompileDialog_WarningBanner");
    auto* warningLabel = dialog.findChild<QLabel*>("QuickCompileDialog_WarningLabel");
    auto* useInEngineBtn =
      dialog.findChild<QPushButton*>("QuickCompileDialog_UseInEngineButton");
    REQUIRE(banner != nullptr);
    REQUIRE(warningLabel != nullptr);
    REQUIRE(useInEngineBtn != nullptr);

    CHECK_FALSE(useInEngineBtn->isHidden());
    useInEngineBtn->click();

    CHECK(gameInfo->quickCompileConfig.dmap.runner == mdl::DmapRunner::InEngine);
    CHECK(gameInfo->quickCompileConfig.aas.command == mdl::AasCommand::RouterMapRbdmap);
    CHECK(useInEngineBtn->isHidden());
    CHECK_FALSE(banner->isHidden());
    CHECK_THAT(warningLabel->text().toStdString(), ContainsSubstring("routerMap"));
    CHECK_THAT(warningLabel->text().toStdString(), ContainsSubstring("rbdmap"));
  }

  SECTION("blocks run and warns when an engine command line exceeds 64 words")
  {
    auto env = fs::TestEnvironment{};
    prefs.set(gamePathPref, env.dir());
    prefs.set(rbdmapPref, std::filesystem::path{CMD_TOOL_PATH});
    prefs.set(enginePref, std::filesystem::path{CMD_TOOL_PATH});
    prefs.saveChanges();

    auto cfg = mdl::QuickCompileConfig{};
    cfg.dmap.enabled = false;
    cfg.lightGrid.enabled = true;
    cfg.launch.enabled = false;
    for (int i = 0; i < 60; ++i)
    {
      cfg.lightGrid.extraSwitches += " w" + std::to_string(i);
    }
    auto logger = NullLogger{};
    REQUIRE(
      appController.gameManager()
        .updateQuickCompileConfig("Doom 3 BFG", cfg, logger)
        .is_success());

    auto dialog = QuickCompileDialog{appController, *document, cameraProvider};

    auto* banner = dialog.findChild<QFrame*>("QuickCompileDialog_WarningBanner");
    auto* warningLabel = dialog.findChild<QLabel*>("QuickCompileDialog_WarningLabel");
    auto* output = dialog.findChild<QTextEdit*>("QuickCompileDialog_Output");
    REQUIRE(banner != nullptr);
    REQUIRE(warningLabel != nullptr);
    REQUIRE(output != nullptr);

    CHECK_FALSE(banner->isHidden());
    CHECK_THAT(warningLabel->text().toStdString(), ContainsSubstring("Lighting bakes"));
    CHECK_THAT(warningLabel->text().toStdString(), ContainsSubstring("82 words"));

    auto startedSpy = QSignalSpy{&dialog, &QuickCompileDialog::runStarted};
    auto endedSpy = QSignalSpy{&dialog, &QuickCompileDialog::runEnded};

    dialog.startCompileAndLaunch(false);
    QApplication::processEvents();

    CHECK(startedSpy.count() == 0);
    CHECK(endedSpy.count() == 0);
    CHECK_FALSE(dialog.running());
    CHECK_THAT(output->toPlainText().toStdString(), ContainsSubstring("Lighting bakes"));
    CHECK_THAT(output->toPlainText().toStdString(), ContainsSubstring("82 words"));
  }

  SECTION("sanitizes trailing backslash on game path in CompilationVariables")
  {
    const auto trailingGamePath = std::string{R"(W:\Doom3BFG\)"};
    const auto expectedGamePath = std::string{R"(W:\Doom3BFG)"};
    const auto subMap = std::string{R"(sub\my map)"};

    prefs.set(gamePathPref, std::filesystem::path{trailingGamePath});
    prefs.saveChanges();

    const auto vars = CompilationVariables{document->map(), ""};
    const auto params = mdl::buildDmapParameters(mdl::DmapOptions{}, false, subMap);
    const auto interpolated = el::interpolate(vars, params);
    REQUIRE(interpolated.is_success());

    const auto argv = kdl::cmd_parse_args(interpolated.value());
    const auto expectedArgv = std::vector<std::string>{
      "-nogui", "+set", "fs_basepath", expectedGamePath, "+set", "fs_game", "base",
      subMap};
    CHECK(argv == expectedArgv);
  }

  SECTION("queries the current camera from the provider at run time")
  {
    auto env = fs::TestEnvironment{};
    prefs.set(gamePathPref, env.dir());
    prefs.set(rbdmapPref, env.dir() / "nonexistent_rbdmap");
    prefs.set(enginePref, std::filesystem::path{CMD_TOOL_PATH});
    prefs.saveChanges();

    auto cam1 = gl::PerspectiveCamera{};
    cam1.moveTo(vm::vec3f{10.0f, 20.0f, 30.0f});
    auto cam2 = gl::PerspectiveCamera{};
    cam2.moveTo(vm::vec3f{123.0f, 456.0f, 789.0f});
    const gl::PerspectiveCamera* activeCamera = &cam1;

    auto cfg = mdl::QuickCompileConfig{};
    cfg.dmap.enabled = true;
    cfg.dmap.runner = mdl::DmapRunner::Rbdmap;
    cfg.launch.enabled = true;
    cfg.launch.testExportAtCamera = true;
    auto logger = NullLogger{};
    REQUIRE(
      appController.gameManager()
        .updateQuickCompileConfig("Doom 3 BFG", cfg, logger)
        .is_success());

    auto dialog = QuickCompileDialog{
      appController,
      *document,
      [&]() -> const gl::PerspectiveCamera& { return *activeCamera; }};

    // Simulate a layout change replacing the perspective camera after dialog creation.
    activeCamera = &cam2;

    auto endedSpy = QSignalSpy{&dialog, &QuickCompileDialog::runEnded};
    dialog.startCompileAndLaunch(false);

    const auto deadline = std::chrono::steady_clock::now() + 5000ms;
    while (endedSpy.isEmpty() && std::chrono::steady_clock::now() < deadline)
    {
      QApplication::processEvents();
    }

    REQUIRE(endedSpy.count() == 1);
    const auto exportedPath =
      std::filesystem::path{"base/maps/_test"}
      / (document->map().path().stem().string() + ".map");
    REQUIRE(env.fileExists(exportedPath));
    CHECK_THAT(env.loadFile(exportedPath), ContainsSubstring("123 456 789"));
  }

  SECTION("stops chain and skips launch when a compile step fails")
  {
    auto env = fs::TestEnvironment{};
    prefs.set(gamePathPref, env.dir());
    // Missing binary fails the dmap step immediately.
    prefs.set(rbdmapPref, env.dir() / "nonexistent_rbdmap");
    prefs.set(enginePref, std::filesystem::path{CMD_TOOL_PATH});
    prefs.saveChanges();

    auto cfg = mdl::QuickCompileConfig{};
    cfg.dmap.enabled = true;
    cfg.dmap.runner = mdl::DmapRunner::Rbdmap;
    cfg.launch.enabled = true;
    auto logger = NullLogger{};
    REQUIRE(
      appController.gameManager()
        .updateQuickCompileConfig("Doom 3 BFG", cfg, logger)
        .is_success());

    auto dialog = QuickCompileDialog{appController, *document, cameraProvider};
    auto endedSpy = QSignalSpy{&dialog, &QuickCompileDialog::runEnded};

    dialog.startCompileAndLaunch(false);

    const auto deadline = std::chrono::steady_clock::now() + 5000ms;
    while (endedSpy.isEmpty() && std::chrono::steady_clock::now() < deadline)
    {
      QApplication::processEvents();
    }

    REQUIRE(endedSpy.count() == 1);
    CHECK(endedSpy.at(0).at(0).toBool() == false);

    auto* output = dialog.findChild<QTextEdit*>("QuickCompileDialog_Output");
    REQUIRE(output != nullptr);
    CHECK_THAT(
      output->toPlainText().toStdString(),
      ContainsSubstring("skipping game launch"));
  }

  SECTION("preserves maps/ subfolder in MAP_REL_NAME and falls back outside maps/")
  {
    auto env = fs::TestEnvironment{};
    env.createDirectory("base/maps/game");
    prefs.set(gamePathPref, env.dir());
    prefs.saveChanges();

    const auto nestedMapPath = env.dir() / "base/maps/game/mars_city1.map";
    REQUIRE(document->map().saveAs(nestedMapPath).is_success());

    const auto nestedVars = CompilationVariables{document->map(), env.dir().string()};
    CHECK(el::interpolate(nestedVars, "${MAP_BASE_NAME}") == Result<std::string>{"mars_city1"});
    CHECK(
      el::interpolate(nestedVars, "${MAP_REL_NAME}")
      == Result<std::string>{"game/mars_city1"});

    const auto outsideMapPath = env.dir() / "work/standalone.map";
    env.createDirectory("work");
    REQUIRE(document->map().saveAs(outsideMapPath).is_success());

    const auto outsideVars = CompilationVariables{document->map(), env.dir().string()};
    CHECK(
      el::interpolate(outsideVars, "${MAP_REL_NAME}")
      == Result<std::string>{"standalone"});
  }

  SECTION("disables Test export at camera while dmap is off and bounds output pane")
  {
    auto dialog = QuickCompileDialog{appController, *document, cameraProvider};

    auto* dmapEnabled = dialog.findChild<QCheckBox*>("QuickCompileDialog_DmapEnabled");
    auto* testExport =
      dialog.findChild<QCheckBox*>("QuickCompileDialog_LaunchTestExport");
    auto* output = dialog.findChild<QTextEdit*>("QuickCompileDialog_Output");
    REQUIRE(dmapEnabled != nullptr);
    REQUIRE(testExport != nullptr);
    REQUIRE(output != nullptr);

    CHECK(testExport->isEnabled());
    dmapEnabled->setChecked(false);
    CHECK_FALSE(testExport->isEnabled());
    dmapEnabled->setChecked(true);
    CHECK(testExport->isEnabled());

    CHECK_FALSE(output->isUndoRedoEnabled());
    CHECK(output->document()->maximumBlockCount() == 50000);
  }

  SECTION("checks aasrouterbake directly in Game Path rather than the tool preference")
  {
    const auto routerExe = expectedToolExecutableFilename("aasrouterbake");
    REQUIRE(routerExe.has_value());

    auto env = fs::TestEnvironment{};
    prefs.set(gamePathPref, env.dir());
    prefs.set(rbdmapPref, std::filesystem::path{CMD_TOOL_PATH});
    prefs.set(enginePref, std::filesystem::path{CMD_TOOL_PATH});
    // Pointing the preference outside Game Path must NOT silence the warning (A5-7).
    prefs.set(routerPref, std::filesystem::path{CMD_TOOL_PATH});
    prefs.saveChanges();

    auto cfg = mdl::QuickCompileConfig{};
    cfg.dmap.enabled = false;
    cfg.aas.enabled = true;
    cfg.aas.command = mdl::AasCommand::RunAasRbdmap;
    cfg.aas.routerBake = true;
    cfg.launch.enabled = false;
    auto logger = NullLogger{};
    REQUIRE(
      appController.gameManager()
        .updateQuickCompileConfig("Doom 3 BFG", cfg, logger)
        .is_success());

    auto dialog = QuickCompileDialog{appController, *document, cameraProvider};
    auto* banner = dialog.findChild<QFrame*>("QuickCompileDialog_WarningBanner");
    auto* warningLabel = dialog.findChild<QLabel*>("QuickCompileDialog_WarningLabel");
    REQUIRE(banner != nullptr);
    REQUIRE(warningLabel != nullptr);

    CHECK_FALSE(banner->isHidden());
    CHECK_THAT(warningLabel->text().toStdString(), ContainsSubstring("aasrouterbake"));

    // Placing aasrouterbake inside Game Path clears the warning even with an empty pref.
    env.createFile(*routerExe, "");
    prefs.set(routerPref, std::filesystem::path{});
    prefs.saveChanges();

    CHECK(banner->isHidden());
  }

  SECTION("flushPendingEdits saves uncommitted line-edit and spinbox changes")
  {
    auto dialog = QuickCompileDialog{appController, *document, cameraProvider};

    auto* launchExtra =
      dialog.findChild<QLineEdit*>("QuickCompileDialog_LaunchExtraSwitches");
    auto* maxVertsSpin =
      dialog.findChild<QSpinBox*>("QuickCompileDialog_DmapMaxSurfaceVerts");
    REQUIRE(launchExtra != nullptr);
    REQUIRE(maxVertsSpin != nullptr);

    launchExtra->setText("+set r_fullscreen 0");
    maxVertsSpin->stepDown();
    CHECK(gameInfo->quickCompileConfig.launch.extraSwitches.empty());

    dialog.flushPendingEdits();

    CHECK(gameInfo->quickCompileConfig.launch.extraSwitches == "+set r_fullscreen 0");
    CHECK(gameInfo->quickCompileConfig.dmap.maxSurfaceVerts == maxVertsSpin->value());
  }
}

} // namespace tb::ui
