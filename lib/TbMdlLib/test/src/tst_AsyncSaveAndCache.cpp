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

#include "Observer.h"
#include "fs/TestEnvironment.h"
#include "mdl/Autosaver.h"
#include "mdl/BezierPatch.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/ExportOptions.h"
#include "mdl/Group.h"
#include "mdl/GroupNode.h"
#include "mdl/Layer.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/MapFileSerializer.h"
#include "mdl/MapFixture.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_NodeLocking.h"
#include "mdl/Map_NodeVisibility.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/NodeWriter.h"
#include "mdl/PatchNode.h"
#include "mdl/WorldNode.h"

#include "kd/overload.h"
#include "kd/result.h"

#include "vm/mat_ext.h"

#include <chrono>
#include <filesystem>
#include <future>
#include <map>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{
namespace
{

std::map<const Node*, std::tuple<size_t, size_t>> collectFilePositions(
  const WorldNode& world)
{
  auto positions = std::map<const Node*, std::tuple<size_t, size_t>>{};
  world.accept(kdl::overload(
    [&](auto&& self, const WorldNode& w) {
      positions.emplace(&w, std::tuple{w.lineNumber(), w.lineCount()});
      w.visitChildren(self);
    },
    [&](auto&& self, const LayerNode& l) {
      positions.emplace(&l, std::tuple{l.lineNumber(), l.lineCount()});
      l.visitChildren(self);
    },
    [&](auto&& self, const GroupNode& g) {
      positions.emplace(&g, std::tuple{g.lineNumber(), g.lineCount()});
      g.visitChildren(self);
    },
    [&](auto&& self, const EntityNode& e) {
      positions.emplace(&e, std::tuple{e.lineNumber(), e.lineCount()});
      e.visitChildren(self);
    },
    [&](const BrushNode& b) {
      positions.emplace(&b, std::tuple{b.lineNumber(), b.lineCount()});
    },
    [&](const PatchNode& p) {
      positions.emplace(&p, std::tuple{p.lineNumber(), p.lineCount()});
    }));
  return positions;
}

std::string serializeWithStream(Map& map)
{
  auto stream = std::ostringstream{};
  auto writer = NodeWriter{map.worldNode(), stream};
  writer.setExporting(false);
  writer.writeMap(map.taskManager());
  return stream.str();
}

std::string serializeWithSnapshot(Map& map)
{
  auto snapshot = SerializedMapSnapshot{};
  auto writer = NodeWriter{map.worldNode(), snapshot};
  writer.setExporting(false);
  writer.writeMapToSnapshot(snapshot, map.taskManager());
  return snapshot.toString();
}

} // namespace

TEST_CASE("AsyncSaveAndCache.PerNodeCacheParityAndInvalidation")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create({.mapFormat = MapFormat::Doom3_Valve});

  const auto builder = BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

  auto* layerNode = new LayerNode{Layer{"custom"}};
  auto* groupNode = new GroupNode{Group{"grp"}};
  auto* entityNode = new EntityNode{Entity{{{"classname", "light"}, {"name", "l1"}}}};

  auto b1 = builder.createCuboid(vm::bbox3d{{0.0, 0.0, 0.0}, {64.0, 64.0, 64.0}}, "wall");
  auto b2 =
    builder.createCuboid(vm::bbox3d{{128.0, 0.0, 0.0}, {192.0, 64.0, 64.0}}, "floor");
  REQUIRE(b1.is_success());
  REQUIRE(b2.is_success());

  auto* brushNode1 = new BrushNode{std::move(b1).value()};
  auto* brushNode2 = new BrushNode{std::move(b2).value()};

  auto points = std::vector<BezierPatch::Point>{};
  for (size_t r = 0; r < 3; ++r)
  {
    for (size_t c = 0; c < 3; ++c)
    {
      points.emplace_back(double(c * 32), double(r * 32), 0.0, 0.0, 0.0);
    }
  }
  auto* patchNode = new PatchNode{BezierPatch{3, 3, std::move(points), "patch_mat"}};

  groupNode->addChild(brushNode2);

  REQUIRE(!addNodes(
             map,
             {{&map.worldNode(), {layerNode}},
              {&parentForNodes(map), {groupNode, entityNode, brushNode1, patchNode}}})
             .empty());

  const auto baselineStream = serializeWithStream(map);
  const auto baselinePositions = collectFilePositions(map.worldNode());

  const auto coldSnapshot = serializeWithSnapshot(map);
  CHECK(coldSnapshot == baselineStream);
  CHECK(collectFilePositions(map.worldNode()) == baselinePositions);
  CHECK(brushNode1->serializedCache().has_value());
  CHECK(patchNode->serializedCache().has_value());
  CHECK(entityNode->serializedCache().has_value());

  const auto warmSnapshot = serializeWithSnapshot(map);
  CHECK(warmSnapshot == baselineStream);
  CHECK(collectFilePositions(map.worldNode()) == baselinePositions);

  // Mutate brush geometry -> cache invalidates and re-serializes identically to stream
  selectNodes(map, {brushNode1});
  REQUIRE(translateSelection(map, {16.0, 0.0, 0.0}));
  CHECK(!brushNode1->serializedCache().has_value());

  const auto afterBrushMoveStream = serializeWithStream(map);
  const auto afterBrushMovePositions = collectFilePositions(map.worldNode());
  const auto afterBrushMoveSnapshot = serializeWithSnapshot(map);
  CHECK(afterBrushMoveSnapshot == afterBrushMoveStream);
  CHECK(collectFilePositions(map.worldNode()) == afterBrushMovePositions);

  // Visibility & lock state mutation -> cache invalidates and matches stream
  hideNodes(map, {brushNode2});
  CHECK(!brushNode2->serializedCache().has_value());
  lockNodes(map, {layerNode});
  CHECK(!layerNode->serializedCache().has_value());
  CHECK(serializeWithSnapshot(map) == serializeWithStream(map));
}

TEST_CASE("AsyncSaveAndCache.BackgroundSaveConcurrentEditAndFailure")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create({.mapFormat = MapFormat::Valve});

  const auto builder = BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};
  auto b = builder.createCuboid(vm::bbox3d{{0.0, 0.0, 0.0}, {64.0, 64.0, 64.0}}, "wall");
  REQUIRE(b.is_success());
  auto* brushNode = new BrushNode{std::move(b).value()};
  REQUIRE(!addNodes(map, {{&parentForNodes(map), {brushNode}}}).empty());
  REQUIRE(map.modified());

  auto env = fs::TestEnvironment{};
  const auto path1 = env.dir() / "map1.map";
  const auto path2 = env.dir() / "map2.map";

  SECTION("In-flight snapshot isolates concurrent edit and keeps modified()")
  {
    std::promise<void> writerEntered;
    std::promise<void> releaseWriter;
    auto writerEnteredFuture = writerEntered.get_future();
    auto releaseFuture = releaseWriter.get_future().share();

    std::string writtenBytes;
    map.setSaveWriterForTesting(
      [&](const std::filesystem::path& path, const SerializedMapSnapshot& snapshot)
        -> Result<void> {
        writerEntered.set_value();
        releaseFuture.wait();
        writtenBytes = snapshot.toString();
        return snapshot.writeToFile(path);
      });

    auto savedObserver = Observer<>{map.mapWasSavedNotifier};
    const auto preEditSnapshot = map.gatherSerializedMap().toString();

    REQUIRE(map.saveAsAsync(path1).is_success());
    writerEnteredFuture.wait();

    // Mutate while save is in flight
    selectNodes(map, {brushNode});
    REQUIRE(translateSelection(map, {32.0, 0.0, 0.0}));
    CHECK(map.modified());

    releaseWriter.set_value();
    REQUIRE(map.waitForPendingSaves().is_success());

    CHECK(savedObserver.notifications.size() == 1u);
    CHECK(writtenBytes == preEditSnapshot);
    CHECK(map.path() == path1);
    // Still modified because concurrent edit bumped m_modificationCount
    CHECK(map.modified());

    map.setSaveWriterForTesting({});
    REQUIRE(map.saveAsync().is_success());
    REQUIRE(map.waitForPendingSaves().is_success());
    CHECK(!map.modified());
    CHECK(env.loadFile(path1).size() > 0u);
  }

  SECTION("Wait barriers for chained saveAsAsync, save, and exportAs")
  {
    std::promise<void> writerEntered;
    std::promise<void> releaseWriter;
    auto writerEnteredFuture = writerEntered.get_future();
    auto releaseFuture = releaseWriter.get_future().share();

    std::atomic<int> writeCount{0};
    map.setSaveWriterForTesting(
      [&](const std::filesystem::path& path, const SerializedMapSnapshot& snapshot)
        -> Result<void> {
        if (writeCount.fetch_add(1) == 0)
        {
          writerEntered.set_value();
          releaseFuture.wait();
        }
        return snapshot.writeToFile(path);
      });

    REQUIRE(map.saveAsAsync(path1).is_success());
    writerEnteredFuture.wait();
    CHECK(map.hasPendingSave());

    std::thread releaser([&]() {
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
      releaseWriter.set_value();
    });

    REQUIRE(map.saveAsAsync(path2).is_success());
    REQUIRE(map.waitForPendingSaves().is_success());
    releaser.join();

    CHECK(writeCount.load() == 2);
    CHECK(env.fileExists("map1.map"));
    CHECK(env.fileExists("map2.map"));

    const auto exportPath = env.dir() / "exported.map";
    REQUIRE(map.exportAs(MapExportOptions{exportPath, false, std::nullopt, std::nullopt})
              .is_success());
    CHECK(env.fileExists("exported.map"));
  }

  SECTION("Disk full failure keeps map modified and notifies failure")
  {
    map.setSaveWriterForTesting(
      [](const std::filesystem::path&, const SerializedMapSnapshot&) -> Result<void> {
        return Error{"No space left on device"};
      });

    auto savedObserver = Observer<>{map.mapWasSavedNotifier};
    auto failedObserver =
      Observer<std::filesystem::path, Error>{map.mapSaveFailedNotifier};

    REQUIRE(map.saveAsAsync(path1).is_success());
    const auto waitRes = map.waitForPendingSaves();
    CHECK(waitRes.is_error());
    CHECK(map.modified());
    CHECK(savedObserver.notifications.empty());
    REQUIRE(failedObserver.notifications.size() == 1u);
    CHECK(std::get<0>(failedObserver.notifications.front()) == path1);
    CHECK(std::get<1>(failedObserver.notifications.front()).msg == "No space left on device");
  }
}

TEST_CASE("AsyncSaveAndCache.AsyncAutosaveAndMaxBackups")
{
  auto env = fs::TestEnvironment{};
  const auto mapPath = env.dir() / "autosave_test.map";

  auto fixture = MapFixture{};
  auto& map = fixture.create({.mapFormat = MapFormat::Valve});
  REQUIRE(map.saveAs(mapPath).is_success());

  auto autosaver = Autosaver{map, std::chrono::milliseconds{0}, 3u};
  CHECK(autosaver.maxBackups() == 3u);

  for (int i = 0; i < 4; ++i)
  {
    map.incModificationCount();
    autosaver.triggerAutosaveAsync();
    REQUIRE(map.waitForPendingSaves().is_success());
  }

  CHECK(env.fileExists("autosave/autosave_test.1.map"));
  CHECK(env.fileExists("autosave/autosave_test.2.map"));
  CHECK(env.fileExists("autosave/autosave_test.3.map"));
  CHECK(!env.fileExists("autosave/autosave_test.4.map"));
}

TEST_CASE("AsyncSaveAndCache.AtomicTempCleanupAndFailedSaveAsCleanState")
{
  auto env = fs::TestEnvironment{};
  const auto primaryPath = env.dir() / "primary.map";
  const auto otherPath = env.dir() / "other.map";

  auto fixture = MapFixture{};
  auto& map = fixture.create({.mapFormat = MapFormat::Valve});
  REQUIRE(map.saveAs(primaryPath).is_success());
  CHECK(!map.modified());

  // Failed Save As to a different path leaves unmodified primary map clean
  map.setSaveWriterForTesting(
    [](const std::filesystem::path&, const SerializedMapSnapshot&) -> Result<void> {
      return Error{"Injected failure"};
    });
  REQUIRE(map.saveAsAsync(otherPath).is_success());
  CHECK(map.waitForPendingSaves().is_error());
  CHECK(!map.modified());

  // Real atomic snapshot write succeeds cleanly without leftover .tmp files
  map.setSaveWriterForTesting({});
  REQUIRE(map.saveAsync().is_success());
  REQUIRE(map.waitForPendingSaves().is_success());
  for (const auto& entry : std::filesystem::directory_iterator{env.dir()})
  {
    const auto name = entry.path().filename().string();
    CHECK(name.find(".tmp.") == std::string::npos);
  }
}

} // namespace tb::mdl
