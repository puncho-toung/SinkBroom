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

#pragma once

#include "img/Image.h"

#include <array>
#include <cstddef>
#include <optional>
#include <vector>

namespace tb::img
{

struct CurvePoint
{
  float x = 0.0f;
  float y = 0.0f;

  bool operator==(const CurvePoint&) const = default;
};

struct ImageFilterParams
{
  float brightness = 0.0f;   // [-1.0, +1.0]
  float contrast = 1.0f;     // [0.0, 3.0] (normal map: XY strength)
  float saturation = 1.0f;   // [0.0, 2.0]
  float tintR = 1.0f;        // [0.0, 2.0]
  float tintG = 1.0f;        // [0.0, 2.0]
  float tintB = 1.0f;        // [0.0, 2.0]
  float levelsBlack = 0.0f;  // [0.0, 0.99]
  float levelsWhite = 1.0f;  // [0.01, 1.0]
  float gamma = 1.0f;        // [0.1, 4.0]
  std::vector<CurvePoint> curve = {{0.0f, 0.0f}, {1.0f, 1.0f}};
  bool invert = false;            // invert RGB (useful for glossiness -> roughness)
  bool invertGreen = false;       // flip green channel on normal maps (DX <-> GL)
  float blurSharpen = 0.0f;       // [-2.0, +2.0]: <0 blurs, 0 off, >0 sharpens (unsharp mask)
  float blurRadius = 2.0f;        // [0.5, 16.0] px Gaussian-equivalent blur radius
  bool invertUnsharpMask = false; // inverts high-pass unsharp mask detail when blurSharpen > 0

  bool isIdentity() const;
  bool operator==(const ImageFilterParams&) const = default;
};

struct ChannelAdjustParams
{
  float brightness = 0.0f;        // [-1.0, +1.0] direct component offset
  float contrast = 1.0f;          // [0.0, 3.0] around 0.5
  float levelsBlack = 0.0f;       // [0.0, 0.99] input low
  float levelsWhite = 1.0f;       // [0.01, 1.0] input high
  float gamma = 1.0f;             // [0.1, 4.0]
  float outputMin = 0.0f;         // [0.0, 1.0] output range min
  float outputMax = 1.0f;         // [0.0, 1.0] output range max
  std::vector<CurvePoint> curve = {{0.0f, 0.0f}, {1.0f, 1.0f}};
  bool invert = false;
  std::optional<float> constant;  // [0.0, 1.0] optional flat override
  float blurSharpen = 0.0f;       // [-2.0, +2.0]: <0 blurs, 0 off, >0 sharpens (unsharp mask)
  float blurRadius = 2.0f;        // [0.5, 16.0] px Gaussian-equivalent blur radius
  bool invertUnsharpMask = false; // inverts high-pass unsharp mask detail when blurSharpen > 0

  bool isIdentity() const;
  bool operator==(const ChannelAdjustParams&) const = default;
};

/**
 * Builds a 256-entry byte LUT for a single PBR scalar channel (Roughness, Metallic,
 * Ambient Occlusion, or Height/Displacement).
 */
std::array<unsigned char, 256> buildChannelAdjustLut(const ChannelAdjustParams& params);

/**
 * Applies `params` (point-wise LUT plus optional spatial blur/unsharp mask) strictly to
 * RGBA channel `channel` (0=R, 1=G, 2=B, 3=A) of `image` in-place without modifying any
 * sibling channel. Updates `alphaDomain` when `channel == 3`.
 */
void applyChannelAdjustInPlace(
  Image& image, size_t channel, const ChannelAdjustParams& params);

/**
 * Builds a 256-entry normalized [0, 1] tone curve lookup table using
 * Fritsch-Carlson monotonic cubic Hermite interpolation.
 */
std::array<float, 256> buildToneCurveLut(const std::vector<CurvePoint>& points);

/**
 * Applies per-component image filters (including optional blur/unsharp mask) to a
 * canonical RGBA8 image. When `isNormalMap` is true, adjusts tangent-space XY strength
 * via `contrast`, optionally flips Y via `invertGreen`, applies optional blur/unsharp
 * mask, and renormalizes every normal to unit length. Preserves alpha channel.
 */
Image applyImageFilters(
  const Image& source, const ImageFilterParams& params, bool isNormalMap = false);

/**
 * Resizes a canonical RGBA8 image to `targetWidth x targetHeight` using bilinear filtering.
 */
Image resizeImageBilinear(const Image& source, size_t targetWidth, size_t targetHeight);

/**
 * Resizes a canonical RGBA8 image to `targetWidth x targetHeight` using an anti-aliased
 * separable area/box filter when downscaling (or bilinear interpolation along any
 * upscaling axis).
 *
 * When `isSrgb` is true (and `isNormalMap` is false), RGB channels are converted to
 * linear light via IEC 61966-2-1 sRGB before filtering and encoded back to sRGB; alpha
 * remains linear.
 * When `isNormalMap` is true, RGB channels are unpacked to tangent-space `[-1, 1]`
 * vectors, filtered linearly, and renormalized to unit length before packing back to
 * `[0, 255]`; alpha is filtered linearly.
 */
Image resizeImageArea(
  const Image& source,
  size_t targetWidth,
  size_t targetHeight,
  bool isNormalMap = false,
  bool isSrgb = false);

/**
 * Extracts a single channel (`0=R, 1=G, 2=B, 3=A, -1=Rec.709 Luma`) into an opaque
 * grayscale RGBA8 image (R=G=B=value, A=255).
 */
Image extractImageChannelGrayscale(const Image& source, int channel);

/**
 * Packs Roughness (R), Metallic (G), Ambient Occlusion (B), and optionally
 * Height/Displacement (A) into a canonical RGBA8 RMAO / RMAOD image.
 *
 * Output dimensions are the maximum width and height across all provided non-null
 * active channels (or `fallbackSize x fallbackSize` if all inputs are null).
 * Any provided channel with differing dimensions is bilinearly resized to match.
 * When `includeDisplacementAlpha` is false, the displacement input is ignored and
 * alpha is filled with 255 (opaque `_rmao`).
 */
Image packRmaoImage(
  const Image* roughness,
  const Image* metallic,
  const Image* ao,
  const Image* displacement,
  bool includeDisplacementAlpha,
  unsigned char defaultRoughness = 204,
  unsigned char defaultMetallic = 0,
  unsigned char defaultAo = 255,
  unsigned char defaultDisplacement = 128,
  size_t fallbackSize = 64);

} // namespace tb::img
