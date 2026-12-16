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
#include "img/SaveImage.h"
#include "mdl/Doom3MaterialParser.h"
#include "mdl/MaterialAssembler.h"
#include "mdl/Quake3Shader.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{
namespace
{

img::Image makeSolid(
  const size_t w,
  const size_t h,
  const unsigned char r,
  const unsigned char g,
  const unsigned char b,
  const unsigned char a = 255)
{
  auto im = img::Image{};
  im.width = w;
  im.height = h;
  im.alphaDomain = a == 255 ? img::ImageAlphaDomain::Opaque : img::ImageAlphaDomain::Graduated;
  im.pixels.resize(w * h * 4);
  for (size_t i = 0; i < w * h; ++i)
  {
    im.pixels[i * 4 + 0] = r;
    im.pixels[i * 4 + 1] = g;
    im.pixels[i * 4 + 2] = b;
    im.pixels[i * 4 + 3] = a;
  }
  return im;
}

struct TempDirGuard
{
  std::filesystem::path path;
  explicit TempDirGuard(const std::string& tag)
  {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path() / ("tb_ma_" + tag + "_" + std::to_string(stamp));
    std::filesystem::create_directories(path);
  }
  ~TempDirGuard()
  {
    auto ec = std::error_code{};
    std::filesystem::remove_all(path, ec);
  }
};

} // namespace

TEST_CASE("MaterialAssembler.namingAndMtrGeneration")
{
  CHECK(sanitizeMaterialIdentifier("Crypt Stone-Wall 01!") == "crypt_stone_wall_01");
  CHECK(sanitizeMaterialFolder("/Crypt\\Walls/Trim/") == "crypt/walls/trim");
  CHECK(materialDeclPath("crypt/walls", "stone_01") == "textures/crypt/walls/stone_01");
  CHECK(materialMtrFilename("crypt/walls", "stone_01") == "crypt_walls_stone_01.mtr");
  CHECK(materialMtrFilename("", "stone_01") == "stone_01.mtr");

  auto spec = MaterialAssemblerSpec{};
  CHECK(spec.defaultDensity == 12.0);
  CHECK(spec.includeDisplacementAlpha == false);

  spec.name = "crypt_arch";
  spec.folder = "crypt/stone";
  spec.workflow = MaterialWorkflowMode::PbrRmao;
  spec.keywords.surfaceType = "stone";
  spec.keywords.twoSided = true;
  spec.keywords.alphaTest = true;
  spec.keywords.alphaTestThreshold = 0.5;
  spec.keywords.noShadows = true;
  spec.keywords.polygonOffset = true;
  spec.keywords.sortOrder = "decal";
  spec.keywords.advancedRawText = "noimpact";

  const auto presence = MaterialAssemblerPresence{
    .hasBaseColor = true,
    .hasNormal = true,
    .hasRmao = true,
    .hasEmissive = true,
    .hasLegacySpecular = false,
  };

  SECTION("PBR RMAO without displacement alpha emits _rmao and alphaTest inside stage")
  {
    spec.includeDisplacementAlpha = false;
    const auto text = generateMaterialMtrText(spec, presence);
    CHECK(text.find("textures/crypt/stone/crypt_arch\n") == 0u);
    CHECK(text.find("  stone\n") != std::string::npos);
    CHECK(text.find("  twoSided\n") != std::string::npos);
    CHECK(text.find("  polygonOffset\n") != std::string::npos);
    CHECK(text.find("  sort decal\n") != std::string::npos);
    CHECK(text.find("    blend basecolormap\n") != std::string::npos);
    CHECK(text.find("    alphaTest 0.5\n") != std::string::npos);
    CHECK(text.find("  bumpmap textures/crypt/stone/crypt_arch_local\n") != std::string::npos);
    CHECK(text.find("  rmaomap textures/crypt/stone/crypt_arch_rmao\n") != std::string::npos);
    CHECK(text.find("    blend add\n") != std::string::npos);
    CHECK(text.find("    map textures/crypt/stone/crypt_arch_glow\n") != std::string::npos);
    CHECK(text.find("  noimpact\n") != std::string::npos);

    // Must parse cleanly through TrenchBroom's Doom3MaterialParser
    auto logger = NullLogger{};
    auto status = SimpleParserStatus{logger};
    auto parser = Doom3MaterialParser{text};
    const auto shaders = parser.parse(status);
    REQUIRE(shaders.size() == 1u);
    CHECK(shaders.front().shaderPath.generic_string() == "textures/crypt/stone/crypt_arch");
  }

  SECTION("checking displacement alpha emits _rmaod")
  {
    spec.includeDisplacementAlpha = true;
    const auto text = generateMaterialMtrText(spec, presence);
    CHECK(text.find("  rmaomap textures/crypt/stone/crypt_arch_rmaod\n") != std::string::npos);
  }

  SECTION("legacy specular workflow emits diffusemap and specularmap _s")
  {
    spec.workflow = MaterialWorkflowMode::LegacySpecular;
    spec.keywords.alphaTest = false;
    const auto legPresence = MaterialAssemblerPresence{
      .hasBaseColor = true,
      .hasNormal = true,
      .hasRmao = false,
      .hasEmissive = false,
      .hasLegacySpecular = true,
    };
    const auto text = generateMaterialMtrText(spec, legPresence);
    CHECK(text.find("  diffusemap textures/crypt/stone/crypt_arch\n") != std::string::npos);
    CHECK(text.find("  specularmap textures/crypt/stone/crypt_arch_s\n") != std::string::npos);
    CHECK(text.find("rmaomap") == std::string::npos);
  }
}

TEST_CASE("MaterialAssembler.saveAndRoundTripLeavesSourceUntouched")
{
  auto modDir = TempDirGuard{"mod"};
  auto externalDir = TempDirGuard{"ext"};

  // Write an external source image on disk and verify saving leaves it untouched
  const auto sourcePng = externalDir.path / "raw_albedo.png";
  const auto rawBase = makeSolid(8, 8, 100, 120, 140, 255);
  REQUIRE(img::savePng(rawBase, sourcePng).is_success());
  const auto sourceBefore = loadImageFromDiskPath(sourcePng);
  REQUIRE(sourceBefore.is_success());

  auto spec = MaterialAssemblerSpec{};
  spec.name = "iron_plate";
  spec.folder = "metal/plates";
  spec.workflow = MaterialWorkflowMode::PbrRmao;
  spec.includeDisplacementAlpha = true;
  spec.keywords.surfaceType = "metal";
  spec.keywords.noSelfShadow = true;
  // Apply destructive brightness filter to BaseColor
  spec.filters[static_cast<size_t>(MaterialComponentSlot::BaseColor)].brightness = 0.25f;
  spec.sourcePaths[static_cast<size_t>(MaterialComponentSlot::BaseColor)] = sourcePng;

  auto images = MaterialAssemblerImages{};
  images.setSlotImage(MaterialComponentSlot::BaseColor, sourceBefore.value());
  images.setSlotImage(MaterialComponentSlot::Normal, makeSolid(8, 8, 128, 128, 255));
  images.setSlotImage(MaterialComponentSlot::Roughness, makeSolid(8, 8, 150, 150, 150));
  images.setSlotImage(MaterialComponentSlot::Metallic, makeSolid(8, 8, 220, 220, 220));
  images.setSlotImage(MaterialComponentSlot::AmbientOcclusion, makeSolid(8, 8, 240, 240, 240));
  images.setSlotImage(MaterialComponentSlot::Displacement, makeSolid(8, 8, 80, 80, 80));

  const auto saveRes = saveAssembledMaterial(modDir.path, spec, images);
  REQUIRE(saveRes.is_success());
  const auto& saved = saveRes.value();

  // Flat .mtr file directly in modRoot/materials/
  CHECK(saved.mtrPath == modDir.path / "materials" / "metal_plates_iron_plate.mtr");
  CHECK(std::filesystem::is_regular_file(saved.mtrPath));

  // Auto-named images in modRoot/textures/metal/plates/
  const auto texDir = modDir.path / "textures" / "metal" / "plates";
  CHECK(std::filesystem::is_regular_file(texDir / "iron_plate.png"));
  CHECK(std::filesystem::is_regular_file(texDir / "iron_plate_local.png"));
  CHECK(std::filesystem::is_regular_file(texDir / "iron_plate_rmaod.png"));

  // Baked base color must reflect the brightness filter
  const auto bakedBase = loadImageFromDiskPath(texDir / "iron_plate.png");
  REQUIRE(bakedBase.is_success());
  CHECK(bakedBase.value().pixels[0] > 150);

  // Baked _rmaod must pack R=150, G=220, B=240, A=80
  const auto bakedRmaod = loadImageFromDiskPath(texDir / "iron_plate_rmaod.png");
  REQUIRE(bakedRmaod.is_success());
  CHECK(bakedRmaod.value().pixels[0] == 150);
  CHECK(bakedRmaod.value().pixels[1] == 220);
  CHECK(bakedRmaod.value().pixels[2] == 240);
  CHECK(bakedRmaod.value().pixels[3] == 80);

  // External dragged-in source PNG MUST be completely untouched!
  const auto sourceAfter = loadImageFromDiskPath(sourcePng);
  REQUIRE(sourceAfter.is_success());
  CHECK(sourceAfter.value().pixels == sourceBefore.value().pixels);

  // Existing folders helper discovers "metal" and "metal/plates"
  const auto folders = listExistingMaterialFolders(modDir.path);
  CHECK(std::ranges::find(folders, "metal/plates") != folders.end());

  // Round-trip load back from .mtr
  const auto loadedRes = loadAssembledMaterialFromMtr(modDir.path, saved.mtrPath);
  REQUIRE(loadedRes.is_success());
  CHECK(loadedRes.value().spec.name == "iron_plate");
  CHECK(loadedRes.value().spec.folder == "metal/plates");
  CHECK(loadedRes.value().spec.includeDisplacementAlpha == true);
  CHECK(loadedRes.value().spec.keywords.surfaceType == "metal");
  CHECK(loadedRes.value().spec.keywords.noSelfShadow == true);
  CHECK(loadedRes.value().images.hasSlot(MaterialComponentSlot::BaseColor));
  CHECK(loadedRes.value().images.hasSlot(MaterialComponentSlot::Normal));
  CHECK(loadedRes.value().images.hasSlot(MaterialComponentSlot::RmaoPacked));
}

TEST_CASE("MaterialAssembler.perChannelRmaoAdjustmentsAndBaking")
{
  auto makeRgba = [](const unsigned char r, const unsigned char g, const unsigned char b, const unsigned char a) {
    auto img = img::Image{};
    img.width = 4;
    img.height = 4;
    img.pixels.resize(4 * 4 * 4);
    for (size_t i = 0; i < 16; ++i)
    {
      img.pixels[i * 4 + 0] = r;
      img.pixels[i * 4 + 1] = g;
      img.pixels[i * 4 + 2] = b;
      img.pixels[i * 4 + 3] = a;
    }
    img.alphaDomain = (a == 255u) ? img::ImageAlphaDomain::Opaque : img::ImageAlphaDomain::Graduated;
    return img;
  };

  SECTION("adjusting Roughness and Height on packed _rmaod leaves Metallic and AO untouched")
  {
    auto spec = MaterialAssemblerSpec{};
    spec.name = "packed_test";
    spec.includeDisplacementAlpha = true;
    spec.rmaoChannels[static_cast<size_t>(RmaoChannel::Roughness)].outputMin = 0.5f;
    spec.rmaoChannels[static_cast<size_t>(RmaoChannel::Roughness)].outputMax = 0.5f;
    spec.rmaoChannels[static_cast<size_t>(RmaoChannel::Height)].invert = true;

    auto images = MaterialAssemblerImages{};
    images.setSlotImage(MaterialComponentSlot::RmaoPacked, makeRgba(60, 180, 220, 55));

    const auto eff = resolveEffectiveRmaoImage(spec, images);
    REQUIRE(eff.has_value());
    CHECK(eff->pixels[0] == 128); // Roughness remapped to 0.5
    CHECK(eff->pixels[1] == 180); // Metallic untouched
    CHECK(eff->pixels[2] == 220); // AO untouched
    CHECK(eff->pixels[3] == 200); // Height inverted (255 - 55 = 200)
  }

  SECTION("individual slot overrides packed channel while still receiving its channel adjust")
  {
    auto spec = MaterialAssemblerSpec{};
    spec.name = "override_test";
    spec.rmaoChannels[static_cast<size_t>(RmaoChannel::Metallic)].invert = true;

    auto images = MaterialAssemblerImages{};
    images.setSlotImage(MaterialComponentSlot::RmaoPacked, makeRgba(100, 10, 240, 255));
    images.setSlotImage(MaterialComponentSlot::Metallic, makeRgba(50, 50, 50, 255));

    CHECK(rmaoChannelSource(spec, images, RmaoChannel::Roughness) == RmaoChannelSource::PackedChannel);
    CHECK(rmaoChannelSource(spec, images, RmaoChannel::Metallic) == RmaoChannelSource::IndividualSlot);

    const auto eff = resolveEffectiveRmaoImage(spec, images);
    REQUIRE(eff.has_value());
    CHECK(eff->pixels[0] == 100);
    CHECK(eff->pixels[1] == 205); // 255 - 50
    CHECK(eff->pixels[2] == 240);
  }

  SECTION("bakeRmaoChannel preserves effective output byte-for-byte and resets params")
  {
    auto spec = MaterialAssemblerSpec{};
    spec.name = "bake_test";
    spec.rmaoChannels[static_cast<size_t>(RmaoChannel::Roughness)].brightness = 0.2f;
    spec.rmaoChannels[static_cast<size_t>(RmaoChannel::Roughness)].invert = true;

    auto images = MaterialAssemblerImages{};
    images.setSlotImage(MaterialComponentSlot::RmaoPacked, makeRgba(80, 140, 210, 255));

    const auto before = resolveEffectiveRmaoImage(spec, images);
    REQUIRE(before.has_value());

    REQUIRE(bakeRmaoChannel(spec, images, RmaoChannel::Roughness));
    CHECK(spec.rmaoChannels[static_cast<size_t>(RmaoChannel::Roughness)].isIdentity());

    const auto after = resolveEffectiveRmaoImage(spec, images);
    REQUIRE(after.has_value());
    CHECK(after->pixels == before->pixels);
  }

  SECTION("constant Roughness produces RMAO output even with no RMAO image loaded")
  {
    auto spec = MaterialAssemblerSpec{};
    spec.name = "const_rough";
    spec.rmaoChannels[static_cast<size_t>(RmaoChannel::Roughness)].constant = 0.25f;

    auto images = MaterialAssemblerImages{};
    images.setSlotImage(MaterialComponentSlot::BaseColor, makeRgba(128, 128, 128, 255));

    CHECK(images.presence(spec).hasRmao);
    const auto eff = resolveEffectiveRmaoImage(spec, images);
    REQUIRE(eff.has_value());
    CHECK(eff->pixels[0] == 64);
    CHECK(eff->pixels[1] == 0);
    CHECK(eff->pixels[2] == 255);
    CHECK(eff->pixels[3] == 255);
  }

  SECTION("individual RMAO slot resolveFilteredSlotImage and bakeRmaoChannel apply blur/unsharp mask")
  {
    auto roughStep = img::Image{};
    roughStep.width = 16;
    roughStep.height = 16;
    roughStep.alphaDomain = img::ImageAlphaDomain::Opaque;
    roughStep.pixels.resize(16 * 16 * 4);
    for (size_t y = 0; y < 16; ++y)
    {
      for (size_t x = 0; x < 16; ++x)
      {
        const unsigned char v = (x < 8) ? 40u : 220u;
        const size_t o = (y * 16 + x) * 4;
        roughStep.pixels[o + 0] = v;
        roughStep.pixels[o + 1] = v;
        roughStep.pixels[o + 2] = v;
        roughStep.pixels[o + 3] = 255u;
      }
    }

    auto spec = MaterialAssemblerSpec{};
    spec.name = "blur_rough";
    spec.rmaoChannels[static_cast<size_t>(RmaoChannel::Roughness)].blurSharpen = -1.0f;
    spec.rmaoChannels[static_cast<size_t>(RmaoChannel::Roughness)].blurRadius = 2.0f;

    auto images = MaterialAssemblerImages{};
    images.setSlotImage(MaterialComponentSlot::Roughness, roughStep);

    const auto filtered =
      resolveFilteredSlotImage(spec, images, MaterialComponentSlot::Roughness);
    REQUIRE(filtered.has_value());
    const size_t leftEdgeOff = (8 * 16 + 7) * 4;
    const size_t rightEdgeOff = (8 * 16 + 8) * 4;
    CHECK(filtered->pixels[leftEdgeOff] > 40u);
    CHECK(filtered->pixels[rightEdgeOff] < 220u);

    REQUIRE(bakeRmaoChannel(spec, images, RmaoChannel::Roughness));
    CHECK(spec.rmaoChannels[static_cast<size_t>(RmaoChannel::Roughness)].isIdentity());
    const auto* baked = images.slotImage(MaterialComponentSlot::Roughness);
    REQUIRE(baked != nullptr);
    CHECK(baked->pixels == filtered->pixels);
  }
}

TEST_CASE("MaterialAssembler.loadMtrPbrAtlasAndSingleLineBraces")
{
  auto modDir = TempDirGuard{"mtr_pbr_single"};
  const auto texDir = modDir.path / "textures" / "wall";
  const auto matDir = modDir.path / "materials";
  std::filesystem::create_directories(texDir);
  std::filesystem::create_directories(matDir);

  REQUIRE(img::savePng(makeSolid(8, 8, 180, 140, 120, 255), texDir / "brick.png").is_success());
  REQUIRE(img::savePng(makeSolid(8, 8, 128, 128, 255, 255), texDir / "brick_local.png").is_success());
  REQUIRE(img::savePng(makeSolid(8, 8, 160, 20, 240, 255), texDir / "brick_rmao.png").is_success());

  SECTION("RBDOOM-3-BFG PBR atlas with basecolormap + specularmap *_rmao and single-line braces")
  {
    const auto mtrPath = matDir / "brick_pbr.mtr";
    {
      auto out = std::ofstream{mtrPath};
      out << "textures/wall/brick {\n"
          << "  stone\n"
          << "  basecolormap textures/wall/brick\n"
          << "  bumpmap textures/wall/brick_local\n"
          << "  specularmap textures/wall/brick_rmao\n"
          << "}\n";
    }

    const auto loaded = loadAssembledMaterialFromMtr(modDir.path, mtrPath);
    REQUIRE(loaded.is_success());
    CHECK(loaded.value().spec.name == "brick");
    CHECK(loaded.value().spec.folder == "wall");
    CHECK(loaded.value().spec.workflow == MaterialWorkflowMode::PbrRmao);
    CHECK(loaded.value().spec.includeDisplacementAlpha == false);
    CHECK(loaded.value().images.hasSlot(MaterialComponentSlot::BaseColor));
    CHECK(loaded.value().images.hasSlot(MaterialComponentSlot::Normal));
    CHECK(loaded.value().images.hasSlot(MaterialComponentSlot::RmaoPacked));
    CHECK_FALSE(loaded.value().images.hasSlot(MaterialComponentSlot::LegacySpecular));
  }

  SECTION("single-line stage brace and *_rmaod displacement detection")
  {
    REQUIRE(
      img::savePng(makeSolid(8, 8, 140, 10, 230, 90), texDir / "brick_rmaod.png").is_success());
    const auto mtrPath = matDir / "brick_stage.mtr";
    {
      auto out = std::ofstream{mtrPath};
      out << "textures/wall/brick {\n"
          << "  {\n"
          << "    blend basecolormap\n"
          << "    map textures/wall/brick\n"
          << "  }\n"
          << "  {\n"
          << "    blend specularmap\n"
          << "    map textures/wall/brick_rmaod\n"
          << "  }\n"
          << "}\n";
    }

    const auto loaded = loadAssembledMaterialFromMtr(modDir.path, mtrPath);
    REQUIRE(loaded.is_success());
    CHECK(loaded.value().spec.workflow == MaterialWorkflowMode::PbrRmao);
    CHECK(loaded.value().spec.includeDisplacementAlpha == true);
    CHECK(loaded.value().images.hasSlot(MaterialComponentSlot::BaseColor));
    CHECK(loaded.value().images.hasSlot(MaterialComponentSlot::RmaoPacked));
  }

  SECTION("[F1-L3] diffusemap + specularmap *_rmao classifies as PbrRmao")
  {
    const auto mtrPath = matDir / "brick_diffuse_rmao.mtr";
    {
      auto out = std::ofstream{mtrPath};
      out << "textures/wall/brick {\n"
          << "  diffusemap textures/wall/brick\n"
          << "  bumpmap textures/wall/brick_local\n"
          << "  specularmap textures/wall/brick_rmao\n"
          << "}\n";
    }

    const auto loaded = loadAssembledMaterialFromMtr(modDir.path, mtrPath);
    REQUIRE(loaded.is_success());
    CHECK(loaded.value().spec.workflow == MaterialWorkflowMode::PbrRmao);
    CHECK(loaded.value().spec.includeDisplacementAlpha == false);
    CHECK(loaded.value().images.hasSlot(MaterialComponentSlot::BaseColor));
    CHECK(loaded.value().images.hasSlot(MaterialComponentSlot::RmaoPacked));
    CHECK_FALSE(loaded.value().images.hasSlot(MaterialComponentSlot::LegacySpecular));
    CHECK(loaded.value().spec.mtrFile == "brick_diffuse_rmao.mtr");
  }
}

TEST_CASE("MaterialAssembler.mtrDeclTextOperations")
{
  const auto header = std::string{
    "// File header comment with { and }\r\n"
    "/* Multi-line block comment\r\n"
    "   with { nested } braces */\r\n"
    "table flickerTable { { 0, 1, 0 } }\r\n"};

  const auto firstDecl = std::string{
    "textures/shared/first\r\n"
    "{\r\n"
    "  qer_editorimage \"textures/shared/{brace}\"\r\n"
    "  {\r\n"
    "    blend basecolormap\r\n"
    "    map textures/shared/first\r\n"
    "  }\r\n"
    "}\r\n"};

  const auto middleDecl = std::string{
    "material textures/shared/middle\r\n"
    "{\r\n"
    "  diffusemap textures/shared/middle\r\n"
    "}\r\n"};

  const auto thirdDecl = std::string{
    "textures/shared/third\r\n"
    "{\r\n"
    "  diffusemap textures/shared/third\r\n"
    "}\r\n"};

  const auto fileText =
    header + "\r\n" + firstDecl + "\r\n" + middleDecl + "\r\n" + thirdDecl;

  SECTION("listMaterialDeclNames returns material decls only, in file order")
  {
    CHECK(
      listMaterialDeclNames(fileText)
      == std::vector<std::string>{
        "textures/shared/first",
        "textures/shared/middle",
        "textures/shared/third",
      });
  }

  SECTION("mtrTextHasNoDecl")
  {
    CHECK(mtrTextHasNoDecl(""));
    CHECK(mtrTextHasNoDecl("  \r\n\t\n"));
    CHECK(mtrTextHasNoDecl("// only a comment\r\n/* and a\r\nblock comment */\r\n"));
    CHECK_FALSE(mtrTextHasNoDecl("table t { { 0, 1 } }\r\n"));
    CHECK_FALSE(mtrTextHasNoDecl(fileText));
  }

  SECTION("upsertMaterialDecl replaces the middle decl in place with file CRLF")
  {
    const auto replacementLf = std::string{
      "textures/shared/middle\n"
      "{\n"
      "  stone\n"
      "  basecolormap textures/shared/middle\n"
      "}\n"};
    const auto replacementCrlf = std::string{
      "textures/shared/middle\r\n"
      "{\r\n"
      "  stone\r\n"
      "  basecolormap textures/shared/middle\r\n"
      "}\r\n"};

    const auto updated =
      upsertMaterialDecl(fileText, "TEXTURES/SHARED/MIDDLE", replacementLf);
    const auto expected =
      header + "\r\n" + firstDecl + "\r\n" + replacementCrlf + "\r\n" + thirdDecl;
    CHECK(updated == expected);
    CHECK(
      listMaterialDeclNames(updated)
      == std::vector<std::string>{
        "textures/shared/first",
        "textures/shared/middle",
        "textures/shared/third",
      });
  }

  SECTION("upsertMaterialDecl appends a new decl after one empty line using file CRLF")
  {
    const auto fourthLf = std::string{
      "textures/shared/fourth\n"
      "{\n"
      "  basecolormap textures/shared/fourth\n"
      "}\n"};
    const auto fourthCrlf = std::string{
      "textures/shared/fourth\r\n"
      "{\r\n"
      "  basecolormap textures/shared/fourth\r\n"
      "}\r\n"};

    const auto updated = upsertMaterialDecl(fileText, "textures/shared/fourth", fourthLf);
    CHECK(updated == fileText + "\r\n" + fourthCrlf);
    CHECK(
      listMaterialDeclNames(updated)
      == std::vector<std::string>{
        "textures/shared/first",
        "textures/shared/middle",
        "textures/shared/third",
        "textures/shared/fourth",
      });
  }

  SECTION("removeMaterialDecl removes the first decl with the empty line before it")
  {
    const auto removed = removeMaterialDecl(fileText, "textures/shared/first");
    const auto expected = header + "\r\n" + middleDecl + "\r\n" + thirdDecl;
    CHECK(removed == expected);
    CHECK(
      listMaterialDeclNames(removed)
      == std::vector<std::string>{
        "textures/shared/middle",
        "textures/shared/third",
      });
  }

  SECTION("removeMaterialDecl leaves text unchanged when decl is absent")
  {
    CHECK(removeMaterialDecl(fileText, "textures/shared/nonexistent") == fileText);
  }

  SECTION("removeMaterialDecl removes the only decl leaving no decls")
  {
    const auto onlyText =
      std::string{"// single comment\r\n\r\n"} + firstDecl;
    const auto afterRemove = removeMaterialDecl(onlyText, "textures/shared/first");
    CHECK(afterRemove == "// single comment\r\n");
    CHECK(mtrTextHasNoDecl(afterRemove));

    const auto bareRemoved = removeMaterialDecl(firstDecl, "textures/shared/first");
    CHECK(bareRemoved.empty());
    CHECK(mtrTextHasNoDecl(bareRemoved));
  }

  SECTION("materialDeclText returns exact decl text and distinguishes prefix names")
  {
    const auto stripTrailingCrlf = [](const std::string& s) {
      return s.ends_with("\r\n") ? s.substr(0, s.size() - 2u) : s;
    };

    CHECK(
      materialDeclText(fileText, "textures/shared/first")
      == stripTrailingCrlf(firstDecl));
    CHECK(
      materialDeclText(fileText, "TEXTURES/SHARED/MIDDLE")
      == stripTrailingCrlf(middleDecl));
    CHECK(
      materialDeclText(fileText, "textures/shared/third")
      == stripTrailingCrlf(thirdDecl));
    CHECK_FALSE(materialDeclText(fileText, "flickerTable").has_value());
    CHECK_FALSE(materialDeclText(fileText, "textures/shared/missing").has_value());

    const auto trimDecl = std::string{
      "textures/shared/wall_trim\n"
      "{\n"
      "  diffusemap textures/shared/wall_trim\n"
      "}"};
    const auto shortDecl = std::string{
      "textures/shared/wall\n"
      "{\n"
      "  diffusemap textures/shared/wall\n"
      "}"};
    const auto prefixText = trimDecl + "\n\n" + shortDecl + "\n";

    CHECK(materialDeclText(prefixText, "textures/shared/wall") == shortDecl);
    CHECK(materialDeclText(prefixText, "textures/shared/wall_trim") == trimDecl);
    CHECK_FALSE(materialDeclText(trimDecl + "\n", "textures/shared/wall").has_value());
  }

  SECTION("materialDeclLinesLost reports dropped lines ignoring case, whitespace and braces")
  {
    const auto existing = std::string{
      "textures/base_wall/lfwall10_zap\r\n"
      "{\r\n"
      "\r\n"
      "  stone\r\n"
      "  {\r\n"
      "    blend   basecolormap\r\n"
      "    map\ttextures/base_wall/lfwall10_zap\r\n"
      "  }\r\n"
      "  {\r\n"
      "    blend add\r\n"
      "    map textures/base_wall/lfwall10_zap_fx\r\n"
      "    rgb mattyzaptable[ time ]\r\n"
      "  }\r\n"
      "}\r\n"};

    const auto regenerated = std::string{
      "TEXTURES/BASE_WALL/LFWALL10_ZAP\n"
      "{\n"
      "  STONE\n"
      "  {\n"
      "    blend basecolormap\n"
      "    map textures/base_wall/lfwall10_zap\n"
      "  }\n"
      "}\n"};

    CHECK(
      materialDeclLinesLost(existing, regenerated)
      == std::vector<std::string>{
        "blend add",
        "map textures/base_wall/lfwall10_zap_fx",
        "rgb mattyzaptable[ time ]",
      });

    // When every non-brace, non-empty line survives (even with different whitespace/case)
    const auto losslessExisting = std::string{
      "  textures/wall/brick  \r\n"
      "  {  \r\n"
      "    \tSTONE\t  \r\n"
      "\r\n"
      "    basecolormap   textures/wall/brick\r\n"
      "  }\r\n"};
    const auto losslessNew = std::string{
      "textures/wall/brick\n"
      "{\n"
      "  stone\n"
      "  basecolormap textures/wall/brick\n"
      "}\n"};
    CHECK(materialDeclLinesLost(losslessExisting, losslessNew).empty());
  }
}

TEST_CASE("MaterialAssembler.sanitizeAndListMtrFiles")
{
  CHECK(sanitizeMtrFileName("Base_Wall-01.MTR") == "base_wall-01.mtr");
  CHECK(sanitizeMtrFileName("crypt_stones") == "crypt_stones.mtr");
  CHECK(sanitizeMtrFileName("  my-file_2.mtr  ") == "my-file_2.mtr");
  CHECK(sanitizeMtrFileName("sub/walls.mtr").empty());
  CHECK(sanitizeMtrFileName("sub\\walls.mtr").empty());
  CHECK(sanitizeMtrFileName("../walls.mtr").empty());
  CHECK(sanitizeMtrFileName("").empty());
  CHECK(sanitizeMtrFileName(".mtr").empty());

  auto modDir = TempDirGuard{"list_mtr"};
  const auto matDir = modDir.path / "materials";
  std::filesystem::create_directories(matDir / "nested");

  auto writeDummy = [](const std::filesystem::path& p) {
    auto out = std::ofstream{p};
    out << "// dummy\n";
  };
  writeDummy(matDir / "zeta.mtr");
  writeDummy(matDir / "Beta.MTR");
  writeDummy(matDir / "alpha.mtr");
  writeDummy(matDir / "readme.txt");
  writeDummy(matDir / "nested" / "ignored.mtr");

  CHECK(
    listMaterialMtrFiles(modDir.path)
    == std::vector<std::string>{"alpha.mtr", "Beta.MTR", "zeta.mtr"});
}

TEST_CASE("MaterialAssembler.sharedMtrFileSaveMoveAndMultiDeclLoad")
{
  auto modDir = TempDirGuard{"shared_move"};
  const auto matDir = modDir.path / "materials";
  std::filesystem::create_directories(matDir);

  const auto readAll = [](const std::filesystem::path& p) {
    auto in = std::ifstream{p, std::ios::binary};
    return std::string{
      std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
  };

  // Seed an existing shared .mtr file with CRLF, a comment, a table, and one material
  const auto sharedPath = matDir / "shared.mtr";
  const auto initialSharedText = std::string{
    "// Shared materials\r\n"
    "table sharedTbl { { 0, 1 } }\r\n"
    "\r\n"
    "textures/existing/floor\r\n"
    "{\r\n"
    "  diffusemap textures/existing/floor\r\n"
    "}\r\n"};
  {
    auto out = std::ofstream{sharedPath, std::ios::binary};
    out << initialSharedText;
  }

  auto spec = MaterialAssemblerSpec{};
  spec.name = "stone";
  spec.folder = "wall";
  spec.workflow = MaterialWorkflowMode::PbrRmao;
  spec.keywords.surfaceType = "stone";

  auto images = MaterialAssemblerImages{};
  images.setSlotImage(MaterialComponentSlot::BaseColor, makeSolid(8, 8, 120, 120, 120));

  // Refuses folder separator in mtrFileName
  CHECK(saveAssembledMaterial(modDir.path, spec, images, "sub/bad.mtr").is_error());

  // 1. Save into existing shared.mtr (atomic write: byte-equal to upsert, no .tmp left)
  const auto expectedDeclText = generateMaterialMtrText(spec, images.presence(spec));
  const auto save1Res = saveAssembledMaterial(modDir.path, spec, images, "shared.mtr");
  REQUIRE(save1Res.is_success());
  CHECK(save1Res.value().mtrPath == sharedPath);
  CHECK_FALSE(save1Res.value().movedFromMtrPath.has_value());
  CHECK_FALSE(save1Res.value().untouchedSourceMtrPath.has_value());
  CHECK_FALSE(std::filesystem::exists(matDir / "shared.mtr.tmp"));

  const auto sharedAfterSave1 = readAll(sharedPath);
  CHECK(
    sharedAfterSave1
    == upsertMaterialDecl(initialSharedText, "textures/wall/stone", expectedDeclText));
  CHECK(
    listMaterialDeclNames(sharedAfterSave1)
    == std::vector<std::string>{"textures/existing/floor", "textures/wall/stone"});
  CHECK(sharedAfterSave1.find("// Shared materials\r\n") == 0u);
  CHECK(sharedAfterSave1.find("table sharedTbl { { 0, 1 } }\r\n") != std::string::npos);

  // 2. Load the second decl specifically from shared.mtr; spec remembers path and name
  const auto loadRes =
    loadAssembledMaterialFromMtr(modDir.path, sharedPath, "textures/wall/stone");
  REQUIRE(loadRes.is_success());
  CHECK(loadRes.value().spec.name == "stone");
  CHECK(loadRes.value().spec.folder == "wall");
  CHECK(loadRes.value().spec.mtrFile == "shared.mtr");
  CHECK(loadRes.value().spec.loadedMtrPath == sharedPath);
  CHECK(loadRes.value().loadedDeclPath == "textures/wall/stone");
  CHECK(loadRes.value().spec.keywords.surfaceType == "stone");
  CHECK(loadRes.value().images.hasSlot(MaterialComponentSlot::BaseColor));

  // 3. Move textures/wall/stone from shared.mtr to walls_only.mtr
  auto loadedSpec = loadRes.value().spec;
  const auto wallsOnlyPath = matDir / "walls_only.mtr";
  const auto move1Res =
    saveAssembledMaterial(modDir.path, loadedSpec, loadRes.value().images, "walls_only.mtr");
  REQUIRE(move1Res.is_success());
  CHECK(move1Res.value().mtrPath == wallsOnlyPath);
  REQUIRE(move1Res.value().movedFromMtrPath.has_value());
  CHECK(*move1Res.value().movedFromMtrPath == sharedPath);
  CHECK_FALSE(std::filesystem::exists(matDir / "shared.mtr.tmp"));
  CHECK_FALSE(std::filesystem::exists(matDir / "walls_only.mtr.tmp"));

  // shared.mtr stays on disk with textures/existing/floor intact, without textures/wall/stone
  CHECK(std::filesystem::is_regular_file(sharedPath));
  CHECK(readAll(sharedPath) == removeMaterialDecl(sharedAfterSave1, "textures/wall/stone"));
  CHECK(
    listMaterialDeclNames(readAll(sharedPath))
    == std::vector<std::string>{"textures/existing/floor"});
  // walls_only.mtr has textures/wall/stone
  CHECK(std::filesystem::is_regular_file(wallsOnlyPath));
  CHECK(
    listMaterialDeclNames(readAll(wallsOnlyPath))
    == std::vector<std::string>{"textures/wall/stone"});

  // 4. Move the only decl out of walls_only.mtr into final.mtr -> walls_only.mtr is deleted
  loadedSpec.mtrFile = "walls_only.mtr";
  loadedSpec.loadedMtrPath = wallsOnlyPath;
  const auto finalPath = matDir / "final.mtr";
  const auto move2Res =
    saveAssembledMaterial(modDir.path, loadedSpec, loadRes.value().images, "final");
  REQUIRE(move2Res.is_success());
  CHECK(move2Res.value().mtrPath == finalPath);
  REQUIRE(move2Res.value().movedFromMtrPath.has_value());
  CHECK(*move2Res.value().movedFromMtrPath == wallsOnlyPath);
  CHECK_FALSE(std::filesystem::exists(wallsOnlyPath));
  CHECK_FALSE(std::filesystem::exists(matDir / "final.mtr.tmp"));
  CHECK(std::filesystem::is_regular_file(finalPath));
  CHECK(
    listMaterialDeclNames(readAll(finalPath))
    == std::vector<std::string>{"textures/wall/stone"});

  // 5. Atomic replace failure cleans up .tmp and returns an error
  const auto blockedPath = matDir / "blocked.mtr";
  std::filesystem::create_directories(blockedPath);
  const auto blockedRes =
    saveAssembledMaterial(modDir.path, spec, images, "blocked.mtr");
  CHECK(blockedRes.is_error());
  CHECK(std::filesystem::is_directory(blockedPath));
  CHECK_FALSE(std::filesystem::exists(matDir / "blocked.mtr.tmp"));

  // 6. Renaming a loaded material while changing its .mtr file does not delete an
  // unrelated sibling declaration with the new name in the source file
  const auto cryptWallsPath = matDir / "crypt_walls.mtr";
  const auto initialCryptWallsText = std::string{
    "textures/crypt/stone_a\n"
    "{\n"
    "  stone\n"
    "  basecolormap textures/wall/stone\n"
    "}\n"
    "\n"
    "textures/crypt/stone_b\n"
    "{\n"
    "  metal\n"
    "  basecolormap textures/wall/stone\n"
    "}\n"};
  {
    auto out = std::ofstream{cryptWallsPath, std::ios::binary};
    out << initialCryptWallsText;
  }

  const auto loadARes =
    loadAssembledMaterialFromMtr(modDir.path, cryptWallsPath, "textures/crypt/stone_a");
  REQUIRE(loadARes.is_success());
  CHECK(loadARes.value().spec.loadedDeclPath == "textures/crypt/stone_a");

  auto renamedSpec = loadARes.value().spec;
  renamedSpec.name = "stone_b";
  const auto saveRenamedRes =
    saveAssembledMaterial(modDir.path, renamedSpec, loadARes.value().images, "dungeon.mtr");
  REQUIRE(saveRenamedRes.is_success());
  CHECK(saveRenamedRes.value().mtrPath == matDir / "dungeon.mtr");
  CHECK_FALSE(saveRenamedRes.value().movedFromMtrPath.has_value());
  CHECK(readAll(cryptWallsPath) == initialCryptWallsText);
  CHECK(
    listMaterialDeclNames(readAll(cryptWallsPath))
    == std::vector<std::string>{"textures/crypt/stone_a", "textures/crypt/stone_b"});
  CHECK(
    listMaterialDeclNames(readAll(matDir / "dungeon.mtr"))
    == std::vector<std::string>{"textures/crypt/stone_b"});

  // 7. Refuses to append into a .mtr file ending in an unterminated '{' block or
  // unclosed '/*' block comment, leaving the file untouched
  const auto unterminatedBracePath = matDir / "unterminated_brace.mtr";
  const auto unterminatedBraceText = std::string{
    "textures/broken/open\n"
    "{\n"
    "  diffusemap textures/broken/open\n"};
  {
    auto out = std::ofstream{unterminatedBracePath, std::ios::binary};
    out << unterminatedBraceText;
  }
  CHECK(saveAssembledMaterial(modDir.path, spec, images, "unterminated_brace.mtr").is_error());
  CHECK(readAll(unterminatedBracePath) == unterminatedBraceText);
  CHECK_FALSE(std::filesystem::exists(matDir / "unterminated_brace.mtr.tmp"));

  const auto unclosedCommentPath = matDir / "unclosed_comment.mtr";
  const auto unclosedCommentText = std::string{
    "textures/ok/wall\n"
    "{\n"
    "  diffusemap textures/ok/wall\n"
    "}\n"
    "/* unclosed trailing comment\n"};
  {
    auto out = std::ofstream{unclosedCommentPath, std::ios::binary};
    out << unclosedCommentText;
  }
  CHECK(saveAssembledMaterial(modDir.path, spec, images, "unclosed_comment.mtr").is_error());
  CHECK(readAll(unclosedCommentPath) == unclosedCommentText);
  CHECK_FALSE(std::filesystem::exists(matDir / "unclosed_comment.mtr.tmp"));

  const auto slashStarSlashPath = matDir / "slash_star_slash.mtr";
  const auto slashStarSlashText = std::string{"/*/"};
  {
    auto out = std::ofstream{slashStarSlashPath, std::ios::binary};
    out << slashStarSlashText;
  }
  CHECK(saveAssembledMaterial(modDir.path, spec, images, "slash_star_slash.mtr").is_error());
  CHECK(readAll(slashStarSlashPath) == slashStarSlashText);
}

TEST_CASE("MaterialAssembler.outsideModMtrAndNonTexturesDecl")
{
  auto modDir = TempDirGuard{"outside_mod"};
  auto otherDir = TempDirGuard{"outside_base"};
  const auto matDir = modDir.path / "materials";
  const auto texDir = modDir.path / "textures" / "wall";
  const auto outsideMatDir = otherDir.path / "materials";
  std::filesystem::create_directories(matDir);
  std::filesystem::create_directories(texDir);
  std::filesystem::create_directories(outsideMatDir);

  REQUIRE(
    img::savePng(makeSolid(8, 8, 100, 110, 120, 255), texDir / "stone.png").is_success());

  const auto readAll = [](const std::filesystem::path& p) {
    auto in = std::ifstream{p, std::ios::binary};
    return std::string{
      std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
  };

  // Place a .mtr outside <modRoot>/materials/ AND a same-named file inside <modRoot>/materials/
  const auto outsideMtr = outsideMatDir / "base_wall.mtr";
  const auto outsideBytes = std::string{
    "// Base game file\r\n"
    "textures/wall/stone\r\n"
    "{\r\n"
    "  stone\r\n"
    "  basecolormap textures/wall/stone\r\n"
    "}\r\n"};
  {
    auto out = std::ofstream{outsideMtr, std::ios::binary};
    out << outsideBytes;
  }

  const auto insideSameNameMtr = matDir / "base_wall.mtr";
  const auto insideBytes = std::string{
    "// Mod's own same-named file\n"
    "textures/wall/stone\n"
    "{\n"
    "  metal\n"
    "  basecolormap textures/wall/stone\n"
    "}\n"};
  {
    auto out = std::ofstream{insideSameNameMtr, std::ios::binary};
    out << insideBytes;
  }

  const auto loadRes = loadAssembledMaterialFromMtr(modDir.path, outsideMtr);
  REQUIRE(loadRes.is_success());
  CHECK(loadRes.value().spec.loadedMtrPath == outsideMtr);
  CHECK(loadRes.value().spec.mtrFile.empty());
  CHECK(loadRes.value().loadedDeclPath == "textures/wall/stone");

  const auto saveRes = saveAssembledMaterial(
    modDir.path, loadRes.value().spec, loadRes.value().images, "mod_custom.mtr");
  REQUIRE(saveRes.is_success());
  CHECK(saveRes.value().mtrPath == matDir / "mod_custom.mtr");
  CHECK_FALSE(saveRes.value().movedFromMtrPath.has_value());
  REQUIRE(saveRes.value().untouchedSourceMtrPath.has_value());
  CHECK(*saveRes.value().untouchedSourceMtrPath == outsideMtr);
  CHECK_FALSE(std::filesystem::exists(matDir / "mod_custom.mtr.tmp"));

  // Neither the outside file nor the same-named file in <modRoot>/materials/ is modified
  CHECK(readAll(outsideMtr) == outsideBytes);
  CHECK(readAll(insideSameNameMtr) == insideBytes);

  // Loading a decl outside textures/ preserves original loadedDeclPath and leaves it intact on save
  const auto modelsMtr = matDir / "models.mtr";
  {
    auto out = std::ofstream{modelsMtr, std::ios::binary};
    out << "models/props/crate\n"
        << "{\n"
        << "  wood\n"
        << "  basecolormap textures/wall/stone\n"
        << "}\n";
  }

  const auto nonTexLoad = loadAssembledMaterialFromMtr(modDir.path, modelsMtr);
  REQUIRE(nonTexLoad.is_success());
  CHECK(nonTexLoad.value().loadedDeclPath == "models/props/crate");
  CHECK(
    materialDeclPath(nonTexLoad.value().spec.folder, nonTexLoad.value().spec.name)
    == "textures/models/props/crate");

  const auto nonTexSave = saveAssembledMaterial(
    modDir.path, nonTexLoad.value().spec, nonTexLoad.value().images, "models.mtr");
  REQUIRE(nonTexSave.is_success());
  CHECK(
    listMaterialDeclNames(readAll(modelsMtr))
    == std::vector<std::string>{"models/props/crate", "textures/models/props/crate"});
}

TEST_CASE("MaterialAssembler.canonicalDeclNamesAndQuotedTokens")
{
  SECTION("canonical matching across backslashes and extensions in text functions")
  {
    const auto dupMtr = std::string{
      "Textures\\Crypt\\Stone\n"
      "{\n"
      "  stone\n"
      "  diffusemap textures/crypt/stone\n"
      "}\n\n"
      "textures/crypt/stone.tga\n"
      "{\n"
      "  metal\n"
      "  diffusemap textures/crypt/other\n"
      "}\n"};

    // Engine keeps first definition and ignores canonical duplicates
    CHECK(
      listMaterialDeclNames(dupMtr)
      == std::vector<std::string>{"Textures\\Crypt\\Stone"});

    const auto foundBackslash = materialDeclText(dupMtr, "textures/crypt/stone");
    REQUIRE(foundBackslash.has_value());
    CHECK(foundBackslash->starts_with("Textures\\Crypt\\Stone"));

    const auto extOnlyMtr = std::string{
      "textures/crypt/stone.tga\n"
      "{\n"
      "  stone\n"
      "  diffusemap textures/crypt/stone\n"
      "}\n"};

    const auto foundExt = materialDeclText(extOnlyMtr, "textures/crypt/stone");
    REQUIRE(foundExt.has_value());
    CHECK(foundExt->starts_with("textures/crypt/stone.tga"));

    const auto replacement = std::string{
      "textures/crypt/stone\n"
      "{\n"
      "  basecolormap textures/crypt/stone\n"
      "}\n"};

    // Upsert replaces canonical match in place instead of appending a shadowed duplicate
    const auto upsertedExt =
      upsertMaterialDecl(extOnlyMtr, "textures/crypt/stone", replacement);
    CHECK(upsertedExt == replacement);
    CHECK(
      listMaterialDeclNames(upsertedExt)
      == std::vector<std::string>{"textures/crypt/stone"});

    const auto removedExt = removeMaterialDecl(extOnlyMtr, "textures/crypt/stone");
    CHECK(removedExt.empty());
    CHECK(mtrTextHasNoDecl(removedExt));
  }

  SECTION("loading backslash/extension names, moving them, and parsing quoted braces/paths")
  {
    auto modDir = TempDirGuard{"canonical_quoted"};
    const auto matDir = modDir.path / "materials";
    const auto texDir = modDir.path / "textures" / "crypt";
    std::filesystem::create_directories(matDir);
    std::filesystem::create_directories(texDir);

    REQUIRE(
      img::savePng(makeSolid(8, 8, 180, 140, 120, 255), texDir / "stone.png").is_success());
    REQUIRE(
      img::savePng(makeSolid(8, 8, 128, 128, 255, 255), texDir / "stone_local.png")
        .is_success());
    REQUIRE(
      img::savePng(makeSolid(8, 8, 160, 20, 240, 255), texDir / "stone_rmao.png")
        .is_success());
    REQUIRE(
      img::savePng(makeSolid(8, 8, 255, 200, 50, 255), texDir / "stone_glow.png")
        .is_success());

    const auto readAll = [](const std::filesystem::path& p) {
      auto in = std::ifstream{p, std::ios::binary};
      return std::string{
        std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
    };

    // 1. Backslash decl name + quoted brace & "//" in description + quoted texture paths
    const auto backslashMtr = matDir / "legacy_slash.mtr";
    {
      auto out = std::ofstream{backslashMtr, std::ios::binary};
      out << "Textures\\Crypt\\Stone\n"
          << "{\n"
          << "  description \"trim } edge // keep\"\n"
          << "  stone // trailing comment\n"
          << "  basecolormap \"textures/crypt/stone\"\n"
          << "  bumpmap \"textures/crypt/stone_local\"\n"
          << "  {\n"
          << "    blend specularmap\n"
          << "    map \"textures/crypt/stone_rmao\"\n"
          << "  }\n"
          << "  {\n"
          << "    blend add\n"
          << "    map \"textures/crypt/stone_glow\"\n"
          << "  }\n"
          << "}\n";
    }

    const auto loadBackslash =
      loadAssembledMaterialFromMtr(modDir.path, backslashMtr, "textures/crypt/stone");
    REQUIRE(loadBackslash.is_success());
    CHECK(loadBackslash.value().spec.folder == "crypt");
    CHECK(loadBackslash.value().spec.name == "stone");
    CHECK(loadBackslash.value().spec.workflow == MaterialWorkflowMode::PbrRmao);
    CHECK(loadBackslash.value().spec.keywords.surfaceType == "stone");
    CHECK(
      loadBackslash.value().spec.keywords.advancedRawText
      == "description \"trim } edge // keep\"");
    CHECK(loadBackslash.value().images.hasSlot(MaterialComponentSlot::BaseColor));
    CHECK(loadBackslash.value().images.hasSlot(MaterialComponentSlot::Normal));
    CHECK(loadBackslash.value().images.hasSlot(MaterialComponentSlot::RmaoPacked));
    CHECK(loadBackslash.value().images.hasSlot(MaterialComponentSlot::Emissive));

    // Moving the loaded backslash decl removes it from legacy_slash.mtr (deleting empty file)
    const auto movedRes = saveAssembledMaterial(
      modDir.path, loadBackslash.value().spec, loadBackslash.value().images, "moved.mtr");
    REQUIRE(movedRes.is_success());
    REQUIRE(movedRes.value().movedFromMtrPath.has_value());
    CHECK(*movedRes.value().movedFromMtrPath == backslashMtr);
    CHECK_FALSE(std::filesystem::exists(backslashMtr));
    CHECK(
      listMaterialDeclNames(readAll(matDir / "moved.mtr"))
      == std::vector<std::string>{"textures/crypt/stone"});

    // 2. Extension decl name (.tga) splits to folder "crypt", name "stone" (not "stonetga")
    const auto extMtr = matDir / "legacy_ext.mtr";
    {
      auto out = std::ofstream{extMtr, std::ios::binary};
      out << "textures/crypt/stone.tga\n"
          << "{\n"
          << "  basecolormap \"textures/crypt/stone\"\n"
          << "}\n";
    }

    const auto loadExt =
      loadAssembledMaterialFromMtr(modDir.path, extMtr, "textures/crypt/stone");
    REQUIRE(loadExt.is_success());
    CHECK(loadExt.value().spec.folder == "crypt");
    CHECK(loadExt.value().spec.name == "stone");
    CHECK(loadExt.value().images.hasSlot(MaterialComponentSlot::BaseColor));
  }
}

TEST_CASE("MaterialAssembler.loadFromBaseMtrFallsBackToMtrRootForImages")
{
  auto rootDir = TempDirGuard{"mod_fallback"};
  const auto baseRoot = rootDir.path / "base";
  const auto modRoot = rootDir.path / "mymod";
  std::filesystem::create_directories(baseRoot / "materials");
  std::filesystem::create_directories(modRoot / "materials");

  auto spec = MaterialAssemblerSpec{};
  spec.name = "cliff_a";
  spec.folder = "rock";
  spec.workflow = MaterialWorkflowMode::PbrRmao;

  auto images = MaterialAssemblerImages{};
  images.setSlotImage(MaterialComponentSlot::BaseColor, makeSolid(4, 4, 80, 90, 100));

  const auto saveRes = saveAssembledMaterial(baseRoot, spec, images, "rock.mtr");
  REQUIRE(saveRes.is_success());
  const auto baseMtrPath = saveRes.value().mtrPath;
  const auto baseTexPath = baseRoot / "textures" / "rock" / "cliff_a.png";
  REQUIRE(std::filesystem::is_regular_file(baseTexPath));

  // Loading base/materials/rock.mtr while modRoot is mymod/ falls back to base/ for images
  const auto fallbackLoad =
    loadAssembledMaterialFromMtr(modRoot, baseMtrPath, "textures/rock/cliff_a");
  REQUIRE(fallbackLoad.is_success());
  CHECK(fallbackLoad.value().images.hasSlot(MaterialComponentSlot::BaseColor));
  CHECK(
    fallbackLoad.value().spec.sourcePaths[static_cast<size_t>(
      MaterialComponentSlot::BaseColor)]
    == baseTexPath);

  // If mymod/ overrides the texture, modRoot still wins over the fallback root
  const auto modTexPath = modRoot / "textures" / "rock" / "cliff_a.png";
  std::filesystem::create_directories(modTexPath.parent_path());
  REQUIRE(img::savePng(makeSolid(4, 4, 200, 10, 10), modTexPath).is_success());

  const auto overrideLoad =
    loadAssembledMaterialFromMtr(modRoot, baseMtrPath, "textures/rock/cliff_a");
  REQUIRE(overrideLoad.is_success());
  CHECK(overrideLoad.value().images.hasSlot(MaterialComponentSlot::BaseColor));
  CHECK(
    overrideLoad.value().spec.sourcePaths[static_cast<size_t>(
      MaterialComponentSlot::BaseColor)]
    == modTexPath);
}

} // namespace tb::mdl
