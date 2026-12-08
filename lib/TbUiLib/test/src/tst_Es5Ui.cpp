/*
 Copyright (C) 2026 NecroGame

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
#include <QCoreApplication>
#include <QKeyEvent>
#include <QPointer>
#include <QSettings>
#include <QTest>

#include "fs/TestEnvironment.h"
#include "gl/GlManager.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/GameConfigFixture.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Nodes.h"
#include "mdl/WorldNode.h"
#include "ui/AppController.h"
#include "ui/AppControllerFixture.h"
#include "ui/CatchConfig.h"
#include "ui/MapDocument.h"
#include "ui/MapWindow.h"
#include "ui/MapWindowManager.h"

#include "kd/invoke.h"
#include "kd/result.h"

#include <chrono>
#include <filesystem>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

void deleteClosedWindows()
{
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

void closeAllWindows(MapWindowManager& manager)
{
  const auto windows = manager.mapWindows();
  for (auto* mapWindow : windows)
  {
    auto& map = mapWindow->document().map();
    while (map.modified() && map.modificationCount() > 0u)
    {
      map.decModificationCount();
    }
    mapWindow->close();
  }
  deleteClosedWindows();
}

std::filesystem::path createSavedTestMap(
  AppController& appController, const std::filesystem::path& path, const int brushCount)
{
  const auto worldBounds = vm::bbox3d{8192.0};
  auto doc = MapDocument::createDocument(
               appController.environmentConfig(),
               mdl::DefaultGameInfo,
               mdl::MapFormat::Standard,
               worldBounds,
               appController.taskManager(),
               appController.glManager().resourceManager())
             | kdl::value();
  auto& map = doc->map();
  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};
  std::vector<mdl::Node*> toAdd;
  for (int i = 0; i < brushCount; ++i)
  {
    auto b = builder.createCuboid(
      vm::bbox3d{
        vm::vec3d{double(i * 64), 0.0, 0.0},
        vm::vec3d{double(i * 64 + 32), 32.0, 32.0}},
      "brick");
    REQUIRE(b.is_success());
    toAdd.push_back(new mdl::BrushNode{std::move(b).value()});
  }
  REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), toAdd}}).empty());
  REQUIRE(map.saveAs(path).is_success());
  return path;
}

} // namespace

TEST_CASE("Es5Ui.ProgressAsyncOpenAndNudgeKeyDrop")
{
  auto appControllerFixture = AppControllerFixture{};
  auto& appController = appControllerFixture.appController();
  auto& manager = appController.mapWindowManager();
  manager.setSingleMapWindowForTesting(false);
  manager.setShowMapWindowForTesting([](MapWindow&) {});

  const auto cleanup = kdl::invoke_later{[&] { closeAllWindows(manager); }};

  auto env = fs::TestEnvironment{};
  const auto worldBounds = vm::bbox3d{8192.0};
  const auto mapPath = createSavedTestMap(appController, env.dir() / "ui_async.map", 32);

  SECTION("Status-bar progress widget and cancel callback")
  {
    REQUIRE(
      manager.createDocument(mdl::DefaultGameInfo, mdl::MapFormat::Standard, worldBounds)
      | kdl::is_success());
    auto* win = manager.topMapWindow();
    REQUIRE(win != nullptr);
    CHECK(!win->isProgressVisible());

    bool cancelled = false;
    win->beginProgress("Working", true, [&]() { cancelled = true; });
    CHECK(win->isProgressVisible());
    win->updateProgress(50);
    win->cancelActiveProgress();
    CHECK(cancelled);

    win->endProgress();
    CHECK(!win->isProgressVisible());
  }

  SECTION("MapWindowManager::loadDocumentAsync opens immediately and finishes load")
  {
    REQUIRE(manager.loadDocumentAsync(
              mdl::DefaultGameInfo, mdl::MapFormat::Standard, worldBounds, mapPath)
            | kdl::is_success());
    REQUIRE(manager.mapWindows().size() == 1u);

    auto win = QPointer<MapWindow>{manager.topMapWindow()};
    REQUIRE(win != nullptr);
    CHECK(win->isLoadingDocument());
    CHECK(win->loadingPath() == mapPath);
    CHECK(win->isProgressVisible());

    REQUIRE(QTest::qWaitFor([&]() { return !win || !win->isLoadingDocument(); }, 10000));
    REQUIRE(win != nullptr);
    CHECK(!win->isProgressVisible());
    CHECK(win->document().map().path() == mapPath);
    CHECK(win->document().map().worldNode().nodeTree().size() >= 32u);
  }

  SECTION("Cancelling async load closes owned placeholder window cleanly")
  {
    REQUIRE(manager.loadDocumentAsync(
              mdl::DefaultGameInfo, mdl::MapFormat::Standard, worldBounds, mapPath)
            | kdl::is_success());
    auto win = QPointer<MapWindow>{manager.topMapWindow()};
    REQUIRE(win != nullptr);
    CHECK(win->isLoadingDocument());

    win->cancelActiveProgress();
    deleteClosedWindows();
    QCoreApplication::processEvents();
    CHECK(manager.mapWindows().empty());
  }

  SECTION("Slow nudge command drops auto-repeat key presses until next event turn")
  {
    REQUIRE(
      manager.createDocument(mdl::DefaultGameInfo, mdl::MapFormat::Standard, worldBounds)
      | kdl::is_success());
    auto* win = manager.topMapWindow();
    REQUIRE(win != nullptr);

    win->document().nudgeCommandDidFinishNotifier(std::chrono::milliseconds{50});
    CHECK(win->isDroppingAutoRepeatKeys());

    auto repeatKey = QKeyEvent{QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier, {}, true};
    CHECK(win->eventFilter(win, &repeatKey));
    CHECK(win->isDroppingAutoRepeatKeys());

    QCoreApplication::processEvents();
    CHECK(!win->isDroppingAutoRepeatKeys());

    // Non-auto-repeat key also clears drop flag immediately
    win->document().nudgeCommandDidFinishNotifier(std::chrono::milliseconds{50});
    CHECK(win->isDroppingAutoRepeatKeys());
    auto freshKey = QKeyEvent{QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier, {}, false};
    win->eventFilter(win, &freshKey);
    CHECK(!win->isDroppingAutoRepeatKeys());
  }
}

} // namespace tb::ui
