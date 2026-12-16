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

#include "base/NotifierConnection.h"
#include "gl/Material.h"
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/HotspotFitter.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/HotspotSheet.h"
#include "mdl/LockState.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/Map_Brushes.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Hotspots.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/NodeHandleManager.h"
#include "mdl/NodeHandles.h"
#include "mdl/PatchNode.h"
#include "mdl/Transaction.h"
#include "mdl/TransactionScope.h"
#include "mdl/UpdateBrushFaceAttributes.h"
#include "mdl/WorldNode.h"

#include "vm/bbox.h"
#include "vm/mat_ext.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_approx.hpp>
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
           / ("tb_hs_fit_" + tag + "_" + std::to_string(stamp));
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

void installMaterials(
  Map& map, const std::vector<std::tuple<std::string, size_t, size_t>>& specs)
{
  auto mats = std::vector<gl::Material>{};
  for (const auto& [name, w, h] : specs)
  {
    mats.emplace_back(name, gl::createTextureResource(gl::Texture{w, h}));
  }
  auto collections = std::vector<gl::MaterialCollection>{};
  collections.emplace_back("hs_test", std::move(mats));
  map.materialManager().setMaterialCollections(std::move(collections));
}

BrushNode* addBoxBrush(
  Map& map, const vm::bbox3d& bounds, const std::string& materialName)
{
  const auto builder = BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};
  auto brushRes = builder.createCuboid(bounds, materialName);
  REQUIRE(brushRes.is_success());
  auto* node = new BrushNode{std::move(brushRes.value())};
  REQUIRE(!addNodes(map, {{&parentForNodes(map), {node}}}).empty());
  return node;
}

std::tuple<double, double, double, double> faceTexelBounds(
  const BrushFace& face, const vm::vec2f& texSize)
{
  double minU = std::numeric_limits<double>::max();
  double maxU = std::numeric_limits<double>::lowest();
  double minV = std::numeric_limits<double>::max();
  double maxV = std::numeric_limits<double>::lowest();
  for (const auto* v : face.vertices())
  {
    const auto uv = face.uvCoords(v->position());
    minU = std::min(minU, static_cast<double>(uv.x()) * texSize.x());
    maxU = std::max(maxU, static_cast<double>(uv.x()) * texSize.x());
    minV = std::min(minV, static_cast<double>(uv.y()) * texSize.y());
    maxV = std::max(maxV, static_cast<double>(uv.y()) * texSize.y());
  }
  return {minU, maxU, minV, maxV};
}

HotspotSheet makeAtlasSheet()
{
  auto sheet = HotspotSheet{};
  sheet.name = "Metal Trim Atlas";
  sheet.materials = {"textures/metal/trim_atlas"};
  sheet.looseMode = false;
  sheet.imageWidth = 2048;
  sheet.imageHeight = 2048;
  sheet.density = 8.0;
  sheet.tolerance = 2.0;
  sheet.inset = 2;
  sheet.islands = {
    HotspotIsland{
      .id = 1,
      .x = 0,
      .y = 0,
      .width = 512,
      .height = 512,
      .kind = HotspotIslandKind::Island,
      .allowTurns = true,
      .allowMirror = true,
      .weight = 1.0,
      .name = "SquarePanel"},
    HotspotIsland{
      .id = 2,
      .x = 512,
      .y = 0,
      .width = 1024,
      .height = 512,
      .kind = HotspotIslandKind::Island,
      .allowTurns = true,
      .allowMirror = true,
      .weight = 1.0,
      .name = "WidePanel"},
    HotspotIsland{
      .id = 3,
      .x = 0,
      .y = 512,
      .width = 2048,
      .height = 256,
      .kind = HotspotIslandKind::TrimU,
      .allowTurns = false,
      .allowMirror = true,
      .weight = 1.0,
      .name = "HorizontalTrim"},
  };
  sheet.nextIslandId = 4;
  return sheet;
}

} // namespace

TEST_CASE("HotspotFitter.frameIndependenceAndExactLanding")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create(MapFixtureConfig{.mapFormat = MapFormat::Valve});
  installMaterials(map, {{"textures/metal/trim_atlas", 2048, 2048}});

  auto* brushNode = addBoxBrush(
    map, vm::bbox3d{{-64.0, -64.0, 0.0}, {64.0, 64.0, 64.0}}, "textures/metal/trim_atlas");
  const auto sheet = makeAtlasSheet();

  // South wall (-Y normal): 128 wide x 64 tall -> matches WidePanel (1024x512 @ 8 px/u = 128x64)
  const auto wallIdx = brushNode->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
  REQUIRE(wallIdx.has_value());

  SECTION("frame is independent of existing UV offset, scale, and rotation")
  {
    auto brushA = brushNode->brush();
    auto brushB = brushNode->brush();
    auto& faceA = brushA.face(*wallIdx);
    auto& faceB = brushB.face(*wallIdx);
    auto attrs = faceB.uvAttributes();
    attrs.offset = {123.0f, -456.0f};
    attrs.scale = {2.5f, -0.35f};
    attrs.rotation = 37.0f;
    REQUIRE(faceB.setUvAttributes(attrs).is_success());

    const auto frameA = computeHotspotFaceFrame(faceA);
    const auto frameB = computeHotspotFaceFrame(faceB);
    CHECK(vm::is_equal(frameA.uAxis, frameB.uAxis, 1e-6));
    CHECK(vm::is_equal(frameA.vAxis, frameB.vAxis, 1e-6));
    CHECK(frameA.width() == Catch::Approx(128.0));
    CHECK(frameA.height() == Catch::Approx(64.0));
  }

  SECTION("exact 1/64-texel landing across all 4 quarter-turns and 2 mirrors with rotation=0")
  {
    const auto texSize = vm::vec2f{2048.0f, 2048.0f};

    // 64x64 face matches SquarePanel (512x512 @ 8 px/u) cleanly in all 4 turns
    auto* squareBrush = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {64.0, 64.0, 64.0}}, "textures/metal/trim_atlas");
    const auto sqWallIdx = squareBrush->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(sqWallIdx.has_value());

    const auto& sqIsland = sheet.islands[0]; // (0, 0, 512, 512), inset = 2
    for (int turn = 0; turn < 4; ++turn)
    {
      for (int m = 0; m < 4; ++m)
      {
        const bool mirrorU = (m & 1) != 0;
        const bool mirrorV = (m & 2) != 0;

        auto brushCopy = squareBrush->brush();
        auto& face = brushCopy.face(*sqWallIdx);
        const auto frame = computeHotspotFaceFrame(face);
        const auto res = applyHotspotIslandToFace(
          face, sheet, sqIsland, frame, turn, mirrorU, mirrorV, &map.materialManager());
        REQUIRE(res.is_success());
        CHECK(face.uvAttributes().rotation == 0.0f);

        const auto [minU, maxU, minV, maxV] = faceTexelBounds(face, texSize);
        CHECK(minU == Catch::Approx(0.0 + 2.0).margin(1.0 / 64.0));
        CHECK(maxU == Catch::Approx(512.0 - 2.0).margin(1.0 / 64.0));
        CHECK(minV == Catch::Approx(0.0 + 2.0).margin(1.0 / 64.0));
        CHECK(maxV == Catch::Approx(512.0 - 2.0).margin(1.0 / 64.0));

        const auto detected = detectHotspotFit(face, sheet, &map.materialManager());
        REQUIRE(detected.has_value());
        CHECK(detected->islandId == sqIsland.id);
        CHECK(detected->turn == turn);
        CHECK(detected->mirrorU == mirrorU);
        CHECK(detected->mirrorV == mirrorV);
      }
    }

    // 128x64 face matches WidePanel (1024x512 @ 8 px/u) cleanly at turns 0 and 2
    const auto& wideIsland = sheet.islands[1]; // (512, 0, 1024, 512), inset = 2
    for (const int turn : {0, 2})
    {
      for (int m = 0; m < 4; ++m)
      {
        const bool mirrorU = (m & 1) != 0;
        const bool mirrorV = (m & 2) != 0;

        auto brushCopy = brushNode->brush();
        auto& face = brushCopy.face(*wallIdx);
        const auto frame = computeHotspotFaceFrame(face);
        const auto res = applyHotspotIslandToFace(
          face, sheet, wideIsland, frame, turn, mirrorU, mirrorV, &map.materialManager());
        REQUIRE(res.is_success());
        CHECK(face.uvAttributes().rotation == 0.0f);

        const auto [minU, maxU, minV, maxV] = faceTexelBounds(face, texSize);
        CHECK(minU == Catch::Approx(512.0 + 2.0).margin(1.0 / 64.0));
        CHECK(maxU == Catch::Approx(512.0 + 1024.0 - 2.0).margin(1.0 / 64.0));
        CHECK(minV == Catch::Approx(0.0 + 2.0).margin(1.0 / 64.0));
        CHECK(maxV == Catch::Approx(512.0 - 2.0).margin(1.0 / 64.0));

        const auto detected = detectHotspotFit(face, sheet, &map.materialManager());
        REQUIRE(detected.has_value());
        CHECK(detected->islandId == wideIsland.id);
        CHECK(detected->turn == turn);
        CHECK(detected->mirrorU == mirrorU);
        CHECK(detected->mirrorV == mirrorV);
      }
    }
  }

  SECTION("within-island flip and rotate preserve island bounds")
  {
    auto brushCopy = brushNode->brush();
    auto& face = brushCopy.face(*wallIdx);
    const auto frame = computeHotspotFaceFrame(face);
    REQUIRE(applyHotspotIslandToFace(
              face, sheet, sheet.islands[1], frame, 0, false, false, &map.materialManager())
              .is_success());

    REQUIRE(flipHotspotFittedFace(face, sheet, true, &map.materialManager()));
    auto d1 = detectHotspotFit(face, sheet, &map.materialManager());
    REQUIRE(d1.has_value());
    CHECK(d1->islandId == 2u);
    CHECK(d1->mirrorU);

    REQUIRE(rotateHotspotFittedFace(face, sheet, true, &map.materialManager()));
    auto d2 = detectHotspotFit(face, sheet, &map.materialManager());
    REQUIRE(d2.has_value());
    CHECK(d2->islandId == 2u);
    CHECK(d2->turn == 1);
    CHECK(face.uvAttributes().rotation == 0.0f);
  }
}

TEST_CASE("HotspotFitter.sessionRegionTogglesAndLooseMode")
{
  auto tempDir = ScopedTempDir{"session"};
  auto fixture = MapFixture{};
  auto& map = fixture.create(MapFixtureConfig{.mapFormat = MapFormat::Valve});
  installMaterials(
    map,
    {
      {"textures/metal/trim_atlas", 2048, 2048},
      {"textures/loose/panel_a", 512, 512},
      {"textures/loose/panel_b", 1024, 512},
    });

  auto& lib = map.hotspotLibrary();
  lib.setUserRoot(tempDir.path);

  auto sheet = makeAtlasSheet();
  auto saveRes = saveHotspotSheet(
    lib, sheet, SaveHotspotOptions{.name = "trim_test", .root = HotspotRoot::User});
  REQUIRE(saveRes.is_success());
  lib.rescan();
  drainScan(lib);

  const auto* entry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
  REQUIRE(entry != nullptr);

  auto* brushNode = addBoxBrush(
    map, vm::bbox3d{{-64.0, -64.0, 0.0}, {64.0, 64.0, 64.0}}, "textures/metal/trim_atlas");
  const auto wallIdx = brushNode->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
  REQUIRE(wallIdx.has_value());
  const auto handle = BrushFaceHandle{brushNode, *wallIdx};

  SECTION("disabling a region excludes it from auto-UV and disabling all mutates nothing")
  {
    // Disable WidePanel (#2) and HorizontalTrim (#3); only SquarePanel (#1) stays ON.
    map.setHotspotIslandEnabled(entry->pathKey, 2u, false);
    map.setHotspotIslandEnabled(entry->pathKey, 3u, false);

    const auto rep1 = fitFacesToHotspotSheet(map, {handle}, *entry);
    CHECK(rep1.fittedFaces == 1u);
    const auto d1 =
      detectHotspotFit(handle.face(), entry->sheet, &map.materialManager());
    REQUIRE(d1.has_value());
    CHECK(d1->islandId == 1u);

    // Disable the last remaining region (#1) -> allRegionsDisabled, face untouched
    const auto attrsBefore = handle.face().uvAttributes();
    map.setHotspotIslandEnabled(entry->pathKey, 1u, false);
    const auto rep2 = fitFacesToHotspotSheet(map, {handle}, *entry);
    CHECK(rep2.allRegionsDisabled);
    CHECK(rep2.fittedFaces == 0u);
    CHECK(handle.face().uvAttributes() == attrsBefore);

    // Re-enable all -> WidePanel (#2) or Trim (#3) is back in play
    map.resetHotspotSheetRegions(entry->pathKey);
    CHECK(map.hotspotSessionState().disabledIslandCount(entry->pathKey) == 0u);
    const auto rep3 = fitFacesToHotspotSheet(map, {handle}, *entry);
    CHECK(rep3.fittedFaces == 1u);

    // Verify session state is flushed on a new Map instance (never rides with .hotspot)
    auto freshFixture = MapFixture{};
    auto& freshMap = freshFixture.create(MapFixtureConfig{.mapFormat = MapFormat::Valve});
    CHECK(freshMap.isHotspotIslandEnabled(entry->pathKey, 1u));
    CHECK(freshMap.isHotspotIslandEnabled(entry->pathKey, 2u));
  }

  SECTION("loose multi-material sheet assigns per-island sourceMaterial")
  {
    auto loose = HotspotSheet{};
    loose.name = "Loose Kit";
    loose.materials = {"textures/loose/panel_a", "textures/loose/panel_b"};
    loose.looseMode = true;
    loose.imageWidth = 2048;
    loose.imageHeight = 2048;
    loose.density = 8.0;
    loose.tolerance = 2.0;
    loose.inset = 1;
    loose.islands = {
      HotspotIsland{
        .id = 1,
        .x = 0,
        .y = 0,
        .width = 512,
        .height = 512,
        .sourceMaterial = "textures/loose/panel_a"},
      HotspotIsland{
        .id = 2,
        .x = 512,
        .y = 0,
        .width = 1024,
        .height = 512,
        .sourceMaterial = "textures/loose/panel_b"},
    };
    loose.nextIslandId = 3;

    auto looseEntry = HotspotEntry{};
    looseEntry.pathKey = "user/loose.hotspot";
    looseEntry.sheet = loose;

    // 128 x 64 wall matches panel_b (1024x512 @ 8 px/u)
    map.setHotspotIslandEnabled(looseEntry.pathKey, 1u, false);
    const auto rep = fitFacesToHotspotSheet(map, {handle}, looseEntry);
    CHECK(rep.fittedFaces == 1u);
    CHECK(handle.face().materialName() == "textures/loose/panel_b");
  }
}

TEST_CASE("HotspotFitter.adjoiningAsOneAndCycleAndBenchmark")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create(MapFixtureConfig{.mapFormat = MapFormat::Valve});
  installMaterials(map, {{"textures/metal/trim_atlas", 2048, 2048}});

  auto entry = HotspotEntry{};
  entry.pathKey = "user/atlas.hotspot";
  entry.sheet = makeAtlasSheet();

  SECTION("adjoining coplanar faces fit across merged bounds")
  {
    auto* left = addBoxBrush(
      map, vm::bbox3d{{-64.0, -32.0, 0.0}, {0.0, 32.0, 64.0}}, "textures/metal/trim_atlas");
    auto* right = addBoxBrush(
      map, vm::bbox3d{{0.0, -32.0, 0.0}, {64.0, 32.0, 64.0}}, "textures/metal/trim_atlas");

    const auto leftIdx = left->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    const auto rightIdx = right->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(leftIdx.has_value());
    REQUIRE(rightIdx.has_value());

    // Force WidePanel (#2) across the 128x64 merged wall
    auto opts = HotspotFitOptions{};
    opts.treatAdjoiningAsOne = true;
    opts.forceIslandId = 2u;

    const auto rep = fitFacesToHotspotSheet(
      map, {BrushFaceHandle{left, *leftIdx}, BrushFaceHandle{right, *rightIdx}}, entry, opts);
    CHECK(rep.fittedFaces == 2u);

    const auto [lMinU, lMaxU, lMinV, lMaxV] =
      faceTexelBounds(left->brush().face(*leftIdx), {2048.0f, 2048.0f});
    const auto [rMinU, rMaxU, rMinV, rMaxV] =
      faceTexelBounds(right->brush().face(*rightIdx), {2048.0f, 2048.0f});

    // Left covers first half of WidePanel, right covers second half seamlessly
    CHECK(lMinU == Catch::Approx(512.0 + 2.0).margin(0.1));
    CHECK(rMaxU == Catch::Approx(512.0 + 1024.0 - 2.0).margin(0.1));
    CHECK(lMaxU == Catch::Approx(rMinU).margin(0.1));
    CHECK(lMinV == Catch::Approx(rMinV).margin(0.1));
    CHECK(lMaxV == Catch::Approx(rMaxV).margin(0.1));
  }

  SECTION("10000-face hotspot fit benchmark completes under 100 ms")
  {
    auto* sample = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {128.0, 64.0, 64.0}}, "textures/metal/trim_atlas");
    auto brushesCopy = std::vector<Brush>{};
    brushesCopy.reserve(1667u);
    for (size_t i = 0u; i < 1667u; ++i)
    {
      brushesCopy.push_back(sample->brush());
    }

    const auto opts = HotspotFitOptions{.mapSeed = 42u};
    const auto t0 = std::chrono::steady_clock::now();
    size_t okCount = 0u;
    for (auto& brush : brushesCopy)
    {
      for (size_t fi = 0u; fi < brush.faceCount() && okCount < 10000u; ++fi)
      {
        const auto res = fitBrushFaceToHotspotSheet(
          brush.face(fi),
          entry.sheet,
          entry.pathKey,
          &map.hotspotSessionState(),
          opts,
          &map.materialManager());
        if (res.applied)
        {
          ++okCount;
        }
      }
    }
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t0)
                             .count();
    CHECK(okCount == 10000u);
    INFO("10,000-face hotspot fit elapsed: " << elapsedMs << " ms");
    CHECK(elapsedMs < 100);
  }
}

TEST_CASE("HotspotFitter.stayingFittedAndChangedSheet")
{
  auto tempDir = ScopedTempDir{"hs3"};
  auto fixture = MapFixture{};
  auto& map = fixture.create(MapFixtureConfig{.mapFormat = MapFormat::Valve});
  installMaterials(map, {{"textures/metal/trim_atlas", 2048, 2048}});

  auto& lib = map.hotspotLibrary();
  lib.setUserRoot(tempDir.path);
  REQUIRE(saveHotspotSheet(
            lib,
            makeAtlasSheet(),
            SaveHotspotOptions{.name = "trim_hs3", .root = HotspotRoot::User})
            .is_success());
  lib.rescan();
  drainScan(lib);

  const auto* entry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
  REQUIRE(entry != nullptr);

  SECTION("100 rigid moves, Texture Lock off move, and 90-deg rotation keep face fitted")
  {
    map.editorContext().setHotspotKeepFitted(true);
    auto* brushNode = addBoxBrush(
      map, vm::bbox3d{{-64.0, -32.0, 0.0}, {64.0, 32.0, 64.0}}, "textures/metal/trim_atlas");
    const auto wallIdx = brushNode->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(wallIdx.has_value());

    // Fit south wall specifically to WidePanel (#2)
    auto opts = HotspotFitOptions{};
    opts.forceIslandId = 2u;
    REQUIRE(fitFacesToHotspotSheet(map, {BrushFaceHandle{brushNode, *wallIdx}}, *entry, opts)
              .fittedFaces == 1u);

    deselectAll(map);
    selectNodes(map, {brushNode});

    // 100 rigid moves with Texture Lock ON
    map.editorContext().setAlignmentLock(true);
    for (int i = 0; i < 100; ++i)
    {
      REQUIRE(translateSelection(map, vm::vec3d{7.0, -3.0, 1.0}));
    }
    auto idxAfter100 = brushNode->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(idxAfter100.has_value());
    auto d100 =
      detectHotspotFit(brushNode->brush().face(*idxAfter100), entry->sheet, &map.materialManager());
    REQUIRE(d100.has_value());
    CHECK(d100->islandId == 2u);

    // 1 rigid move with Texture Lock OFF (Keep faces fitted wins per HS D19/D20)
    map.editorContext().setAlignmentLock(false);
    REQUIRE(translateSelection(map, vm::vec3d{32.0, 16.0, 0.0}));
    auto idxAfterOff = brushNode->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(idxAfterOff.has_value());
    auto dOff =
      detectHotspotFit(brushNode->brush().face(*idxAfterOff), entry->sheet, &map.materialManager());
    REQUIRE(dOff.has_value());
    CHECK(dOff->islandId == 2u);

    // 90-degree rotation around Z: south wall (-Y) rotates to east wall (+X)
    const auto center = brushNode->logicalBounds().center();
    REQUIRE(rotateSelection(map, center, vm::vec3d{0.0, 0.0, 1.0}, vm::to_radians(90.0)));
    auto idxRotated = brushNode->brush().findFace(vm::vec3d{1.0, 0.0, 0.0});
    REQUIRE(idxRotated.has_value());
    auto dRot =
      detectHotspotFit(brushNode->brush().face(*idxRotated), entry->sheet, &map.materialManager());
    REQUIRE(dRot.has_value());
    CHECK(dRot->islandId == 2u);
  }

  SECTION("extrude/scale stays fitted, defers island switch during LongRunning drag, and respects Keep Fitted off")
  {
    map.editorContext().setHotspotKeepFitted(true);
    auto* brushNode = addBoxBrush(
      map, vm::bbox3d{{-32.0, -32.0, 0.0}, {32.0, 32.0, 64.0}}, "textures/metal/trim_atlas");
    const auto wallIdx = brushNode->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(wallIdx.has_value());

    // Start on SquarePanel (#1: 512x512 @ 8 px/u = 64x64)
    auto opts = HotspotFitOptions{};
    opts.forceIslandId = 1u;
    REQUIRE(fitFacesToHotspotSheet(map, {BrushFaceHandle{brushNode, *wallIdx}}, *entry, opts)
              .fittedFaces == 1u);

    deselectAll(map);
    selectNodes(map, {brushNode});

    // LongRunning drag scaling X by 3x (64 -> 192, beyond tolerance=2.0 for SquarePanel)
    map.startTransaction("Scale Drag", TransactionScope::LongRunning);
    const auto oldBounds = brushNode->logicalBounds();
    auto targetBounds = oldBounds;
    targetBounds.max = vm::vec3d{160.0, 32.0, 64.0}; // 192 wide x 64 tall
    REQUIRE(scaleSelection(map, oldBounds, targetBounds));

    // Mid-drag (before release): keeps SquarePanel (#1) smoothly scaled (HS D21)
    auto idxMid = brushNode->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(idxMid.has_value());
    auto dMid =
      detectHotspotFit(brushNode->brush().face(*idxMid), entry->sheet, &map.materialManager());
    REQUIRE(dMid.has_value());
    CHECK(dMid->islandId == 1u);

    // Release drag: commits transaction and re-fits to a better island (WidePanel #2 or Trim #3)
    REQUIRE(map.commitTransaction());
    auto idxEnd = brushNode->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(idxEnd.has_value());
    auto dEnd =
      detectHotspotFit(brushNode->brush().face(*idxEnd), entry->sheet, &map.materialManager());
    REQUIRE(dEnd.has_value());
    CHECK(dEnd->islandId != 1u);

    // Single undo restores the original 64x64 brush and SquarePanel (#1)
    map.undoCommand();
    auto idxUndo = brushNode->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(idxUndo.has_value());
    auto dUndo =
      detectHotspotFit(brushNode->brush().face(*idxUndo), entry->sheet, &map.materialManager());
    REQUIRE(dUndo.has_value());
    CHECK(dUndo->islandId == 1u);

    // With Keep Fitted OFF, moving with AlignmentLock OFF does NOT keep face fitted
    map.editorContext().setHotspotKeepFitted(false);
    map.editorContext().setAlignmentLock(false);
    REQUIRE(translateSelection(map, vm::vec3d{37.0, 0.0, 0.0}));
    auto idxNoKeep = brushNode->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(idxNoKeep.has_value());
    CHECK_FALSE(
      detectHotspotFit(brushNode->brush().face(*idxNoKeep), entry->sheet, &map.materialManager())
        .has_value());
    map.editorContext().setHotspotKeepFitted(true);
  }

  SECTION("changed sheet _previous_<k> detects editable vs locked faces and updates only editable")
  {
    auto* editableBrush = addBoxBrush(
      map, vm::bbox3d{{-32.0, -32.0, 0.0}, {32.0, 32.0, 64.0}}, "textures/metal/trim_atlas");
    auto* lockedBrush = addBoxBrush(
      map, vm::bbox3d{{64.0, -32.0, 0.0}, {128.0, 32.0, 64.0}}, "textures/metal/trim_atlas");

    const auto editWall = editableBrush->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    const auto lockWall = lockedBrush->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(editWall.has_value());
    REQUIRE(lockWall.has_value());

    // Fit both faces to v1's SquarePanel (#1 at x=0, y=0)
    auto opts = HotspotFitOptions{};
    opts.forceIslandId = 1u;
    REQUIRE(fitFacesToHotspotSheet(
              map,
              {BrushFaceHandle{editableBrush, *editWall},
               BrushFaceHandle{lockedBrush, *lockWall}},
              *entry,
              opts)
              .fittedFaces == 2u);

    lockedBrush->setLockState(LockState::Locked);

    // Save sheet v2 where SquarePanel moved to (0, 1024) — records v1 in _previous_0!
    auto v2 = makeAtlasSheet();
    v2.islands[0].y = 1024;
    v2.islands[1].y = 1024;
    v2.islands[2].y = 1536;
    REQUIRE(saveHotspotSheet(
              lib, v2, SaveHotspotOptions{.name = "trim_hs3", .root = HotspotRoot::User})
              .is_success());
    lib.rescan();
    drainScan(lib);

    const auto* v2Entry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
    REQUIRE(v2Entry != nullptr);
    REQUIRE(!v2Entry->sheet.previousLayouts.empty());

    const auto matches = findFacesFittedToPreviousLayouts(map, *v2Entry);
    CHECK(matches.editableFaces.size() == 1u);
    CHECK(matches.lockedFaces.size() == 1u);

    const auto lockedUvBefore = lockedBrush->brush().face(*lockWall).uvAttributes();
    const auto rep = refitChangedSheetFaces(map, *v2Entry, matches.editableFaces);
    CHECK(rep.fittedFaces == 1u);

    // Editable face now matches v2; locked face was left untouched!
    CHECK(detectHotspotFit(
            editableBrush->brush().face(*editWall), v2Entry->sheet, &map.materialManager())
            .has_value());
    CHECK(lockedBrush->brush().face(*lockWall).uvAttributes() == lockedUvBefore);
  }

  SECTION("150-brush vertex drag step stays under 16 ms")
  {
    map.editorContext().setHotspotKeepFitted(true);
    auto* sample = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {64.0, 64.0, 64.0}}, "textures/metal/trim_atlas");
    const auto allHandles = toHandles(sample);
    REQUIRE(fitFacesToHotspotSheet(map, allHandles, *entry).fittedFaces == 6u);

    auto brushes = std::vector<Brush>{};
    brushes.reserve(150u);
    for (size_t i = 0u; i < 150u; ++i)
    {
      brushes.push_back(sample->brush());
    }

    const auto moveVerts = std::vector<vm::vec3d>{vm::vec3d{64.0, 64.0, 64.0}};
    const auto deltaTransform = vm::translation_matrix(vm::vec3d{8.0, 0.0, 0.0});

    const auto t0 = std::chrono::steady_clock::now();
    size_t okCount = 0u;
    for (auto& brush : brushes)
    {
      const auto beforeFits = captureBrushHotspotFits(map, brush);
      if (brush.transformVertices(map.worldBounds(), moveVerts, deltaTransform, false)
            .is_success())
      {
        refitBrushHotspotFits(map, brush, beforeFits, false);
        ++okCount;
      }
    }
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t0)
                             .count();
    CHECK(okCount == 150u);
    INFO("150-brush live drag step elapsed: " << elapsedMs << " ms");
    CHECK(elapsedMs < 16);
  }
}

TEST_CASE("HotspotFitter.singleSourceCutUpAndCsgAndLargeCoords")
{
  auto tempDir = ScopedTempDir{"hs_reg"};
  auto fixture = MapFixture{};
  auto& map = fixture.create(MapFixtureConfig{.mapFormat = MapFormat::Valve});
  installMaterials(
    map, {{"textures/metal/trim_atlas", 2048, 2048}, {"common/caulk", 64, 64}});

  auto& lib = map.hotspotLibrary();
  lib.setUserRoot(tempDir.path);
  REQUIRE(saveHotspotSheet(
            lib,
            makeAtlasSheet(),
            SaveHotspotOptions{.name = "reg_sheet", .root = HotspotRoot::User})
            .is_success());
  lib.rescan();
  drainScan(lib);
  const auto* entry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
  REQUIRE(entry != nullptr);

  SECTION("single-source cut-up maps strictly to island sub-rect (not full texture)")
  {
    auto* brush = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {64.0, 64.0, 64.0}}, "textures/metal/trim_atlas");
    const auto faceIdx = brush->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(faceIdx.has_value());

    // Force SquarePanel (#1: x=0, y=0, w=512, h=512) inside 2048x2048 single-source sheet
    auto opts = HotspotFitOptions{.forceIslandId = 1u};
    REQUIRE(
      fitFacesToHotspotSheet(map, {BrushFaceHandle{brush, *faceIdx}}, *entry, opts)
        .fittedFaces
      == 1u);

    const auto [minU, maxU, minV, maxV] =
      faceTexelBounds(brush->brush().face(*faceIdx), {2048.0f, 2048.0f});
    CHECK(minU == Catch::Approx(2.0).margin(0.1));
    CHECK(maxU == Catch::Approx(510.0).margin(0.1));
    CHECK(minV == Catch::Approx(2.0).margin(0.1));
    CHECK(maxV == Catch::Approx(510.0).margin(0.1));
  }

  SECTION("refitBrushHotspotFits never overwrites non-hotspot caulk faces")
  {
    map.editorContext().setHotspotKeepFitted(true);
    auto* brush = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {64.0, 64.0, 64.0}}, "common/caulk");
    auto b = brush->brush();
    const auto frontIdx = b.findFace(vm::vec3d{0.0, -1.0, 0.0});
    const auto backIdx = b.findFace(vm::vec3d{0.0, 1.0, 0.0});
    REQUIRE(frontIdx.has_value());
    REQUIRE(backIdx.has_value());

    // Fit ONLY the front face to hotspot material, leave back face as common/caulk
    b.face(*frontIdx).setMaterialName("textures/metal/trim_atlas");
    const auto res = fitBrushFaceToHotspotSheet(
      b.face(*frontIdx),
      entry->sheet,
      entry->pathKey,
      &map.hotspotSessionState(),
      HotspotFitOptions{.forceIslandId = 1u},
      &map.materialManager());
    REQUIRE(res.applied);

    const auto beforeFits = captureBrushHotspotFits(map, b);
    REQUIRE(hasAnyCapturedHotspotFits(beforeFits));

    // Even if we feed a synthetic record whose normal matches back face, material mismatch
    // must keep back face untouched as common/caulk!
    auto mismatchedRecords = beforeFits;
    mismatchedRecords[*frontIdx]->normal = vm::vec3d{0.0, 1.0, 0.0};
    const auto caulkUvBefore = b.face(*backIdx).uvAttributes();
    refitBrushHotspotFits(map, b, mismatchedRecords, true, false);
    CHECK(b.face(*backIdx).materialName() == "common/caulk");
    CHECK(b.face(*backIdx).uvAttributes() == caulkUvBefore);
  }

  SECTION("CSG subtract preserves fitted island and CSG intersect preserves fits")
  {
    map.editorContext().setHotspotKeepFitted(true);
    auto* target = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {128.0, 64.0, 64.0}}, "textures/metal/trim_atlas");
    const auto frontIdx = target->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(frontIdx.has_value());

    // Fit front face explicitly to island #1 (SquarePanel) with forced turn/mirror
    auto opts = HotspotFitOptions{.forceIslandId = 1u};
    REQUIRE(
      fitFacesToHotspotSheet(map, {BrushFaceHandle{target, *frontIdx}}, *entry, opts)
        .fittedFaces
      == 1u);

    // Subtract right half so surviving front face is 64x64 (still within tolerance for #1)
    auto* cutter = addBoxBrush(
      map, vm::bbox3d{{64.0, -16.0, -16.0}, {144.0, 80.0, 80.0}}, "common/caulk");
    deselectAll(map);
    selectNodes(map, {cutter});
    REQUIRE(csgSubtract(map));

    // Find surviving carved brush (selected after csgSubtract)
    REQUIRE(map.selection().brushes.size() == 1u);
    const auto* survived = map.selection().brushes.front();
    const auto survFront = survived->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(survFront.has_value());
    const auto detectedAfterSub =
      detectHotspotFit(survived->brush().face(*survFront), entry->sheet, &map.materialManager());
    REQUIRE(detectedAfterSub.has_value());
    CHECK(detectedAfterSub->islandId == 1u);

    // Now test CSG intersect on a fitted brush
    auto* other = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {48.0, 64.0, 64.0}}, "common/caulk");
    deselectAll(map);
    selectNodes(map, {map.selection().brushes.front(), other});
    REQUIRE(csgIntersect(map));
    REQUIRE(map.selection().brushes.size() == 1u);
    const auto* inter = map.selection().brushes.front();
    const auto interFront = inter->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(interFront.has_value());
    const auto detectedAfterInt =
      detectHotspotFit(inter->brush().face(*interFront), entry->sheet, &map.materialManager());
    REQUIRE(detectedAfterInt.has_value());
    CHECK(detectedAfterInt->islandId == 1u);
  }

  SECTION("large world coordinate face wraps UV offset and detects cleanly")
  {
    auto* farBrush = addBoxBrush(
      map,
      vm::bbox3d{{7680.0, 0.0, 0.0}, {7744.0, 64.0, 64.0}},
      "textures/metal/trim_atlas");
    const auto faceIdx = farBrush->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(faceIdx.has_value());

    REQUIRE(
      fitFacesToHotspotSheet(
        map, {BrushFaceHandle{farBrush, *faceIdx}}, *entry, HotspotFitOptions{.forceIslandId = 1u})
        .fittedFaces
      == 1u);

    const auto& face = farBrush->brush().face(*faceIdx);
    CHECK(face.uvAttributes().offset.x() >= 0.0f);
    CHECK(face.uvAttributes().offset.x() < 2048.0f);
    CHECK(face.uvAttributes().offset.y() >= 0.0f);
    CHECK(face.uvAttributes().offset.y() < 2048.0f);
    CHECK(detectHotspotFit(face, entry->sheet, &map.materialManager()).has_value());
  }
}

TEST_CASE("HotspotFitter.max25PercentStretchCapAndMutualExclusion")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create(MapFixtureConfig{.mapFormat = MapFormat::Valve});
  installMaterials(
    map,
    {
      {"textures/metal/trim_atlas", 2048, 2048},
      {"textures/stone/plain", 512, 512},
    });

  auto sheet = HotspotSheet{};
  sheet.name = "SingleSquare";
  sheet.materials = {"textures/metal/trim_atlas"};
  sheet.imageWidth = 2048;
  sheet.imageHeight = 2048;
  sheet.density = 12.0; // 12 px/in -> ideal scale = 1/12
  sheet.tolerance = 3.0; // deliberately high; engine must cap at 1.25x
  sheet.inset = 2;
  sheet.islands = {
    HotspotIsland{
      .id = 1,
      .x = 0,
      .y = 0,
      .width = 512,
      .height = 512,
      .kind = HotspotIslandKind::Island,
      .allowTurns = true,
      .allowMirror = true,
      .weight = 1.0,
      .name = "Square512"},
  };
  sheet.nextIslandId = 2;

  const double idealScale = 1.0 / 12.0;
  const double maxScale = idealScale * HotspotMaxStretchRatio;
  const double minScale = idealScale * HotspotMinCompressRatio;

  SECTION("oversized face clamps stretch to at most 1.10x (+10%) of chosen texel density")
  {
    // 256x256 face vs ~42.67x42.67 world-unit island (6x larger -> must clamp to 1.10x!)
    auto* bigBrush = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {256.0, 64.0, 256.0}}, "textures/metal/trim_atlas");
    const auto wallIdx = bigBrush->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(wallIdx.has_value());

    auto b = bigBrush->brush();
    auto& face = b.face(*wallIdx);
    const auto res = fitBrushFaceToHotspotSheet(
      face, sheet, "user/single.hotspot", nullptr, HotspotFitOptions{}, &map.materialManager());
    REQUIRE(res.applied);
    CHECK_FALSE(res.withinTolerance);
    CHECK(std::abs(face.uvAttributes().scale.x()) == Catch::Approx(maxScale).margin(1e-4));
    CHECK(std::abs(face.uvAttributes().scale.y()) == Catch::Approx(maxScale).margin(1e-4));

    const auto detected = detectHotspotFit(face, sheet, &map.materialManager());
    REQUIRE(detected.has_value());
    CHECK(detected->islandId == 1u);
  }

  SECTION("compressed face down to 0.25x fits within tolerance; below 0.25x clamps to 0.25x")
  {
    // ~42.67 world-unit island compressed to 16x16 (~0.375x >= 0.25x) -> fits within tolerance!
    auto* compressedBrush = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {16.0, 16.0, 16.0}}, "textures/metal/trim_atlas");
    const auto wallIdx1 = compressedBrush->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(wallIdx1.has_value());

    auto b1 = compressedBrush->brush();
    auto& face1 = b1.face(*wallIdx1);
    const auto res1 = fitBrushFaceToHotspotSheet(
      face1, sheet, "user/single.hotspot", nullptr, HotspotFitOptions{}, &map.materialManager());
    REQUIRE(res1.applied);
    CHECK(res1.withinTolerance);
    const auto [minU, maxU, minV, maxV] =
      faceTexelBounds(face1, vm::vec2f{2048.0f, 2048.0f});
    CHECK(minU == Catch::Approx(2.0).margin(1.0 / 32.0));
    CHECK(maxU == Catch::Approx(510.0).margin(1.0 / 32.0));
    CHECK(minV == Catch::Approx(2.0).margin(1.0 / 32.0));
    CHECK(maxV == Catch::Approx(510.0).margin(1.0 / 32.0));

    // 4x4 face (~0.094x < 0.25x) -> clamps to 0.25x compression floor
    auto* tinyBrush = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {4.0, 4.0, 4.0}}, "textures/metal/trim_atlas");
    const auto wallIdx2 = tinyBrush->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(wallIdx2.has_value());

    auto b2 = tinyBrush->brush();
    auto& face2 = b2.face(*wallIdx2);
    const auto res2 = fitBrushFaceToHotspotSheet(
      face2, sheet, "user/single.hotspot", nullptr, HotspotFitOptions{}, &map.materialManager());
    REQUIRE(res2.applied);
    CHECK_FALSE(res2.withinTolerance);
    CHECK(std::abs(face2.uvAttributes().scale.x()) == Catch::Approx(minScale).margin(1e-4));
    CHECK(std::abs(face2.uvAttributes().scale.y()) == Catch::Approx(minScale).margin(1e-4));

    const auto detected = detectHotspotFit(face2, sheet, &map.materialManager());
    REQUIRE(detected.has_value());
    CHECK(detected->islandId == 1u);
  }

  SECTION("atlas-safe coupled clamp enforces 10% max aspect distortion with zero atlas bleed")
  {
    // 42x21 face on ~42.67x42.67 square island: raw aspect = 2.0 > 1.10 -> V scale is raised
    // so max(sU/sV, sV/sU) <= 1.10 and V texel span stays strictly inside [2, 510]
    auto* rectBrush = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {42.0, 16.0, 21.0}}, "textures/metal/trim_atlas");
    const auto wallIdx = rectBrush->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(wallIdx.has_value());

    auto b = rectBrush->brush();
    auto& face = b.face(*wallIdx);
    const auto res = fitBrushFaceToHotspotSheet(
      face, sheet, "user/single.hotspot", nullptr, HotspotFitOptions{}, &map.materialManager());
    REQUIRE(res.applied);
    CHECK_FALSE(res.withinTolerance);

    const double su = std::abs(static_cast<double>(face.uvAttributes().scale.x()));
    const double sv = std::abs(static_cast<double>(face.uvAttributes().scale.y()));
    CHECK(std::max(su / sv, sv / su) == Catch::Approx(HotspotMaxAspectRatio).margin(1e-3));

    const auto [minU, maxU, minV, maxV] =
      faceTexelBounds(face, vm::vec2f{2048.0f, 2048.0f});
    CHECK(minU >= 2.0 - 1.0 / 32.0);
    CHECK(maxU <= 510.0 + 1.0 / 32.0);
    CHECK(minV >= 2.0 - 1.0 / 32.0);
    CHECK(maxV <= 510.0 + 1.0 / 32.0);

    const auto detected = detectHotspotFit(face, sheet, &map.materialManager());
    REQUIRE(detected.has_value());
    CHECK(detected->islandId == 1u);
  }

  SECTION("sliding application weights shuffle equal regions, let bigger supercede smaller, and forbid smaller superceding bigger")
  {
    // 1. Equal-sized square regions with equal weights and distinct seeds shuffle across
    //    faces AND across successive applications (advancing applicationSalt).
    auto equalSheet = sheet;
    equalSheet.density = 1.0;
    equalSheet.inset = 0;
    equalSheet.islands = {
      HotspotIsland{
        .id = 1, .x = 0, .y = 0, .width = 64, .height = 64, .weight = 1.0, .seed = 0x11111111u, .name = "SqA"},
      HotspotIsland{
        .id = 2, .x = 64, .y = 0, .width = 64, .height = 64, .weight = 1.0, .seed = 0x22222222u, .name = "SqB"},
      HotspotIsland{
        .id = 3, .x = 128, .y = 0, .width = 64, .height = 64, .weight = 1.0, .seed = 0x33333333u, .name = "SqC"},
    };

    auto faceCounts = std::unordered_map<uint32_t, int>{};
    bool allDisabled = false;
    for (int i = 0; i < 64; ++i)
    {
      auto opts = HotspotFitOptions{};
      opts.applicationSalt = 1u;
      const auto choice = chooseHotspotIsland(
        equalSheet,
        "user/equal.hotspot",
        nullptr,
        64.0,
        64.0,
        vm::vec3d{static_cast<double>(i) * 64.0, 0.0, 0.0},
        vm::vec3d{0.0, -1.0, 0.0},
        opts,
        std::nullopt,
        allDisabled);
      REQUIRE(choice.has_value());
      CHECK(choice->withinTolerance);
      faceCounts[choice->islandId]++;
    }
    CHECK(faceCounts[1u] > 0);
    CHECK(faceCounts[2u] > 0);
    CHECK(faceCounts[3u] > 0);

    // Same face, successive applications (applicationSalt = 1..64) shuffle among equal regions
    auto appIds = std::unordered_set<uint32_t>{};
    for (uint64_t app = 1u; app <= 64u; ++app)
    {
      auto opts = HotspotFitOptions{};
      opts.applicationSalt = app;
      const auto choice = chooseHotspotIsland(
        equalSheet,
        "user/equal.hotspot",
        nullptr,
        64.0,
        64.0,
        vm::vec3d{0.0, 0.0, 0.0},
        vm::vec3d{0.0, -1.0, 0.0},
        opts,
        std::nullopt,
        allDisabled);
      REQUIRE(choice.has_value());
      appIds.insert(choice->islandId);
    }
    CHECK(appIds.size() >= 2u);

    // 2. Bigger feasible region (128x128 compressing 0.5x) can sometimes supercede exact-fit
    //    64x64 normally, and supercedes more often when Random Rotation is ON for that region.
    auto bigVsExact = sheet;
    bigVsExact.density = 1.0;
    bigVsExact.inset = 0;
    bigVsExact.islands = {
      HotspotIsland{
        .id = 10, .x = 0, .y = 0, .width = 128, .height = 128, .weight = 1.0, .seed = 0xA1B2C3D4u, .name = "Big128"},
      HotspotIsland{
        .id = 11, .x = 128, .y = 0, .width = 64, .height = 64, .weight = 1.0, .seed = 0x5E6F7A8Bu, .name = "Exact64"},
    };

    constexpr int Trials = 240;
    int normalBigWins = 0;
    int broadenedBigWins = 0;
    auto session = HotspotSessionState{};
    for (int i = 0; i < Trials; ++i)
    {
      auto opts = HotspotFitOptions{};
      opts.applicationSalt = static_cast<uint64_t>(i + 1);
      const auto cNormal = chooseHotspotIsland(
        bigVsExact,
        "user/big_exact.hotspot",
        &session,
        64.0,
        64.0,
        vm::vec3d{0.0, 0.0, 0.0},
        vm::vec3d{0.0, -1.0, 0.0},
        opts,
        std::nullopt,
        allDisabled);
      REQUIRE(cNormal.has_value());
      if (cNormal->islandId == 10u)
      {
        ++normalBigWins;
      }
    }

    session.setIslandRandomRotation("user/big_exact.hotspot", 10u, true);
    for (int i = 0; i < Trials; ++i)
    {
      auto opts = HotspotFitOptions{};
      opts.applicationSalt = static_cast<uint64_t>(i + 1);
      const auto cBroad = chooseHotspotIsland(
        bigVsExact,
        "user/big_exact.hotspot",
        &session,
        64.0,
        64.0,
        vm::vec3d{0.0, 0.0, 0.0},
        vm::vec3d{0.0, -1.0, 0.0},
        opts,
        std::nullopt,
        allDisabled);
      REQUIRE(cBroad.has_value());
      if (cBroad->islandId == 10u)
      {
        ++broadenedBigWins;
      }
    }
    CHECK(normalBigWins > 0);
    CHECK(normalBigWins < Trials / 2);
    CHECK(broadenedBigWins > normalBigWins);

    // 3. Directional rule: smaller feasible region (120x120 stretched +6.7%, even with huge
    //    weight and Random Rotation ON) NEVER supercedes exact bigger region (128x128).
    auto smallVsExact = sheet;
    smallVsExact.density = 1.0;
    smallVsExact.inset = 0;
    smallVsExact.islands = {
      HotspotIsland{
        .id = 20, .x = 0, .y = 0, .width = 120, .height = 120, .weight = 100.0, .seed = 0x13579BDFu, .name = "Small120"},
      HotspotIsland{
        .id = 21, .x = 128, .y = 0, .width = 128, .height = 128, .weight = 1.0, .seed = 0x2468ACE0u, .name = "Exact128"},
    };
    session.setIslandRandomRotation("user/small_exact.hotspot", 20u, true);
    for (int i = 0; i < 64; ++i)
    {
      auto opts = HotspotFitOptions{};
      opts.applicationSalt = static_cast<uint64_t>(i + 1);
      const auto c = chooseHotspotIsland(
        smallVsExact,
        "user/small_exact.hotspot",
        &session,
        128.0,
        128.0,
        vm::vec3d{static_cast<double>(i) * 32.0, 0.0, 0.0},
        vm::vec3d{0.0, -1.0, 0.0},
        opts,
        std::nullopt,
        allDisabled);
      REQUIRE(c.has_value());
      CHECK(c->withinTolerance);
      CHECK(c->islandId == 21u);
    }
  }

  SECTION("repeated texture in loose hotspot sheet sizes accurately and cycles without looping")
  {
    auto looseSheet = HotspotSheet{};
    looseSheet.name = "RepeatedLoose";
    looseSheet.looseMode = true;
    looseSheet.materials = {"textures/stone/plain", "textures/metal/trim_atlas"};
    looseSheet.imageWidth = 1024;
    looseSheet.imageHeight = 1024;
    looseSheet.density = 12.0;
    looseSheet.inset = 2;
    looseSheet.islands = {
      HotspotIsland{
        .id = 1,
        .x = 0,
        .y = 0,
        .width = 128,
        .height = 128,
        .worldWidth = 0.0,
        .worldHeight = 0.0,
        .weight = 1.0,
        .seed = 0x1001u,
        .name = "StoneSmall",
        .sourceMaterial = "textures/stone/plain"},
      HotspotIsland{
        .id = 2,
        .x = 128,
        .y = 0,
        .width = 256,
        .height = 256,
        .worldWidth = 0.0,
        .worldHeight = 0.0,
        .weight = 1.0,
        .seed = 0x1002u,
        .name = "StoneMedA",
        .sourceMaterial = "textures/stone/plain"},
      HotspotIsland{
        .id = 3,
        .x = 384,
        .y = 0,
        .width = 256,
        .height = 256,
        .worldWidth = 0.0,
        .worldHeight = 0.0,
        .weight = 1.0,
        .seed = 0x1003u,
        .name = "StoneMedB",
        .sourceMaterial = "textures/stone/plain"},
      HotspotIsland{
        .id = 4,
        .x = 640,
        .y = 0,
        .width = 256,
        .height = 256,
        .worldWidth = 0.0,
        .worldHeight = 0.0,
        .weight = 1.0,
        .seed = 0x1004u,
        .name = "MetalPanel",
        .sourceMaterial = "textures/metal/trim_atlas"},
    };
    looseSheet.nextIslandId = 5u;

    // Face sized for island #1 (128 / 12 = 10.6667 world units) on a 512x512 standalone texture
    const double faceSize = 128.0 / 12.0;
    auto* brush = addBoxBrush(
      map,
      vm::bbox3d{{0.0, 0.0, 0.0}, {faceSize, 16.0, faceSize}},
      "textures/stone/plain");
    const auto wallIdx = brush->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(wallIdx.has_value());

    {
      auto b = brush->brush();
      auto& face = b.face(*wallIdx);
      auto opts = HotspotFitOptions{};
      opts.forceIslandId = 1u;
      const auto res = fitBrushFaceToHotspotSheet(
        face, looseSheet, "user/repeated_loose.hotspot", nullptr, opts, &map.materialManager());
      REQUIRE(res.applied);
      CHECK(res.withinTolerance);

      // Must map full [2, 510] of the 512x512 loose texture without false 0.25x compression clamp
      const auto [minU, maxU, minV, maxV] =
        faceTexelBounds(face, vm::vec2f{512.0f, 512.0f});
      CHECK(minU == Catch::Approx(2.0).margin(0.1));
      CHECK(maxU == Catch::Approx(510.0).margin(0.1));
      CHECK(minV == Catch::Approx(2.0).margin(0.1));
      CHECK(maxV == Catch::Approx(510.0).margin(0.1));

      // detectHotspotFit must disambiguate #1 (128x128) from #2/#3 (256x256) by scale match
      const auto detected = detectHotspotFit(face, looseSheet, &map.materialManager());
      REQUIRE(detected.has_value());
      CHECK(detected->islandId == 1u);
    }

    // Save loose sheet to temp library and verify Next Island cycles through ALL 4 islands
    // (including identical duplicates #2 and #3) without getting stuck in a 1 <-> 2 loop.
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto tempDir =
      std::filesystem::temp_directory_path() / ("tb_hs_rep_loose_" + std::to_string(stamp));
    std::filesystem::create_directories(tempDir);

    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir);
    REQUIRE(saveHotspotSheet(
              lib,
              looseSheet,
              SaveHotspotOptions{.name = "repeated_loose", .root = HotspotRoot::User})
              .is_success());
    lib.rescan();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (lib.scanning() && std::chrono::steady_clock::now() < deadline)
    {
      lib.processPendingResults();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    lib.processPendingResults();

    const auto* entry = lib.defaultSheetForMaterial("textures/stone/plain");
    REQUIRE(entry != nullptr);
    map.setSelectedHotspotSheetKey(entry->pathKey);

    const auto fh = BrushFaceHandle{brush, *wallIdx};
    deselectAll(map);
    selectBrushFaces(map, {fh});

    auto forceFirst = HotspotFitOptions{};
    forceFirst.forceIslandId = 1u;
    REQUIRE(fitFacesToHotspotSheet(map, {fh}, *entry, forceFirst).fittedFaces == 1u);
    CHECK(map.hotspotSessionState().lastCycledIslandId(entry->pathKey) == 1u);

    auto visited = std::vector<uint32_t>{};
    visited.push_back(*map.hotspotSessionState().lastCycledIslandId(entry->pathKey));
    for (int step = 0; step < 4; ++step)
    {
      const auto cyc = cycleSelectedHotspotIsland(map, +1);
      REQUIRE(cyc.fittedFaces == 1u);
      const auto cur = map.hotspotSessionState().lastCycledIslandId(entry->pathKey);
      REQUIRE(cur.has_value());
      visited.push_back(*cur);
    }
    // Must step cleanly 1 -> 2 -> 3 -> 4 -> 1 across all islands including duplicate #2 & #3
    CHECK(visited == std::vector<uint32_t>{1u, 2u, 3u, 4u, 1u});

    auto ec = std::error_code{};
    std::filesystem::remove_all(tempDir, ec);
  }

  SECTION("Map currentMaterialName and selectedHotspotSheetKey are independent and Keep Fitted defaults OFF")
  {
    CHECK_FALSE(map.editorContext().hotspotKeepFitted());

    map.setCurrentMaterialName("textures/stone/plain");
    CHECK(map.currentMaterialName() == "textures/stone/plain");
    CHECK(map.selectedHotspotSheetKey().empty());

    map.setSelectedHotspotSheetKey("user/single.hotspot");
    CHECK(map.selectedHotspotSheetKey() == "user/single.hotspot");
    CHECK(map.currentMaterialName() == "textures/stone/plain");

    map.setCurrentMaterialName("textures/metal/trim_atlas");
    CHECK(map.currentMaterialName() == "textures/metal/trim_atlas");
    CHECK(map.selectedHotspotSheetKey() == "user/single.hotspot");
  }

  SECTION("setMaterialReleasingHotspotFits resets only fitted faces and preserves regular face UVs")
  {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto tempDir =
      std::filesystem::temp_directory_path() / ("tb_hs_release_" + std::to_string(stamp));
    std::filesystem::create_directories(tempDir);

    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir);
    auto saveRes = saveHotspotSheet(
      lib, sheet, SaveHotspotOptions{.name = "release_sheet", .root = HotspotRoot::User});
    REQUIRE(saveRes.is_success());
    lib.rescan();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (lib.scanning() && std::chrono::steady_clock::now() < deadline)
    {
      lib.processPendingResults();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    lib.processPendingResults();

    const auto* entry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
    REQUIRE(entry != nullptr);

    auto* brushA = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {64.0, 64.0, 64.0}}, "textures/metal/trim_atlas");
    auto* brushB = addBoxBrush(
      map, vm::bbox3d{{128.0, 0.0, 0.0}, {192.0, 64.0, 64.0}}, "textures/stone/plain");
    const auto idxA = brushA->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    const auto idxB = brushB->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(idxA.has_value());
    REQUIRE(idxB.has_value());

    // Fit face A to hotspot sheet; give face B custom regular UVs
    const auto fhA = BrushFaceHandle{brushA, *idxA};
    const auto fhB = BrushFaceHandle{brushB, *idxB};
    REQUIRE(fitFacesToHotspotSheet(map, {fhA}, *entry).fittedFaces == 1u);
    CHECK(isFaceHotspotFitted(map, fhA.face()));

    deselectAll(map);
    selectBrushFaces(map, {fhB});
    REQUIRE(setBrushFaceAttributes(
      map, {.xOffset = SetValue{37.0f}, .xScale = SetValue{2.5f}, .yScale = SetValue{2.5f}}));
    CHECK_FALSE(isFaceHotspotFitted(map, fhB.face()));

    // Selecting fitted face A must NOT hijack selectedHotspotSheetKey (H4)
    deselectAll(map);
    map.setSelectedHotspotSheetKey({});
    selectBrushFaces(map, {fhA});
    CHECK(map.selectedHotspotSheetKey().empty());
    CHECK(map.currentMaterialName() == "textures/metal/trim_atlas");

    // Select both faces and apply regular texture via setMaterialReleasingHotspotFits (H1)
    selectBrushFaces(map, {fhB});
    REQUIRE(setMaterialReleasingHotspotFits(map, "textures/stone/plain"));

    // Face A had its hotspot sizing released back to default scale (1.0), offset (0.0)
    CHECK(fhA.face().materialName() == "textures/stone/plain");
    CHECK_FALSE(isFaceHotspotFitted(map, fhA.face()));
    CHECK(fhA.face().uvAttributes().scale.x() == Catch::Approx(1.0f).margin(1e-4));
    CHECK(fhA.face().uvAttributes().scale.y() == Catch::Approx(1.0f).margin(1e-4));
    CHECK(fhA.face().uvAttributes().offset.x() == Catch::Approx(0.0f).margin(1e-4));

    // Face B kept its custom regular UVs intact
    CHECK(fhB.face().materialName() == "textures/stone/plain");
    CHECK(fhB.face().uvAttributes().offset.x() == Catch::Approx(37.0f).margin(1e-4));
    CHECK(fhB.face().uvAttributes().scale.x() == Catch::Approx(2.5f).margin(1e-4));

    // releaseSelectedHotspotFits releases fitted face without changing material
    deselectAll(map);
    selectBrushFaces(map, {fhA});
    REQUIRE(fitFacesToHotspotSheet(map, {fhA}, *entry).fittedFaces == 1u);
    CHECK(isFaceHotspotFitted(map, fhA.face()));
    REQUIRE(releaseSelectedHotspotFits(map));
    CHECK(fhA.face().materialName() == "textures/metal/trim_atlas");
    CHECK_FALSE(isFaceHotspotFitted(map, fhA.face()));
    CHECK(fhA.face().uvAttributes().scale.x() == Catch::Approx(1.0f).margin(1e-4));

    // H2: refitBrushHotspotFits with autoFitNewHotspotFaces=true and Keep Fitted OFF
    // leaves hand-textured faces on hotspot materials untouched
    map.editorContext().setHotspotKeepFitted(false);
    auto handBrush = brushA->brush();
    const auto beforeEmpty = captureBrushHotspotFits(map, handBrush);
    CHECK(beforeEmpty.empty());
    const auto origScale = handBrush.face(*idxA).uvAttributes().scale;
    refitBrushHotspotFits(map, handBrush, beforeEmpty, true, true);
    CHECK(handBrush.face(*idxA).uvAttributes().scale == origScale);
    map.editorContext().setHotspotKeepFitted(true);

    auto ec = std::error_code{};
    std::filesystem::remove_all(tempDir, ec);
  }

  SECTION("refitBrushHotspotFits preserves pre-existing unfitted face and uses brush's sheet for new caps")
  {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto tempDir =
      std::filesystem::temp_directory_path() / ("tb_hs_cap_" + std::to_string(stamp));
    std::filesystem::create_directories(tempDir);

    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir);

    // Sheet 1 (default): single 128x128 island at (0,0)
    auto sheet1 = sheet;
    sheet1.name = "sheet_one";
    REQUIRE(saveHotspotSheet(
              lib, sheet1, SaveHotspotOptions{.name = "a_sheet_one", .root = HotspotRoot::User})
              .is_success());

    // Sheet 2 (non-default): single 256x256 island at (256, 256)
    auto sheet2 = sheet;
    sheet2.name = "sheet_two";
    sheet2.density = 2.0;
    sheet2.islands = {
      HotspotIsland{
        .id = 9,
        .x = 256,
        .y = 256,
        .width = 256,
        .height = 256,
        .kind = HotspotIslandKind::Island,
        .allowTurns = true,
        .allowMirror = false,
        .weight = 1.0,
        .name = "big_256",
      },
    };
    REQUIRE(saveHotspotSheet(
              lib, sheet2, SaveHotspotOptions{.name = "z_sheet_two", .root = HotspotRoot::User})
              .is_success());

    lib.rescan();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (lib.scanning() && std::chrono::steady_clock::now() < deadline)
    {
      lib.processPendingResults();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    lib.processPendingResults();

    const HotspotEntry* entry2 = nullptr;
    for (const auto& e : lib.entries())
    {
      if (e->sheet.name == "z_sheet_two")
      {
        entry2 = e.get();
        break;
      }
    }
    REQUIRE(entry2 != nullptr);

    // Create a brush with all faces on trim_atlas; fit ONLY the -Y face to sheet2;
    // give the +Z face custom regular UVs (pre-existing unfitted).
    map.editorContext().setHotspotKeepFitted(true);
    auto* brushNode = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {128.0, 128.0, 128.0}}, "textures/metal/trim_atlas");
    const auto southIdx = brushNode->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    const auto topIdx = brushNode->brush().findFace(vm::vec3d{0.0, 0.0, 1.0});
    REQUIRE(southIdx.has_value());
    REQUIRE(topIdx.has_value());

    REQUIRE(fitFacesToHotspotSheet(map, {BrushFaceHandle{brushNode, *southIdx}}, *entry2).fittedFaces == 1u);
    deselectAll(map);
    selectBrushFaces(map, {BrushFaceHandle{brushNode, *topIdx}});
    REQUIRE(setBrushFaceAttributes(
      map, {.xOffset = SetValue{19.0f}, .xScale = SetValue{3.25f}, .yScale = SetValue{3.25f}}));

    const auto beforeFits = captureBrushHotspotFits(map, brushNode->brush());
    REQUIRE(hasAnyCapturedHotspotFits(beforeFits));

    // Simulate a clip creating a new cap face with normal (+1, +1, 0) not present before
    auto clipped = brushNode->brush();
    auto capFace = BrushFace::create(
      vm::vec3d{64.0, 0.0, 0.0},
      vm::vec3d{64.0, 0.0, 64.0},
      vm::vec3d{0.0, 64.0, 0.0},
      "textures/metal/trim_atlas",
      UvAttributes{},
      SurfaceAttributes{},
      map.worldNode().mapFormat())
      | kdl::value();
    REQUIRE(clipped.clip(map.worldBounds(), std::move(capFace)).is_success());
    refitBrushHotspotFits(map, clipped, beforeFits, true, true);

    // Pre-existing unfitted +Z face MUST keep its custom regular scale (3.25)
    const auto newTopIdx = clipped.findFace(vm::vec3d{0.0, 0.0, 1.0});
    REQUIRE(newTopIdx.has_value());
    CHECK(clipped.face(*newTopIdx).uvAttributes().scale.x() == Catch::Approx(3.25f).margin(1e-3));

    // Newly created diagonal cap face MUST be fitted to sheet2 (island 9)
    const auto capNormal = vm::normalize(vm::vec3d{1.0, 1.0, 0.0});
    std::optional<size_t> newCapIdx;
    for (size_t i = 0; i < clipped.faceCount(); ++i)
    {
      if (vm::dot(clipped.face(i).boundary().normal, capNormal) > 0.99)
      {
        newCapIdx = i;
        break;
      }
    }
    REQUIRE(newCapIdx.has_value());
    const auto capDetected =
      detectHotspotFit(clipped.face(*newCapIdx), entry2->sheet, &map.materialManager());
    REQUIRE(capDetected.has_value());
    CHECK(capDetected->islandId == 9u);

    auto ec = std::error_code{};
    std::filesystem::remove_all(tempDir, ec);
  }

  SECTION("loose multi-material sheet switches islands on refit when face outgrows previous island")
  {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto tempDir =
      std::filesystem::temp_directory_path() / ("tb_hs_loose_switch_" + std::to_string(stamp));
    std::filesystem::create_directories(tempDir);

    auto loose = HotspotSheet{};
    loose.name = "loose_kit";
    loose.looseMode = true;
    loose.imageWidth = 512;
    loose.imageHeight = 512;
    loose.density = 1.0;
    loose.tolerance = 1.15;
    loose.islands = {
      HotspotIsland{
        .id = 1,
        .x = 0,
        .y = 0,
        .width = 64,
        .height = 64,
        .kind = HotspotIslandKind::Island,
        .worldWidth = 64.0,
        .worldHeight = 64.0,
        .allowTurns = false,
        .allowMirror = false,
        .weight = 1.0,
        .name = "panel_a",
        .sourceMaterial = "textures/metal/trim_atlas",
      },
      HotspotIsland{
        .id = 2,
        .x = 64,
        .y = 0,
        .width = 256,
        .height = 64,
        .kind = HotspotIslandKind::Island,
        .worldWidth = 256.0,
        .worldHeight = 64.0,
        .allowTurns = false,
        .allowMirror = false,
        .weight = 1.0,
        .name = "panel_b",
        .sourceMaterial = "textures/stone/plain",
      },
    };

    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir);
    REQUIRE(saveHotspotSheet(
              lib, loose, SaveHotspotOptions{.name = "loose_kit", .root = HotspotRoot::User})
              .is_success());
    lib.rescan();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (lib.scanning() && std::chrono::steady_clock::now() < deadline)
    {
      lib.processPendingResults();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    lib.processPendingResults();

    const auto* looseEntry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
    REQUIRE(looseEntry != nullptr);

    // Fit 64x64 face -> picks panel_a (trim_atlas)
    map.editorContext().setHotspotKeepFitted(true);
    auto* brushNode = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {64.0, 64.0, 64.0}}, "textures/metal/trim_atlas");
    const auto southIdx = brushNode->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(southIdx.has_value());
    REQUIRE(fitFacesToHotspotSheet(map, {BrushFaceHandle{brushNode, *southIdx}}, *looseEntry).fittedFaces == 1u);
    CHECK(brushNode->brush().face(*southIdx).materialName() == "textures/metal/trim_atlas");

    const auto beforeFits = captureBrushHotspotFits(map, brushNode->brush());
    REQUIRE(hasAnyCapturedHotspotFits(beforeFits));

    // Stretch brush to 256x64 along X and refit with allowIslandChange=true
    auto stretched = brushNode->brush();
    REQUIRE(stretched.transform(
              map.worldBounds(), vm::scaling_matrix(vm::vec3d{4.0, 1.0, 1.0}), false)
              .is_success());
    refitBrushHotspotFits(map, stretched, beforeFits, true, false);
    const auto newSouthIdx = stretched.findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(newSouthIdx.has_value());
    CHECK(stretched.face(*newSouthIdx).materialName() == "textures/stone/plain");

    auto ec = std::error_code{};
    std::filesystem::remove_all(tempDir, ec);
  }

  SECTION("selectNodes with a brush while a patch is already selected preserves selectedHotspotSheetKey")
  {
    auto* brushNode = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {64.0, 64.0, 64.0}}, "textures/stone/plain");
    auto cps = std::vector<BezierPatch::Point>{};
    for (size_t r = 0; r < 3; ++r)
    {
      for (size_t c = 0; c < 3; ++c)
      {
        cps.emplace_back(static_cast<double>(c) * 32.0, static_cast<double>(r) * 32.0, 0.0,
                         static_cast<double>(c), static_cast<double>(r));
      }
    }
    auto* patchNode = new PatchNode{BezierPatch{3, 3, std::move(cps), "textures/stone/plain"}};
    addNodes(map, {{&parentForNodes(map), {patchNode}}});

    deselectAll(map);
    selectNodes(map, {patchNode});
    map.setSelectedHotspotSheetKey("user/keep_me.hotspot");
    CHECK(map.selectedHotspotSheetKey() == "user/keep_me.hotspot");

    // Shift-selecting a brush while the patch is already selected must NOT wipe selectedHotspotSheetKey
    selectNodes(map, {brushNode});
    CHECK(map.selectedHotspotSheetKey() == "user/keep_me.hotspot");
  }
}

TEST_CASE("HotspotFitter.polygonFittingDiscreteRandomRotationAndBezierPatches")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create(MapFixtureConfig{.mapFormat = MapFormat::Valve});
  installMaterials(
    map,
    {
      {"textures/metal/trim_atlas", 2048, 2048},
      {"textures/poly/loose_tri", 512, 512},
    });

  SECTION("session discrete Random Rotation covers all valid symmetry turns only")
  {
    auto sheet = HotspotSheet{};
    sheet.name = "RotTest";
    sheet.materials = {"textures/metal/trim_atlas"};
    sheet.looseMode = false;
    sheet.imageWidth = 2048;
    sheet.imageHeight = 2048;
    sheet.density = 1.0;
    sheet.islands = {
      HotspotIsland{
        .id = 1, .x = 0, .y = 0, .width = 128, .height = 128, .allowTurns = true, .allowMirror = false},
      HotspotIsland{
        .id = 2, .x = 128, .y = 0, .width = 256, .height = 128, .allowTurns = true, .allowMirror = false},
    };
    const std::string key = "user/rot.hotspot";
    auto session = HotspotSessionState{};
    session.setIslandRandomRotation(key, 1, true);
    session.setIslandRandomRotation(key, 2, true);

    // Square 128x128 face -> must visit all 4 discrete turns {0, 1, 2, 3}
    std::unordered_set<int> squareTurns;
    bool allDisabled = false;
    for (uint32_t salt = 0; salt < 64u; ++salt)
    {
      auto opts = HotspotFitOptions{};
      opts.rerollSalt = salt;
      opts.forceIslandId = 1u;
      const auto choice = chooseHotspotIsland(
        sheet, key, &session, 128.0, 128.0, {0, 0, 0}, {0, -1, 0}, opts, std::nullopt, allDisabled);
      REQUIRE(choice.has_value());
      squareTurns.insert(choice->turn);
    }
    CHECK(squareTurns.size() == 4u);

    // Rectangular 256x128 face on 256x128 island -> ONLY {0, 2} (never 90/270 aspect-breaking turns)
    std::unordered_set<int> rectTurns;
    for (uint32_t salt = 0; salt < 64u; ++salt)
    {
      auto opts = HotspotFitOptions{};
      opts.rerollSalt = salt;
      opts.forceIslandId = 2u;
      const auto choice = chooseHotspotIsland(
        sheet, key, &session, 256.0, 128.0, {0, 0, 0}, {0, -1, 0}, opts, std::nullopt, allDisabled);
      REQUIRE(choice.has_value());
      rectTurns.insert(choice->turn);
    }
    CHECK(rectTurns == std::unordered_set<int>{0, 2});
  }

  SECTION("triangular brush face fits polygonal island in loose mode with zero bleed")
  {
    auto sheet = HotspotSheet{};
    sheet.name = "LooseTriSheet";
    sheet.looseMode = true;
    sheet.imageWidth = 512;
    sheet.imageHeight = 512;
    sheet.density = 8.0; // 512 px / 8 = 64 world units
    sheet.inset = 2;

    auto triIsl = HotspotIsland{
      .id = 1,
      .kind = HotspotIslandKind::Island,
      .allowTurns = true,
      .allowMirror = true,
      .name = "RightTri",
      .sourceMaterial = "textures/poly/loose_tri",
      .vertices = canonicalizeHotspotPolygon({{0, 0}, {512, 0}, {0, 512}})};
    triIsl.syncBoundsFromVertices();
    sheet.islands = {triIsl};

    // Build a triangular prism brush whose +Z face is the right triangle (0,0)-(64,0)-(0,64)
    auto* box = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {64.0, 64.0, 64.0}}, "textures/poly/loose_tri");
    auto prism = box->brush();
    auto clipFace = BrushFace::create(
      vm::vec3d{64.0, 0.0, 0.0},
      vm::vec3d{64.0, 0.0, 64.0},
      vm::vec3d{0.0, 64.0, 0.0},
      "textures/poly/loose_tri",
      UvAttributes{},
      SurfaceAttributes{},
      map.worldNode().mapFormat())
      | kdl::value();
    REQUIRE(prism.clip(map.worldBounds(), std::move(clipFace)).is_success());

    const auto topIdx = prism.findFace(vm::vec3d{0.0, 0.0, 1.0});
    REQUIRE(topIdx.has_value());
    auto& topFace = prism.face(*topIdx);
    REQUIRE(topFace.vertexCount() == 3u);

    const auto res = fitBrushFaceToHotspotSheet(
      topFace, sheet, "user/tri.hotspot", nullptr, HotspotFitOptions{}, &map.materialManager());
    REQUIRE(res.applied);
    CHECK(res.withinTolerance);
    CHECK(topFace.uvAttributes().rotation == 0.0f);

    // Every vertex UV must stay strictly inside the triangle (x >= 0, y >= 0, x + y <= 512)
    for (const auto* v : topFace.vertices())
    {
      const auto uv = topFace.uvCoords(v->position());
      const double tx = static_cast<double>(uv.x()) * 512.0;
      const double ty = static_cast<double>(uv.y()) * 512.0;
      CHECK(tx >= -0.5);
      CHECK(ty >= -0.5);
      CHECK(tx + ty <= 512.5);
    }

    const auto det = detectHotspotFit(topFace, sheet, &map.materialManager());
    REQUIRE(det.has_value());
    CHECK(det->islandId == 1u);
  }

  SECTION("Bezier patch arc-length, closed-loop trim, collapsed-pole triangle gore, and Map_Hotspots")
  {
    // 1. Curved 90-degree arch patch of radius R = 64: true arc = pi/2 * 64 ~= 100.53
    //    (control-polygon chord would be 128 = +27% error!)
    const double R = 64.0;
    auto archPts = std::vector<BezierPatch::Point>{};
    for (size_t r = 0; r < 3; ++r)
    {
      const double y = static_cast<double>(r) * 32.0; // height = 64
      archPts.emplace_back(R, y, 0.0, 0.0, static_cast<double>(r) * 0.5);
      archPts.emplace_back(R, y, R, 0.5, static_cast<double>(r) * 0.5);
      archPts.emplace_back(0.0, y, R, 1.0, static_cast<double>(r) * 0.5);
    }
    auto archPatch = BezierPatch{3, 3, std::move(archPts), "textures/metal/trim_atlas"};
    const auto archFrame = computePatchHotspotFrame(archPatch);
    // Exact analytical arc length of quadratic Bezier (R,0)-(R,R)-(0,R) is
    // R * (1 + asinh(1) / sqrt(2)) ~= 103.886 (control-polygon chord is 128.0 = +23.2%!)
    const double trueQuadraticArc = R * (1.0 + std::asinh(1.0) / std::sqrt(2.0));
    CHECK(std::max(archFrame.width, archFrame.height) == Catch::Approx(trueQuadraticArc).epsilon(0.01));
    CHECK(std::max(archFrame.width, archFrame.height) < 110.0);
    CHECK(std::min(archFrame.width, archFrame.height) == Catch::Approx(64.0).epsilon(0.01));

    auto sheet = makeAtlasSheet();
    const auto fitArch = fitPatchToHotspotSheet(
      archPatch, sheet, "user/atlas.hotspot", nullptr, HotspotFitOptions{}, &map.materialManager());
    REQUIRE(fitArch.applied);
    const auto detArch = detectHotspotFit(archPatch, sheet, &map.materialManager());
    REQUIRE(detArch.has_value());

    // 2. Closed-loop 9x3 cylinder patch fitted onto TrimU must have integer U repeat count
    auto cylPts = std::vector<BezierPatch::Point>{};
    const double cylR = 64.0;
    const std::array<vm::vec2d, 9> ring = {
      vm::vec2d{cylR, 0},    vm::vec2d{cylR, cylR},  vm::vec2d{0, cylR},
      vm::vec2d{-cylR, cylR}, vm::vec2d{-cylR, 0},   vm::vec2d{-cylR, -cylR},
      vm::vec2d{0, -cylR},   vm::vec2d{cylR, -cylR}, vm::vec2d{cylR, 0}};
    for (size_t r = 0; r < 3; ++r)
    {
      const double z = static_cast<double>(r) * 16.0; // height = 32 -> matches TrimU (256/8 = 32)
      for (size_t c = 0; c < 9; ++c)
      {
        cylPts.emplace_back(ring[c].x(), ring[c].y(), z, static_cast<double>(c) / 8.0, static_cast<double>(r) / 2.0);
      }
    }
    auto cylPatch = BezierPatch{3, 9, std::move(cylPts), "textures/metal/trim_atlas"};
    const auto cylFrame = computePatchHotspotFrame(cylPatch);
    CHECK(cylFrame.closedU);
    auto cylOpts = HotspotFitOptions{};
    cylOpts.forceIslandId = 3u; // HorizontalTrim (TrimU)
    const auto cylRes = fitPatchToHotspotSheet(
      cylPatch, sheet, "user/atlas.hotspot", nullptr, cylOpts, &map.materialManager());
    REQUIRE(cylRes.applied);
    const double uSpan = std::abs(cylPatch.controlPoint(0, 8)[3] - cylPatch.controlPoint(0, 0)[3]);
    CHECK(uSpan >= 1.0 - 1e-4);
    CHECK(uSpan == Catch::Approx(std::round(uSpan)).margin(1e-4));

    // 3. Collapsed-pole triangular dome gore onto a 3-vertex polygon island
    auto gorePts = std::vector<BezierPatch::Point>{};
    for (size_t r = 0; r < 3; ++r)
    {
      const double frac = static_cast<double>(r) / 2.0; // r=0 collapsed to apex (0,0,64)
      for (size_t c = 0; c < 3; ++c)
      {
        const double x = (static_cast<double>(c) / 2.0) * 64.0 * frac;
        const double z = 64.0 * (1.0 - frac);
        gorePts.emplace_back(x, 0.0, z, 0.0, 0.0);
      }
    }
    auto gorePatch = BezierPatch{3, 3, std::move(gorePts), "textures/poly/loose_tri"};
    const auto goreFrame = computePatchHotspotFrame(gorePatch);
    CHECK(goreFrame.collapsedEdge == 0);

    auto triSheet = HotspotSheet{};
    triSheet.name = "GoreTri";
    triSheet.looseMode = true;
    triSheet.imageWidth = 512;
    triSheet.imageHeight = 512;
    triSheet.density = 8.0;
    triSheet.inset = 2;
    auto triIsl = HotspotIsland{
      .id = 1,
      .sourceMaterial = "textures/poly/loose_tri",
      .vertices = canonicalizeHotspotPolygon({{0, 0}, {512, 0}, {0, 512}})};
    triIsl.syncBoundsFromVertices();
    triSheet.islands = {triIsl};

    const auto goreRes = fitPatchToHotspotSheet(
      gorePatch, triSheet, "user/gore.hotspot", nullptr, HotspotFitOptions{}, &map.materialManager());
    REQUIRE(goreRes.applied);
    // Apex row points must all map to the same apex UV inside the triangle
    CHECK(gorePatch.controlPoint(0, 0)[3] == Catch::Approx(gorePatch.controlPoint(0, 2)[3]).margin(1e-4));
    CHECK(gorePatch.controlPoint(0, 0)[4] == Catch::Approx(gorePatch.controlPoint(0, 2)[4]).margin(1e-4));
    for (const auto& cp : gorePatch.controlPoints())
    {
      const double tx = cp[3] * 512.0;
      const double ty = cp[4] * 512.0;
      CHECK(tx >= 0.0);
      CHECK(ty >= 0.0);
      CHECK(tx + ty <= 512.5);
    }

    // 4. End-to-end Map_Hotspots on selected PatchNode: Apply, Cycle, Re-roll, Release UVs
    auto tempDir = ScopedTempDir{"patch_hs"};
    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir.path);
    REQUIRE(saveHotspotSheet(
              lib, sheet, SaveHotspotOptions{.name = "patch_atlas", .root = HotspotRoot::User})
              .is_success());
    lib.rescan();
    drainScan(lib);
    const auto* entry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
    REQUIRE(entry != nullptr);

    auto flatPts = std::vector<BezierPatch::Point>{};
    for (size_t r = 0; r < 3; ++r)
    {
      for (size_t c = 0; c < 3; ++c)
      {
        flatPts.emplace_back(
          static_cast<double>(c) * 32.0,
          static_cast<double>(r) * 32.0,
          0.0,
          static_cast<double>(c),
          static_cast<double>(r));
      }
    }
    auto* patchNode = new PatchNode{BezierPatch{3, 3, std::move(flatPts), "textures/metal/trim_atlas"}};
    addNodes(map, {{&parentForNodes(map), {patchNode}}});
    deselectAll(map);
    selectNodes(map, {patchNode});

    const auto rep = fitSelectedFacesToHotspotSheet(map, *entry);
    CHECK(rep.fittedPatches == 1u);
    CHECK(rep.anyApplied());
    CHECK(isPatchHotspotFitted(map, patchNode->patch()));

    const auto cycRep = cycleSelectedHotspotIsland(map, 1);
    CHECK(cycRep.fittedPatches == 1u);

    const auto rrRep = rerollSelectedHotspotFaces(map, 42u);
    CHECK(rrRep.fittedPatches == 1u);

    REQUIRE(releaseSelectedHotspotFits(map));
    CHECK_FALSE(isPatchHotspotFitted(map, patchNode->patch()));
  }
}

TEST_CASE("HotspotFitter.bugFixRegressions")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create(MapFixtureConfig{.mapFormat = MapFormat::Valve});

  SECTION("[H1] mismatched loaded texture resolution (0.5x and 2x) fits without bleed and detects")
  {
    installMaterials(
      map,
      {
        {"textures/atlas/halfres", 1024, 1024},
        {"textures/atlas/hires", 4096, 4096},
      });

    for (const auto& [matName, texDim] :
         std::vector<std::pair<std::string, double>>{
           {"textures/atlas/halfres", 1024.0}, {"textures/atlas/hires", 4096.0}})
    {
      auto sheet = HotspotSheet{};
      sheet.name = "ResMismatch";
      sheet.looseMode = false;
      sheet.materials = {matName};
      sheet.imageWidth = 2048;
      sheet.imageHeight = 2048;
      sheet.density = 8.0; // 512 authored px => 64 wu
      sheet.tolerance = 2.0;
      sheet.inset = 2;
      auto polyIsl = HotspotIsland{
        .id = 4,
        .kind = HotspotIslandKind::Island,
        .allowTurns = true,
        .allowMirror = true,
        .name = "PolyTri",
        .vertices = canonicalizeHotspotPolygon({{1024, 0}, {1536, 0}, {1024, 512}})};
      polyIsl.syncBoundsFromVertices();
      sheet.islands = {
        HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 512, .height = 512, .name = "Rect"},
        HotspotIsland{
          .id = 2,
          .x = 0,
          .y = 512,
          .width = 2048,
          .height = 256,
          .kind = HotspotIslandKind::TrimU,
          .name = "TrimU"},
        HotspotIsland{
          .id = 3,
          .x = 512,
          .y = 0,
          .width = 256,
          .height = 2048,
          .kind = HotspotIslandKind::TrimV,
          .name = "TrimV"},
        polyIsl,
      };

      const double scaleRatio = texDim / 2048.0;
      // 1. Rect 64x64 face
      auto* box = addBoxBrush(map, vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, matName);
      auto bRect = box->brush();
      auto& topFace = bRect.face(*bRect.findFace(vm::vec3d{0, 0, 1}));
      auto rectOpts = HotspotFitOptions{};
      rectOpts.forceIslandId = 1u;
      const auto rRect = fitBrushFaceToHotspotSheet(
        topFace, sheet, "user/res.hotspot", nullptr, rectOpts, &map.materialManager());
      REQUIRE(rRect.applied);
      const auto [rMinU, rMaxU, rMinV, rMaxV] =
        faceTexelBounds(topFace, vm::vec2f{float(texDim), float(texDim)});
      CHECK(rMinU >= -0.25);
      CHECK(rMaxU <= 512.0 * scaleRatio + 0.25);
      CHECK(rMinV >= -0.25);
      CHECK(rMaxV <= 512.0 * scaleRatio + 0.25);
      const auto dRect = detectHotspotFit(topFace, sheet, &map.materialManager());
      REQUIRE(dRect.has_value());
      CHECK(dRect->islandId == 1u);

      // 2. TrimU on 128x32 wall face
      auto* trimBox = addBoxBrush(map, vm::bbox3d{{0, 0, 0}, {128, 32, 32}}, matName);
      auto bTrim = trimBox->brush();
      auto& wallFace = bTrim.face(*bTrim.findFace(vm::vec3d{0, -1, 0}));
      auto trimUOpts = HotspotFitOptions{};
      trimUOpts.forceIslandId = 2u;
      const auto rTrimU = fitBrushFaceToHotspotSheet(
        wallFace, sheet, "user/res.hotspot", nullptr, trimUOpts, &map.materialManager());
      REQUIRE(rTrimU.applied);
      const auto [tuMinU, tuMaxU, tuMinV, tuMaxV] =
        faceTexelBounds(wallFace, vm::vec2f{float(texDim), float(texDim)});
      CHECK(tuMinV >= 512.0 * scaleRatio - 0.25);
      CHECK(tuMaxV <= 768.0 * scaleRatio + 0.25);
      const auto dTrimU = detectHotspotFit(wallFace, sheet, &map.materialManager());
      REQUIRE(dTrimU.has_value());
      CHECK(dTrimU->islandId == 2u);

      // 3. TrimV on 32x128 wall face
      auto* trimVBox = addBoxBrush(map, vm::bbox3d{{0, 0, 0}, {32, 32, 128}}, matName);
      auto bTrimV = trimVBox->brush();
      auto& tallFace = bTrimV.face(*bTrimV.findFace(vm::vec3d{0, -1, 0}));
      auto trimVOpts = HotspotFitOptions{};
      trimVOpts.forceIslandId = 3u;
      const auto rTrimV = fitBrushFaceToHotspotSheet(
        tallFace, sheet, "user/res.hotspot", nullptr, trimVOpts, &map.materialManager());
      REQUIRE(rTrimV.applied);
      const auto [tvMinU, tvMaxU, tvMinV, tvMaxV] =
        faceTexelBounds(tallFace, vm::vec2f{float(texDim), float(texDim)});
      CHECK(tvMinU >= 512.0 * scaleRatio - 0.25);
      CHECK(tvMaxU <= 768.0 * scaleRatio + 0.25);
      const auto dTrimV = detectHotspotFit(tallFace, sheet, &map.materialManager());
      REQUIRE(dTrimV.has_value());
      CHECK(dTrimV->islandId == 3u);

      // 4. Polygon triangle on 64x64 right-triangle floor
      auto prism = box->brush();
      auto clipFace = BrushFace::create(
        vm::vec3d{64, 0, 0},
        vm::vec3d{64, 0, 64},
        vm::vec3d{0, 64, 0},
        matName,
        UvAttributes{},
        SurfaceAttributes{},
        map.worldNode().mapFormat())
        | kdl::value();
      REQUIRE(prism.clip(map.worldBounds(), std::move(clipFace)).is_success());
      auto& triFace = prism.face(*prism.findFace(vm::vec3d{0, 0, 1}));
      auto polyOpts = HotspotFitOptions{};
      polyOpts.forceIslandId = 4u;
      const auto rPoly = fitBrushFaceToHotspotSheet(
        triFace, sheet, "user/res.hotspot", nullptr, polyOpts, &map.materialManager());
      REQUIRE(rPoly.applied);
      const auto [pMinU, pMaxU, pMinV, pMaxV] =
        faceTexelBounds(triFace, vm::vec2f{float(texDim), float(texDim)});
      CHECK(pMinU >= 1024.0 * scaleRatio - 0.5);
      CHECK(pMaxU <= 1536.0 * scaleRatio + 0.5);
      CHECK(pMinV >= -0.5);
      CHECK(pMaxV <= 512.0 * scaleRatio + 0.5);
      const auto dPoly = detectHotspotFit(triFace, sheet, &map.materialManager());
      REQUIRE(dPoly.has_value());
      CHECK(dPoly->islandId == 4u);
    }
  }

  SECTION("[H2] polygon wall & floor detection preserves mirror & exact polygonShift; flip/rotate work")
  {
    installMaterials(map, {{"textures/poly/wall_tri", 512, 512}});
    auto sheet = HotspotSheet{};
    sheet.name = "PolyOps";
    sheet.looseMode = true;
    sheet.imageWidth = 512;
    sheet.imageHeight = 512;
    sheet.density = 8.0;
    sheet.inset = 0;
    auto triIsl = HotspotIsland{
      .id = 1,
      .allowTurns = true,
      .allowMirror = true,
      .name = "ScaleneTri",
      .sourceMaterial = "textures/poly/wall_tri",
      .vertices = canonicalizeHotspotPolygon({{0, 0}, {512, 0}, {128, 384}})};
    triIsl.syncBoundsFromVertices();
    sheet.islands = {triIsl};

    // Build a brush with a triangular wall face (-Y normal)
    auto* box = addBoxBrush(map, vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "textures/poly/wall_tri");
    auto wedge = box->brush();
    auto clipPlane = BrushFace::create(
      vm::vec3d{0, 0, 64},
      vm::vec3d{64, 0, 0},
      vm::vec3d{0, 64, 64},
      "textures/poly/wall_tri",
      UvAttributes{},
      SurfaceAttributes{},
      map.worldNode().mapFormat())
      | kdl::value();
    REQUIRE(wedge.clip(map.worldBounds(), std::move(clipPlane)).is_success());
    auto& wallTri = wedge.face(*wedge.findFace(vm::vec3d{0, -1, 0}));
    REQUIRE(wallTri.vertexCount() == 3u);

    const auto frame = computeHotspotFaceFrame(wallTri);
    // Apply shift=1, mirrorU=false and verify detect recovers exact shift & mirror
    REQUIRE(applyHotspotIslandToFace(
              wallTri, sheet, triIsl, frame, 0, false, false, &map.materialManager(), nullptr, nullptr, 1)
              .is_success());
    const auto det0 = detectHotspotFit(wallTri, sheet, &map.materialManager());
    REQUIRE(det0.has_value());
    CHECK(det0->islandId == 1u);
    CHECK(det0->polygonShift == 1);
    CHECK(det0->mirrorU == false);

    // Flip horizontally -> mirrorU toggles to true, polygonShift preserved!
    REQUIRE(flipHotspotFittedFace(wallTri, sheet, true, &map.materialManager()));
    const auto detFlipped = detectHotspotFit(wallTri, sheet, &map.materialManager());
    REQUIRE(detFlipped.has_value());
    CHECK(detFlipped->mirrorU == true);
    CHECK(detFlipped->polygonShift == 1);

    // Flip again -> un-flips back to false, polygonShift still 1!
    REQUIRE(flipHotspotFittedFace(wallTri, sheet, true, &map.materialManager()));
    const auto detUnflipped = detectHotspotFit(wallTri, sheet, &map.materialManager());
    REQUIRE(detUnflipped.has_value());
    CHECK(detUnflipped->mirrorU == false);
    CHECK(detUnflipped->polygonShift == 1);

    // Rotate CW in +Y-down texture space decrements polygonShift mod 3: 1 -> 0 -> 2
    REQUIRE(rotateHotspotFittedFace(wallTri, sheet, true, &map.materialManager()));
    const auto detRot1 = detectHotspotFit(wallTri, sheet, &map.materialManager());
    REQUIRE(detRot1.has_value());
    CHECK(detRot1->polygonShift == 0);

    REQUIRE(rotateHotspotFittedFace(wallTri, sheet, true, &map.materialManager()));
    const auto detRot2 = detectHotspotFit(wallTri, sheet, &map.materialManager());
    REQUIRE(detRot2.has_value());
    CHECK(detRot2->polygonShift == 2);

    // Rotate CCW increments polygonShift mod 3: 2 -> 0
    REQUIRE(rotateHotspotFittedFace(wallTri, sheet, false, &map.materialManager()));
    const auto detRotCcw = detectHotspotFit(wallTri, sheet, &map.materialManager());
    REQUIRE(detRotCcw.has_value());
    CHECK(detRotCcw->polygonShift == 0);
  }

  SECTION("[H3] better rect beats worse polygon; collapsed-pole patch respects restrictToMaterialName")
  {
    installMaterials(
      map,
      {
        {"textures/mix/atlas", 1024, 1024},
        {"textures/mix/tri_a", 512, 512},
        {"textures/mix/tri_b", 512, 512},
      });

    // 1. Quad face 64x64: exact 512x512 rect vs tiny 64x64 4-vertex polygon
    auto sheet = HotspotSheet{};
    sheet.name = "RectVsPoly";
    sheet.looseMode = false;
    sheet.materials = {"textures/mix/atlas"};
    sheet.imageWidth = 1024;
    sheet.imageHeight = 1024;
    sheet.density = 8.0;
    sheet.tolerance = 4.0;
    auto tinyQuadPoly = HotspotIsland{
      .id = 2,
      .name = "TinyPolyQuad",
      .vertices = canonicalizeHotspotPolygon({{512, 0}, {576, 0}, {576, 64}, {512, 64}})};
    tinyQuadPoly.syncBoundsFromVertices();
    sheet.islands = {
      HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 512, .height = 512, .name = "ExactRect"},
      tinyQuadPoly,
    };

    auto* box = addBoxBrush(map, vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "textures/mix/atlas");
    auto b = box->brush();
    auto& topFace = b.face(*b.findFace(vm::vec3d{0, 0, 1}));
    const auto fit = fitBrushFaceToHotspotSheet(
      topFace, sheet, "user/rvp.hotspot", nullptr, HotspotFitOptions{}, &map.materialManager());
    REQUIRE(fit.applied);
    REQUIRE(fit.choice.has_value());
    CHECK(fit.choice->islandId == 1u); // Exact rect MUST win over badly mismatched polygon!

    // 2. Collapsed-pole triangle patch respects restrictToMaterialName
    auto looseSheet = HotspotSheet{};
    looseSheet.name = "LooseTriRestrict";
    looseSheet.looseMode = true;
    looseSheet.imageWidth = 512;
    looseSheet.imageHeight = 512;
    looseSheet.density = 8.0;
    auto triA = HotspotIsland{
      .id = 10,
      .sourceMaterial = "textures/mix/tri_a",
      .vertices = canonicalizeHotspotPolygon({{0, 0}, {512, 0}, {0, 512}})};
    triA.syncBoundsFromVertices();
    auto triB = HotspotIsland{
      .id = 20,
      .sourceMaterial = "textures/mix/tri_b",
      .vertices = canonicalizeHotspotPolygon({{0, 0}, {512, 0}, {0, 512}})};
    triB.syncBoundsFromVertices();
    looseSheet.islands = {triA, triB};

    auto gorePts = std::vector<BezierPatch::Point>{};
    for (size_t r = 0; r < 3; ++r)
    {
      const double frac = static_cast<double>(r) / 2.0;
      for (size_t c = 0; c < 3; ++c)
      {
        gorePts.emplace_back((static_cast<double>(c) / 2.0) * 64.0 * frac, 0.0, 64.0 * (1.0 - frac), 0.0, 0.0);
      }
    }
    auto gorePatch = BezierPatch{3, 3, std::move(gorePts), "textures/mix/tri_b"};
    auto opts = HotspotFitOptions{};
    opts.restrictToMaterialName = "textures/mix/tri_b";
    const auto goreFit = fitPatchToHotspotSheet(
      gorePatch, looseSheet, "user/ltr.hotspot", nullptr, opts, &map.materialManager());
    REQUIRE(goreFit.applied);
    REQUIRE(goreFit.choice.has_value());
    CHECK(goreFit.choice->islandId == 20u); // Must skip triA (#10) and pick triB (#20)
  }

  SECTION("[H4] directional size rule uses turn-adjusted axes for mixed TrimU vs Island")
  {
    auto sheet = HotspotSheet{};
    sheet.name = "TurnAwareRule";
    sheet.looseMode = false;
    sheet.materials = {"textures/mix/atlas"};
    sheet.imageWidth = 1024;
    sheet.imageHeight = 1024;
    sheet.density = 8.0; // 128px=16wu, 256px=32wu, 512px=64wu
    sheet.tolerance = 2.0;
    // Tall wall 32x128:
    // - TrimU rotated 90 deg (turn=1) has face-aligned width=32 (fixed), height=128 (tiles) => exact 1.0x!
    // - Island 16x64 (128x512) is smaller (16 < 32, 64 < 128) and stretched 2x — must NOT beat TrimU!
    sheet.islands = {
      HotspotIsland{
        .id = 1,
        .x = 0,
        .y = 0,
        .width = 1024,
        .height = 256,
        .kind = HotspotIslandKind::TrimU,
        .allowTurns = true},
      HotspotIsland{
        .id = 2,
        .x = 0,
        .y = 256,
        .width = 128,
        .height = 512,
        .kind = HotspotIslandKind::Island,
        .allowTurns = true},
    };
    bool allDisabled = false;
    const auto choice = chooseHotspotIsland(
      sheet,
      "user/rule.hotspot",
      nullptr,
      32.0,
      128.0,
      vm::vec3d{0, 0, 64},
      vm::vec3d{0, -1, 0},
      HotspotFitOptions{},
      std::nullopt,
      allDisabled);
    REQUIRE(choice.has_value());
    CHECK(choice->islandId == 1u);
  }

  SECTION("[H8] loose-sheet cycling separates materials and does not double-step patches")
  {
    installMaterials(
      map,
      {
        {"textures/loose/a", 256, 256},
        {"textures/loose/b", 256, 256},
      });

    auto tempDir = ScopedTempDir{"cycle_loose"};
    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir.path);

    auto sheet = HotspotSheet{};
    sheet.name = "LooseCycle";
    sheet.looseMode = true;
    sheet.imageWidth = 512;
    sheet.imageHeight = 512;
    sheet.density = 8.0;
    sheet.islands = {
      HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 256, .height = 256, .sourceMaterial = "textures/loose/a"},
      HotspotIsland{.id = 2, .x = 256, .y = 0, .width = 256, .height = 256, .sourceMaterial = "textures/loose/b"},
      HotspotIsland{.id = 3, .x = 0, .y = 256, .width = 256, .height = 256, .sourceMaterial = "textures/loose/a"},
    };
    REQUIRE(
      saveHotspotSheet(lib, sheet, SaveHotspotOptions{.name = "loose_cycle", .root = HotspotRoot::User})
        .is_success());
    lib.rescan();
    drainScan(lib);
    const auto* entry = lib.defaultSheetForMaterial("textures/loose/a");
    REQUIRE(entry != nullptr);

    auto* bA = addBoxBrush(map, vm::bbox3d{{0, 0, 0}, {32, 32, 32}}, "textures/loose/a");
    auto* bB = addBoxBrush(map, vm::bbox3d{{64, 0, 0}, {96, 32, 32}}, "textures/loose/b");
    auto pts = std::vector<BezierPatch::Point>{};
    for (size_t r = 0; r < 3; ++r)
    {
      for (size_t c = 0; c < 3; ++c)
      {
        pts.emplace_back(static_cast<double>(c) * 16.0, static_cast<double>(r) * 16.0, 0.0, 0.0, 0.0);
      }
    }
    auto* pA = new PatchNode{BezierPatch{3, 3, std::move(pts), "textures/loose/a"}};
    addNodes(map, {{&parentForNodes(map), {pA}}});

    // Fit bA and pA onto island #1, bB onto island #2
    auto f1Opts = HotspotFitOptions{};
    f1Opts.forceIslandId = 1u;
    fitFacesToHotspotSheet(map, {{bA, *bA->brush().findFace(vm::vec3d{0, 0, 1})}}, *entry, f1Opts);
    fitPatchesToHotspotSheet(map, {pA}, *entry, f1Opts);
    auto f2Opts = HotspotFitOptions{};
    f2Opts.forceIslandId = 2u;
    fitFacesToHotspotSheet(map, {{bB, *bB->brush().findFace(vm::vec3d{0, 0, 1})}}, *entry, f2Opts);

    // Select both bA (island #1) and pA (island #1) and cycle +1 -> BOTH must land on #2 (not pA on #3!)
    deselectAll(map);
    selectNodes(map, {bA, pA});
    const auto cyc = cycleSelectedHotspotIsland(map, 1);
    CHECK(cyc.fittedFaces > 0u);
    CHECK(cyc.fittedPatches == 1u);
    const auto detFace = detectHotspotFit(
      bA->brush().face(*bA->brush().findFace(vm::vec3d{0, 0, 1})), entry->sheet, &map.materialManager());
    const auto detPatch = detectHotspotFit(pA->patch(), entry->sheet, &map.materialManager());
    REQUIRE(detFace.has_value());
    REQUIRE(detPatch.has_value());
    CHECK(detFace->islandId == 2u);
    CHECK(detPatch->islandId == 2u);
  }

  SECTION("[H9] HotspotLibrary creates _previous_1 snapshot on polygon vertex edit inside same AABB")
  {
    auto tempDir = ScopedTempDir{"snap_poly"};
    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir.path);

    auto sheet = HotspotSheet{};
    sheet.name = "PolyHist";
    sheet.looseMode = true;
    sheet.imageWidth = 512;
    sheet.imageHeight = 512;
    sheet.density = 8.0;
    auto poly1 = HotspotIsland{
      .id = 1,
      .sourceMaterial = "textures/loose/a",
      .vertices = canonicalizeHotspotPolygon({{0, 0}, {256, 0}, {0, 256}})};
    poly1.syncBoundsFromVertices();
    sheet.islands = {poly1};
    const auto firstSave =
      saveHotspotSheet(lib, sheet, SaveHotspotOptions{.name = "poly_hist", .root = HotspotRoot::User});
    REQUIRE(firstSave.is_success());

    // Edit polygon vertex while keeping identical 256x256 AABB
    sheet.islands[0].vertices = canonicalizeHotspotPolygon({{0, 0}, {256, 0}, {256, 256}});
    sheet.islands[0].syncBoundsFromVertices();
    const auto secondSave =
      saveHotspotSheet(lib, sheet, SaveHotspotOptions{.name = "poly_hist", .root = HotspotRoot::User});
    REQUIRE(secondSave.is_success());

    lib.rescan();
    drainScan(lib);
    const auto* entry = lib.defaultSheetForMaterial("textures/loose/a");
    REQUIRE(entry != nullptr);
    REQUIRE(entry->sheet.previousLayouts.size() == 1u);
    CHECK(entry->sheet.previousLayouts.front().looseMode == true);
    CHECK(entry->sheet.previousLayouts.front().islands.front().vertices == poly1.vertices);
  }

  SECTION("[H10] pure translation with Keep faces fitted preserves manually forced island")
  {
    installMaterials(map, {{"textures/metal/trim_atlas", 2048, 2048}});
    auto tempDir = ScopedTempDir{"pure_move"};
    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir.path);
    auto sheet = makeAtlasSheet();
    REQUIRE(
      saveHotspotSheet(lib, sheet, SaveHotspotOptions{.name = "move_atlas", .root = HotspotRoot::User})
        .is_success());
    lib.rescan();
    drainScan(lib);
    const auto* entry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
    REQUIRE(entry != nullptr);

    map.editorContext().setHotspotKeepFitted(true);
    auto* box = addBoxBrush(map, vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "textures/metal/trim_atlas");
    const auto topIdx = *box->brush().findFace(vm::vec3d{0, 0, 1});
    // Force a smaller/out-of-tolerance island (#1 or #2) onto the 128x128 top face
    auto forceOpts = HotspotFitOptions{};
    forceOpts.forceIslandId = entry->sheet.islands.front().id;
    fitFacesToHotspotSheet(map, {{box, topIdx}}, *entry, forceOpts);
    const auto forcedId = entry->sheet.islands.front().id;
    REQUIRE(detectHotspotFit(box->brush().face(topIdx), entry->sheet, &map.materialManager())->islandId == forcedId);

    // Pure translation inside a drag-like transaction + release check
    deselectAll(map);
    selectNodes(map, {box});
    map.editorContext().setHotspotDragInProgress(true);
    REQUIRE(translateSelection(map, vm::vec3d{64, 0, 0}));
    CHECK_FALSE(map.editorContext().hotspotGeometryEditedDuringDrag());
    map.editorContext().setHotspotDragInProgress(false);
    const auto afterMove = detectHotspotFit(box->brush().face(topIdx), entry->sheet, &map.materialManager());
    REQUIRE(afterMove.has_value());
    CHECK(afterMove->islandId == forcedId);
  }

  SECTION("[M7b] closed loose-island cylinder snaps to u=0 with integer repeats and detects")
  {
    installMaterials(map, {{"textures/loose/cyl", 512, 512}});
    auto sheet = HotspotSheet{};
    sheet.name = "LooseCyl";
    sheet.looseMode = true;
    sheet.imageWidth = 512;
    sheet.imageHeight = 512;
    sheet.density = 8.0;
    sheet.islands = {
      HotspotIsland{
        .id = 1,
        .x = 0,
        .y = 0,
        .width = 512,
        .height = 512,
        .kind = HotspotIslandKind::Island,
        .sourceMaterial = "textures/loose/cyl"},
    };

    auto cylPts = std::vector<BezierPatch::Point>{};
    const double R = 64.0;
    const std::array<vm::vec2d, 9> ring = {
      vm::vec2d{R, 0},  vm::vec2d{R, R},   vm::vec2d{0, R},
      vm::vec2d{-R, R}, vm::vec2d{-R, 0},  vm::vec2d{-R, -R},
      vm::vec2d{0, -R}, vm::vec2d{R, -R},  vm::vec2d{R, 0}};
    for (size_t r = 0; r < 3; ++r)
    {
      for (size_t c = 0; c < 9; ++c)
      {
        cylPts.emplace_back(ring[c].x(), ring[c].y(), static_cast<double>(r) * 32.0, 0.0, 0.0);
      }
    }
    auto cylPatch = BezierPatch{3, 9, std::move(cylPts), "textures/loose/cyl"};
    const auto fitRes = fitPatchToHotspotSheet(
      cylPatch, sheet, "user/cyl.hotspot", nullptr, HotspotFitOptions{}, &map.materialManager());
    REQUIRE(fitRes.applied);
    const double u0 = cylPatch.controlPoint(0, 0)[3];
    const double u8 = cylPatch.controlPoint(0, 8)[3];
    CHECK(std::min(u0, u8) == Catch::Approx(0.0).margin(1e-4));
    CHECK(u0 == Catch::Approx(std::round(u0)).margin(1e-4));
    CHECK(u8 == Catch::Approx(std::round(u8)).margin(1e-4));
    CHECK(std::abs(u8 - u0) >= 1.0 - 1e-4);
    CHECK(std::abs(u8 - u0) == Catch::Approx(std::round(std::abs(u8 - u0))).margin(1e-4));
    const auto det = detectHotspotFit(cylPatch, sheet, &map.materialManager());
    REQUIRE(det.has_value());
    CHECK(det->islandId == 1u);
  }

  SECTION("[M7c] multi-sheet autoFit undoes in 1 command; refitSelected counts only fitted faces")
  {
    installMaterials(
      map,
      {
        {"textures/s1/mat", 512, 512},
        {"textures/s2/mat", 512, 512},
        {"textures/plain/mat", 512, 512},
      });
    auto tempDir = ScopedTempDir{"autofit_tx"};
    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir.path);

    auto s1 = HotspotSheet{};
    s1.name = "S1";
    s1.materials = {"textures/s1/mat"};
    s1.imageWidth = 512;
    s1.imageHeight = 512;
    s1.density = 8.0;
    s1.islands = {HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 512, .height = 512}};
    REQUIRE(saveHotspotSheet(lib, s1, SaveHotspotOptions{.name = "s1", .root = HotspotRoot::User}).is_success());

    auto s2 = HotspotSheet{};
    s2.name = "S2";
    s2.materials = {"textures/s2/mat"};
    s2.imageWidth = 512;
    s2.imageHeight = 512;
    s2.density = 8.0;
    s2.islands = {HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 512, .height = 512}};
    REQUIRE(saveHotspotSheet(lib, s2, SaveHotspotOptions{.name = "s2", .root = HotspotRoot::User}).is_success());

    lib.rescan();
    drainScan(lib);

    auto* b1 = addBoxBrush(map, vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "textures/s1/mat");
    auto* b2 = addBoxBrush(map, vm::bbox3d{{128, 0, 0}, {192, 64, 64}}, "textures/s2/mat");
    auto* bPlain = addBoxBrush(map, vm::bbox3d{{256, 0, 0}, {320, 64, 64}}, "textures/plain/mat");

    const auto f1 = BrushFaceHandle{b1, *b1->brush().findFace(vm::vec3d{0, 0, 1})};
    const auto f2 = BrushFaceHandle{b2, *b2->brush().findFace(vm::vec3d{0, 0, 1})};
    const auto beforeUv1 = b1->brush().face(f1.faceIndex()).uvAttributes();
    const auto beforeUv2 = b2->brush().face(f2.faceIndex()).uvAttributes();

    const auto rep = autoFitFacesIfHotspotMaterial(map, {f1, f2});
    CHECK(rep.fittedFaces == 2u);
    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    // Single undo MUST revert BOTH sheets' fits
    CHECK(b1->brush().face(f1.faceIndex()).uvAttributes() == beforeUv1);
    CHECK(b2->brush().face(f2.faceIndex()).uvAttributes() == beforeUv2);

    // refitSelectedHotspotFittedFaces on a plain unfitted brush reports 0 fittedFaces
    deselectAll(map);
    selectNodes(map, {bPlain});
    const auto refitRep = refitSelectedHotspotFittedFaces(map);
    CHECK(refitRep.fittedFaces == 0u);
  }

  SECTION("[M7d] csgHollow keeps per-face hotspot islands accurate on fragment brushes")
  {
    installMaterials(map, {{"textures/metal/trim_atlas", 2048, 2048}});
    auto tempDir = ScopedTempDir{"csg_hollow"};
    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir.path);
    auto sheet = makeAtlasSheet();
    REQUIRE(
      saveHotspotSheet(lib, sheet, SaveHotspotOptions{.name = "csg_atlas", .root = HotspotRoot::User})
        .is_success());
    lib.rescan();
    drainScan(lib);
    const auto* entry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
    REQUIRE(entry != nullptr);

    map.editorContext().setHotspotKeepFitted(true);
    auto* box = addBoxBrush(map, vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "textures/metal/trim_atlas");
    deselectAll(map);
    selectNodes(map, {box});
    REQUIRE(fitSelectedFacesToHotspotSheet(map, *entry).fittedFaces == 6u);

    REQUIRE(csgHollow(map));
    const auto hollowBrushes = map.selection().allBrushes();
    REQUIRE(hollowBrushes.size() == 6u);
    // Every fragment brush's faces should remain validly fitted to the sheet
    for (const auto* frag : hollowBrushes)
    {
      for (const auto& face : frag->brush().faces())
      {
        CHECK(detectHotspotFit(face, entry->sheet, &map.materialManager()).has_value());
      }
    }
  }

  SECTION("[P6] pure translation with compact undo and alignmentLock=false preserves forced island at x=7680 and leaves unfitted faces unlocked")
  {
    installMaterials(
      map,
      {
        {"textures/metal/trim_atlas", 2048, 2048},
        {"textures/plain/concrete", 256, 256},
      });
    auto tempDir = ScopedTempDir{"p6_pure_move"};
    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir.path);
    auto sheet = makeAtlasSheet();
    REQUIRE(
      saveHotspotSheet(lib, sheet, SaveHotspotOptions{.name = "p6_atlas", .root = HotspotRoot::User})
        .is_success());
    lib.rescan();
    drainScan(lib);
    const auto* entry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
    REQUIRE(entry != nullptr);

    map.editorContext().setHotspotKeepFitted(true);
    map.editorContext().setAlignmentLock(false);

    // Mixed brush: top face (+Z) is hotspot-fitted to a forced island; side faces are unfitted concrete
    auto* box = addBoxBrush(map, vm::bbox3d{{0, 0, 0}, {128, 128, 128}}, "textures/plain/concrete");
    const auto topIdx = *box->brush().findFace(vm::vec3d{0, 0, 1});
    const auto sideIdx = *box->brush().findFace(vm::vec3d{1, 0, 0});
    const auto topHandle = BrushFaceHandle{box, topIdx};

    // Force island 2 (1024x512) onto the 128x128 top face
    auto forceOpts = HotspotFitOptions{};
    forceOpts.forceIslandId = 2u;
    REQUIRE(fitFacesToHotspotSheet(map, {topHandle}, *entry, forceOpts).fittedFaces == 1u);
    const auto detBefore = detectHotspotFit(box->brush().face(topIdx), entry->sheet, &map.materialManager());
    REQUIRE(detBefore.has_value());
    CHECK(detBefore->islandId == 2u);
    const auto sideUvBefore = box->brush().face(sideIdx).uvAttributes();

    // Translate far away (x = +7680) with allowCompactUndo = true and alignmentLock = false
    deselectAll(map);
    selectNodes(map, {box});
    REQUIRE(translateSelection(map, vm::vec3d{7680.0, 128.0, 0.0}, true));

    // Top face must STILL be fitted to forced island 2 (no drift at x=7680, no island swap)
    const auto detAfter = detectHotspotFit(box->brush().face(topIdx), entry->sheet, &map.materialManager());
    REQUIRE(detAfter.has_value());
    CHECK(detAfter->islandId == 2u);

    // Unfitted side face must NOT have been UV-locked (offset stays identical to pre-move)
    CHECK(box->brush().face(sideIdx).uvAttributes().offset == sideUvBefore.offset);

    // Undo restores exact original bounds and fit
    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(box->logicalBounds() == vm::bbox3d{{0, 0, 0}, {128, 128, 128}});
    const auto detUndo = detectHotspotFit(box->brush().face(topIdx), entry->sheet, &map.materialManager());
    REQUIRE(detUndo.has_value());
    CHECK(detUndo->islandId == 2u);
  }

  SECTION("[P8] spatial clustering merges 100 coplanar adjoining faces into one fit group")
  {
    installMaterials(map, {{"textures/metal/trim_atlas", 2048, 2048}});
    auto tempDir = ScopedTempDir{"p8_cluster"};
    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir.path);
    auto sheet = makeAtlasSheet();
    REQUIRE(
      saveHotspotSheet(lib, sheet, SaveHotspotOptions{.name = "p8_atlas", .root = HotspotRoot::User})
        .is_success());
    lib.rescan();
    drainScan(lib);
    const auto* entry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
    REQUIRE(entry != nullptr);

    // Build a 10x10 contiguous grid of 16x16x16 brushes whose +Z faces form one 160x160 coplanar sheet
    auto topFaces = std::vector<BrushFaceHandle>{};
    topFaces.reserve(100u);
    for (int gy = 0; gy < 10; ++gy)
    {
      for (int gx = 0; gx < 10; ++gx)
      {
        const double x0 = static_cast<double>(gx * 16);
        const double y0 = static_cast<double>(gy * 16);
        auto* b = addBoxBrush(
          map,
          vm::bbox3d{{x0, y0, 0.0}, {x0 + 16.0, y0 + 16.0, 16.0}},
          "textures/metal/trim_atlas");
        topFaces.emplace_back(b, *b->brush().findFace(vm::vec3d{0, 0, 1}));
      }
    }

    auto opts = HotspotFitOptions{};
    opts.treatAdjoiningAsOne = true;
    const auto rep = fitFacesToHotspotSheet(map, topFaces, *entry, opts);
    CHECK(rep.fittedFaces == 100u);

    // Every tile in the single merged cluster shares the exact same UV coordinate system
    const auto& refUv = topFaces.front().face().uvCoordSystem();
    for (const auto& fh : topFaces)
    {
      CHECK(fh.face().uvCoordSystem() == refUv);
    }
  }

  SECTION("[F1-M1] shape-matching triangle polygon beats equal-footprint rect on brush face")
  {
    installMaterials(map, {{"textures/poly/mixed_atlas", 1024, 1024}});
    auto sheet = HotspotSheet{};
    sheet.name = "MixedPolyRect";
    sheet.looseMode = false;
    sheet.materials = {"textures/poly/mixed_atlas"};
    sheet.imageWidth = 1024;
    sheet.imageHeight = 1024;
    sheet.density = 8.0; // 512 px / 8 = 64 world units
    sheet.inset = 2;

    const auto rectIsl = HotspotIsland{
      .id = 1,
      .x = 0,
      .y = 0,
      .width = 512,
      .height = 512,
      .kind = HotspotIslandKind::Island,
      .allowTurns = true,
      .allowMirror = true,
      .name = "Square512"};
    auto triIsl = HotspotIsland{
      .id = 2,
      .kind = HotspotIslandKind::Island,
      .allowTurns = true,
      .allowMirror = true,
      .name = "Tri512",
      .vertices = canonicalizeHotspotPolygon({{512, 0}, {1024, 0}, {512, 512}})};
    triIsl.syncBoundsFromVertices();
    sheet.islands = {rectIsl, triIsl};

    auto* box = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {64.0, 64.0, 64.0}}, "textures/poly/mixed_atlas");
    auto prism = box->brush();
    auto clipFace = BrushFace::create(
      vm::vec3d{64.0, 0.0, 0.0},
      vm::vec3d{64.0, 0.0, 64.0},
      vm::vec3d{0.0, 64.0, 0.0},
      "textures/poly/mixed_atlas",
      UvAttributes{},
      SurfaceAttributes{},
      map.worldNode().mapFormat())
      | kdl::value();
    REQUIRE(prism.clip(map.worldBounds(), std::move(clipFace)).is_success());

    const auto topIdx = prism.findFace(vm::vec3d{0.0, 0.0, 1.0});
    REQUIRE(topIdx.has_value());
    auto& topFace = prism.face(*topIdx);
    REQUIRE(topFace.vertexCount() == 3u);

    const auto res = fitBrushFaceToHotspotSheet(
      topFace, sheet, "user/mixed.hotspot", nullptr, HotspotFitOptions{}, &map.materialManager());
    REQUIRE(res.applied);
    CHECK(res.withinTolerance);
    REQUIRE(res.choice.has_value());
    CHECK(res.choice->islandId == 2u);
  }

  SECTION("[F2-M1] rotating 8-sided prism preserves exact per-face hotspot islands via face map")
  {
    installMaterials(map, {{"textures/metal/trim_atlas", 2048, 2048}});
    auto tempDir = ScopedTempDir{"f2_m1_rot"};
    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir.path);

    auto sheet = HotspotSheet{};
    sheet.name = "OctAtlas";
    sheet.looseMode = false;
    sheet.materials = {"textures/metal/trim_atlas"};
    sheet.imageWidth = 2048;
    sheet.imageHeight = 2048;
    sheet.density = 8.0;
    sheet.inset = 2;
    // 8 distinct 256x512 islands (4 per row x 2 rows)
    for (uint32_t i = 0u; i < 8u; ++i)
    {
      sheet.islands.push_back(HotspotIsland{
        .id = i + 1u,
        .x = static_cast<int>((i % 4u) * 512u),
        .y = static_cast<int>((i / 4u) * 512u),
        .width = 512,
        .height = 512,
        .kind = HotspotIslandKind::Island,
        .allowTurns = true,
        .allowMirror = true});
    }
    REQUIRE(
      saveHotspotSheet(lib, sheet, SaveHotspotOptions{.name = "oct_atlas", .root = HotspotRoot::User})
        .is_success());
    lib.rescan();
    drainScan(lib);
    const auto* entry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
    REQUIRE(entry != nullptr);

    const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto cylRes = builder.createCylinder(
      vm::bbox3d{{-80.0, -80.0, 0.0}, {80.0, 80.0, 64.0}},
      EdgeAlignedCircle{8u},
      vm::axis::z,
      "textures/metal/trim_atlas");
    REQUIRE(cylRes.is_success());
    auto* cylNode = new BrushNode{std::move(cylRes).value()};
    addNodes(map, {{&parentForNodes(map), {cylNode}}});

    // Assign a unique island (1..8) to each of the 8 vertical side faces and record (normal, islandId)
    auto expectedSides = std::vector<std::pair<vm::vec3d, uint32_t>>{};
    uint32_t nextIsl = 1u;
    for (size_t fi = 0u; fi < cylNode->brush().faceCount(); ++fi)
    {
      const auto n = cylNode->brush().face(fi).boundary().normal;
      if (std::abs(n.z()) > 0.5)
      {
        continue;
      }
      auto opts = HotspotFitOptions{};
      opts.forceIslandId = nextIsl;
      REQUIRE(fitFacesToHotspotSheet(map, {{cylNode, fi}}, *entry, opts).fittedFaces == 1u);
      expectedSides.emplace_back(n, nextIsl);
      ++nextIsl;
    }
    REQUIRE(expectedSides.size() == 8u);

    map.editorContext().setHotspotKeepFitted(true);
    deselectAll(map);
    selectNodes(map, {cylNode});

    const auto angle = vm::to_radians(45.0);
    const auto rotMat = vm::rotation_matrix(vm::vec3d{0.0, 0.0, 1.0}, angle);
    REQUIRE(rotateSelection(map, vm::vec3d{0.0, 0.0, 32.0}, vm::vec3d{0.0, 0.0, 1.0}, angle));

    for (const auto& [origNormal, expectedId] : expectedSides)
    {
      const auto rotNormal = vm::normalize(rotMat * origNormal);
      const auto faceIdx = cylNode->brush().findFace(rotNormal);
      REQUIRE(faceIdx.has_value());
      const auto det = detectHotspotFit(
        cylNode->brush().face(*faceIdx), entry->sheet, &map.materialManager());
      REQUIRE(det.has_value());
      CHECK(det->islandId == expectedId);
    }
  }

  SECTION("[F2-M2] legacy 4-field _previous_0 snapshot inherits sheet density/looseMode and preserves format")
  {
    installMaterials(
      map,
      {
        {"textures/legacy/wall", 512, 512},
        {"textures/legacy/wall_v2", 512, 512},
      });
    const std::string legacyText =
      "{\n"
      "\"_tb_hotspot_version\" \"1\"\n"
      "\"_name\" \"LegacyLoose\"\n"
      "\"_mode\" \"loose\"\n"
      "\"_image\" \"512 512\"\n"
      "\"_density\" \"8\"\n"
      "\"_inset\" \"0\"\n"
      "\"island_1\" \"0 0 256 256 island 0 0 1 1 1 -\"\n"
      "\"island_mat_1\" \"textures/legacy/wall_v2\"\n"
      "\"_previous_0\" \"2026-12-01T00:00:00|512|512|0;1,0,0,256,256,island,-,0,0,textures%2Flegacy%2Fwall\"\n"
      "}\n";
    const auto parsed = parseHotspotSheet(legacyText);
    REQUIRE(parsed.is_success());
    REQUIRE(parsed.value().previousLayouts.size() == 1u);
    const auto& snap = parsed.value().previousLayouts.front();
    CHECK_FALSE(snap.looseMode.has_value());
    CHECK_FALSE(snap.density.has_value());

    // Round-trip serialization must preserve the 4-field legacy header without fabricating |0|12
    const auto reserialized = serializeHotspotSheet(parsed.value());
    CHECK(reserialized.find("2026-12-01T00%3A00%3A00|512|512|0;") != std::string::npos);

    // Fit a 32x32 face using the previous loose layout (256 px / density 8 = 32 world units,
    // looseMode=true so UV covers full [0, 1] x [0, 1] rather than atlas sub-rect [0, 0.5]).
    auto prevSheet = parsed.value();
    prevSheet.islands = snap.islands;
    prevSheet.previousLayouts.clear();
    auto* box = addBoxBrush(map, vm::bbox3d{{0, 0, 0}, {32, 32, 32}}, "textures/legacy/wall");
    const auto topIdx = *box->brush().findFace(vm::vec3d{0, 0, 1});
    auto prevEntry = HotspotEntry{};
    prevEntry.pathKey = "user/legacy.hotspot";
    prevEntry.sheet = prevSheet;
    REQUIRE(fitFacesToHotspotSheet(map, {{box, topIdx}}, prevEntry, HotspotFitOptions{}).fittedFaces == 1u);

    // Now findFacesFittedToPreviousLayouts against the updated sheet (wall_v2 current, wall legacy previous)
    auto curEntry = HotspotEntry{};
    curEntry.pathKey = "user/legacy.hotspot";
    curEntry.sheet = parsed.value();
    const auto matches = findFacesFittedToPreviousLayouts(map, curEntry);
    CHECK(matches.editableFaces.size() >= 1u);
  }

  SECTION("[Audit] Brush::geometryId monotonicity and dual-slot drag cache across non-rollback scale ticks")
  {
    map.editorContext().setHotspotKeepFitted(true);
    installMaterials(map, {{"textures/metal/trim_atlas", 2048, 2048}});

    auto sheet = HotspotSheet{};
    sheet.name = "DragCacheSheet";
    sheet.materials = {"textures/metal/trim_atlas"};
    sheet.imageWidth = 2048;
    sheet.imageHeight = 2048;
    sheet.density = 1.0;
    sheet.inset = 0;
    sheet.islands = {
      HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 64, .height = 64, .name = "Small"},
      HotspotIsland{.id = 2, .x = 64, .y = 0, .width = 128, .height = 128, .name = "Big"},
    };
    sheet.nextIslandId = 3u;

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto tempDir =
      std::filesystem::temp_directory_path() / ("tb_hs_gid_" + std::to_string(stamp));
    std::filesystem::create_directories(tempDir);
    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir);
    REQUIRE(saveHotspotSheet(
              lib, sheet, SaveHotspotOptions{.name = "drag_cache", .root = HotspotRoot::User})
              .is_success());
    lib.rescan();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (lib.scanning() && std::chrono::steady_clock::now() < deadline)
    {
      lib.processPendingResults();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    lib.processPendingResults();
    const auto* entry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
    REQUIRE(entry != nullptr);

    auto* brush = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {64.0, 64.0, 64.0}}, "textures/metal/trim_atlas");
    const auto g0 = brush->brush().geometryId();
    const auto frontIdx = *brush->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(
      fitFacesToHotspotSheet(
        map, {{brush, frontIdx}}, *entry, HotspotFitOptions{.forceIslandId = 1u})
        .fittedFaces
      == 1u);

    deselectAll(map);
    selectNodes(map, {brush});

    // Multi-tick non-rollback scale drag: stretch to 2x (still keeps base island #1 during drag),
    // then return to 1x, verifying geometryId advances and island #1 is preserved!
    map.startTransaction("Scale Drag", TransactionScope::LongRunning);
    REQUIRE(transformSelection(
      map, "Scale", vm::scaling_matrix(vm::vec3d{2.0, 1.0, 2.0})));
    const auto g1 = brush->brush().geometryId();
    CHECK(g1 > g0);
    REQUIRE(transformSelection(
      map, "Scale", vm::scaling_matrix(vm::vec3d{0.5, 1.0, 0.5})));
    const auto g2 = brush->brush().geometryId();
    CHECK(g2 > g1);
    map.commitTransaction();

    const auto afterFront = *brush->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    const auto det =
      detectHotspotFit(brush->brush().face(afterFront), entry->sheet, &map.materialManager());
    REQUIRE(det.has_value());
    CHECK(det->islandId == 1u);

    auto ec = std::error_code{};
    std::filesystem::remove_all(tempDir, ec);
  }

  SECTION("LongRunning commit refits only edited hotspot brushes and preserves selected handles")
  {
    map.editorContext().setHotspotKeepFitted(true);
    installMaterials(map, {{"textures/metal/trim_atlas", 2048, 2048}});

    auto sheet = HotspotSheet{};
    sheet.name = "SelectiveRefitSheet";
    sheet.materials = {"textures/metal/trim_atlas"};
    sheet.imageWidth = 2048;
    sheet.imageHeight = 2048;
    sheet.density = 1.0;
    sheet.inset = 0;
    sheet.islands = {
      HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 64, .height = 64, .name = "Small"},
      HotspotIsland{.id = 2, .x = 64, .y = 0, .width = 128, .height = 128, .name = "Big"},
    };
    sheet.nextIslandId = 3u;

    ScopedTempDir tempDir{"a1_6"};
    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir.path);
    REQUIRE(saveHotspotSheet(
              lib,
              sheet,
              SaveHotspotOptions{.name = "selective_refit", .root = HotspotRoot::User})
              .is_success());
    lib.rescan();
    drainScan(lib);
    const auto* entry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
    REQUIRE(entry != nullptr);

    auto* brushA = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {64.0, 64.0, 64.0}}, "textures/metal/trim_atlas");
    auto* brushB = addBoxBrush(
      map, vm::bbox3d{{256.0, 0.0, 0.0}, {384.0, 64.0, 128.0}}, "textures/metal/trim_atlas");
    const auto frontA = *brushA->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    const auto frontB = *brushB->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(
      fitFacesToHotspotSheet(
        map, {{brushA, frontA}, {brushB, frontB}}, *entry, HotspotFitOptions{.forceIslandId = 1u})
        .fittedFaces
      == 2u);
    REQUIRE(
      detectHotspotFit(brushB->brush().face(frontB), entry->sheet, &map.materialManager())
        ->islandId
      == 1u);

    deselectAll(map);
    selectNodes(map, {brushA, brushB});

    map.startTransaction("Vertex Drag", TransactionScope::LongRunning);
    REQUIRE(
      transformVertices(
        map,
        {{64, 0, 0}, {64, 64, 0}, {64, 0, 64}, {64, 64, 64}},
        vm::translation_matrix(vm::vec3d{64, 0, 0}))
        .success);
    REQUIRE(
      transformVertices(
        map,
        {{0, 0, 64}, {0, 64, 64}, {128, 0, 64}, {128, 64, 64}},
        vm::translation_matrix(vm::vec3d{0, 0, 64}))
        .success);

    const auto corner = VertexHandle{vm::vec3d{128, 0, 128}};
    map.nodeHandles().addHandles<VertexHandle>(*brushA);
    map.nodeHandles().selectHandle<VertexHandle>(corner);
    REQUIRE(map.nodeHandles().isHandleSelected<VertexHandle>(corner));

    // Simulate a handle tool removing/re-adding handles on node swap during commit refit
    auto conn = NotifierConnection{};
    conn += map.nodesWillChangeNotifier.connect(
      [&](const auto& nodes) { map.nodeHandles().removeHandles<VertexHandle>(nodes); });
    conn += map.nodesDidChangeNotifier.connect(
      [&](const auto& nodes) { map.nodeHandles().addHandles<VertexHandle>(nodes); });

    REQUIRE(map.commitTransaction());

    // Edited brushA refitted to island #2 (Big); untouched brushB kept island #1 (Small)
    const auto afterFrontA = *brushA->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    const auto afterFrontB = *brushB->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    const auto detA =
      detectHotspotFit(brushA->brush().face(afterFrontA), entry->sheet, &map.materialManager());
    const auto detB =
      detectHotspotFit(brushB->brush().face(afterFrontB), entry->sheet, &map.materialManager());
    REQUIRE(detA.has_value());
    REQUIRE(detB.has_value());
    CHECK(detA->islandId == 2u);
    CHECK(detB->islandId == 1u);
    CHECK(map.nodeHandles().isHandleSelected<VertexHandle>(corner));
  }

  SECTION("HotspotDragCache retains pre-drag geometryId across rollback drag ticks")
  {
    map.editorContext().setHotspotKeepFitted(true);
    installMaterials(map, {{"textures/metal/trim_atlas", 2048, 2048}});

    auto sheet = HotspotSheet{};
    sheet.name = "RollbackCacheSheet";
    sheet.materials = {"textures/metal/trim_atlas"};
    sheet.imageWidth = 2048;
    sheet.imageHeight = 2048;
    sheet.density = 1.0;
    sheet.inset = 0;
    sheet.islands = {
      HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 64, .height = 64, .name = "Small"},
      HotspotIsland{.id = 2, .x = 64, .y = 0, .width = 128, .height = 128, .name = "Big"},
    };
    sheet.nextIslandId = 3u;

    ScopedTempDir tempDir{"a1_7"};
    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir.path);
    REQUIRE(saveHotspotSheet(
              lib,
              sheet,
              SaveHotspotOptions{.name = "rollback_cache", .root = HotspotRoot::User})
              .is_success());
    lib.rescan();
    drainScan(lib);
    const auto* entry = lib.defaultSheetForMaterial("textures/metal/trim_atlas");
    REQUIRE(entry != nullptr);

    auto* brush = addBoxBrush(
      map, vm::bbox3d{{0.0, 0.0, 0.0}, {64.0, 64.0, 64.0}}, "textures/metal/trim_atlas");
    const auto frontIdx = *brush->brush().findFace(vm::vec3d{0.0, -1.0, 0.0});
    REQUIRE(
      fitFacesToHotspotSheet(
        map, {{brush, frontIdx}}, *entry, HotspotFitOptions{.forceIslandId = 1u})
        .fittedFaces
      == 1u);

    deselectAll(map);
    selectNodes(map, {brush});

    const auto g0 = brush->brush().geometryId();
    auto cached = std::vector<std::optional<HotspotFittedFaceRecord>>{};

    map.startTransaction("Rotate Drag", TransactionScope::LongRunning);
    REQUIRE(
      rotateSelection(map, vm::vec3d{32, 32, 32}, vm::vec3d{0, 0, 1}, vm::to_radians(15.0)));
    const auto g1 = brush->brush().geometryId();
    REQUIRE(g1 != g0);
    CHECK(map.lookupHotspotDragFits(brush, g0, cached));
    CHECK(map.lookupHotspotDragFits(brush, g1, cached));

    map.rollbackTransaction();
    REQUIRE(brush->brush().geometryId() == g0);
    REQUIRE(
      rotateSelection(map, vm::vec3d{32, 32, 32}, vm::vec3d{0, 0, 1}, vm::to_radians(30.0)));
    const auto g2 = brush->brush().geometryId();
    REQUIRE(g2 != g0);
    REQUIRE(g2 != g1);
    CHECK(map.lookupHotspotDragFits(brush, g0, cached));
    CHECK(map.lookupHotspotDragFits(brush, g2, cached));

    REQUIRE(map.commitTransaction());
    CHECK_FALSE(map.lookupHotspotDragFits(brush, g0, cached));
  }
}

} // namespace tb::mdl
