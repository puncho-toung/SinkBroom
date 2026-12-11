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

#include "mdl/HotspotLibrary.h"
#include "mdl/HotspotSheet.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"

#include <chrono>
#include <filesystem>
#include <thread>

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{
namespace
{

struct ScopedTempDir
{
  std::filesystem::path path;

  explicit ScopedTempDir(const std::string& tag)
  {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path()
           / ("tb_hs_lib_" + tag + "_" + std::to_string(stamp));
    std::filesystem::create_directories(path);
  }

  ~ScopedTempDir()
  {
    auto ec = std::error_code{};
    std::filesystem::remove_all(path, ec);
  }
};

void drainScan(HotspotLibrary& lib)
{
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (lib.scanning() && std::chrono::steady_clock::now() < deadline)
  {
    lib.processPendingResults();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  lib.processPendingResults();
}

} // namespace

TEST_CASE("HotspotLibrary.scanSaveAndMaterialLookup")
{
  auto tempDir = ScopedTempDir{"scan"};
  auto fixture = MapFixture{};
  auto& map = fixture.create(QuakeFixtureConfig);

  auto& lib = map.hotspotLibrary();
  lib.setUserRoot(tempDir.path);
  REQUIRE(lib.writeRoot() == HotspotRoot::User);

  auto sheet = HotspotSheet{};
  sheet.materials = {"textures/base/brick_trim"};
  sheet.looseMode = true;
  sheet.islands.push_back(HotspotIsland{
    .id = 1,
    .x = 0,
    .y = 0,
    .width = 512,
    .height = 512,
    .name = "Brick Panel",
    .sourceMaterial = "textures/base/brick_panel"});

  auto opts = SaveHotspotOptions{};
  opts.name = "BrickSet";
  opts.category = "walls/industrial";
  opts.tags = {"brick", "wall"};
  opts.description = "Industrial brick trims";

  const auto savedRes = saveHotspotSheet(lib, sheet, opts);
  REQUIRE(savedRes.is_success());
  CHECK(std::filesystem::exists(savedRes.value()));

  lib.rescan();
  drainScan(lib);

  REQUIRE(lib.entries().size() == 1u);
  const auto* entry = lib.entries().front().get();
  REQUIRE(entry->isValid());
  CHECK(entry->sheet.name == "BrickSet");
  CHECK(entry->relativePathString == "walls/industrial/BrickSet.hotspot");

  // Material lookup finds both sheet.materials and loose island.sourceMaterial
  CHECK(lib.isHotspotMaterial("textures/base/brick_trim"));
  CHECK(lib.isHotspotMaterial("TEXTURES/BASE/BRICK_PANEL"));
  CHECK_FALSE(lib.isHotspotMaterial("textures/base/unrelated"));

  const auto payload = lib.payloadFor(*entry);
  CHECK(payload == "hotspot:user/walls/industrial/BrickSet.hotspot");
  CHECK(lib.fromPayload(payload) == entry);

  // Overwriting with changed islands appends previous layout snapshot (D22)
  sheet.islands[0].width = 1024;
  const auto savedRes2 = saveHotspotSheet(lib, sheet, opts);
  REQUIRE(savedRes2.is_success());

  lib.updateEntry(savedRes2.value());
  drainScan(lib);

  REQUIRE(lib.entries().size() == 1u);
  CHECK(lib.entries().front()->sheet.islands[0].width == 1024);
  REQUIRE(lib.entries().front()->sheet.previousLayouts.size() == 1u);
  CHECK(lib.entries().front()->sheet.previousLayouts[0].islands[0].width == 512);
}

TEST_CASE("HotspotLibrary.mapSessionRegionStateFlushesOnNewMap")
{
  auto fixture = MapFixture{};
  auto& map1 = fixture.create(QuakeFixtureConfig);

  CHECK(map1.isHotspotIslandEnabled("user/sheet.hotspot", 3u));
  CHECK_FALSE(map1.toggleHotspotIslandEnabled("user/sheet.hotspot", 3u));
  CHECK_FALSE(map1.isHotspotIslandEnabled("user/sheet.hotspot", 3u));

  // New map starts with a clean session state
  auto& map2 = fixture.create(QuakeFixtureConfig);
  CHECK(map2.isHotspotIslandEnabled("user/sheet.hotspot", 3u));
}

} // namespace tb::mdl
