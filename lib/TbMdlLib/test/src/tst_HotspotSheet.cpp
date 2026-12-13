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

#include "base/Logger.h"
#include "base/SimpleParserStatus.h"
#include "gl/Material.h"
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "mdl/Doom3MaterialParser.h"
#include "mdl/HotspotSheet.h"
#include "mdl/Quake3Shader.h"

#include <algorithm>
#include <cmath>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

namespace tb::mdl
{
namespace
{

gl::Material makeTestMaterial(
  std::string name, const bool hasTransform, const bool hasClamp)
{
  auto mat = gl::Material{
    std::move(name), gl::createTextureResource(gl::Texture{64, 64})};
  mat.setHasStageTransform(hasTransform);
  mat.setHasClampedStage(hasClamp);
  return mat;
}

} // namespace

TEST_CASE("HotspotSheet.roundTripAndUnknownKeys")
{
  auto sheet = HotspotSheet{};
  sheet.version = 1;
  sheet.name = "Concrete Wall Trim";
  sheet.tags = {"concrete", "trim"};
  sheet.description = "Line one\n  line   two";
  sheet.saved = "2026-12-09T20:00:00";
  sheet.materials = {"textures/base/concrete_trim", "textures/base/concrete_trim_alt"};
  sheet.looseMode = true;
  sheet.imageWidth = 2048;
  sheet.imageHeight = 1024;
  sheet.density = 8.0;
  sheet.tolerance = 1.75;
  sheet.snap = 64;
  sheet.inset = 1;
  sheet.nextIslandId = 10;

  sheet.islands.push_back(HotspotIsland{
    .id = 2,
    .x = 0,
    .y = 0,
    .width = 2048,
    .height = 256,
    .kind = HotspotIslandKind::TrimU,
    .worldWidth = 0.0,
    .worldHeight = 32.0,
    .allowTurns = false,
    .allowMirror = true,
    .weight = 1.5,
    .tag = "trim",
    .name = "Top Trim Band",
    .sourceMaterial = "textures/base/concrete_trim",
  });
  sheet.islands.push_back(HotspotIsland{
    .id = 5,
    .x = 64,
    .y = 256,
    .width = 512,
    .height = 512,
    .kind = HotspotIslandKind::Island,
    .worldWidth = 64.0,
    .worldHeight = 64.0,
    .allowTurns = true,
    .allowMirror = false,
    .weight = 2.0,
    .tag = "panel",
    .name = "Square Panel",
    .sourceMaterial = "textures/base/concrete_panel",
  });
  sheet.unknownKeys.emplace_back("_custom_meta", "preserve_me");

  const auto serialized = serializeHotspotSheet(sheet);
  CHECK(serialized.find("\r\n") == std::string::npos);

  const auto parsedRes = parseHotspotSheet(serialized);
  REQUIRE(parsedRes.is_success());
  const auto& parsed = parsedRes.value();

  CHECK(parsed.version == 1);
  CHECK(parsed.name == "Concrete Wall Trim");
  CHECK(parsed.tags == std::vector<std::string>{"concrete", "trim"});
  CHECK(parsed.description == "Line one line two");
  CHECK(parsed.materials == sheet.materials);
  CHECK(parsed.looseMode == true);
  CHECK(parsed.imageWidth == 2048);
  CHECK(parsed.imageHeight == 1024);
  CHECK(parsed.snap == 64);
  CHECK(parsed.inset == 1);
  // Never reuses deleted IDs
  CHECK(parsed.nextIslandId == 10u);
  REQUIRE(parsed.islands.size() == 2u);
  CHECK(parsed.islands[0].id == 2u);
  CHECK(parsed.islands[0].kind == HotspotIslandKind::TrimU);
  CHECK(parsed.islands[0].name == "Top Trim Band");
  CHECK(parsed.islands[0].sourceMaterial == "textures/base/concrete_trim");
  CHECK(parsed.islands[1].id == 5u);
  CHECK(parsed.islands[1].allowMirror == false);
  CHECK(parsed.islands[1].sourceMaterial == "textures/base/concrete_panel");
  REQUIRE(parsed.unknownKeys.size() == 1u);
  CHECK(parsed.unknownKeys[0] == std::pair<std::string, std::string>{"_custom_meta", "preserve_me"});
}

TEST_CASE("HotspotSheet.refusesHigherVersionAndMissingMaterials")
{
  const auto higherVer = R"({
"_tb_hotspot_version" "2"
"_materials" "textures/foo"
})";
  const auto res1 = parseHotspotSheet(higherVer);
  REQUIRE(res1.is_error());
  CHECK(std::get<Error>(res1.error()).msg.find("version 2") != std::string::npos);

  const auto noMat = R"({
"_tb_hotspot_version" "1"
"_name" "Empty"
})";
  const auto res2 = parseHotspotSheet(noMat);
  REQUIRE(res2.is_error());
  CHECK(std::get<Error>(res2.error()).msg == "No material");
}

TEST_CASE("HotspotSheet.validationRefusalsAndDoom3MaterialFlags")
{
  auto logger = NullLogger{};
  auto status = SimpleParserStatus{logger};

  const auto mtrData = R"(
textures/hs/scrolling
{
  qer_editorimage textures/hs/scrolling
  {
    blend diffusemap
    map textures/hs/scrolling
    scroll time * 0.1, 0
  }
}

textures/hs/rotating
{
  {
    blend diffusemap
    map textures/hs/rotating
    rotate time
  }
}

textures/hs/clamped
{
  clamp
  {
    blend diffusemap
    map textures/hs/clamped
  }
}

textures/hs/clean
{
  {
    blend diffusemap
    map textures/hs/clean
  }
}
)";

  auto parser = Doom3MaterialParser{mtrData};
  const auto shaders = parser.parse(status);
  REQUIRE(shaders.size() == 4u);

  const auto findShader = [&](const std::string& path) -> const Quake3Shader& {
    const auto it = std::ranges::find_if(
      shaders, [&](const auto& s) { return s.shaderPath.generic_string() == path; });
    REQUIRE(it != shaders.end());
    return *it;
  };

  CHECK(findShader("textures/hs/scrolling").hasStageTransform == true);
  CHECK(findShader("textures/hs/rotating").hasStageTransform == true);
  CHECK(findShader("textures/hs/clamped").hasClampedStage == true);
  CHECK(findShader("textures/hs/clean").hasStageTransform == false);
  CHECK(findShader("textures/hs/clean").hasClampedStage == false);

  auto matMgr = gl::MaterialManager{logger};
  auto mats = std::vector<gl::Material>{};
  mats.push_back(makeTestMaterial("textures/hs/scrolling", true, false));
  mats.push_back(makeTestMaterial("textures/hs/clamped", false, true));
  mats.push_back(makeTestMaterial("textures/hs/clean", false, false));
  auto collections = std::vector<gl::MaterialCollection>{};
  collections.emplace_back("hs", std::move(mats));
  matMgr.setMaterialCollections(std::move(collections));

  // Transformed material refused
  auto s1 = HotspotSheet{};
  s1.materials = {"textures/hs/scrolling"};
  const auto e1 = validateHotspotSheet(s1, &matMgr);
  REQUIRE(e1.size() == 1u);
  CHECK(
    e1[0]
    == "The material has a stage with its own texture transform "
       "(scroll/translate/scale/centerScale/shear/rotate)");

  // Clamped material with tiling trim refused
  auto s2 = HotspotSheet{};
  s2.materials = {"textures/hs/clamped"};
  s2.islands.push_back(HotspotIsland{
    .id = 1, .x = 0, .y = 0, .width = 2048, .height = 256, .kind = HotspotIslandKind::TrimU});
  const auto e2 = validateHotspotSheet(s2, &matMgr);
  CHECK(
    std::ranges::find(e2, "A stage clamps its texture; tiling trims are not possible")
    != e2.end());

  // Non-spanning trim, overlap, and out-of-bounds refused
  auto s3 = HotspotSheet{};
  s3.materials = {"textures/hs/clean"};
  s3.islands.push_back(HotspotIsland{
    .id = 1, .x = 64, .y = 0, .width = 512, .height = 256, .kind = HotspotIslandKind::TrimU});
  s3.islands.push_back(HotspotIsland{
    .id = 2, .x = 256, .y = 64, .width = 256, .height = 256, .kind = HotspotIslandKind::Island});
  s3.islands.push_back(HotspotIsland{
    .id = 3, .x = 1920, .y = 1920, .width = 256, .height = 256, .kind = HotspotIslandKind::Island});
  const auto e3 = validateHotspotSheet(s3, &matMgr);
  CHECK(
    std::ranges::find(e3, "A tiling trim must span the full width (or height)")
    != e3.end());
  CHECK(std::ranges::find(e3, "Islands overlap") != e3.end());
  CHECK(std::ranges::find(e3, "An island leaves the image") != e3.end());
}

TEST_CASE("HotspotSheet.snap64ScalingAndSessionState")
{
  CHECK(snapTexelCoord(30, 64) == 0);
  CHECK(snapTexelCoord(35, 64) == 64);
  CHECK(snapTexelCoord(192, 64) == 192);
  CHECK(is4096FamilyLayout(2048, 2048) == false);
  CHECK(is4096FamilyLayout(4096, 2048) == true);
  CHECK(is4096FamilyLayout(2048, 4096) == true);

  auto sheet = HotspotSheet{};
  sheet.name = "ScaleTest";
  sheet.imageWidth = 2048;
  sheet.imageHeight = 2048;
  sheet.islands.push_back(HotspotIsland{.id = 1, .x = 512, .y = 1024, .width = 512, .height = 256});

  const auto scaled = scaledIslandsForTextureSize(sheet, vm::vec2f{1024.0f, 1024.0f});
  REQUIRE(scaled.size() == 1u);
  CHECK(scaled[0].x == 256);
  CHECK(scaled[0].y == 512);
  CHECK(scaled[0].width == 256);
  CHECK(scaled[0].height == 128);

  // Session-only enabled/disabled toggle state
  auto session = HotspotSessionState{};
  CHECK(session.isIslandEnabled("user/a.hotspot", 1) == true);
  CHECK(session.toggleIslandEnabled("user/a.hotspot", 1) == false);
  CHECK(session.isIslandEnabled("user/a.hotspot", 1) == false);
  CHECK(session.isIslandEnabled("user/a.hotspot", 2) == true);
  CHECK(session.disabledIslandCount("user/a.hotspot") == 1u);

  session.resetSheetRegions("user/a.hotspot");
  CHECK(session.isIslandEnabled("user/a.hotspot", 1) == true);
  CHECK(session.disabledIslandCount("user/a.hotspot") == 0u);

  // Fresh session (as on restart) flushes all toggles
  session.setIslandEnabled("user/a.hotspot", 7, false);
  session.clear();
  CHECK(session.isIslandEnabled("user/a.hotspot", 7) == true);
}

TEST_CASE("HotspotSheet.defaultsDensity12AndAsymmetricStretchRules")
{
  CHECK(HotspotDefaultDensity == 12.0);
  CHECK(HotspotMaxStretchRatio == 1.10);
  CHECK(HotspotMinCompressRatio == 0.25);
  CHECK(HotspotMaxAspectRatio == 1.10);
  CHECK(HotspotDefaultTolerance == 1.10);

  const auto sheet = HotspotSheet{};
  CHECK(sheet.density == 12.0);
  CHECK(sheet.tolerance == 1.10);
}

TEST_CASE("HotspotSheet.polygonSchemaOverlapScalingAndSessionRandomRotation")
{
  // 1. Canonicalization, simplicity, convexity, visual center for concave polygon
  const auto triCCW = std::vector<vm::vec2i>{{0, 0}, {0, 128}, {128, 0}};
  const auto triCanon = canonicalizeHotspotPolygon(triCCW);
  CHECK(triCanon.size() == 3u);
  CHECK(hotspotPolygonSignedArea2(triCanon) > 0);
  CHECK(isSimpleHotspotPolygon(triCanon));
  CHECK(isConvexHotspotPolygon(triCanon));

  // Concave L-shape: centroid can fall near/outside the notch, visual center must stay inside
  const auto lShape = canonicalizeHotspotPolygon(
    {{0, 0}, {256, 0}, {256, 64}, {64, 64}, {64, 256}, {0, 256}});
  CHECK(isSimpleHotspotPolygon(lShape));
  CHECK_FALSE(isConvexHotspotPolygon(lShape));
  const auto vc = hotspotPolygonVisualCenter(lShape);
  CHECK(pointInHotspotPolygon(vc, lShape));

  // Self-intersecting bowtie is rejected
  const auto bowtie = std::vector<vm::vec2i>{{0, 0}, {128, 128}, {128, 0}, {0, 128}};
  CHECK_FALSE(isSimpleHotspotPolygon(bowtie));

  // 2. Touching-edge interlocking triangles do NOT overlap; interior-crossing ones DO
  auto triA = HotspotIsland{
    .id = 1,
    .kind = HotspotIslandKind::Island,
    .name = "TriA",
    .sourceMaterial = "textures/hs/tri_a",
    .vertices = canonicalizeHotspotPolygon({{0, 0}, {128, 0}, {0, 128}})};
  triA.syncBoundsFromVertices();
  auto triB = HotspotIsland{
    .id = 2,
    .kind = HotspotIslandKind::Island,
    .name = "TriB",
    .sourceMaterial = "textures/hs/tri_b",
    .vertices = canonicalizeHotspotPolygon({{128, 0}, {128, 128}, {0, 128}})};
  triB.syncBoundsFromVertices();

  CHECK(triA.isPolygon());
  CHECK(triA.x == 0);
  CHECK(triA.y == 0);
  CHECK(triA.width == 128);
  CHECK(triA.height == 128);
  CHECK_FALSE(hotspotIslandsOverlap(triA, triB));

  auto triOverlap = HotspotIsland{
    .id = 3,
    .kind = HotspotIslandKind::Island,
    .vertices = canonicalizeHotspotPolygon({{0, 0}, {128, 128}, {0, 128}})};
  triOverlap.syncBoundsFromVertices();
  CHECK(hotspotIslandsOverlap(triA, triOverlap));

  // 3. Round-trip serialization of island_poly_<id> & _previous_<k> 7th field, version stays 1
  auto sheet = HotspotSheet{};
  sheet.name = "PolySheet";
  sheet.looseMode = true;
  sheet.imageWidth = 1024;
  sheet.imageHeight = 1024;
  sheet.islands = {triA, triB};
  sheet.nextIslandId = 3;
  sheet.previousLayouts.push_back(HotspotLayoutSnapshot{
    .saved = "2026-12-10T00:00:00",
    .imageWidth = 1024,
    .imageHeight = 1024,
    .inset = 1,
    .islands = {triA}});

  CHECK(validateHotspotSheet(sheet, nullptr).empty());

  const auto text = serializeHotspotSheet(sheet);
  CHECK(text.find("\"_tb_hotspot_version\" \"1\"") != std::string::npos);
  CHECK(text.find("\"island_poly_1\"") != std::string::npos);
  CHECK(text.find("\"island_poly_2\"") != std::string::npos);

  const auto parsedRes = parseHotspotSheet(text);
  REQUIRE(parsedRes.is_success());
  const auto& parsed = parsedRes.value();
  CHECK(parsed.version == 1);
  REQUIRE(parsed.islands.size() == 2u);
  CHECK(parsed.islands[0].isPolygon());
  CHECK(parsed.islands[0].vertices == triA.vertices);
  CHECK(parsed.islands[1].vertices == triB.vertices);
  REQUIRE(parsed.previousLayouts.size() == 1u);
  REQUIRE(parsed.previousLayouts[0].islands.size() == 1u);
  CHECK(parsed.previousLayouts[0].islands[0].vertices == triA.vertices);

  // 4. scaledIslandsForTextureSize scales polygon vertices & syncs AABB
  const auto scaled = scaledIslandsForTextureSize(sheet, vm::vec2f{512.0f, 512.0f});
  REQUIRE(scaled.size() == 2u);
  CHECK(scaled[0].width == 64);
  CHECK(scaled[0].height == 64);
  CHECK(scaled[0].vertices == canonicalizeHotspotPolygon({{0, 0}, {64, 0}, {0, 64}}));

  // 5. Validation refuses self-intersecting and TrimU polygons
  auto badSheet = sheet;
  badSheet.islands[0].vertices = bowtie;
  badSheet.islands[0].kind = HotspotIslandKind::TrimU;
  const auto badErrs = validateHotspotSheet(badSheet, nullptr);
  CHECK(
    std::ranges::find(badErrs, "A polygon island is degenerate or self-intersecting")
    != badErrs.end());
  CHECK(
    std::ranges::find(badErrs, "Polygonal islands cannot be tiling trims") != badErrs.end());

  // 6. Session-only Random Rotation state (flushed on clear)
  auto session = HotspotSessionState{};
  CHECK_FALSE(session.isIslandRandomRotation("user/poly.hotspot", 1));
  CHECK(session.toggleIslandRandomRotation("user/poly.hotspot", 1) == true);
  CHECK(session.isIslandRandomRotation("user/poly.hotspot", 1));
  CHECK(session.randomRotationIslandCount("user/poly.hotspot") == 1u);
  session.setIslandRandomRotation("user/poly.hotspot", 1, false);
  CHECK_FALSE(session.isIslandRandomRotation("user/poly.hotspot", 1));
  session.setIslandRandomRotation("user/poly.hotspot", 2, true);
  session.clear();
  CHECK_FALSE(session.isIslandRandomRotation("user/poly.hotspot", 2));
  CHECK(session.randomRotationIslandCount("user/poly.hotspot") == 0u);
}

TEST_CASE("HotspotSheet.islandSeedsAndSessionApplicationCounter")
{
  // 1. generateRandomHotspotSeed always produces non-zero values
  for (int i = 0; i < 16; ++i)
  {
    CHECK(generateRandomHotspotSeed() != 0u);
  }

  // 2. effectiveHotspotIslandSeed uses explicit seed when non-zero, deterministic hash when 0
  auto islExplicit = HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 128, .height = 128, .seed = 0xCAFEBABEu};
  CHECK(effectiveHotspotIslandSeed(islExplicit) == 0xCAFEBABEu);

  auto islZeroA = HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 128, .height = 128, .seed = 0u};
  auto islZeroB = HotspotIsland{.id = 2, .x = 128, .y = 0, .width = 128, .height = 128, .seed = 0u};
  const auto effA = effectiveHotspotIslandSeed(islZeroA);
  const auto effB = effectiveHotspotIslandSeed(islZeroB);
  CHECK(effA != 0u);
  CHECK(effB != 0u);
  CHECK(effA == effectiveHotspotIslandSeed(islZeroA));
  CHECK(effA != effB);

  // 3. Round-trip serialization of island_seed_<id> keeps format version 1 and omits seed == 0
  auto sheet = HotspotSheet{};
  sheet.name = "SeedSheet";
  sheet.materials = {"textures/stone/plain"};
  sheet.imageWidth = 1024;
  sheet.imageHeight = 1024;
  sheet.islands = {islExplicit, islZeroB};
  sheet.nextIslandId = 3u;

  const auto text = serializeHotspotSheet(sheet);
  CHECK(text.find("\"_tb_hotspot_version\" \"1\"") != std::string::npos);
  CHECK(text.find("\"island_seed_1\" \"" + std::to_string(0xCAFEBABEu) + "\"") != std::string::npos);
  CHECK(text.find("\"island_seed_2\"") == std::string::npos);

  const auto parsedRes = parseHotspotSheet(text);
  REQUIRE(parsedRes.is_success());
  const auto& parsed = parsedRes.value();
  CHECK(parsed.version == 1);
  REQUIRE(parsed.islands.size() == 2u);
  CHECK(parsed.islands[0].id == 1u);
  CHECK(parsed.islands[0].seed == 0xCAFEBABEu);
  CHECK(parsed.islands[1].id == 2u);
  CHECK(parsed.islands[1].seed == 0u);

  // 4. Session applicationCounter and lastCycledIslandId cursor (flushed on clear)
  auto session = HotspotSessionState{};
  CHECK(session.applicationCounter() == 0u);
  CHECK(session.advanceApplicationCounter() == 1u);
  CHECK(session.advanceApplicationCounter() == 2u);
  CHECK(session.applicationCounter() == 2u);

  CHECK_FALSE(session.lastCycledIslandId("user/loose.hotspot").has_value());
  session.setLastCycledIslandId("user/loose.hotspot", 42u);
  CHECK(session.lastCycledIslandId("user/loose.hotspot") == 42u);
  CHECK_FALSE(session.lastCycledIslandId("user/other.hotspot").has_value());

  session.clear();
  CHECK(session.applicationCounter() == 0u);
  CHECK_FALSE(session.lastCycledIslandId("user/loose.hotspot").has_value());
}

TEST_CASE("HotspotSheet.untrustedParsingSeedRangeSnapshotsAndDisabledCount")
{
  SECTION("[M1] rejects NaN/Inf, signed overflow, trailing junk suffixes, and duplicate IDs")
  {
    const auto nanDensity = R"(
{
  "_tb_hotspot_version" "1"
  "_name" "BadDensity"
  "_materials" "textures/test"
  "_image" "512 512"
  "_density" "nan"
  "island_1" "0 0 128 128 island 0 0 1 1 1 -"
}
)";
    CHECK(parseHotspotSheet(nanDensity).is_error());

    const auto infTolerance = R"(
{
  "_tb_hotspot_version" "1"
  "_name" "BadTolerance"
  "_materials" "textures/test"
  "_image" "512 512"
  "_tolerance" "inf"
  "island_1" "0 0 128 128 island 0 0 1 1 1 -"
}
)";
    CHECK(parseHotspotSheet(infTolerance).is_error());

    const auto nanWeight = R"(
{
  "_tb_hotspot_version" "1"
  "_name" "BadWeight"
  "_materials" "textures/test"
  "_image" "512 512"
  "island_1" "0 0 128 128 island 0 0 1 1 nan -"
}
)";
    CHECK(parseHotspotSheet(nanWeight).is_error());

    const auto junkKeysSheet = R"(
{
  "_tb_hotspot_version" "1"
  "_name" "JunkKeys"
  "_materials" "textures/test"
  "_image" "512 512"
  "island_1" "0 0 128 128 island 0 0 1 1 1 -"
  "island_1_extra" "0 0 64 64 island 0 0 1 1 1 -"
  "island_-1" "0 0 64 64 island 0 0 1 1 1 -"
}
)";
    const auto parsedRes = parseHotspotSheet(junkKeysSheet);
    REQUIRE(parsedRes.is_success());
    const auto& parsed = parsedRes.value();
    REQUIRE(parsed.islands.size() == 1u);
    CHECK(parsed.islands[0].id == 1u);
    // Trailing junk keys must not create islands; they are preserved in unknownKeys
    CHECK(std::ranges::any_of(parsed.unknownKeys, [](const auto& kv) {
      return kv.first == "island_1_extra";
    }));
    CHECK(std::ranges::any_of(parsed.unknownKeys, [](const auto& kv) {
      return kv.first == "island_-1";
    }));

    // Duplicate island IDs rejected by parser and validator
    const auto dupSheet = R"(
{
  "_tb_hotspot_version" "1"
  "_name" "DupIds"
  "_materials" "textures/test"
  "_image" "512 512"
  "island_1" "0 0 128 128 island 0 0 1 1 1 -"
  "island_1" "128 0 128 128 island 0 0 1 1 1 -"
}
)";
    CHECK(parseHotspotSheet(dupSheet).is_error());

    auto dupManual = HotspotSheet{};
    dupManual.imageWidth = 512;
    dupManual.imageHeight = 512;
    dupManual.islands = {
      HotspotIsland{.id = 3, .x = 0, .y = 0, .width = 64, .height = 64},
      HotspotIsland{.id = 3, .x = 64, .y = 0, .width = 64, .height = 64},
    };
    CHECK_FALSE(validateHotspotSheet(dupManual, nullptr).empty());

    // Signed int overflow on x + width rejected cleanly by validator
    auto overflowSheet = HotspotSheet{};
    overflowSheet.imageWidth = 512;
    overflowSheet.imageHeight = 512;
    overflowSheet.islands = {
      HotspotIsland{.id = 1, .x = 2000000000, .y = 0, .width = 2000000000, .height = 64},
    };
    CHECK_FALSE(validateHotspotSheet(overflowSheet, nullptr).empty());
  }

  SECTION("[H5] generateRandomHotspotSeed stays in 31-bit non-zero range [1, 0x7FFFFFFF]")
  {
    for (int i = 0; i < 64; ++i)
    {
      const auto seed = generateRandomHotspotSeed();
      CHECK(seed >= 1u);
      CHECK(seed <= 0x7FFFFFFFu);
    }
  }

  SECTION("[H9] _previous_<k> snapshot round-trips looseMode, density, world dims, sourceMaterial, vertices")
  {
    auto sheet = HotspotSheet{};
    sheet.name = "SnapLoose";
    sheet.looseMode = true;
    sheet.imageWidth = 1024;
    sheet.imageHeight = 1024;
    sheet.density = 12.0;
    sheet.inset = 2;

    auto prevPoly = HotspotIsland{
      .id = 7,
      .x = 0,
      .y = 0,
      .width = 256,
      .height = 256,
      .kind = HotspotIslandKind::Island,
      .worldWidth = 32.0,
      .worldHeight = 48.0,
      .sourceMaterial = "textures/stone/wall_a",
      .vertices = canonicalizeHotspotPolygon({{0, 0}, {256, 0}, {128, 256}})};
    prevPoly.syncBoundsFromVertices();

    sheet.previousLayouts.push_back(HotspotLayoutSnapshot{
      .saved = "2026-12-09T20:00:00",
      .imageWidth = 1024,
      .imageHeight = 1024,
      .inset = 2,
      .islands = {prevPoly},
      .looseMode = true,
      .density = 12.0});
    sheet.islands = {HotspotIsland{
      .id = 7,
      .x = 0,
      .y = 0,
      .width = 512,
      .height = 512,
      .sourceMaterial = "textures/stone/wall_b"}};

    const auto text = serializeHotspotSheet(sheet);
    const auto parsedRes = parseHotspotSheet(text);
    REQUIRE(parsedRes.is_success());
    REQUIRE(parsedRes.value().previousLayouts.size() == 1u);
    const auto& snap = parsedRes.value().previousLayouts.front();
    CHECK(snap.looseMode == true);
    REQUIRE(snap.density.has_value());
    CHECK(*snap.density == Catch::Approx(12.0));
    REQUIRE(snap.islands.size() == 1u);
    CHECK(snap.islands[0].id == 7u);
    CHECK(snap.islands[0].worldWidth == Catch::Approx(32.0));
    CHECK(snap.islands[0].worldHeight == Catch::Approx(48.0));
    CHECK(snap.islands[0].sourceMaterial == "textures/stone/wall_a");
    CHECK(snap.islands[0].vertices == prevPoly.vertices);
  }

  SECTION("[M3] disabledIslandCount(sheetKey, sheet) ignores deleted island IDs")
  {
    auto sheet = HotspotSheet{};
    sheet.islands = {
      HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 64, .height = 64},
      HotspotIsland{.id = 2, .x = 64, .y = 0, .width = 64, .height = 64},
    };
    auto session = HotspotSessionState{};
    session.setIslandEnabled("user/test.hotspot", 1u, false);
    session.setIslandEnabled("user/test.hotspot", 99u, false); // deleted island ID
    CHECK(session.disabledIslandCount("user/test.hotspot") == 2u);
    CHECK(session.disabledIslandCount("user/test.hotspot", sheet) == 1u);
  }

  SECTION("[Audit] formatDouble handles huge magnitudes without UB and parseSnapshotValue rejects invalid dims/inset")
  {
    auto bigSheet = HotspotSheet{};
    bigSheet.name = "BigDensity";
    bigSheet.materials = {"textures/test"};
    bigSheet.imageWidth = 512;
    bigSheet.imageHeight = 512;
    bigSheet.density = 1.0e20;
    bigSheet.islands = {
      HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 64, .height = 64, .weight = 1.0e20},
    };
    const auto text = serializeHotspotSheet(bigSheet);
    const auto reparsed = parseHotspotSheet(text);
    REQUIRE(reparsed.is_success());
    CHECK(std::isfinite(reparsed.value().density));
    CHECK(reparsed.value().density == Catch::Approx(1.0e20));

    const auto badSnapSheet = R"(
{
  "_tb_hotspot_version" "1"
  "_name" "BadSnap"
  "_materials" "textures/test"
  "_image" "512 512"
  "island_1" "0 0 128 128 island 0 0 1 1 1 -"
  "_previous_0" "2026-12-01T00:00:00|0|512|0;1,0,0,128,128,island,-,0,0,"
  "_previous_1" "2026-12-01T00:00:00|512|512|-2;1,0,0,128,128,island,-,0,0,"
}
)";
    const auto badParsed = parseHotspotSheet(badSnapSheet);
    REQUIRE(badParsed.is_success());
    CHECK(badParsed.value().previousLayouts.empty());
  }
}

} // namespace tb::mdl
