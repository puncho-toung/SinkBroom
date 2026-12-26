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

#include "img/DecodeImage.h"
#include "img/ImageFilters.h"
#include "img/SaveImage.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace tb::img
{
namespace
{

Image makeSolidImage(
  const size_t w,
  const size_t h,
  const unsigned char r,
  const unsigned char g,
  const unsigned char b,
  const unsigned char a = 255)
{
  auto img = Image{};
  img.width = w;
  img.height = h;
  img.alphaDomain = a == 255 ? ImageAlphaDomain::Opaque : ImageAlphaDomain::Graduated;
  img.pixels.resize(w * h * 4);
  for (size_t i = 0; i < w * h; ++i)
  {
    img.pixels[i * 4 + 0] = r;
    img.pixels[i * 4 + 1] = g;
    img.pixels[i * 4 + 2] = b;
    img.pixels[i * 4 + 3] = a;
  }
  return img;
}

} // namespace

TEST_CASE("ImageFilters.identityAndColorTransforms")
{
  const auto src = makeSolidImage(4, 4, 200, 100, 50, 180);

  SECTION("identity params leave pixels bit-for-bit identical")
  {
    const auto params = ImageFilterParams{};
    CHECK(params.isIdentity());
    const auto out = applyImageFilters(src, params, false);
    CHECK(out == src);
  }

  SECTION("saturation=0 converts RGB to Rec.709 luma and preserves alpha")
  {
    auto params = ImageFilterParams{};
    params.saturation = 0.0f;
    const auto out = applyImageFilters(src, params, false);
    const int expectedLuma = static_cast<int>(std::lround(
      0.2126 * 200.0 + 0.7152 * 100.0 + 0.0722 * 50.0));
    CHECK(std::abs(static_cast<int>(out.pixels[0]) - expectedLuma) <= 1);
    CHECK(out.pixels[0] == out.pixels[1]);
    CHECK(out.pixels[1] == out.pixels[2]);
    CHECK(out.pixels[3] == 180);
  }

  SECTION("brightness, tint, levels, gamma, and curve modify RGB predictably")
  {
    auto params = ImageFilterParams{};
    params.brightness = 0.1f;
    params.tintR = 0.5f;
    params.gamma = 2.0f;
    const auto out = applyImageFilters(makeSolidImage(2, 2, 128, 128, 128, 255), params, false);
    // Gamma 2 brightens midtones, +0.1 brightness pushes higher, tintR halves red
    CHECK(out.pixels[1] > 180);
    CHECK(out.pixels[0] < out.pixels[1]);
    CHECK(out.pixels[3] == 255);
  }

  SECTION("tone curve LUT is monotonic and hits control points")
  {
    const auto lut = buildToneCurveLut({{0.0f, 0.0f}, {0.5f, 0.75f}, {1.0f, 1.0f}});
    CHECK(lut[0] == Catch::Approx(0.0f).margin(1e-4f));
    CHECK(lut[128] == Catch::Approx(0.75f).margin(0.02f));
    CHECK(lut[255] == Catch::Approx(1.0f).margin(1e-4f));
    for (size_t i = 1; i < 256; ++i)
    {
      CHECK(lut[i] >= lut[i - 1] - 1e-4f);
    }
  }

  SECTION("diagonal curves with inset or single endpoints are not treated as identity")
  {
    auto identityParams = ImageFilterParams{};
    identityParams.curve = {{0.0f, 0.0f}, {0.5f, 0.5f}, {1.0f, 1.0f}};
    CHECK(identityParams.isIdentity());

    auto singlePtParams = ImageFilterParams{};
    singlePtParams.curve = {{0.5f, 0.5f}};
    CHECK_FALSE(singlePtParams.isIdentity());
    const auto flatOut = applyImageFilters(makeSolidImage(2, 2, 0, 128, 255, 255), singlePtParams, false);
    CHECK(std::abs(static_cast<int>(flatOut.pixels[0]) - 128) <= 1);
    CHECK(std::abs(static_cast<int>(flatOut.pixels[1]) - 128) <= 1);
    CHECK(std::abs(static_cast<int>(flatOut.pixels[2]) - 128) <= 1);

    auto clampParams = ImageFilterParams{};
    clampParams.curve = {{0.25f, 0.25f}, {0.75f, 0.75f}};
    CHECK_FALSE(clampParams.isIdentity());
    const auto clampedOut = applyImageFilters(makeSolidImage(2, 2, 0, 128, 255, 255), clampParams, false);
    CHECK(std::abs(static_cast<int>(clampedOut.pixels[0]) - 64) <= 1);
    CHECK(std::abs(static_cast<int>(clampedOut.pixels[1]) - 128) <= 1);
    CHECK(std::abs(static_cast<int>(clampedOut.pixels[2]) - 191) <= 1);
  }
}

TEST_CASE("ImageFilters.normalMapRenormalization")
{
  // Tilted normal (0.5, 0.25, ~0.829) encoded to RGBA8
  const unsigned char r = static_cast<unsigned char>(std::lround((0.5f * 0.5f + 0.5f) * 255.0f));
  const unsigned char g = static_cast<unsigned char>(std::lround((0.25f * 0.5f + 0.5f) * 255.0f));
  const unsigned char b = static_cast<unsigned char>(std::lround((0.829f * 0.5f + 0.5f) * 255.0f));
  const auto src = makeSolidImage(2, 2, r, g, b, 255);

  auto params = ImageFilterParams{};
  params.contrast = 2.0f; // amplify XY strength
  params.invertGreen = true;

  const auto out = applyImageFilters(src, params, true);
  const float nx = (static_cast<float>(out.pixels[0]) / 255.0f) * 2.0f - 1.0f;
  const float ny = (static_cast<float>(out.pixels[1]) / 255.0f) * 2.0f - 1.0f;
  const float nz = (static_cast<float>(out.pixels[2]) / 255.0f) * 2.0f - 1.0f;
  const float len = std::sqrt(nx * nx + ny * ny + nz * nz);

  CHECK(len == Catch::Approx(1.0f).margin(0.02f));
  CHECK(nx > 0.6f);
  CHECK(ny < -0.25f); // inverted green
  CHECK(nz > 0.0f);
}

TEST_CASE("ImageFilters.packRmaoAndAlphaToggleAndResize")
{
  const auto rough = makeSolidImage(8, 8, 160, 160, 160);
  const auto metal = makeSolidImage(4, 4, 240, 240, 240);
  const auto ao = makeSolidImage(8, 4, 200, 200, 200);
  const auto disp = makeSolidImage(4, 8, 90, 90, 90);

  SECTION("unchecked displacement alpha produces opaque _rmao with A=255")
  {
    const auto rmao = packRmaoImage(&rough, &metal, &ao, &disp, false);
    CHECK(rmao.width == 8u);
    CHECK(rmao.height == 8u);
    CHECK(rmao.alphaDomain == ImageAlphaDomain::Opaque);
    CHECK(rmao.pixels[0] == 160);
    CHECK(rmao.pixels[1] == 240);
    CHECK(rmao.pixels[2] == 200);
    CHECK(rmao.pixels[3] == 255);
  }

  SECTION("checked displacement alpha writes displacement into A for _rmaod")
  {
    const auto rmaod = packRmaoImage(&rough, &metal, &ao, &disp, true);
    CHECK(rmaod.width == 8u);
    CHECK(rmaod.height == 8u);
    CHECK(rmaod.alphaDomain == ImageAlphaDomain::Graduated);
    CHECK(rmaod.pixels[0] == 160);
    CHECK(rmaod.pixels[1] == 240);
    CHECK(rmaod.pixels[2] == 200);
    CHECK(rmaod.pixels[3] == 90);
  }

  SECTION("channel extraction produces opaque grayscale RGBA8")
  {
    const auto rmaod = packRmaoImage(&rough, &metal, &ao, &disp, true);
    const auto gChan = extractImageChannelGrayscale(rmaod, 1);
    CHECK(gChan.alphaDomain == ImageAlphaDomain::Opaque);
    CHECK(gChan.pixels[0] == 240);
    CHECK(gChan.pixels[1] == 240);
    CHECK(gChan.pixels[2] == 240);
    CHECK(gChan.pixels[3] == 255);
  }
}

TEST_CASE("ImageFilters.channelAdjustInPlace")
{
  auto img = Image{};
  img.width = 3;
  img.height = 1;
  img.pixels = {
    0,   50, 100, 150,
    128, 50, 100, 150,
    255, 50, 100, 150,
  };
  img.alphaDomain = ImageAlphaDomain::Graduated;

  SECTION("identity ChannelAdjustParams is a no-op")
  {
    const auto params = ChannelAdjustParams{};
    CHECK(params.isIdentity());
    auto copy = img;
    applyChannelAdjustInPlace(copy, 0, params);
    CHECK(copy.pixels == img.pixels);
  }

  SECTION("invert and output range only touch target channel")
  {
    auto params = ChannelAdjustParams{};
    params.invert = true;
    params.outputMin = 0.2f;
    params.outputMax = 0.8f;
    CHECK_FALSE(params.isIdentity());

    auto copy = img;
    applyChannelAdjustInPlace(copy, 0, params);

    // 0 -> inverted 1.0 -> 0.8 * 255 = 204
    CHECK(copy.pixels[0] == 204);
    // 128 -> ~0.502 -> inverted ~0.498 -> 0.2 + 0.498*0.6 = 0.4988 -> 127
    CHECK(copy.pixels[4] == 127);
    // 255 -> inverted 0.0 -> 0.2 * 255 = 51
    CHECK(copy.pixels[8] == 51);

    // Sibling G, B, A channels MUST be untouched
    for (size_t i = 0; i < 3; ++i)
    {
      CHECK(copy.pixels[i * 4 + 1] == 50);
      CHECK(copy.pixels[i * 4 + 2] == 100);
      CHECK(copy.pixels[i * 4 + 3] == 150);
    }
  }

  SECTION("constant override on alpha updates alphaDomain cleanly")
  {
    auto params = ChannelAdjustParams{};
    params.constant = 1.0f;
    auto copy = img;
    applyChannelAdjustInPlace(copy, 3, params);
    CHECK(copy.pixels[3] == 255);
    CHECK(copy.pixels[7] == 255);
    CHECK(copy.pixels[11] == 255);
    CHECK(copy.alphaDomain == ImageAlphaDomain::Opaque);
    // R channel untouched
    CHECK(copy.pixels[0] == 0);
    CHECK(copy.pixels[4] == 128);
    CHECK(copy.pixels[8] == 255);
  }

  SECTION("NaN and Inf parameters do not cause UB or out-of-bounds LUT reads")
  {
    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const float infVal = std::numeric_limits<float>::infinity();

    auto ch = ChannelAdjustParams{};
    ch.levelsBlack = nanVal;
    ch.levelsWhite = nanVal;
    ch.gamma = nanVal;
    ch.brightness = infVal;
    ch.contrast = nanVal;
    ch.outputMin = nanVal;
    ch.outputMax = nanVal;
    ch.curve = {{nanVal, 0.5f}, {0.0f, 0.0f}, {0.5f, infVal}, {1.0f, 1.0f}};
    const auto lut = buildChannelAdjustLut(ch);
    CHECK(lut[0] <= 255);
    CHECK(lut[255] <= 255);

    auto chConst = ChannelAdjustParams{};
    chConst.constant = nanVal;
    const auto lutConst = buildChannelAdjustLut(chConst);
    CHECK(lutConst[0] == 0);

    auto filt = ImageFilterParams{};
    filt.levelsBlack = nanVal;
    filt.levelsWhite = nanVal;
    filt.gamma = nanVal;
    filt.brightness = nanVal;
    filt.contrast = nanVal;
    filt.saturation = nanVal;
    filt.tintR = nanVal;
    filt.tintG = infVal;
    filt.tintB = -infVal;
    filt.curve = {{nanVal, nanVal}, {0.0f, 0.0f}, {1.0f, 1.0f}};
    const auto out = applyImageFilters(img, filt, false);
    REQUIRE(out.pixels.size() == img.pixels.size());
  }

  SECTION("outputMin > outputMax clamps flat to outputMin without inverting polarity")
  {
    auto params = ChannelAdjustParams{};
    params.outputMin = 0.75f;
    params.outputMax = 0.25f;
    const auto lut = buildChannelAdjustLut(params);
    const unsigned char expected = static_cast<unsigned char>(std::lround(0.75f * 255.0f));
    CHECK(lut[0] == expected);
    CHECK(lut[128] == expected);
    CHECK(lut[255] == expected);
  }

  SECTION("packRmaoImage matching-size zero-copy path matches resized path")
  {
    const auto r = makeSolidImage(4, 4, 180, 180, 180);
    const auto m = makeSolidImage(4, 4, 20, 20, 20);
    const auto a = makeSolidImage(4, 4, 240, 240, 240);
    const auto d = makeSolidImage(4, 4, 90, 90, 90);
    const auto same = packRmaoImage(&r, &m, &a, &d, true);

    const auto rSmall = makeSolidImage(2, 2, 180, 180, 180);
    const auto resized = packRmaoImage(&rSmall, &m, &a, &d, true);
    CHECK(same.width == 4u);
    CHECK(same.height == 4u);
    CHECK(same.pixels == resized.pixels);
  }
}

TEST_CASE("ImageFilters.blurAndUnsharpMask")
{
  // Build a 16x16 step edge image: left half = 60, right half = 200 (A=255)
  auto stepImg = Image{};
  stepImg.width = 16;
  stepImg.height = 16;
  stepImg.alphaDomain = ImageAlphaDomain::Opaque;
  stepImg.pixels.resize(16 * 16 * 4);
  for (size_t y = 0; y < 16; ++y)
  {
    for (size_t x = 0; x < 16; ++x)
    {
      const unsigned char v = (x < 8) ? 60u : 200u;
      const size_t o = (y * 16 + x) * 4;
      stepImg.pixels[o + 0] = v;
      stepImg.pixels[o + 1] = v;
      stepImg.pixels[o + 2] = v;
      stepImg.pixels[o + 3] = 255u;
    }
  }

  const auto pxR = [](const Image& im, const size_t x, const size_t y) -> int {
    return static_cast<int>(im.pixels[(y * im.width + x) * 4]);
  };

  SECTION("blurSharpen == 0 is identity regardless of blurRadius or invertUnsharpMask")
  {
    auto p = ImageFilterParams{};
    p.blurSharpen = 0.0f;
    p.blurRadius = 8.0f;
    p.invertUnsharpMask = true;
    CHECK(p.isIdentity());
    CHECK(applyImageFilters(stepImg, p, false).pixels == stepImg.pixels);

    auto ch = ChannelAdjustParams{};
    ch.blurSharpen = 0.0f;
    ch.blurRadius = 8.0f;
    ch.invertUnsharpMask = true;
    CHECK(ch.isIdentity());
  }

  SECTION("negative blurSharpen blurs step edge and preserves flat DC images")
  {
    auto p = ImageFilterParams{};
    p.blurSharpen = -1.0f;
    p.blurRadius = 2.0f;
    CHECK_FALSE(p.isIdentity());

    const auto blurred = applyImageFilters(stepImg, p, false);
    // Edge contrast at x=7 vs x=8 must decrease significantly compared to original (200 - 60 = 140)
    const int origContrast = pxR(stepImg, 8, 8) - pxR(stepImg, 7, 8);
    const int blurContrast = pxR(blurred, 8, 8) - pxR(blurred, 7, 8);
    CHECK(blurContrast < origContrast);
    CHECK(pxR(blurred, 7, 8) > 60);
    CHECK(pxR(blurred, 8, 8) < 200);

    // Larger radius blurs even further out from the edge
    p.blurRadius = 6.0f;
    const auto widerBlur = applyImageFilters(stepImg, p, false);
    CHECK((pxR(widerBlur, 8, 8) - pxR(widerBlur, 7, 8)) < blurContrast);

    // Flat solid image preserves exact DC value
    const auto flat = makeSolidImage(16, 16, 123, 77, 211, 180);
    const auto flatBlurred = applyImageFilters(flat, p, false);
    CHECK(flatBlurred.pixels == flat.pixels);
  }

  SECTION("positive blurSharpen sharpens and invertUnsharpMask inverts the high-pass detail")
  {
    // Start from a mildly blurred ramp so sharpening can push contrast higher without clipping immediately
    auto preBlur = ImageFilterParams{};
    preBlur.blurSharpen = -1.0f;
    preBlur.blurRadius = 2.0f;
    const auto soft = applyImageFilters(stepImg, preBlur, false);
    const int softContrast = pxR(soft, 8, 8) - pxR(soft, 7, 8);

    auto sharpen = ImageFilterParams{};
    sharpen.blurSharpen = 1.25f;
    sharpen.blurRadius = 2.0f;
    sharpen.invertUnsharpMask = false;
    const auto sharp = applyImageFilters(soft, sharpen, false);
    const int sharpContrast = pxR(sharp, 8, 8) - pxR(sharp, 7, 8);
    CHECK(sharpContrast > softContrast);

    auto invSharpen = sharpen;
    invSharpen.invertUnsharpMask = true;
    const auto invOut = applyImageFilters(soft, invSharpen, false);
    const int invContrast = pxR(invOut, 8, 8) - pxR(invOut, 7, 8);
    CHECK(invContrast < softContrast);
  }

  SECTION("normal map blur/sharpen maintains unit-length tangent normals")
  {
    auto norm = Image{};
    norm.width = 16;
    norm.height = 16;
    norm.alphaDomain = ImageAlphaDomain::Opaque;
    norm.pixels.resize(16 * 16 * 4);
    for (size_t y = 0; y < 16; ++y)
    {
      for (size_t x = 0; x < 16; ++x)
      {
        const size_t o = (y * 16 + x) * 4;
        // Left half tilted -X, right half tilted +X
        norm.pixels[o + 0] = (x < 8) ? 64u : 192u;
        norm.pixels[o + 1] = 128u;
        norm.pixels[o + 2] = 240u;
        norm.pixels[o + 3] = 255u;
      }
    }

    auto p = ImageFilterParams{};
    p.blurSharpen = 1.0f;
    p.blurRadius = 2.0f;
    const auto out = applyImageFilters(norm, p, true);
    for (size_t i = 0; i < 16 * 16; ++i)
    {
      const size_t o = i * 4;
      const float nx = static_cast<float>(out.pixels[o + 0]) / 255.0f * 2.0f - 1.0f;
      const float ny = static_cast<float>(out.pixels[o + 1]) / 255.0f * 2.0f - 1.0f;
      const float nz = static_cast<float>(out.pixels[o + 2]) / 255.0f * 2.0f - 1.0f;
      const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
      CHECK(len == Catch::Approx(1.0f).margin(0.03f));
      CHECK(nz > 0.0f);
    }
  }

  SECTION("ChannelAdjustParams blur/sharpen modifies only target channel and handles NaN safely")
  {
    auto rmao = stepImg;
    for (size_t i = 0; i < 16 * 16; ++i)
    {
      rmao.pixels[i * 4 + 1] = 42u;
      rmao.pixels[i * 4 + 2] = 199u;
      rmao.pixels[i * 4 + 3] = 128u;
    }

    auto ch = ChannelAdjustParams{};
    ch.blurSharpen = -1.0f;
    ch.blurRadius = 2.0f;
    applyChannelAdjustInPlace(rmao, 0u, ch);
    CHECK(pxR(rmao, 7, 8) > 60);
    CHECK(pxR(rmao, 8, 8) < 200);
    for (size_t i = 0; i < 16 * 16; ++i)
    {
      CHECK(rmao.pixels[i * 4 + 1] == 42u);
      CHECK(rmao.pixels[i * 4 + 2] == 199u);
      CHECK(rmao.pixels[i * 4 + 3] == 128u);
    }

    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    auto bad = ChannelAdjustParams{};
    bad.blurSharpen = nanVal;
    bad.blurRadius = nanVal;
    auto safeCopy = rmao;
    applyChannelAdjustInPlace(safeCopy, 0u, bad);
    CHECK(safeCopy.pixels == rmao.pixels);
  }

  SECTION("[P1-Img] fused saturation==1.0 LUT parity & row-major vertical blur on thin/1x1 images")
  {
    // Build a 4x512 gradient image covering all 256 byte values and non-uniform alpha
    auto thin = Image{};
    thin.width = 4;
    thin.height = 512;
    thin.alphaDomain = ImageAlphaDomain::Graduated;
    thin.pixels.resize(4 * 512 * 4);
    for (size_t y = 0; y < 512; ++y)
    {
      for (size_t x = 0; x < 4; ++x)
      {
        const size_t o = (y * 4 + x) * 4;
        thin.pixels[o + 0] = static_cast<unsigned char>((y + x * 17) & 255);
        thin.pixels[o + 1] = static_cast<unsigned char>((255 - (y & 255)));
        thin.pixels[o + 2] = static_cast<unsigned char>(((y * 3 + x * 41) & 255));
        thin.pixels[o + 3] = static_cast<unsigned char>((y & 1) ? 123 : 241);
      }
    }

    // Compare saturation == 1.0 (fused LUT path) vs saturation == 1.0002 (general path)
    auto pLut = ImageFilterParams{};
    pLut.brightness = 0.08f;
    pLut.contrast = 1.25f;
    pLut.gamma = 0.85f;
    pLut.tintR = 1.15f;
    pLut.tintG = 0.90f;
    pLut.tintB = 0.80f;
    pLut.invert = true;
    pLut.curve = {{0.0f, 0.05f}, {0.5f, 0.70f}, {1.0f, 0.95f}};
    pLut.saturation = 1.0f;

    auto pRef = pLut;
    pRef.saturation = 1.0002f; // just above Epsilon so general path executes

    const auto outLut = applyImageFilters(thin, pLut, false);
    const auto outRef = applyImageFilters(thin, pRef, false);
    REQUIRE(outLut.pixels.size() == outRef.pixels.size());
    for (size_t i = 0; i < 4 * 512; ++i)
    {
      const size_t o = i * 4;
      CHECK(std::abs(int(outLut.pixels[o + 0]) - int(outRef.pixels[o + 0])) <= 1);
      CHECK(std::abs(int(outLut.pixels[o + 1]) - int(outRef.pixels[o + 1])) <= 1);
      CHECK(std::abs(int(outLut.pixels[o + 2]) - int(outRef.pixels[o + 2])) <= 1);
      CHECK(outLut.pixels[o + 3] == thin.pixels[o + 3]);
    }

    // Row-major vertical blur on 4x512 vertical step & 1x1 image
    auto vStep = Image{};
    vStep.width = 4;
    vStep.height = 512;
    vStep.alphaDomain = ImageAlphaDomain::Opaque;
    vStep.pixels.resize(4 * 512 * 4, 255u);
    for (size_t y = 0; y < 512; ++y)
    {
      const unsigned char v = (y < 256) ? 30u : 230u;
      for (size_t x = 0; x < 4; ++x)
      {
        const size_t o = (y * 4 + x) * 4;
        vStep.pixels[o + 0] = v;
        vStep.pixels[o + 1] = v;
        vStep.pixels[o + 2] = v;
      }
    }
    auto pBlur = ImageFilterParams{};
    pBlur.blurSharpen = -1.0f;
    pBlur.blurRadius = 6.0f;
    const auto vBlurred = applyImageFilters(vStep, pBlur, false);
    // Smooth transition across y=255..256, identical across all 4 columns, flat at far ends
    CHECK(vBlurred.pixels[(0 * 4 + 0) * 4] == 30u);
    CHECK(vBlurred.pixels[(511 * 4 + 0) * 4] == 230u);
    CHECK(vBlurred.pixels[(255 * 4 + 0) * 4] > 70u);
    CHECK(vBlurred.pixels[(256 * 4 + 0) * 4] < 190u);
    for (size_t x = 1; x < 4; ++x)
    {
      CHECK(vBlurred.pixels[(255 * 4 + x) * 4] == vBlurred.pixels[(255 * 4 + 0) * 4]);
    }

    // 1x1 image remains unchanged under blur
    const auto onePx = makeSolidImage(1, 1, 77, 88, 99, 200);
    const auto oneOut = applyImageFilters(onePx, pBlur, false);
    CHECK(oneOut.pixels == onePx.pixels);
  }

  SECTION("[P12-SaveImage] zero-copy savePng round-trips non-power-of-2 RGBA8 byte-for-byte")
  {
    auto src = Image{};
    src.width = 17;
    src.height = 13;
    src.alphaDomain = ImageAlphaDomain::Graduated;
    src.pixels.resize(17 * 13 * 4);
    for (size_t y = 0; y < 13; ++y)
    {
      for (size_t x = 0; x < 17; ++x)
      {
        const size_t o = (y * 17 + x) * 4;
        src.pixels[o + 0] = static_cast<unsigned char>((x * 13 + y * 5) & 255);
        src.pixels[o + 1] = static_cast<unsigned char>((y * 19 + x * 3) & 255);
        src.pixels[o + 2] = static_cast<unsigned char>((255 - x * 11) & 255);
        src.pixels[o + 3] = static_cast<unsigned char>(((x + y) % 2 == 0) ? 255 : 117);
      }
    }

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto pngPath =
      std::filesystem::temp_directory_path() / ("tb_savepng_rt_" + std::to_string(stamp) + ".png");
    REQUIRE(savePng(src, pngPath).is_success());

    auto in = std::ifstream{pngPath, std::ios::binary};
    REQUIRE(in.is_open());
    const auto bytes = std::vector<unsigned char>{
      std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    in.close();
    auto ec = std::error_code{};
    std::filesystem::remove(pngPath, ec);

    const auto dec = decodeImage(bytes.data(), bytes.size());
    REQUIRE(dec.is_success());
    CHECK(dec.value().width == 17u);
    CHECK(dec.value().height == 13u);
    CHECK(dec.value().alphaDomain == ImageAlphaDomain::Graduated);
    CHECK(dec.value().pixels == src.pixels);
  }
}

TEST_CASE("ImageFilters.resizeImageArea")
{
  SECTION("4x4 high-frequency checkerboard downscaled to 1x1 averages cleanly in linear and sRGB")
  {
    auto checker = Image{};
    checker.width = 4u;
    checker.height = 4u;
    checker.alphaDomain = ImageAlphaDomain::Graduated;
    checker.pixels.resize(4u * 4u * 4u);
    for (size_t y = 0; y < 4u; ++y)
    {
      for (size_t x = 0; x < 4u; ++x)
      {
        const unsigned char v = ((x + y) % 2u == 0u) ? 0u : 255u;
        const size_t o = (y * 4u + x) * 4u;
        checker.pixels[o + 0] = v;
        checker.pixels[o + 1] = v;
        checker.pixels[o + 2] = v;
        checker.pixels[o + 3] = v;
      }
    }

    const auto lin = resizeImageArea(checker, 1u, 1u, /*isNormalMap=*/false, /*isSrgb=*/false);
    REQUIRE(lin.width == 1u);
    REQUIRE(lin.height == 1u);
    REQUIRE(lin.pixels.size() == 4u);
    CHECK(lin.alphaDomain == ImageAlphaDomain::Graduated);
    CHECK(std::abs(static_cast<int>(lin.pixels[0]) - 128) <= 1);
    CHECK(std::abs(static_cast<int>(lin.pixels[1]) - 128) <= 1);
    CHECK(std::abs(static_cast<int>(lin.pixels[2]) - 128) <= 1);
    CHECK(std::abs(static_cast<int>(lin.pixels[3]) - 128) <= 1);

    const auto srgb = resizeImageArea(checker, 1u, 1u, /*isNormalMap=*/false, /*isSrgb=*/true);
    REQUIRE(srgb.width == 1u);
    REQUIRE(srgb.height == 1u);
    REQUIRE(srgb.pixels.size() == 4u);
    CHECK(srgb.alphaDomain == ImageAlphaDomain::Graduated);
    // 50% linear light encodes to ~188 in IEC 61966-2-1 sRGB; alpha remains linear (~128)
    CHECK(std::abs(static_cast<int>(srgb.pixels[0]) - 188) <= 1);
    CHECK(std::abs(static_cast<int>(srgb.pixels[1]) - 188) <= 1);
    CHECK(std::abs(static_cast<int>(srgb.pixels[2]) - 188) <= 1);
    CHECK(std::abs(static_cast<int>(srgb.pixels[3]) - 128) <= 1);
  }

  SECTION("normal map downscaling and upscaling preserve unit-length tangent normals")
  {
    auto norm = Image{};
    norm.width = 8u;
    norm.height = 8u;
    norm.alphaDomain = ImageAlphaDomain::Opaque;
    norm.pixels.resize(8u * 8u * 4u);
    for (size_t y = 0; y < 8u; ++y)
    {
      for (size_t x = 0; x < 8u; ++x)
      {
        const size_t o = (y * 8u + x) * 4u;
        // Alternate tilted +X and tilted +Y normals so raw linear average has |N| < 1
        if ((x + y) % 2u == 0u)
        {
          norm.pixels[o + 0] = 230u;
          norm.pixels[o + 1] = 128u;
          norm.pixels[o + 2] = 204u;
        }
        else
        {
          norm.pixels[o + 0] = 128u;
          norm.pixels[o + 1] = 230u;
          norm.pixels[o + 2] = 204u;
        }
        norm.pixels[o + 3] = 255u;
      }
    }

    const auto down = resizeImageArea(norm, 3u, 3u, /*isNormalMap=*/true, /*isSrgb=*/false);
    REQUIRE(down.width == 3u);
    REQUIRE(down.height == 3u);
    CHECK(down.alphaDomain == ImageAlphaDomain::Opaque);
    for (size_t i = 0; i < 9u; ++i)
    {
      const size_t o = i * 4u;
      const float nx = static_cast<float>(down.pixels[o + 0]) / 255.0f * 2.0f - 1.0f;
      const float ny = static_cast<float>(down.pixels[o + 1]) / 255.0f * 2.0f - 1.0f;
      const float nz = static_cast<float>(down.pixels[o + 2]) / 255.0f * 2.0f - 1.0f;
      const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
      CHECK(len == Catch::Approx(1.0f).margin(0.02f));
      CHECK(nz > 0.0f);
    }

    // Degenerate cancelling normals sum to (0, 0, 0) and fall back to neutral (128, 128, 255)
    auto cancel = Image{};
    cancel.width = 2u;
    cancel.height = 1u;
    cancel.alphaDomain = ImageAlphaDomain::Opaque;
    cancel.pixels = {
      0u, 127u, 127u, 255u,
      255u, 128u, 128u, 255u,
    };
    const auto neutral = resizeImageArea(cancel, 1u, 1u, /*isNormalMap=*/true, /*isSrgb=*/false);
    REQUIRE(neutral.pixels.size() == 4u);
    CHECK(std::abs(static_cast<int>(neutral.pixels[0]) - 128) <= 1);
    CHECK(std::abs(static_cast<int>(neutral.pixels[1]) - 128) <= 1);
    CHECK(neutral.pixels[2] == 255u);

    // Upscaling path also renormalizes normals
    const auto up = resizeImageArea(norm, 12u, 12u, /*isNormalMap=*/true, /*isSrgb=*/false);
    REQUIRE(up.width == 12u);
    REQUIRE(up.height == 12u);
    for (size_t i = 0; i < 12u * 12u; ++i)
    {
      const size_t o = i * 4u;
      const float nx = static_cast<float>(up.pixels[o + 0]) / 255.0f * 2.0f - 1.0f;
      const float ny = static_cast<float>(up.pixels[o + 1]) / 255.0f * 2.0f - 1.0f;
      const float nz = static_cast<float>(up.pixels[o + 2]) / 255.0f * 2.0f - 1.0f;
      const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
      CHECK(len == Catch::Approx(1.0f).margin(0.02f));
    }
  }

  SECTION("non-power-of-two, mixed-axis scale, identity, and invalid inputs")
  {
    const auto solid = makeSolidImage(15u, 9u, 73u, 149u, 211u, 190u);
    const auto npot = resizeImageArea(solid, 5u, 4u, /*isNormalMap=*/false, /*isSrgb=*/false);
    REQUIRE(npot.width == 5u);
    REQUIRE(npot.height == 4u);
    CHECK(npot.alphaDomain == solid.alphaDomain);
    for (size_t i = 0; i < 5u * 4u; ++i)
    {
      const size_t o = i * 4u;
      CHECK(npot.pixels[o + 0] == 73u);
      CHECK(npot.pixels[o + 1] == 149u);
      CHECK(npot.pixels[o + 2] == 211u);
      CHECK(npot.pixels[o + 3] == 190u);
    }

    // Single-axis downscale + other-axis upscale (both orientations)
    const auto wideToTall = resizeImageArea(makeSolidImage(12u, 4u, 40u, 120u, 200u, 255u), 3u, 8u);
    REQUIRE(wideToTall.width == 3u);
    REQUIRE(wideToTall.height == 8u);
    CHECK(wideToTall.pixels[0] == 40u);
    CHECK(wideToTall.pixels[1] == 120u);
    CHECK(wideToTall.pixels[2] == 200u);

    const auto tallToWide = resizeImageArea(makeSolidImage(4u, 12u, 55u, 135u, 215u, 255u), 8u, 3u);
    REQUIRE(tallToWide.width == 8u);
    REQUIRE(tallToWide.height == 3u);
    CHECK(tallToWide.pixels[0] == 55u);
    CHECK(tallToWide.pixels[1] == 135u);
    CHECK(tallToWide.pixels[2] == 215u);

    // Identity size returns exact copy
    const auto same = resizeImageArea(solid, 15u, 9u);
    CHECK(same == solid);

    // Zero / invalid inputs return empty Image
    CHECK(resizeImageArea(solid, 0u, 4u).pixels.empty());
    CHECK(resizeImageArea(solid, 4u, 0u).pixels.empty());
    CHECK(resizeImageArea(Image{}, 4u, 4u).pixels.empty());
  }

  SECTION("sRGB upscaling interpolates in linear light rather than encoded sRGB")
  {
    // 2x1 black-to-white edge upscaled to 4x1:
    // Encoded bilinear midpoint (0.25/0.75 taps -> 64 and 191);
    // Linear-light sRGB midpoint lifts shadow tap (0.25 linear -> ~137 sRGB) and
    // highlight tap (0.75 linear -> ~224 sRGB).
    auto edge = Image{};
    edge.width = 2u;
    edge.height = 1u;
    edge.alphaDomain = ImageAlphaDomain::Opaque;
    edge.pixels = {0u, 0u, 0u, 255u, 255u, 255u, 255u, 255u};

    const auto upLinear = resizeImageArea(edge, 4u, 1u, /*isNormalMap=*/false, /*isSrgb=*/false);
    const auto upSrgb = resizeImageArea(edge, 4u, 1u, /*isNormalMap=*/false, /*isSrgb=*/true);
    REQUIRE(upLinear.width == 4u);
    REQUIRE(upSrgb.width == 4u);
    // Interior pixels x=1 and x=2 are strictly brighter in linear-light sRGB upscaling
    CHECK(upSrgb.pixels[1 * 4 + 0] > upLinear.pixels[1 * 4 + 0] + 40);
    CHECK(upSrgb.pixels[2 * 4 + 0] > upLinear.pixels[2 * 4 + 0] + 20);
  }
}

} // namespace tb::img
