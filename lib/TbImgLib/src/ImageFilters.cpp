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

#include "img/ImageFilters.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace tb::img
{
namespace
{

constexpr float Epsilon = 1e-4f;

inline float sanitizeClamp(
  const float v, const float lo, const float hi, const float fallback)
{
  return std::isnan(v) ? fallback : std::clamp(v, lo, hi);
}

inline float clamp01(const float v)
{
  return std::isnan(v) ? 0.0f : std::clamp(v, 0.0f, 1.0f);
}

inline unsigned char floatToByte(const float v)
{
  return static_cast<unsigned char>(std::lround(clamp01(v) * 255.0f));
}

inline float byteToFloat(const unsigned char b)
{
  return static_cast<float>(b) * (1.0f / 255.0f);
}

inline float rec709Luma(const float r, const float g, const float b)
{
  return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

inline float sampleLut(const std::array<float, 256>& lut, const float x)
{
  if (!std::isfinite(x))
  {
    return lut[0];
  }
  const float scaled = clamp01(x) * 255.0f;
  const auto idx0 = std::min<size_t>(static_cast<size_t>(std::floor(scaled)), 255u);
  const auto idx1 = std::min<size_t>(idx0 + 1u, 255u);
  const float frac = scaled - static_cast<float>(idx0);
  return lut[idx0] * (1.0f - frac) + lut[idx1] * frac;
}

bool isValidImage(const Image& image)
{
  return image.width > 0 && image.height > 0
         && image.pixels.size() >= image.width * image.height * 4;
}

ImageAlphaDomain classifyAlphaDomain(const std::vector<unsigned char>& pixels)
{
  bool allOpaque = true;
  bool anyIntermediate = false;
  for (size_t i = 3; i < pixels.size(); i += 4)
  {
    const unsigned char a = pixels[i];
    if (a != 255u)
    {
      allOpaque = false;
      if (a != 0u)
      {
        anyIntermediate = true;
        break;
      }
    }
  }
  if (allOpaque)
  {
    return ImageAlphaDomain::Opaque;
  }
  return anyIntermediate ? ImageAlphaDomain::Graduated : ImageAlphaDomain::Binary;
}

bool isIdentityCurve(const std::vector<CurvePoint>& curve)
{
  if (curve.empty())
  {
    return true;
  }
  if (curve.size() < 2u)
  {
    return false;
  }
  auto pts = std::vector<CurvePoint>{};
  pts.reserve(curve.size());
  for (const auto& pt : curve)
  {
    if (!std::isfinite(pt.x) || !std::isfinite(pt.y))
    {
      return false;
    }
    pts.push_back(CurvePoint{std::clamp(pt.x, 0.0f, 1.0f), std::clamp(pt.y, 0.0f, 1.0f)});
  }
  std::ranges::sort(pts, [](const CurvePoint& a, const CurvePoint& b) { return a.x < b.x; });
  if (pts.front().x > Epsilon || pts.back().x < 1.0f - Epsilon)
  {
    return false;
  }
  for (const auto& pt : pts)
  {
    if (std::abs(pt.x - pt.y) >= Epsilon)
    {
      return false;
    }
  }
  return true;
}

struct BlurScratch
{
  std::vector<float> blurred;
  std::vector<float> temp;
};

void boxBlur1DHorizontal(
  const std::vector<float>& src,
  std::vector<float>& dst,
  const size_t width,
  const size_t height,
  const double halfWidth)
{
  const int w = static_cast<int>(width);
  if (w <= 1 || halfWidth <= 1e-6)
  {
    std::copy_n(src.data(), width * height, dst.data());
    return;
  }

  const int k = static_cast<int>(std::floor(halfWidth));
  const double f = halfWidth - static_cast<double>(k);
  const double invNorm = 1.0 / (2.0 * halfWidth + 1.0);

  for (size_t y = 0; y < height; ++y)
  {
    const float* rowIn = src.data() + y * width;
    float* rowOut = dst.data() + y * width;

    double sum = 0.0;
    for (int d = -k; d <= k; ++d)
    {
      sum += static_cast<double>(rowIn[std::clamp(d, 0, w - 1)]);
    }

    for (int x = 0; x < w; ++x)
    {
      const int leftOuter = std::clamp(x - k - 1, 0, w - 1);
      const int rightOuter = std::clamp(x + k + 1, 0, w - 1);
      const double edge =
        f * (static_cast<double>(rowIn[leftOuter]) + static_cast<double>(rowIn[rightOuter]));
      rowOut[x] = static_cast<float>((sum + edge) * invNorm);

      sum += static_cast<double>(rowIn[rightOuter])
             - static_cast<double>(rowIn[std::clamp(x - k, 0, w - 1)]);
    }
  }
}

void boxBlur1DVertical(
  const std::vector<float>& src,
  std::vector<float>& dst,
  const size_t width,
  const size_t height,
  const double halfWidth)
{
  const int h = static_cast<int>(height);
  if (h <= 1 || halfWidth <= 1e-6)
  {
    std::copy_n(src.data(), width * height, dst.data());
    return;
  }

  const int k = static_cast<int>(std::floor(halfWidth));
  const double f = halfWidth - static_cast<double>(k);
  const double invNorm = 1.0 / (2.0 * halfWidth + 1.0);

  // Row-major strip-tiled vertical blur: eliminates power-of-2 column-stride cache-set
  // conflict thrashing on 4K/8K planes while preserving bit-exact IEEE-754 double sums.
  constexpr size_t TileW = 512u;
  auto runningSum = std::array<double, TileW>{};
  const float* const srcBase = src.data();
  float* const dstBase = dst.data();

  for (size_t x0 = 0; x0 < width; x0 += TileW)
  {
    const size_t tileLen = std::min(TileW, width - x0);
    std::fill_n(runningSum.data(), tileLen, 0.0);

    for (int d = -k; d <= k; ++d)
    {
      const float* const sRow =
        srcBase + static_cast<size_t>(std::clamp(d, 0, h - 1)) * width + x0;
      for (size_t i = 0; i < tileLen; ++i)
      {
        runningSum[i] += static_cast<double>(sRow[i]);
      }
    }

    for (int y = 0; y < h; ++y)
    {
      const float* const topRow =
        srcBase + static_cast<size_t>(std::clamp(y - k - 1, 0, h - 1)) * width + x0;
      const float* const botRow =
        srcBase + static_cast<size_t>(std::clamp(y + k + 1, 0, h - 1)) * width + x0;
      const float* const leaveRow =
        srcBase + static_cast<size_t>(std::clamp(y - k, 0, h - 1)) * width + x0;
      float* const outRow = dstBase + static_cast<size_t>(y) * width + x0;

      for (size_t i = 0; i < tileLen; ++i)
      {
        const double botVal = static_cast<double>(botRow[i]);
        const double edge = f * (static_cast<double>(topRow[i]) + botVal);
        outRow[i] = static_cast<float>((runningSum[i] + edge) * invNorm);
        runningSum[i] += botVal - static_cast<double>(leaveRow[i]);
      }
    }
  }
}

void blurSingleChannelFloat(
  std::vector<float>& buf,
  std::vector<float>& temp,
  const size_t width,
  const size_t height,
  const float sigmaRaw)
{
  const double sigma = static_cast<double>(sanitizeClamp(sigmaRaw, 0.5f, 32.0f, 2.0f));
  // 3-pass fractional box blur has variance ~ r(r+1) = sigma^2 => r = (-1 + sqrt(1 + 4*sigma^2)) / 2
  const double halfWidth = 0.5 * (-1.0 + std::sqrt(1.0 + 4.0 * sigma * sigma));
  if (halfWidth <= 1e-6 || (width <= 1u && height <= 1u))
  {
    return;
  }

  const size_t count = width * height;
  if (temp.size() < count)
  {
    temp.resize(count);
  }
  for (int pass = 0; pass < 3; ++pass)
  {
    boxBlur1DHorizontal(buf, temp, width, height, halfWidth);
    boxBlur1DVertical(temp, buf, width, height, halfWidth);
  }
}

void applyBlurUnsharpToChannel(
  std::vector<float>& buf,
  BlurScratch& scratch,
  const size_t width,
  const size_t height,
  const float blurSharpenRaw,
  const float blurRadiusRaw,
  const bool invertUnsharpMask)
{
  const float amount = sanitizeClamp(blurSharpenRaw, -2.0f, 2.0f, 0.0f);
  if (std::abs(amount) < Epsilon || width == 0u || height == 0u || buf.size() < width * height)
  {
    return;
  }

  const float radius = sanitizeClamp(blurRadiusRaw, 0.5f, 16.0f, 2.0f);
  const float effRadius = (amount < -1.0f) ? (radius * (-amount)) : radius;

  const size_t count = width * height;
  if (scratch.blurred.size() < count)
  {
    scratch.blurred.resize(count);
  }
  std::copy_n(buf.data(), count, scratch.blurred.data());
  blurSingleChannelFloat(scratch.blurred, scratch.temp, width, height, effRadius);

  if (amount < 0.0f)
  {
    const float mix = std::min(-amount, 1.0f);
    const float invMix = 1.0f - mix;
    for (size_t i = 0; i < count; ++i)
    {
      buf[i] = clamp01(buf[i] * invMix + scratch.blurred[i] * mix);
    }
  }
  else
  {
    const float signedAmount = invertUnsharpMask ? -amount : amount;
    for (size_t i = 0; i < count; ++i)
    {
      const float detail = buf[i] - scratch.blurred[i];
      buf[i] = clamp01(buf[i] + signedAmount * detail);
    }
  }
}

const std::array<float, 256>& srgbToLinearLut()
{
  static const auto lut = []() {
    auto table = std::array<float, 256>{};
    for (size_t i = 0; i < 256u; ++i)
    {
      const double s = static_cast<double>(i) / 255.0;
      const double lin =
        (s <= 0.04045) ? (s / 12.92) : std::pow((s + 0.055) / 1.055, 2.4);
      table[i] = static_cast<float>(lin);
    }
    return table;
  }();
  return lut;
}

inline float linearToSrgb(const float linear)
{
  const float c = clamp01(linear);
  if (c <= 0.0031308f)
  {
    return c * 12.92f;
  }
  return 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

struct AreaSpan
{
  size_t first = 0;
  size_t last = 0; // exclusive, always > first
  float firstWeight = 1.0f;
  float lastWeight = 0.0f;
  float invSum = 1.0f;
};

std::vector<AreaSpan> buildAreaSpans(const size_t srcLen, const size_t dstLen)
{
  auto spans = std::vector<AreaSpan>(dstLen);
  const double scale = static_cast<double>(srcLen) / static_cast<double>(dstLen);
  for (size_t d = 0; d < dstLen; ++d)
  {
    const double start = static_cast<double>(d) * scale;
    const double end = (d + 1u == dstLen)
                         ? static_cast<double>(srcLen)
                         : std::min(static_cast<double>(d + 1u) * scale, static_cast<double>(srcLen));
    const size_t first = std::min(static_cast<size_t>(std::floor(start)), srcLen - 1u);
    const size_t last = std::clamp(static_cast<size_t>(std::ceil(end)), first + 1u, srcLen);
    if (first + 1u == last)
    {
      const double w = std::max(end - start, 1e-9);
      spans[d] = AreaSpan{first, last, static_cast<float>(w), 0.0f, static_cast<float>(1.0 / w)};
    }
    else
    {
      const double wFirst = std::max(static_cast<double>(first + 1u) - start, 0.0);
      const double wLast = std::max(end - static_cast<double>(last - 1u), 0.0);
      const size_t midCount = (last - 1u) - (first + 1u);
      const double wSum = wFirst + static_cast<double>(midCount) + wLast;
      spans[d] = AreaSpan{
        first,
        last,
        static_cast<float>(wFirst),
        static_cast<float>(wLast),
        wSum > 0.0 ? static_cast<float>(1.0 / wSum) : 1.0f};
    }
  }
  return spans;
}

struct BilinearTap
{
  size_t i0 = 0;
  size_t i1 = 0;
  float w0 = 1.0f;
  float w1 = 0.0f;
};

std::vector<BilinearTap> buildBilinearTaps(const size_t srcLen, const size_t dstLen)
{
  auto taps = std::vector<BilinearTap>(dstLen);
  const float scale = static_cast<float>(srcLen) / static_cast<float>(dstLen);
  const size_t maxIdx = srcLen - 1u;
  for (size_t d = 0; d < dstLen; ++d)
  {
    const float s = std::clamp(
      (static_cast<float>(d) + 0.5f) * scale - 0.5f, 0.0f, static_cast<float>(maxIdx));
    const auto i0 = static_cast<size_t>(std::floor(s));
    const auto i1 = std::min(i0 + 1u, maxIdx);
    const float w1 = s - static_cast<float>(i0);
    taps[d] = BilinearTap{i0, i1, 1.0f - w1, w1};
  }
  return taps;
}

} // namespace

bool ImageFilterParams::isIdentity() const
{
  return std::abs(brightness) < Epsilon && std::abs(contrast - 1.0f) < Epsilon
         && std::abs(saturation - 1.0f) < Epsilon && std::abs(tintR - 1.0f) < Epsilon
         && std::abs(tintG - 1.0f) < Epsilon && std::abs(tintB - 1.0f) < Epsilon
         && std::abs(levelsBlack) < Epsilon && std::abs(levelsWhite - 1.0f) < Epsilon
         && std::abs(gamma - 1.0f) < Epsilon && !invert && !invertGreen
         && std::abs(blurSharpen) < Epsilon && isIdentityCurve(curve);
}

bool ChannelAdjustParams::isIdentity() const
{
  return !constant.has_value() && std::abs(brightness) < Epsilon
         && std::abs(contrast - 1.0f) < Epsilon && std::abs(levelsBlack) < Epsilon
         && std::abs(levelsWhite - 1.0f) < Epsilon && std::abs(gamma - 1.0f) < Epsilon
         && std::abs(outputMin) < Epsilon && std::abs(outputMax - 1.0f) < Epsilon
         && !invert && std::abs(blurSharpen) < Epsilon && isIdentityCurve(curve);
}

std::array<unsigned char, 256> buildChannelAdjustLut(const ChannelAdjustParams& params)
{
  auto lut = std::array<unsigned char, 256>{};
  if (params.constant.has_value())
  {
    lut.fill(floatToByte(sanitizeClamp(*params.constant, 0.0f, 1.0f, 0.0f)));
    return lut;
  }

  const float black = sanitizeClamp(params.levelsBlack, 0.0f, 0.99f, 0.0f);
  const float white = sanitizeClamp(params.levelsWhite, black + 0.01f, 1.0f, 1.0f);
  const float invRange = 1.0f / (white - black);
  const float invGamma = 1.0f / sanitizeClamp(params.gamma, 0.1f, 4.0f, 1.0f);
  const float brightness = sanitizeClamp(params.brightness, -1.0f, 1.0f, 0.0f);
  const float contrast = sanitizeClamp(params.contrast, 0.0f, 3.0f, 1.0f);
  const float outMin = sanitizeClamp(params.outputMin, 0.0f, 1.0f, 0.0f);
  const float outMax = std::max(outMin, sanitizeClamp(params.outputMax, 0.0f, 1.0f, 1.0f));
  const bool applyCurve = !isIdentityCurve(params.curve);
  const auto curveLut =
    applyCurve ? buildToneCurveLut(params.curve) : std::array<float, 256>{};

  for (size_t i = 0; i < 256; ++i)
  {
    float v = static_cast<float>(i) / 255.0f;
    v = clamp01((v - black) * invRange);
    if (std::abs(invGamma - 1.0f) > Epsilon)
    {
      v = std::pow(v, invGamma);
    }
    v = clamp01((v - 0.5f) * contrast + 0.5f + brightness);
    if (applyCurve)
    {
      v = sampleLut(curveLut, v);
    }
    if (params.invert)
    {
      v = 1.0f - v;
    }
    v = outMin + v * (outMax - outMin);
    lut[i] = floatToByte(v);
  }
  return lut;
}

void applyChannelAdjustInPlace(
  Image& image, const size_t channel, const ChannelAdjustParams& params)
{
  if (channel >= 4u || !isValidImage(image) || params.isIdentity())
  {
    return;
  }

  const auto lut = buildChannelAdjustLut(params);
  const size_t pixelCount = image.width * image.height;
  const size_t byteEnd = pixelCount * 4u;
  for (size_t o = channel; o < byteEnd; o += 4u)
  {
    image.pixels[o] = lut[image.pixels[o]];
  }

  const float blurSharpen = sanitizeClamp(params.blurSharpen, -2.0f, 2.0f, 0.0f);
  if (!params.constant.has_value() && std::abs(blurSharpen) >= Epsilon)
  {
    auto buf = std::vector<float>(pixelCount);
    auto scratch = BlurScratch{};
    for (size_t i = 0; i < pixelCount; ++i)
    {
      buf[i] = byteToFloat(image.pixels[i * 4u + channel]);
    }
    applyBlurUnsharpToChannel(
      buf,
      scratch,
      image.width,
      image.height,
      blurSharpen,
      params.blurRadius,
      params.invertUnsharpMask);
    for (size_t i = 0; i < pixelCount; ++i)
    {
      image.pixels[i * 4u + channel] = floatToByte(buf[i]);
    }
  }

  if (channel == 3u)
  {
    image.alphaDomain = classifyAlphaDomain(image.pixels);
  }
}

std::array<float, 256> buildToneCurveLut(const std::vector<CurvePoint>& points)
{
  auto lut = std::array<float, 256>{};

  auto sorted = std::vector<CurvePoint>{};
  sorted.reserve(points.size());
  for (const auto& p : points)
  {
    if (!std::isfinite(p.x) || !std::isfinite(p.y))
    {
      continue;
    }
    sorted.push_back(CurvePoint{clamp01(p.x), clamp01(p.y)});
  }

  std::sort(
    sorted.begin(),
    sorted.end(),
    [](const CurvePoint& a, const CurvePoint& b) { return a.x < b.x; });

  // Deduplicate near-identical x values (keep average y)
  auto pts = std::vector<CurvePoint>{};
  pts.reserve(sorted.size());
  for (const auto& p : sorted)
  {
    if (!pts.empty() && std::abs(p.x - pts.back().x) < 1e-4f)
    {
      pts.back().y = p.y;
    }
    else
    {
      pts.push_back(p);
    }
  }

  if (pts.empty())
  {
    for (size_t i = 0; i < 256; ++i)
    {
      lut[i] = static_cast<float>(i) / 255.0f;
    }
    return lut;
  }

  if (pts.size() == 1)
  {
    lut.fill(pts.front().y);
    return lut;
  }

  const size_t n = pts.size();
  auto h = std::vector<float>(n - 1);
  auto delta = std::vector<float>(n - 1);
  for (size_t i = 0; i + 1 < n; ++i)
  {
    h[i] = std::max(pts[i + 1].x - pts[i].x, 1e-5f);
    delta[i] = (pts[i + 1].y - pts[i].y) / h[i];
  }

  // Fritsch-Carlson monotonic tangents
  auto m = std::vector<float>(n, 0.0f);
  m[0] = delta[0];
  m[n - 1] = delta[n - 2];
  for (size_t i = 1; i + 1 < n; ++i)
  {
    if (delta[i - 1] * delta[i] <= 0.0f)
    {
      m[i] = 0.0f;
    }
    else
    {
      m[i] = 0.5f * (delta[i - 1] + delta[i]);
    }
  }

  for (size_t i = 0; i + 1 < n; ++i)
  {
    if (std::abs(delta[i]) < 1e-6f)
    {
      m[i] = 0.0f;
      m[i + 1] = 0.0f;
    }
    else
    {
      const float alpha = m[i] / delta[i];
      const float beta = m[i + 1] / delta[i];
      const float sq = alpha * alpha + beta * beta;
      if (sq > 9.0f)
      {
        const float tau = 3.0f / std::sqrt(sq);
        m[i] = tau * alpha * delta[i];
        m[i + 1] = tau * beta * delta[i];
      }
    }
  }

  size_t seg = 0;
  for (size_t i = 0; i < 256; ++i)
  {
    const float x = static_cast<float>(i) / 255.0f;
    if (x <= pts.front().x)
    {
      lut[i] = pts.front().y;
      continue;
    }
    if (x >= pts.back().x)
    {
      lut[i] = pts.back().y;
      continue;
    }
    while (seg + 1 < n && x > pts[seg + 1].x)
    {
      ++seg;
    }
    const float t = clamp01((x - pts[seg].x) / h[seg]);
    const float t2 = t * t;
    const float t3 = t2 * t;
    const float h00 = 2.0f * t3 - 3.0f * t2 + 1.0f;
    const float h10 = t3 - 2.0f * t2 + t;
    const float h01 = -2.0f * t3 + 3.0f * t2;
    const float h11 = t3 - t2;
    const float y = h00 * pts[seg].y + h10 * h[seg] * m[seg] + h01 * pts[seg + 1].y
                    + h11 * h[seg] * m[seg + 1];
    lut[i] = clamp01(y);
  }

  return lut;
}

Image applyImageFilters(
  const Image& source, const ImageFilterParams& params, const bool isNormalMap)
{
  if (!isValidImage(source) || params.isIdentity())
  {
    return source;
  }

  auto result = Image{};
  result.width = source.width;
  result.height = source.height;
  result.alphaDomain = source.alphaDomain;
  const size_t pixelCount = source.width * source.height;
  result.pixels.resize(pixelCount * 4);

  if (isNormalMap)
  {
    const float strength = sanitizeClamp(params.contrast, 0.0f, 3.0f, 1.0f);
    for (size_t i = 0; i < pixelCount; ++i)
    {
      const size_t o = i * 4;
      float nx = byteToFloat(source.pixels[o + 0]) * 2.0f - 1.0f;
      float ny = byteToFloat(source.pixels[o + 1]) * 2.0f - 1.0f;
      float nz = byteToFloat(source.pixels[o + 2]) * 2.0f - 1.0f;

      if (params.invertGreen)
      {
        ny = -ny;
      }

      nx *= strength;
      ny *= strength;
      if (nz < 0.001f)
      {
        nz = 0.001f;
      }

      const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
      if (len > 1e-6f)
      {
        nx /= len;
        ny /= len;
        nz /= len;
      }
      else
      {
        nx = 0.0f;
        ny = 0.0f;
        nz = 1.0f;
      }

      result.pixels[o + 0] = floatToByte(nx * 0.5f + 0.5f);
      result.pixels[o + 1] = floatToByte(ny * 0.5f + 0.5f);
      result.pixels[o + 2] = floatToByte(nz * 0.5f + 0.5f);
      result.pixels[o + 3] = source.pixels[o + 3];
    }

    const float blurSharpen = sanitizeClamp(params.blurSharpen, -2.0f, 2.0f, 0.0f);
    if (std::abs(blurSharpen) >= Epsilon)
    {
      std::array<std::vector<float>, 3> ch;
      auto scratch = BlurScratch{};
      for (size_t c = 0; c < 3u; ++c)
      {
        ch[c].resize(pixelCount);
        for (size_t i = 0; i < pixelCount; ++i)
        {
          ch[c][i] = byteToFloat(result.pixels[i * 4u + c]);
        }
        applyBlurUnsharpToChannel(
          ch[c],
          scratch,
          source.width,
          source.height,
          blurSharpen,
          params.blurRadius,
          params.invertUnsharpMask);
      }
      for (size_t i = 0; i < pixelCount; ++i)
      {
        float nx = ch[0][i] * 2.0f - 1.0f;
        float ny = ch[1][i] * 2.0f - 1.0f;
        float nz = std::max(ch[2][i] * 2.0f - 1.0f, 0.001f);
        const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (len > 1e-6f)
        {
          nx /= len;
          ny /= len;
          nz /= len;
        }
        else
        {
          nx = 0.0f;
          ny = 0.0f;
          nz = 1.0f;
        }
        const size_t o = i * 4u;
        result.pixels[o + 0] = floatToByte(nx * 0.5f + 0.5f);
        result.pixels[o + 1] = floatToByte(ny * 0.5f + 0.5f);
        result.pixels[o + 2] = floatToByte(nz * 0.5f + 0.5f);
      }
    }
    return result;
  }

  const float black = sanitizeClamp(params.levelsBlack, 0.0f, 0.99f, 0.0f);
  const float white = sanitizeClamp(params.levelsWhite, black + 0.01f, 1.0f, 1.0f);
  const float invRange = 1.0f / (white - black);
  const float invGamma = 1.0f / sanitizeClamp(params.gamma, 0.1f, 4.0f, 1.0f);
  const float brightness = sanitizeClamp(params.brightness, -1.0f, 1.0f, 0.0f);
  const float contrast = sanitizeClamp(params.contrast, 0.0f, 3.0f, 1.0f);
  const float saturation = sanitizeClamp(params.saturation, 0.0f, 2.0f, 1.0f);
  const float tintR = sanitizeClamp(params.tintR, 0.0f, 2.0f, 1.0f);
  const float tintG = sanitizeClamp(params.tintG, 0.0f, 2.0f, 1.0f);
  const float tintB = sanitizeClamp(params.tintB, 0.0f, 2.0f, 1.0f);
  const bool applyCurve = !isIdentityCurve(params.curve);
  const auto curveLut = applyCurve ? buildToneCurveLut(params.curve) : std::array<float, 256>{};

  // Precompute scalar per-channel pre-saturation LUT (levels + gamma + brightness/contrast)
  auto scalarLut = std::array<float, 256>{};
  for (size_t i = 0; i < 256; ++i)
  {
    float v = static_cast<float>(i) / 255.0f;
    v = clamp01((v - black) * invRange);
    if (std::abs(invGamma - 1.0f) > Epsilon)
    {
      v = std::pow(v, invGamma);
    }
    v = clamp01((v - 0.5f) * contrast + 0.5f + brightness);
    scalarLut[i] = v;
  }

  if (std::abs(saturation - 1.0f) <= Epsilon)
  {
    auto buildChannelByteLut = [&](const float tint) {
      auto lut = std::array<unsigned char, 256>{};
      for (size_t i = 0; i < 256; ++i)
      {
        float v = clamp01(scalarLut[i] * tint);
        if (applyCurve)
        {
          v = sampleLut(curveLut, v);
        }
        if (params.invert)
        {
          v = 1.0f - v;
        }
        lut[i] = floatToByte(v);
      }
      return lut;
    };
    const auto lutR = buildChannelByteLut(tintR);
    const auto lutG = buildChannelByteLut(tintG);
    const auto lutB = buildChannelByteLut(tintB);
    const unsigned char* const srcPx = source.pixels.data();
    unsigned char* const dstPx = result.pixels.data();
    for (size_t i = 0; i < pixelCount; ++i)
    {
      const size_t o = i * 4u;
      dstPx[o + 0] = lutR[srcPx[o + 0]];
      dstPx[o + 1] = lutG[srcPx[o + 1]];
      dstPx[o + 2] = lutB[srcPx[o + 2]];
      dstPx[o + 3] = srcPx[o + 3];
    }
  }
  else
  {
    for (size_t i = 0; i < pixelCount; ++i)
    {
      const size_t o = i * 4;
      float r = scalarLut[source.pixels[o + 0]];
      float g = scalarLut[source.pixels[o + 1]];
      float b = scalarLut[source.pixels[o + 2]];

      const float luma = rec709Luma(r, g, b);
      r = clamp01(luma + (r - luma) * saturation);
      g = clamp01(luma + (g - luma) * saturation);
      b = clamp01(luma + (b - luma) * saturation);

      r = clamp01(r * tintR);
      g = clamp01(g * tintG);
      b = clamp01(b * tintB);

      if (applyCurve)
      {
        r = sampleLut(curveLut, r);
        g = sampleLut(curveLut, g);
        b = sampleLut(curveLut, b);
      }

      if (params.invert)
      {
        r = 1.0f - r;
        g = 1.0f - g;
        b = 1.0f - b;
      }

      result.pixels[o + 0] = floatToByte(r);
      result.pixels[o + 1] = floatToByte(g);
      result.pixels[o + 2] = floatToByte(b);
      result.pixels[o + 3] = source.pixels[o + 3];
    }
  }

  const float blurSharpen = sanitizeClamp(params.blurSharpen, -2.0f, 2.0f, 0.0f);
  if (std::abs(blurSharpen) >= Epsilon)
  {
    auto buf = std::vector<float>(pixelCount);
    auto scratch = BlurScratch{};
    for (size_t c = 0; c < 3u; ++c)
    {
      for (size_t i = 0; i < pixelCount; ++i)
      {
        buf[i] = byteToFloat(result.pixels[i * 4u + c]);
      }
      applyBlurUnsharpToChannel(
        buf,
        scratch,
        source.width,
        source.height,
        blurSharpen,
        params.blurRadius,
        params.invertUnsharpMask);
      for (size_t i = 0; i < pixelCount; ++i)
      {
        result.pixels[i * 4u + c] = floatToByte(buf[i]);
      }
    }
  }

  return result;
}

Image resizeImageBilinear(
  const Image& source, const size_t targetWidth, const size_t targetHeight)
{
  if (!isValidImage(source) || targetWidth == 0 || targetHeight == 0)
  {
    return Image{};
  }
  if (source.width == targetWidth && source.height == targetHeight)
  {
    return source;
  }

  auto dst = Image{};
  dst.width = targetWidth;
  dst.height = targetHeight;
  dst.pixels.resize(targetWidth * targetHeight * 4);

  const float scaleX = static_cast<float>(source.width) / static_cast<float>(targetWidth);
  const float scaleY = static_cast<float>(source.height) / static_cast<float>(targetHeight);
  const size_t maxSrcX = source.width - 1;
  const size_t maxSrcY = source.height - 1;

  for (size_t y = 0; y < targetHeight; ++y)
  {
    const float sy = std::clamp((static_cast<float>(y) + 0.5f) * scaleY - 0.5f, 0.0f, static_cast<float>(maxSrcY));
    const auto y0 = static_cast<size_t>(std::floor(sy));
    const auto y1 = std::min(y0 + 1, maxSrcY);
    const float wy = sy - static_cast<float>(y0);

    for (size_t x = 0; x < targetWidth; ++x)
    {
      const float sx = std::clamp((static_cast<float>(x) + 0.5f) * scaleX - 0.5f, 0.0f, static_cast<float>(maxSrcX));
      const auto x0 = static_cast<size_t>(std::floor(sx));
      const auto x1 = std::min(x0 + 1, maxSrcX);
      const float wx = sx - static_cast<float>(x0);

      const size_t p00 = (y0 * source.width + x0) * 4;
      const size_t p10 = (y0 * source.width + x1) * 4;
      const size_t p01 = (y1 * source.width + x0) * 4;
      const size_t p11 = (y1 * source.width + x1) * 4;

      const size_t dstOff = (y * targetWidth + x) * 4;
      for (size_t c = 0; c < 4; ++c)
      {
        const float top = static_cast<float>(source.pixels[p00 + c]) * (1.0f - wx)
                          + static_cast<float>(source.pixels[p10 + c]) * wx;
        const float bot = static_cast<float>(source.pixels[p01 + c]) * (1.0f - wx)
                          + static_cast<float>(source.pixels[p11 + c]) * wx;
        const float val = top * (1.0f - wy) + bot * wy;
        dst.pixels[dstOff + c] =
          static_cast<unsigned char>(std::clamp(std::lround(val), 0l, 255l));
      }
    }
  }

  dst.alphaDomain = classifyAlphaDomain(dst.pixels);
  return dst;
}

Image resizeImageArea(
  const Image& source,
  const size_t targetWidth,
  const size_t targetHeight,
  const bool isNormalMap,
  const bool isSrgb)
{
  if (!isValidImage(source) || targetWidth == 0 || targetHeight == 0)
  {
    return Image{};
  }
  if (source.width == targetWidth && source.height == targetHeight)
  {
    return source;
  }

  if (targetWidth >= source.width && targetHeight >= source.height && (!isSrgb || isNormalMap))
  {
    auto dst = resizeImageBilinear(source, targetWidth, targetHeight);
    if (isNormalMap)
    {
      const size_t pixelCount = dst.width * dst.height;
      for (size_t i = 0; i < pixelCount; ++i)
      {
        const size_t o = i * 4u;
        const float nx = byteToFloat(dst.pixels[o + 0]) * 2.0f - 1.0f;
        const float ny = byteToFloat(dst.pixels[o + 1]) * 2.0f - 1.0f;
        const float nz = byteToFloat(dst.pixels[o + 2]) * 2.0f - 1.0f;
        const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (len >= 1e-5f)
        {
          const float inv = 1.0f / len;
          dst.pixels[o + 0] = floatToByte(nx * inv * 0.5f + 0.5f);
          dst.pixels[o + 1] = floatToByte(ny * inv * 0.5f + 0.5f);
          dst.pixels[o + 2] = floatToByte(nz * inv * 0.5f + 0.5f);
        }
        else
        {
          dst.pixels[o + 0] = 128u;
          dst.pixels[o + 1] = 128u;
          dst.pixels[o + 2] = 255u;
        }
      }
    }
    dst.alphaDomain = source.alphaDomain;
    return dst;
  }

  const size_t srcW = source.width;
  const size_t srcH = source.height;
  const bool useSrgb = isSrgb && !isNormalMap;
  const auto& srgbLut = srgbToLinearLut();

  auto decodeRow = [&](const unsigned char* srcBytes, float* dstFloats, const size_t count) {
    if (isNormalMap)
    {
      for (size_t x = 0; x < count; ++x)
      {
        const size_t o = x * 4u;
        dstFloats[o + 0] = byteToFloat(srcBytes[o + 0]) * 2.0f - 1.0f;
        dstFloats[o + 1] = byteToFloat(srcBytes[o + 1]) * 2.0f - 1.0f;
        dstFloats[o + 2] = byteToFloat(srcBytes[o + 2]) * 2.0f - 1.0f;
        dstFloats[o + 3] = byteToFloat(srcBytes[o + 3]);
      }
    }
    else if (useSrgb)
    {
      for (size_t x = 0; x < count; ++x)
      {
        const size_t o = x * 4u;
        dstFloats[o + 0] = srgbLut[srcBytes[o + 0]];
        dstFloats[o + 1] = srgbLut[srcBytes[o + 1]];
        dstFloats[o + 2] = srgbLut[srcBytes[o + 2]];
        dstFloats[o + 3] = byteToFloat(srcBytes[o + 3]);
      }
    }
    else
    {
      for (size_t x = 0; x < count; ++x)
      {
        const size_t o = x * 4u;
        dstFloats[o + 0] = byteToFloat(srcBytes[o + 0]);
        dstFloats[o + 1] = byteToFloat(srcBytes[o + 1]);
        dstFloats[o + 2] = byteToFloat(srcBytes[o + 2]);
        dstFloats[o + 3] = byteToFloat(srcBytes[o + 3]);
      }
    }
  };

  auto encodeRow = [&](const float* srcFloats, unsigned char* dstBytes, const size_t count) {
    if (isNormalMap)
    {
      for (size_t x = 0; x < count; ++x)
      {
        const size_t o = x * 4u;
        float nx = srcFloats[o + 0];
        float ny = srcFloats[o + 1];
        float nz = srcFloats[o + 2];
        const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (len >= 1e-5f)
        {
          const float inv = 1.0f / len;
          nx *= inv;
          ny *= inv;
          nz *= inv;
        }
        else
        {
          nx = 0.0f;
          ny = 0.0f;
          nz = 1.0f;
        }
        dstBytes[o + 0] = floatToByte(nx * 0.5f + 0.5f);
        dstBytes[o + 1] = floatToByte(ny * 0.5f + 0.5f);
        dstBytes[o + 2] = floatToByte(nz * 0.5f + 0.5f);
        dstBytes[o + 3] = floatToByte(srcFloats[o + 3]);
      }
    }
    else if (useSrgb)
    {
      for (size_t x = 0; x < count; ++x)
      {
        const size_t o = x * 4u;
        dstBytes[o + 0] = floatToByte(linearToSrgb(srcFloats[o + 0]));
        dstBytes[o + 1] = floatToByte(linearToSrgb(srcFloats[o + 1]));
        dstBytes[o + 2] = floatToByte(linearToSrgb(srcFloats[o + 2]));
        dstBytes[o + 3] = floatToByte(srcFloats[o + 3]);
      }
    }
    else
    {
      for (size_t x = 0; x < count; ++x)
      {
        const size_t o = x * 4u;
        dstBytes[o + 0] = floatToByte(srcFloats[o + 0]);
        dstBytes[o + 1] = floatToByte(srcFloats[o + 1]);
        dstBytes[o + 2] = floatToByte(srcFloats[o + 2]);
        dstBytes[o + 3] = floatToByte(srcFloats[o + 3]);
      }
    }
  };

  // Pass 1: Horizontal resample (srcW x srcH -> targetWidth x srcH)
  auto horiz = std::vector<float>(targetWidth * srcH * 4u);
  auto srcRow = std::vector<float>(srcW * 4u);
  const size_t horizRowFloats = targetWidth * 4u;

  if (targetWidth == srcW)
  {
    for (size_t sy = 0; sy < srcH; ++sy)
    {
      decodeRow(
        source.pixels.data() + sy * srcW * 4u,
        horiz.data() + sy * horizRowFloats,
        srcW);
    }
  }
  else if (targetWidth < srcW)
  {
    const auto xSpans = buildAreaSpans(srcW, targetWidth);
    for (size_t sy = 0; sy < srcH; ++sy)
    {
      decodeRow(source.pixels.data() + sy * srcW * 4u, srcRow.data(), srcW);
      float* hRow = horiz.data() + sy * horizRowFloats;
      for (size_t dx = 0; dx < targetWidth; ++dx)
      {
        const auto& span = xSpans[dx];
        float r = 0.0f;
        float g = 0.0f;
        float b = 0.0f;
        float a = 0.0f;
        for (size_t sx = span.first; sx < span.last; ++sx)
        {
          float w = 1.0f;
          if (sx == span.first)
          {
            w = span.firstWeight;
          }
          else if (sx + 1u == span.last)
          {
            w = span.lastWeight;
          }
          const size_t so = sx * 4u;
          r += srcRow[so + 0] * w;
          g += srcRow[so + 1] * w;
          b += srcRow[so + 2] * w;
          a += srcRow[so + 3] * w;
        }
        const size_t ho = dx * 4u;
        hRow[ho + 0] = r * span.invSum;
        hRow[ho + 1] = g * span.invSum;
        hRow[ho + 2] = b * span.invSum;
        hRow[ho + 3] = a * span.invSum;
      }
    }
  }
  else
  {
    const auto xTaps = buildBilinearTaps(srcW, targetWidth);
    for (size_t sy = 0; sy < srcH; ++sy)
    {
      decodeRow(source.pixels.data() + sy * srcW * 4u, srcRow.data(), srcW);
      float* hRow = horiz.data() + sy * horizRowFloats;
      for (size_t dx = 0; dx < targetWidth; ++dx)
      {
        const auto& tap = xTaps[dx];
        const size_t s0 = tap.i0 * 4u;
        const size_t s1 = tap.i1 * 4u;
        const size_t ho = dx * 4u;
        hRow[ho + 0] = srcRow[s0 + 0] * tap.w0 + srcRow[s1 + 0] * tap.w1;
        hRow[ho + 1] = srcRow[s0 + 1] * tap.w0 + srcRow[s1 + 1] * tap.w1;
        hRow[ho + 2] = srcRow[s0 + 2] * tap.w0 + srcRow[s1 + 2] * tap.w1;
        hRow[ho + 3] = srcRow[s0 + 3] * tap.w0 + srcRow[s1 + 3] * tap.w1;
      }
    }
  }

  // Pass 2: Vertical resample (targetWidth x srcH -> targetWidth x targetHeight)
  auto dst = Image{};
  dst.width = targetWidth;
  dst.height = targetHeight;
  dst.alphaDomain = source.alphaDomain;
  dst.pixels.resize(targetWidth * targetHeight * 4u);

  if (targetHeight == srcH)
  {
    for (size_t dy = 0; dy < targetHeight; ++dy)
    {
      encodeRow(
        horiz.data() + dy * horizRowFloats,
        dst.pixels.data() + dy * horizRowFloats,
        targetWidth);
    }
  }
  else if (targetHeight < srcH)
  {
    const auto ySpans = buildAreaSpans(srcH, targetHeight);
    auto outRow = std::vector<float>(horizRowFloats);
    for (size_t dy = 0; dy < targetHeight; ++dy)
    {
      const auto& span = ySpans[dy];
      std::fill(outRow.begin(), outRow.end(), 0.0f);
      for (size_t sy = span.first; sy < span.last; ++sy)
      {
        float w = 1.0f;
        if (sy == span.first)
        {
          w = span.firstWeight;
        }
        else if (sy + 1u == span.last)
        {
          w = span.lastWeight;
        }
        const float* hRow = horiz.data() + sy * horizRowFloats;
        for (size_t k = 0; k < horizRowFloats; ++k)
        {
          outRow[k] += hRow[k] * w;
        }
      }
      const float inv = span.invSum;
      for (size_t k = 0; k < horizRowFloats; ++k)
      {
        outRow[k] *= inv;
      }
      encodeRow(outRow.data(), dst.pixels.data() + dy * horizRowFloats, targetWidth);
    }
  }
  else
  {
    const auto yTaps = buildBilinearTaps(srcH, targetHeight);
    auto outRow = std::vector<float>(horizRowFloats);
    for (size_t dy = 0; dy < targetHeight; ++dy)
    {
      const auto& tap = yTaps[dy];
      const float* h0 = horiz.data() + tap.i0 * horizRowFloats;
      const float* h1 = horiz.data() + tap.i1 * horizRowFloats;
      for (size_t k = 0; k < horizRowFloats; ++k)
      {
        outRow[k] = h0[k] * tap.w0 + h1[k] * tap.w1;
      }
      encodeRow(outRow.data(), dst.pixels.data() + dy * horizRowFloats, targetWidth);
    }
  }

  return dst;
}

Image extractImageChannelGrayscale(const Image& source, const int channel)
{
  if (!isValidImage(source))
  {
    return Image{};
  }

  auto dst = Image{};
  dst.width = source.width;
  dst.height = source.height;
  dst.alphaDomain = ImageAlphaDomain::Opaque;
  const size_t pixelCount = source.width * source.height;
  dst.pixels.resize(pixelCount * 4);

  for (size_t i = 0; i < pixelCount; ++i)
  {
    const size_t o = i * 4;
    unsigned char v = 0;
    if (channel >= 0 && channel <= 3)
    {
      v = source.pixels[o + static_cast<size_t>(channel)];
    }
    else
    {
      const float r = byteToFloat(source.pixels[o + 0]);
      const float g = byteToFloat(source.pixels[o + 1]);
      const float b = byteToFloat(source.pixels[o + 2]);
      v = floatToByte(rec709Luma(r, g, b));
    }
    dst.pixels[o + 0] = v;
    dst.pixels[o + 1] = v;
    dst.pixels[o + 2] = v;
    dst.pixels[o + 3] = 255u;
  }

  return dst;
}

Image packRmaoImage(
  const Image* roughness,
  const Image* metallic,
  const Image* ao,
  const Image* displacement,
  const bool includeDisplacementAlpha,
  const unsigned char defaultRoughness,
  const unsigned char defaultMetallic,
  const unsigned char defaultAo,
  const unsigned char defaultDisplacement,
  const size_t fallbackSize)
{
  const auto validOrNull = [](const Image* img) -> const Image* {
    return (img && isValidImage(*img)) ? img : nullptr;
  };

  const Image* rImg = validOrNull(roughness);
  const Image* mImg = validOrNull(metallic);
  const Image* aImg = validOrNull(ao);
  const Image* dImg = includeDisplacementAlpha ? validOrNull(displacement) : nullptr;

  size_t outW = 0;
  size_t outH = 0;
  for (const Image* img : {rImg, mImg, aImg, dImg})
  {
    if (img)
    {
      outW = std::max(outW, img->width);
      outH = std::max(outH, img->height);
    }
  }
  if (outW == 0 || outH == 0)
  {
    outW = std::max<size_t>(fallbackSize, 1u);
    outH = std::max<size_t>(fallbackSize, 1u);
  }

  std::array<std::optional<Image>, 4> resizedStorage;
  const auto fitChannel = [&](const Image* img, const size_t slot) -> const Image* {
    if (!img)
    {
      return nullptr;
    }
    if (img->width == outW && img->height == outH)
    {
      return img;
    }
    resizedStorage[slot] = resizeImageBilinear(*img, outW, outH);
    return isValidImage(*resizedStorage[slot]) ? &(*resizedStorage[slot]) : nullptr;
  };

  const Image* rSrc = fitChannel(rImg, 0);
  const Image* mSrc = fitChannel(mImg, 1);
  const Image* aSrc = fitChannel(aImg, 2);
  const Image* dSrc = fitChannel(dImg, 3);

  const auto sampleGray = [](const Image& img, const size_t pixelIdx) -> unsigned char {
    const size_t o = pixelIdx * 4;
    const unsigned char rb = img.pixels[o + 0];
    const unsigned char gb = img.pixels[o + 1];
    const unsigned char bb = img.pixels[o + 2];
    if (rb == gb && gb == bb)
    {
      return rb;
    }
    return floatToByte(rec709Luma(byteToFloat(rb), byteToFloat(gb), byteToFloat(bb)));
  };

  auto out = Image{};
  out.width = outW;
  out.height = outH;
  const size_t pixelCount = outW * outH;
  out.pixels.resize(pixelCount * 4);

  for (size_t i = 0; i < pixelCount; ++i)
  {
    const size_t o = i * 4;
    out.pixels[o + 0] = rSrc ? sampleGray(*rSrc, i) : defaultRoughness;
    out.pixels[o + 1] = mSrc ? sampleGray(*mSrc, i) : defaultMetallic;
    out.pixels[o + 2] = aSrc ? sampleGray(*aSrc, i) : defaultAo;
    out.pixels[o + 3] =
      includeDisplacementAlpha ? (dSrc ? sampleGray(*dSrc, i) : defaultDisplacement) : 255u;
  }

  out.alphaDomain =
    includeDisplacementAlpha ? classifyAlphaDomain(out.pixels) : ImageAlphaDomain::Opaque;
  return out;
}

} // namespace tb::img
