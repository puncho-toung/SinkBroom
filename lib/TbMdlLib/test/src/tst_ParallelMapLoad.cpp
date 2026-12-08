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

#include "TestParserStatus.h"
#include "base/Logger.h"
#include "fs/TestEnvironment.h"
#include "gl/ResourceManager.h"
#include "mdl/BezierPatch.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/Group.h"
#include "mdl/GroupNode.h"
#include "mdl/Layer.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Node.h"
#include "mdl/NodeIndex.h"
#include "mdl/NodeReader.h"
#include "mdl/NodeTree.h"
#include "mdl/PatchNode.h"
#include "mdl/WorldNode.h"
#include "mdl/WorldReader.h"

#include "kd/overload.h"
#include "kd/ranges/to.h"
#include "kd/result.h"
#include "kd/task_manager.h"

#include "vm/bbox.h"
#include "vm/ray.h"
#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_vector.hpp>

namespace tb::mdl
{
using namespace Catch::Matchers;

namespace
{

std::string makeValveBrushText(
  const int x, const int y, const int z, const int size, const std::string& texture)
{
  const int x0 = x, x1 = x + size;
  const int y0 = y, y1 = y + size;
  const int z0 = z, z1 = z + size;
  return fmt::format(
    "{{\n"
    "( {0} {3} {5} ) ( {1} {3} {5} ) ( {1} {2} {5} ) {6} [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 1 1\n"
    "( {0} {2} {4} ) ( {1} {2} {4} ) ( {1} {3} {4} ) {6} [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 1 1\n"
    "( {0} {3} {5} ) ( {0} {2} {5} ) ( {0} {2} {4} ) {6} [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 1 1\n"
    "( {1} {2} {5} ) ( {1} {3} {5} ) ( {1} {3} {4} ) {6} [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 1 1\n"
    "( {0} {2} {5} ) ( {1} {2} {5} ) ( {1} {2} {4} ) {6} [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 1 1\n"
    "( {1} {3} {5} ) ( {0} {3} {5} ) ( {0} {3} {4} ) {6} [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 1 1\n"
    "}}\n",
    x0,
    x1,
    y0,
    y1,
    z0,
    z1,
    texture);
}

std::string buildLargeValveMapText(const bool crlf, const bool includeTripleSlashComment)
{
  auto out = std::ostringstream{};
  out << "{\n"
      << "\"classname\" \"worldspawn\"\n"
      << "\"_tb_comment\" \"escaped \\\"quote\\\" test\"\n";
  if (includeTripleSlashComment)
  {
    out << "/// \n";
  }
  out << "// normal slash comment\n"
      << "; semicolon comment\n";

  for (int i = 0; i < 360; ++i)
  {
    const int gx = (i % 20) * 64;
    const int gy = (i / 20) * 64;
    out << makeValveBrushText(gx, gy, 0, 32, fmt::format("brick_{}", i % 5));
  }
  out << "}\n";

  out << "{\n"
      << "\"classname\" \"func_detail\"\n"
      << "\"targetname\" \"detail_{1}\"\n";
  for (int i = 0; i < 20; ++i)
  {
    out << makeValveBrushText(i * 64, 2000, 0, 24, "metal");
  }
  out << "}\n";

  for (int i = 0; i < 40; ++i)
  {
    out << "{\n"
        << "\"classname\" \"light\"\n"
        << "\"origin\" \"" << (i * 64) << " 0 128\"\n"
        << "\"_light\" \"255 255 200 \\\"300\\\"\"\n"
        << "}\n";
  }

  auto str = out.str();
  if (!crlf)
  {
    return str;
  }

  auto crlfOut = std::string{};
  crlfOut.reserve(str.size() + 1000u);
  for (const char c : str)
  {
    if (c == '\n')
    {
      crlfOut.push_back('\r');
    }
    crlfOut.push_back(c);
  }
  return crlfOut;
}

std::vector<size_t> lineStartOffsets(const std::string_view text)
{
  auto offsets = std::vector<size_t>{0u};
  for (size_t i = 0u; i < text.size(); ++i)
  {
    if (text[i] == '\n')
    {
      offsets.push_back(i + 1u);
    }
  }
  return offsets;
}

std::string extractLineSlice(
  const std::string_view text,
  const std::vector<size_t>& lineOffsets,
  const size_t lineNumber,
  const size_t lineCount)
{
  REQUIRE(lineNumber >= 1u);
  REQUIRE(lineNumber <= lineOffsets.size());
  REQUIRE(lineNumber + lineCount - 1u <= lineOffsets.size());

  const size_t start = lineOffsets[lineNumber - 1u];
  const size_t endLineIdx = lineNumber + lineCount - 1u;
  const size_t end =
    endLineIdx < lineOffsets.size() ? lineOffsets[endLineIdx] : text.size();
  return std::string{text.substr(start, end - start)};
}

} // namespace

TEST_CASE("ParallelMapLoad.WorldReaderParityAndFilePositions")
{
  auto taskManager = kdl::task_manager{4};
  const auto worldBounds = vm::bbox3d{8192.0};

  for (const bool crlf : {false, true})
  {
    const auto mapText = buildLargeValveMapText(crlf, false);
    REQUIRE(mapText.size() >= 65536u);

    auto status = TestParserStatus{};
    auto cancel = std::atomic<bool>{false};
    std::mutex progressMutex;
    auto progressValues = std::vector<int>{};
    const auto progress = MapReadProgress{
      &cancel, [&](const int pct) {
        std::scoped_lock lock{progressMutex};
        progressValues.push_back(pct);
      }};

    auto reader = WorldReader{mapText, MapFormat::Valve, {}};
    auto worldRes = reader.read(
      worldBounds, status, taskManager, WorldReaderNodeTree::Build, progress);
    REQUIRE(worldRes.is_success());
    auto worldPtr = std::move(worldRes).value();
    auto& world = *worldPtr;

    CHECK(progressValues.size() >= 2u);
    CHECK(std::ranges::all_of(progressValues, [](const int pct) { return pct >= 0 && pct <= 100; }));
    CHECK(std::ranges::max(progressValues) == 55);

    size_t brushCount = 0u;
    size_t entityCount = 0u;
    const auto offsets = lineStartOffsets(mapText);

    world.accept(kdl::overload(
      [&](auto&& self, const WorldNode& w) {
        const auto slice = extractLineSlice(mapText, offsets, w.lineNumber(), w.lineCount());
        CHECK(slice.find("\"worldspawn\"") != std::string::npos);
        w.visitChildren(self);
      },
      [](auto&& self, const LayerNode& l) { l.visitChildren(self); },
      [](auto&& self, const GroupNode& g) { g.visitChildren(self); },
      [&](auto&& self, const EntityNode& e) {
        ++entityCount;
        const auto slice = extractLineSlice(mapText, offsets, e.lineNumber(), e.lineCount());
        CHECK(slice.starts_with("{"));
        CHECK(slice.find(e.entity().classname()) != std::string::npos);
        e.visitChildren(self);
      },
      [&](const BrushNode& b) {
        ++brushCount;
        const auto slice = extractLineSlice(mapText, offsets, b.lineNumber(), b.lineCount());
        CHECK(slice.starts_with("{"));
        CHECK(b.brush().faceCount() == 6u);
      },
      [](const PatchNode&) {}));

    CHECK(brushCount == 380u);
    CHECK(entityCount == 41u);
    CHECK(world.nodeTree().size() == 421u); // 380 brushes + 41 entities (40 light + 1 func_detail)
  }

  SECTION("Triple-slash comment falls back cleanly to serial parser")
  {
    const auto mapText = buildLargeValveMapText(false, true);
    REQUIRE(mapText.size() >= 65536u);

    auto status = TestParserStatus{};
    auto reader = WorldReader{mapText, MapFormat::Valve, {}};
    auto worldRes = reader.read(worldBounds, status, taskManager);
    REQUIRE(worldRes.is_success());
  }
}

TEST_CASE("ParallelMapLoad.NodeReaderAndCancellation")
{
  auto taskManager = kdl::task_manager{4};
  const auto worldBounds = vm::bbox3d{8192.0};

  auto snippet = std::string{};
  for (int i = 0; i < 350; ++i)
  {
    snippet += makeValveBrushText((i % 20) * 64, (i / 20) * 64, 0, 32, "stone");
  }
  REQUIRE(snippet.size() >= 65536u);

  SECTION("Parallel NodeReader parses all brushes cleanly")
  {
    auto status = TestParserStatus{};
    auto readRes = NodeReader::read(
      snippet, MapFormat::Valve, worldBounds, {}, status, taskManager);
    REQUIRE(readRes.is_success());
    auto nodes = std::move(readRes).value();
    CHECK(nodes.size() == 350u);
    for (auto* node : nodes)
    {
      delete node;
    }
  }

  SECTION("Cancelled read returns an error promptly")
  {
    auto status = TestParserStatus{};
    auto cancel = std::atomic<bool>{true};
    auto readRes = NodeReader::read(
      snippet, MapFormat::Valve, worldBounds, {}, status, taskManager, {&cancel, {}});
    CHECK(readRes.is_error());
  }
}

TEST_CASE("ParallelMapLoad.DynamicAabbTreeParallelBuildParity")
{
  auto taskManager = kdl::task_manager{4};
  constexpr size_t ItemCount = 12000u;

  std::mt19937 rng{12345u};
  std::uniform_real_distribution<double> coordDist{-4000.0, 4000.0};
  std::uniform_real_distribution<double> extentDist{8.0, 96.0};

  std::vector<std::pair<vm::bbox3d, int>> items;
  items.reserve(ItemCount);
  for (int i = 0; i < static_cast<int>(ItemCount); ++i)
  {
    const auto p = vm::vec3d{coordDist(rng), coordDist(rng), coordDist(rng)};
    const auto e = vm::vec3d{extentDist(rng), extentDist(rng), extentDist(rng)};
    items.emplace_back(vm::bbox3d{p - e, p + e}, i);
  }

  auto serialTree = DynamicAabbTree<double, int>{};
  serialTree.build(items);

  auto parallelTree = DynamicAabbTree<double, int>{};
  parallelTree.build(items, taskManager);

  CHECK(serialTree.size() == ItemCount);
  CHECK(parallelTree.size() == ItemCount);

  for (int q = 0; q < 50; ++q)
  {
    const auto p = vm::vec3d{coordDist(rng), coordDist(rng), coordDist(rng)};
    const auto e = vm::vec3d{400.0, 400.0, 400.0};
    const auto qBox = vm::bbox3d{p - e, p + e};

    auto sBoxes = serialTree.find_intersectors(qBox);
    auto pBoxes = parallelTree.find_intersectors(qBox);
    std::ranges::sort(sBoxes);
    std::ranges::sort(pBoxes);
    CHECK(sBoxes == pBoxes);

    auto sPts = serialTree.find_containers(p);
    auto pPts = parallelTree.find_containers(p);
    std::ranges::sort(sPts);
    std::ranges::sort(pPts);
    CHECK(sPts == pPts);

    const auto ray = vm::ray3d{p, vm::normalize(vm::vec3d{1.0, 0.5, -0.25})};
    auto sRay = serialTree.find_intersectors(ray);
    auto pRay = parallelTree.find_intersectors(ray);
    std::ranges::sort(sRay);
    std::ranges::sort(pRay);
    CHECK(sRay == pRay);
  }
}

TEST_CASE("ParallelMapLoad.BulkNodeIndexParity")
{
  auto serialIndex = NodeIndex{};
  auto bulkIndex = NodeIndex{};

  auto worldNode = WorldNode{{}, {{"classname", "worldspawn"}}, MapFormat::Valve};
  auto* defaultLayer = worldNode.defaultLayer();

  std::vector<Node*> allNodes;
  for (int i = 0; i < 500; ++i)
  {
    auto* entity = new EntityNode{Entity{{
      {"classname", i % 2 == 0 ? "light" : "info_null"},
      {"name", fmt::format("ent_{}", i)},
      {"target", fmt::format("target_{}", i % 25)},
    }}};
    defaultLayer->addChild(entity);
    allNodes.push_back(entity);
  }

  for (auto* node : allNodes)
  {
    serialIndex.addNode(*node);
  }
  bulkIndex.addNodes(allNodes, false);

  for (const auto& query : {"light", "info_null", "ent_4*", "target_12", "*"})
  {
    CHECK_THAT(bulkIndex.findNodes(query), UnorderedEquals(serialIndex.findNodes(query)));
  }

  std::vector<Node*> toRemove(allNodes.begin(), allNodes.begin() + 250);
  for (auto* node : toRemove)
  {
    serialIndex.removeNode(*node);
  }
  bulkIndex.removeNodes(toRemove, false);

  for (const auto& query : {"light", "info_null", "ent_*", "target_12", "*"})
  {
    CHECK_THAT(bulkIndex.findNodes(query), UnorderedEquals(serialIndex.findNodes(query)));
  }
}

TEST_CASE("ParallelMapLoad.PrepareAndFinishLoadMap")
{
  auto env = fs::TestEnvironment{};
  const auto mapPath = env.dir() / "async_test.map";

  auto createFixture = MapFixture{};
  auto& srcMap = createFixture.create({.mapFormat = MapFormat::Valve});
  const auto builder = BrushBuilder{
    srcMap.worldNode().mapFormat(),
    srcMap.worldBounds(),
    srcMap.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    srcMap.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

  std::vector<Node*> toAdd;
  for (int i = 0; i < 40; ++i)
  {
    auto bRes = builder.createCuboid(
      vm::bbox3d{vm::vec3d{double(i * 64), 0.0, 0.0}, vm::vec3d{double(i * 64 + 32), 32.0, 32.0}},
      "brick");
    REQUIRE(bRes.is_success());
    toAdd.push_back(new BrushNode{std::move(bRes).value()});
  }
  toAdd.push_back(new EntityNode{Entity{{{"classname", "light"}, {"name", "l1"}}}});
  REQUIRE(!addNodes(srcMap, {{&parentForNodes(srcMap), toAdd}}).empty());
  REQUIRE(srcMap.saveAs(mapPath));

  auto taskManager = kdl::task_manager{4};
  auto resourceManager = gl::ResourceManager{};
  auto logger = NullLogger{};
  const auto& envConfig = srcMap.environmentConfig();
  const auto& gameInfo = srcMap.gameInfo();
  const auto worldBounds = srcMap.worldBounds();

  std::atomic<bool> cancelFlag{false};
  std::mutex progressMutex;
  std::vector<int> progressPcts;
  Result<PreparedMapLoad> workerRes = Error{"Not run"};
  std::thread worker([&]() {
    workerRes = Map::prepareLoadMap(
      envConfig,
      gameInfo,
      srcMap.gamePath(),
      MapFormat::Valve,
      worldBounds,
      mapPath,
      taskManager,
      {&cancelFlag, [&](const int pct) {
         std::scoped_lock lock{progressMutex};
         progressPcts.push_back(pct);
       }});
  });
  worker.join();

  REQUIRE(workerRes.is_success());
  CHECK(!progressPcts.empty());
  CHECK(std::ranges::all_of(progressPcts, [](const int pct) { return pct >= 0 && pct <= 100; }));
  CHECK(progressPcts.back() == 100);

  auto finishedMap = Map::finishLoadMap(
    std::move(workerRes).value(), taskManager, resourceManager, logger);
  REQUIRE(finishedMap != nullptr);
  CHECK(finishedMap->path() == mapPath);
  CHECK(finishedMap->findNodes<EntityNode>("l1").size() == 1u);
  CHECK(finishedMap->worldNode().nodeTree().size() >= 41u);
}

TEST_CASE("ParallelMapLoad.DestroyPreparedMapLoadSafelyAndSkippedObjects")
{
  auto env = fs::TestEnvironment{};
  const auto mapPath = env.dir() / "unclaimed.map";

  auto createFixture = MapFixture{};
  auto& srcMap = createFixture.create({.mapFormat = MapFormat::Valve});
  const auto builder = BrushBuilder{
    srcMap.worldNode().mapFormat(),
    srcMap.worldBounds(),
    srcMap.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    srcMap.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};
  auto bRes = builder.createCuboid(vm::bbox3d{{0, 0, 0}, {32, 32, 32}}, "brick");
  REQUIRE(bRes.is_success());
  REQUIRE(!addNodes(srcMap, {{&parentForNodes(srcMap), {new BrushNode{std::move(bRes).value()}}}}).empty());
  REQUIRE(srcMap.saveAs(mapPath));

  auto taskManager = kdl::task_manager{4};
  std::atomic<bool> cancelFlag{false};
  {
    auto preparedRes = Map::prepareLoadMap(
      srcMap.environmentConfig(),
      srcMap.gameInfo(),
      srcMap.gamePath(),
      MapFormat::Valve,
      srcMap.worldBounds(),
      mapPath,
      taskManager,
      {&cancelFlag, nullptr});
    REQUIRE(preparedRes.is_success());
    // Intentionally destroy PreparedMapLoad without finishLoadMap (Opus B1).
  }

  SECTION("Parallel parser skips Doom3_Valve <3x3 patch and Quake3 brushDef safely")
  {
    // Build a >64 KB Doom3_Valve map containing an undersized 2x2 patch
    std::ostringstream d3;
    d3 << "{\n\"classname\" \"worldspawn\"\n";
    for (int i = 0; i < 160; ++i)
    {
      d3 << makeValveBrushText((i % 16) * 64, (i / 16) * 64, 0, 32, "brick");
    }
    d3 << "{\n"
          "patchDef2\n"
          "{\n"
          "\"common/caulk\"\n"
          "( 2 2 0 0 0 )\n"
          "(\n"
          "( ( 0 0 0 0 0 ) ( 32 0 0 1 0 ) )\n"
          "( ( 0 32 0 0 1 ) ( 32 32 0 1 1 ) )\n"
          ")\n"
          "}\n"
          "}\n";
    d3 << "}\n";
    const auto d3Text = d3.str();
    REQUIRE(d3Text.size() >= 65536u);

    auto status = TestParserStatus{};
    auto worldReader = WorldReader{d3Text, MapFormat::Doom3_Valve, {}};
    auto d3Res = worldReader.read(vm::bbox3d{8192.0}, status, taskManager);
    REQUIRE(d3Res.is_success());

    // Build a >64 KB Quake3 map containing a brushDef block
    std::ostringstream q3;
    q3 << "{\n\"classname\" \"worldspawn\"\n";
    for (int i = 0; i < 200; ++i)
    {
      const int x = (i % 16) * 64;
      const int y = (i / 16) * 64;
      q3 << fmt::format(
        "{{\n"
        "( {0} {3} 32 ) ( {1} {3} 32 ) ( {1} {2} 32 ) stone 0 0 0 1 1 0 0 0\n"
        "( {0} {2} 0 ) ( {1} {2} 0 ) ( {1} {3} 0 ) stone 0 0 0 1 1 0 0 0\n"
        "( {0} {3} 32 ) ( {0} {2} 32 ) ( {0} {2} 0 ) stone 0 0 0 1 1 0 0 0\n"
        "( {1} {2} 32 ) ( {1} {3} 32 ) ( {1} {3} 0 ) stone 0 0 0 1 1 0 0 0\n"
        "( {0} {2} 32 ) ( {1} {2} 32 ) ( {1} {2} 0 ) stone 0 0 0 1 1 0 0 0\n"
        "( {1} {3} 32 ) ( {0} {3} 32 ) ( {0} {3} 0 ) stone 0 0 0 1 1 0 0 0\n"
        "}}\n",
        x,
        x + 32,
        y,
        y + 32);
    }
    q3 << "{\n"
          "brushDef\n"
          "{\n"
          "( 0 0 0 ) ( 0 1 0 ) ( 1 0 0 ) ( ( 0.015625 0 0 ) ( 0 0.015625 0 ) ) stone 0 0 0\n"
          "}\n"
          "}\n";
    q3 << "}\n";
    const auto q3Text = q3.str();
    REQUIRE(q3Text.size() >= 65536u);

    auto q3Reader = WorldReader{q3Text, MapFormat::Quake3, {}};
    auto q3Res = q3Reader.read(vm::bbox3d{8192.0}, status, taskManager);
    REQUIRE(q3Res.is_success());
  }
}

} // namespace tb::mdl
