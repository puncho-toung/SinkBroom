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
#include "fs/DiskFileSystem.h"
#include "gl/Material.h"
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "img/DecodeImage.h"
#include "img/SaveImage.h"
#include "mdl/GameConfig.h"
#include "mdl/HotspotAtlasBaker.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>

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
           / ("tb_hs_bake_" + tag + "_" + std::to_string(stamp));
    std::filesystem::create_directories(path);
  }

  ~ScopedTempDir()
  {
    auto ec = std::error_code{};
    std::filesystem::remove_all(path, ec);
  }
};

img::Image makeSolidImage(
  const size_t w,
  const size_t h,
  const unsigned char r,
  const unsigned char g,
  const unsigned char b,
  const unsigned char a)
{
  auto img = img::Image{w, h, std::vector<unsigned char>(w * h * 4u), img::ImageAlphaDomain::Opaque};
  for (size_t i = 0; i < img.pixels.size(); i += 4u)
  {
    img.pixels[i + 0] = r;
    img.pixels[i + 1] = g;
    img.pixels[i + 2] = b;
    img.pixels[i + 3] = a;
  }
  return img;
}

} // namespace

TEST_CASE("HotspotAtlasBaker.pngRoundTripPixelExact")
{
  auto dir = ScopedTempDir{"png"};
  const auto outPath = dir.path / "test_rgba.png";

  auto src = img::Image{2, 2, {
    10, 20, 30, 255,   200, 50, 10, 255,
    40, 180, 90, 255,  5, 15, 250, 128,
  }, img::ImageAlphaDomain::Graduated};

  REQUIRE(img::savePng(src, outPath).is_success());

  auto in = std::ifstream{outPath, std::ios::binary};
  REQUIRE(in.is_open());
  const auto bytes = std::vector<unsigned char>{
    std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};

  const auto decoded = img::decodeImage(bytes.data(), bytes.size());
  REQUIRE(decoded.is_success());
  CHECK(decoded.value().width == 2u);
  CHECK(decoded.value().height == 2u);
  CHECK(decoded.value().pixels == src.pixels);
}

TEST_CASE("HotspotAtlasBaker.packSourcesTopToBottomSnapped64")
{
  const auto sources = std::vector<HotspotPackSource>{
    {"textures/a", 256, 256},
    {"textures/b", 300, 128}, // snaps up to 320x128 on 64 grid
    {"textures/huge", 4096, 4096}, // unfittable in 2048x2048
  };

  const auto packed = packSourcesIntoHotspotLayout(sources, 2048, 2048, 64, 1, 8.0, 1);
  REQUIRE(packed.islands.size() == 2u);
  REQUIRE(packed.unfittableMaterials.size() == 1u);
  CHECK(packed.unfittableMaterials[0] == "textures/huge");

  CHECK(packed.islands[0].x == 0);
  CHECK(packed.islands[0].y == 0);
  CHECK(packed.islands[0].width == 256);
  CHECK(packed.islands[0].height == 256);
  CHECK(packed.islands[0].sourceMaterial == "textures/a");

  CHECK(packed.islands[1].x == 256);
  CHECK(packed.islands[1].y == 0);
  CHECK(packed.islands[1].width == 320);
  CHECK(packed.islands[1].height == 128);
  CHECK(packed.islands[1].sourceMaterial == "textures/b");

  CHECK(checkRegionImageFit(packed.islands[0], 256, 256) == HotspotRegionFit::Fits);
  CHECK(checkRegionImageFit(packed.islands[0], 128, 128) == HotspotRegionFit::SmallerThanRegion);
  CHECK(checkRegionImageFit(packed.islands[0], 512, 256) == HotspotRegionFit::ExceedsRegion);
}

TEST_CASE("HotspotAtlasBaker.bakeUnifiedPbrAtlasAndMtr")
{
  auto dir = ScopedTempDir{"atlas"};
  const auto texDir = dir.path / "textures" / "src";
  std::filesystem::create_directories(texDir);

  // Create two distinct source PBR sets
  REQUIRE(img::savePng(makeSolidImage(64, 64, 220, 40, 20, 255), texDir / "red.png").is_success());
  REQUIRE(img::savePng(makeSolidImage(64, 64, 100, 140, 250, 255), texDir / "red_local.png").is_success());
  REQUIRE(img::savePng(makeSolidImage(64, 64, 180, 10, 240, 255), texDir / "red_rmao.png").is_success());

  REQUIRE(img::savePng(makeSolidImage(64, 64, 30, 80, 230, 255), texDir / "blue.png").is_success());

  auto diskFs = fs::DiskFileSystem{dir.path};
  auto logger = NullLogger{};
  auto matMgr = gl::MaterialManager{logger};

  auto mRed = gl::Material{"textures/src/red", gl::createTextureResource(gl::Texture{64, 64})};
  mRed.setDiffuseMapPath("textures/src/red.png");
  mRed.setBumpMapPath("textures/src/red_local.png");
  mRed.setSpecularMapPath("textures/src/red_rmao.png");

  auto mBlue = gl::Material{"textures/src/blue", gl::createTextureResource(gl::Texture{64, 64})};
  mBlue.setDiffuseMapPath("textures/src/blue.png");

  auto mats = std::vector<gl::Material>{};
  mats.push_back(std::move(mRed));
  mats.push_back(std::move(mBlue));
  auto collections = std::vector<gl::MaterialCollection>{};
  collections.emplace_back("src", std::move(mats));
  matMgr.setMaterialCollections(std::move(collections));

  auto sheet = HotspotSheet{};
  sheet.name = "baked_test";
  sheet.imageWidth = 128;
  sheet.imageHeight = 64;
  sheet.islands.push_back(HotspotIsland{
    .id = 1, .x = 0, .y = 0, .width = 64, .height = 64, .name = "red", .sourceMaterial = "textures/src/red"});
  sheet.islands.push_back(HotspotIsland{
    .id = 2, .x = 64, .y = 0, .width = 64, .height = 64, .name = "blue", .sourceMaterial = "textures/src/blue"});

  auto bakeOpts = HotspotAtlasBakeOptions{};
  bakeOpts.outputMaterialsDir = dir.path / "materials";
  bakeOpts.outputTexturesDir = dir.path;
  bakeOpts.materialName = "textures/hotspots/baked_test";
  bakeOpts.layoutWidth = 128;
  bakeOpts.layoutHeight = 64;

  const auto res = bakeHotspotAtlas(sheet, matMgr, diskFs, bakeOpts);
  REQUIRE(res.is_success());
  CHECK(std::filesystem::exists(res.value().baseColorPath));
  CHECK(std::filesystem::exists(res.value().normalPath));
  CHECK(std::filesystem::exists(res.value().rmaoPath));
  CHECK(std::filesystem::exists(res.value().mtrPath));
  CHECK_FALSE(res.value().hasDisplacementAlpha);

  // Verify composited basecolor pixels at (10,10) = red and (74,10) = blue
  auto in = std::ifstream{res.value().baseColorPath, std::ios::binary};
  const auto bytes = std::vector<unsigned char>{
    std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  const auto decoded = img::decodeImage(bytes.data(), bytes.size());
  REQUIRE(decoded.is_success());
  REQUIRE(decoded.value().width == 128u);
  REQUIRE(decoded.value().height == 64u);

  const size_t redIdx = (10u * 128u + 10u) * 4u;
  CHECK(decoded.value().pixels[redIdx + 0] == 220u);
  CHECK(decoded.value().pixels[redIdx + 1] == 40u);
  CHECK(decoded.value().pixels[redIdx + 2] == 20u);

  const size_t blueIdx = (10u * 128u + 74u) * 4u;
  CHECK(decoded.value().pixels[blueIdx + 0] == 30u);
  CHECK(decoded.value().pixels[blueIdx + 1] == 80u);
  CHECK(decoded.value().pixels[blueIdx + 2] == 230u);

  // Verify `.mtr` contains PBR stages
  auto mtrIn = std::ifstream{res.value().mtrPath};
  auto mtrSs = std::ostringstream{};
  mtrSs << mtrIn.rdbuf();
  const auto mtrText = mtrSs.str();
  CHECK(mtrText.find("basecolormap\ttextures/hotspots/baked_test") != std::string::npos);
  CHECK(mtrText.find("bumpmap\t\ttextures/hotspots/baked_test_local") != std::string::npos);
  CHECK(mtrText.find("specularmap\ttextures/hotspots/baked_test_rmao") != std::string::npos);
}

TEST_CASE("HotspotAtlasBaker.4096LabelsAndFreeSlotAndLegacyAndDxtDecoding")
{
  SECTION("4096 presets have clean labels without atlas-only suffix")
  {
    CHECK(hotspotLayoutLabel(HotspotLayoutPreset::L4096x4096) == "4096 x 4096");
    CHECK(hotspotLayoutLabel(HotspotLayoutPreset::L4096x2048) == "4096 x 2048");
    CHECK(hotspotLayoutLabel(HotspotLayoutPreset::L2048x4096) == "2048 x 4096");
    CHECK(is4096FamilyLayout(4096, 4096));
  }

  SECTION("findFirstFreeHotspotSlot appends without disturbing existing islands")
  {
    const auto existing = std::vector<HotspotIsland>{
      HotspotIsland{.id = 5, .x = 0, .y = 0, .width = 512, .height = 512, .name = "keep_me", .sourceMaterial = "a"},
    };
    const auto slot = findFirstFreeHotspotSlot(
      existing, "textures/b", 256, 256, 2048, 2048, 64, 8.0, 6);
    REQUIRE(slot.has_value());
    CHECK(slot->id == 6u);
    CHECK(slot->x == 512);
    CHECK(slot->y == 0);
    CHECK(slot->width == 256);
    CHECK(slot->height == 256);
    CHECK(slot->sourceMaterial == "textures/b");
  }

  SECTION("legacy _tb search path, .tga->.png substitution, S3TC DXT1 DDS decode, and no _s RMAO")
  {
    auto dir = ScopedTempDir{"legacy"};
    const auto tbTexDir = dir.path / "_tb" / "textures" / "base_wall";
    std::filesystem::create_directories(tbTexDir);
    REQUIRE(
      img::savePng(makeSolidImage(32, 32, 180, 90, 45, 255), tbTexDir / "lift_d.png")
        .is_success());
    REQUIRE(
      img::savePng(makeSolidImage(32, 32, 120, 120, 255, 255), tbTexDir / "lift_local.png")
        .is_success());
    // Legacy specular _s should NOT be picked up as RMAO
    REQUIRE(
      img::savePng(makeSolidImage(32, 32, 50, 50, 50, 255), tbTexDir / "lift_s.png")
        .is_success());

    // Build a valid minimal 4x4 DXT1 DDS file (all pixels pure green RGB565 = 0x07E0)
    const auto ddsDir = dir.path / "dds" / "textures" / "base_wall";
    std::filesystem::create_directories(ddsDir);
    {
      std::vector<unsigned char> dds(128 + 8, 0u);
      auto putU32 = [&](size_t off, uint32_t v) {
        dds[off + 0] = static_cast<unsigned char>(v & 0xFFu);
        dds[off + 1] = static_cast<unsigned char>((v >> 8u) & 0xFFu);
        dds[off + 2] = static_cast<unsigned char>((v >> 16u) & 0xFFu);
        dds[off + 3] = static_cast<unsigned char>((v >> 24u) & 0xFFu);
      };
      // "DDS " magic
      dds[0] = 'D'; dds[1] = 'D'; dds[2] = 'S'; dds[3] = ' ';
      putU32(4, 124);   // header size
      putU32(8, 0x1007); // flags
      putU32(12, 4);    // height
      putU32(16, 4);    // width
      putU32(28, 1);    // mipCount
      putU32(76, 32);   // pfSize
      putU32(80, 0x4);  // DDPF_FOURCC
      dds[84] = 'D'; dds[85] = 'X'; dds[86] = 'T'; dds[87] = '1';
      // 4x4 DXT1 block: c0 = 0x07E0 (green), c1 = 0x0000, all indices = 0 (c0)
      dds[128 + 0] = 0xE0;
      dds[128 + 1] = 0x07;
      dds[128 + 2] = 0x00;
      dds[128 + 3] = 0x00;
      auto out = std::ofstream{ddsDir / "dxt_test.dds", std::ios::binary};
      out.write(reinterpret_cast<const char*>(dds.data()), static_cast<std::streamsize>(dds.size()));
    }

    auto diskFs = fs::DiskFileSystem{dir.path};
    auto matCfg = MaterialConfig{};
    matCfg.root = "textures";
    matCfg.extensions = {".tga", ".png", ".dds"};
    matCfg.shaderImageSearchPaths = {"_tb"};

    auto mat = gl::Material{"base_wall/lift", gl::createTextureResource(gl::Texture{32, 32})};
    mat.setDiffuseMapPath("textures/base_wall/lift_d.tga");

    const auto col = loadMaterialPbrChannelImage(mat, diskFs, "colour", &matCfg);
    REQUIRE(col.has_value());
    CHECK(col->width == 32u);
    CHECK(col->pixels[0] == 180u);
    CHECK(col->pixels[1] == 90u);
    CHECK(col->pixels[2] == 45u);

    // Stripped `_d` suffix finds `_local.png` under `_tb/`
    const auto norm = loadMaterialPbrChannelImage(mat, diskFs, "normal", &matCfg);
    REQUIRE(norm.has_value());
    CHECK(norm->pixels[2] == 255u);

    // `_s.png` must NOT be returned as RMAO
    const auto rmao = loadMaterialPbrChannelImage(mat, diskFs, "rmao", &matCfg);
    CHECK_FALSE(rmao.has_value());

    // DXT1 DDS under `dds/` mirror decodes to green RGBA8
    const auto dxtImg =
      loadPbrImageFromFs(diskFs, "textures/base_wall/dxt_test.tga", &matCfg);
    REQUIRE(dxtImg.has_value());
    CHECK(dxtImg->width == 4u);
    CHECK(dxtImg->height == 4u);
    CHECK(dxtImg->pixels[0] == 0u);
    CHECK(dxtImg->pixels[1] == 255u);
    CHECK(dxtImg->pixels[2] == 0u);
    CHECK(dxtImg->pixels[3] == 255u);
  }

  SECTION("single-source atlas bake crops island sub-rect and rejects oversized dimensions")
  {
    auto dir = ScopedTempDir{"single_crop"};
    const auto texDir = dir.path / "textures";
    std::filesystem::create_directories(texDir);

    // 128x64 source: left half red, right half blue
    auto splitImg = img::Image{128, 64, std::vector<unsigned char>(128 * 64 * 4u, 255u), img::ImageAlphaDomain::Opaque};
    for (size_t y = 0; y < 64; ++y)
    {
      for (size_t x = 0; x < 128; ++x)
      {
        const size_t i = (y * 128 + x) * 4u;
        splitImg.pixels[i + 0] = x < 64 ? 220u : 20u;
        splitImg.pixels[i + 1] = 30u;
        splitImg.pixels[i + 2] = x < 64 ? 20u : 220u;
        splitImg.pixels[i + 3] = 255u;
      }
    }
    REQUIRE(img::savePng(splitImg, texDir / "split.png").is_success());

    auto diskFs = fs::DiskFileSystem{dir.path};
    auto logger = NullLogger{};
    auto matMgr = gl::MaterialManager{logger};
    auto m = gl::Material{"split", gl::createTextureResource(gl::Texture{128, 64})};
    m.setPreviewImagePath("textures/split.png");
    auto mats = std::vector<gl::Material>{};
    mats.push_back(std::move(m));
    auto cols = std::vector<gl::MaterialCollection>{};
    cols.emplace_back("root", std::move(mats));
    matMgr.setMaterialCollections(std::move(cols));

    auto sheet = HotspotSheet{};
    sheet.name = "crop_test";
    sheet.looseMode = false;
    sheet.materials = {"split"};
    sheet.imageWidth = 128;
    sheet.imageHeight = 64;
    // Island only covers the right (blue) half
    sheet.islands = {HotspotIsland{.id = 1, .x = 64, .y = 0, .width = 64, .height = 64}};

    auto badOpts = HotspotAtlasBakeOptions{
      .outputMaterialsDir = dir.path / "materials",
      .outputTexturesDir = dir.path,
      .materialName = "textures/hotspots/too_big",
      .layoutWidth = 16384,
      .layoutHeight = 16384};
    CHECK(bakeHotspotAtlas(sheet, matMgr, diskFs, badOpts).is_error());

    auto okOpts = HotspotAtlasBakeOptions{
      .outputMaterialsDir = dir.path / "materials",
      .outputTexturesDir = dir.path,
      .materialName = "textures/hotspots/crop_ok",
      .layoutWidth = 128,
      .layoutHeight = 64,
      .inset = 1};
    const auto res = bakeHotspotAtlas(sheet, matMgr, diskFs, okOpts);
    REQUIRE(res.is_success());

    auto in = std::ifstream{res.value().baseColorPath, std::ios::binary};
    const auto bytes = std::vector<unsigned char>{
      std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const auto decoded = img::decodeImage(bytes.data(), bytes.size());
    REQUIRE(decoded.is_success());
    // Pixel (80, 10) inside right half must be BLUE (cropped from x=64..127), NOT red!
    const size_t idx = (10u * 128u + 80u) * 4u;
    CHECK(decoded.value().pixels[idx + 0] == 20u);
    CHECK(decoded.value().pixels[idx + 2] == 220u);
  }
}

TEST_CASE("HotspotAtlasBaker.bakeLoosePolygonAtlasWithDiagonalIsolationAndInsetDilation")
{
  auto dir = ScopedTempDir{"poly_bake"};
  const auto texDir = dir.path / "textures" / "src";
  std::filesystem::create_directories(texDir);

  // Two distinct PBR sources on two touching right triangles sharing diagonal (64,0)-(0,64)
  REQUIRE(img::savePng(makeSolidImage(64, 64, 240, 30, 30, 255), texDir / "tri_red.png").is_success());
  REQUIRE(img::savePng(makeSolidImage(64, 64, 110, 140, 250, 255), texDir / "tri_red_local.png").is_success());
  REQUIRE(img::savePng(makeSolidImage(64, 64, 30, 210, 60, 255), texDir / "tri_green.png").is_success());
  REQUIRE(img::savePng(makeSolidImage(64, 64, 150, 110, 250, 255), texDir / "tri_green_local.png").is_success());

  auto diskFs = fs::DiskFileSystem{dir.path};
  auto logger = NullLogger{};
  auto matMgr = gl::MaterialManager{logger};

  auto mRed = gl::Material{"textures/src/tri_red", gl::createTextureResource(gl::Texture{64, 64})};
  mRed.setDiffuseMapPath("textures/src/tri_red.png");
  mRed.setBumpMapPath("textures/src/tri_red_local.png");

  auto mGreen =
    gl::Material{"textures/src/tri_green", gl::createTextureResource(gl::Texture{64, 64})};
  mGreen.setDiffuseMapPath("textures/src/tri_green.png");
  mGreen.setBumpMapPath("textures/src/tri_green_local.png");

  auto mats = std::vector<gl::Material>{};
  mats.push_back(std::move(mRed));
  mats.push_back(std::move(mGreen));
  auto collections = std::vector<gl::MaterialCollection>{};
  collections.emplace_back("src", std::move(mats));
  matMgr.setMaterialCollections(std::move(collections));

  auto tri1 = HotspotIsland{
    .id = 1,
    .name = "TopLeftTri",
    .sourceMaterial = "textures/src/tri_red",
    .vertices = canonicalizeHotspotPolygon({{0, 0}, {64, 0}, {0, 64}})};
  tri1.syncBoundsFromVertices();

  auto tri2 = HotspotIsland{
    .id = 2,
    .name = "BotRightTri",
    .sourceMaterial = "textures/src/tri_green",
    .vertices = canonicalizeHotspotPolygon({{64, 0}, {64, 64}, {0, 64}})};
  tri2.syncBoundsFromVertices();

  auto sheet = HotspotSheet{};
  sheet.name = "poly_baked";
  sheet.looseMode = true;
  sheet.imageWidth = 64;
  sheet.imageHeight = 64;
  sheet.inset = 2;
  sheet.islands = {tri1, tri2};

  const auto bakeOpts = HotspotAtlasBakeOptions{
    .outputMaterialsDir = dir.path / "materials",
    .outputTexturesDir = dir.path,
    .materialName = "textures/hotspots/poly_baked",
    .layoutWidth = 64,
    .layoutHeight = 64,
    .inset = 2};

  const auto res = bakeHotspotAtlas(sheet, matMgr, diskFs, bakeOpts);
  REQUIRE(res.is_success());

  auto readPng = [](const std::filesystem::path& p) {
    auto in = std::ifstream{p, std::ios::binary};
    const auto bytes = std::vector<unsigned char>{
      std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    auto dec = img::decodeImage(bytes.data(), bytes.size());
    REQUIRE(dec.is_success());
    return std::move(dec.value());
  };

  const auto base = readPng(res.value().baseColorPath);
  const auto norm = readPng(res.value().normalPath);
  REQUIRE(base.width == 64u);
  REQUIRE(base.height == 64u);

  // Top-left triangle interior (8, 8) and dilated edge pixel (1, 1) must be RED (no bleed)
  for (const auto& [px, py] : std::vector<std::pair<size_t, size_t>>{{8, 8}, {1, 1}, {20, 40}})
  {
    const size_t i = (py * 64u + px) * 4u;
    CHECK(base.pixels[i + 0] == 240u);
    CHECK(base.pixels[i + 1] == 30u);
    CHECK(norm.pixels[i + 0] == 110u);
  }

  // Bottom-right triangle interior (55, 55) and dilated edge pixel (62, 62) must be GREEN
  for (const auto& [px, py] : std::vector<std::pair<size_t, size_t>>{{55, 55}, {62, 62}, {44, 24}})
  {
    const size_t i = (py * 64u + px) * 4u;
    CHECK(base.pixels[i + 0] == 30u);
    CHECK(base.pixels[i + 1] == 210u);
    CHECK(norm.pixels[i + 0] == 150u);
  }
}

TEST_CASE("HotspotAtlasBaker.trimInsetDoesNotSmearTilingSeams")
{
  auto dir = ScopedTempDir{"trim_inset"};
  const auto texDir = dir.path / "textures" / "src";
  std::filesystem::create_directories(texDir);

  // Horizontal gradient (R = x*4, G = y*4) for TrimU and TrimV verification
  auto grad = img::Image{
    64, 64, std::vector<unsigned char>(64 * 64 * 4u, 255u), img::ImageAlphaDomain::Opaque};
  for (size_t y = 0; y < 64; ++y)
  {
    for (size_t x = 0; x < 64; ++x)
    {
      const size_t i = (y * 64 + x) * 4u;
      grad.pixels[i + 0] = static_cast<unsigned char>(x * 4u);
      grad.pixels[i + 1] = static_cast<unsigned char>(y * 4u);
      grad.pixels[i + 2] = 100u;
      grad.pixels[i + 3] = 255u;
    }
  }
  REQUIRE(img::savePng(grad, texDir / "grad.png").is_success());

  auto diskFs = fs::DiskFileSystem{dir.path};
  auto logger = NullLogger{};
  auto matMgr = gl::MaterialManager{logger};
  auto mGrad = gl::Material{"textures/src/grad", gl::createTextureResource(gl::Texture{64, 64})};
  mGrad.setDiffuseMapPath("textures/src/grad.png");
  auto mats = std::vector<gl::Material>{};
  mats.push_back(std::move(mGrad));
  auto collections = std::vector<gl::MaterialCollection>{};
  collections.emplace_back("src", std::move(mats));
  matMgr.setMaterialCollections(std::move(collections));

  auto sheet = HotspotSheet{};
  sheet.name = "trim_seam_test";
  sheet.looseMode = true;
  sheet.imageWidth = 128;
  sheet.imageHeight = 64;
  sheet.inset = 4;
  sheet.islands = {
    HotspotIsland{
      .id = 1,
      .x = 0,
      .y = 0,
      .width = 64,
      .height = 64,
      .kind = HotspotIslandKind::TrimU,
      .name = "TrimUStrip",
      .sourceMaterial = "textures/src/grad"},
    HotspotIsland{
      .id = 2,
      .x = 64,
      .y = 0,
      .width = 64,
      .height = 64,
      .kind = HotspotIslandKind::TrimV,
      .name = "TrimVStrip",
      .sourceMaterial = "textures/src/grad"},
  };

  const auto bakeOpts = HotspotAtlasBakeOptions{
    .outputMaterialsDir = dir.path / "materials",
    .outputTexturesDir = dir.path,
    .materialName = "textures/hotspots/trim_seam_test",
    .layoutWidth = 128,
    .layoutHeight = 64,
    .inset = 4};

  const auto res = bakeHotspotAtlas(sheet, matMgr, diskFs, bakeOpts);
  REQUIRE(res.is_success());

  auto in = std::ifstream{res.value().baseColorPath, std::ios::binary};
  const auto bytes = std::vector<unsigned char>{
    std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  const auto decoded = img::decodeImage(bytes.data(), bytes.size());
  REQUIRE(decoded.is_success());
  const auto& px = decoded.value().pixels;

  // TrimU (x=0..63, y=0..63): U tiles seamlessly (no horizontal inset smear!), V has inset=4 padding.
  // At y=32, x=0 must stay R=0 and x=1 must stay R=4 (not clamped/duplicated across x=0..3).
  CHECK(px[(32u * 128u + 0u) * 4u + 0u] == 0u);
  CHECK(px[(32u * 128u + 1u) * 4u + 0u] == 4u);
  CHECK(px[(32u * 128u + 63u) * 4u + 0u] == 252u);
  // Along V (non-tiling), top padding rows y=0..4 should be clamped equal to the first inner row y=4.
  CHECK(px[(0u * 128u + 32u) * 4u + 1u] == px[(4u * 128u + 32u) * 4u + 1u]);

  // TrimV (x=64..127, y=0..63): V tiles seamlessly (no vertical inset smear!), U has inset=4 padding.
  // At x=96, y=0 must stay G=0 and y=1 must stay G=4.
  CHECK(px[(0u * 128u + 96u) * 4u + 1u] == 0u);
  CHECK(px[(1u * 128u + 96u) * 4u + 1u] == 4u);
  CHECK(px[(63u * 128u + 96u) * 4u + 1u] == 252u);
  // Along U (non-tiling), left padding cols x=64..68 should be clamped equal to x=68.
  CHECK(px[(32u * 128u + 64u) * 4u + 0u] == px[(32u * 128u + 68u) * 4u + 0u]);
}

TEST_CASE("HotspotAtlasBaker.perfFreeSlotParityAndMultiIslandCache")
{
  SECTION("[P4] findFirstFreeHotspotSlot interval-skip matches brute force for snap 1/16/64")
  {
    const auto existing = std::vector<HotspotIsland>{
      HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 137, .height = 93},
      HotspotIsland{.id = 2, .x = 137, .y = 11, .width = 119, .height = 70},
      HotspotIsland{
        .id = 3,
        .x = 0,
        .y = 93,
        .width = 200,
        .height = 100,
        .vertices = {{0, 93}, {200, 93}, {100, 193}}},
      HotspotIsland{.id = 4, .x = 256, .y = 0, .width = 128, .height = 128},
      HotspotIsland{.id = 5, .x = 384, .y = 0, .width = 128, .height = 64},
    };

    const auto bruteForce =
      [&](const int reqW, const int reqH, const int layoutW, const int layoutH, const int snap)
      -> std::optional<std::pair<int, int>> {
      const int step = std::max(1, snap);
      for (int y = 0; y + reqH <= layoutH; y += step)
      {
        for (int x = 0; x + reqW <= layoutW; x += step)
        {
          auto cand = HotspotIsland{.x = x, .y = y, .width = reqW, .height = reqH};
          bool overlaps = false;
          for (const auto& isl : existing)
          {
            if (hotspotIslandsOverlap(cand, isl))
            {
              overlaps = true;
              break;
            }
          }
          if (!overlaps)
          {
            return std::pair<int, int>{x, y};
          }
        }
      }
      return std::nullopt;
    };

    for (const int snap : {1, 16, 64})
    {
      for (const auto& [reqW, reqH] :
           std::vector<std::pair<int, int>>{{64, 64}, {128, 64}, {96, 96}, {256, 128}})
      {
        const auto expected = bruteForce(reqW, reqH, 512, 256, snap);
        const auto actual = findFirstFreeHotspotSlot(
          existing, "textures/new", reqW, reqH, 512, 256, snap, 8.0, 99u);
        REQUIRE(actual.has_value() == expected.has_value());
        if (expected.has_value())
        {
          CHECK(actual->x == expected->first);
          CHECK(actual->y == expected->second);
        }
      }
    }
  }

  SECTION("[P4] multi-island single-source bake and pad==0 polygon bake are exact")
  {
    auto dir = ScopedTempDir{"p4_multi_cache"};
    const auto texDir = dir.path / "textures";
    std::filesystem::create_directories(texDir);

    // 128x128 quadrant image: TL red, TR green, BL blue, BR yellow
    auto quad = img::Image{
      128, 128, std::vector<unsigned char>(128 * 128 * 4u, 255u), img::ImageAlphaDomain::Opaque};
    for (size_t y = 0; y < 128; ++y)
    {
      for (size_t x = 0; x < 128; ++x)
      {
        const size_t i = (y * 128 + x) * 4u;
        quad.pixels[i + 0] = (y < 64) ? (x < 64 ? 220u : 20u) : (x < 64 ? 20u : 230u);
        quad.pixels[i + 1] = (y < 64) ? (x < 64 ? 20u : 210u) : (x < 64 ? 30u : 220u);
        quad.pixels[i + 2] = (y < 64) ? 20u : (x < 64 ? 225u : 20u);
        quad.pixels[i + 3] = 255u;
      }
    }
    REQUIRE(img::savePng(quad, texDir / "quad.png").is_success());

    auto diskFs = fs::DiskFileSystem{dir.path};
    auto logger = NullLogger{};
    auto matMgr = gl::MaterialManager{logger};
    auto m = gl::Material{"textures/quad", gl::createTextureResource(gl::Texture{128, 128})};
    m.setDiffuseMapPath("textures/quad.png");
    auto mats = std::vector<gl::Material>{};
    mats.push_back(std::move(m));
    auto cols = std::vector<gl::MaterialCollection>{};
    cols.emplace_back("root", std::move(mats));
    matMgr.setMaterialCollections(std::move(cols));

    auto sheet = HotspotSheet{};
    sheet.name = "quad_sheet";
    sheet.looseMode = false;
    sheet.materials = {"textures/quad"};
    sheet.imageWidth = 128;
    sheet.imageHeight = 128;
    sheet.islands = {
      HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 64, .height = 64},
      HotspotIsland{.id = 2, .x = 64, .y = 0, .width = 64, .height = 64},
      HotspotIsland{.id = 3, .x = 0, .y = 64, .width = 64, .height = 64},
      HotspotIsland{
        .id = 4,
        .x = 64,
        .y = 64,
        .width = 64,
        .height = 64,
        .vertices = {{64, 64}, {128, 64}, {128, 128}}},
    };

    const auto res = bakeHotspotAtlas(
      sheet,
      matMgr,
      diskFs,
      HotspotAtlasBakeOptions{
        .outputMaterialsDir = dir.path / "materials",
        .outputTexturesDir = dir.path,
        .materialName = "textures/hotspots/quad_baked",
        .layoutWidth = 128,
        .layoutHeight = 128,
        .inset = 0});
    REQUIRE(res.is_success());

    auto in = std::ifstream{res.value().baseColorPath, std::ios::binary};
    const auto bytes = std::vector<unsigned char>{
      std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const auto dec = img::decodeImage(bytes.data(), bytes.size());
    REQUIRE(dec.is_success());
    const auto& px = dec.value().pixels;
    // TL red, TR green, BL blue, BR upper-right triangle yellow
    CHECK(px[(16u * 128u + 16u) * 4u + 0u] == 220u);
    CHECK(px[(16u * 128u + 80u) * 4u + 1u] == 210u);
    CHECK(px[(80u * 128u + 16u) * 4u + 2u] == 225u);
    CHECK(px[(72u * 128u + 116u) * 4u + 0u] == 230u);
    CHECK(px[(72u * 128u + 116u) * 4u + 1u] == 220u);
  }
}

} // namespace tb::mdl
