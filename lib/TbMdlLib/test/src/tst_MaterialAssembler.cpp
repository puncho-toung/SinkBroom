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
#include <string>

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
  }
}

} // namespace tb::mdl
