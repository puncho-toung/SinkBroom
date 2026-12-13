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

#include "mdl/HotspotAtlasBaker.h"

#include "fs/File.h"
#include "fs/FileSystem.h"
#include "fs/PathInfo.h"
#include "gl/GlUtils.h"
#include "gl/Material.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "img/DecodeImage.h"
#include "img/SaveImage.h"
#include "mdl/GameConfig.h"
#include "mdl/LoadTexture.h"

#include "kd/path_utils.h"
#include "kd/string_compare.h"
#include "kd/string_format.h"

#include <fmt/format.h>
#include <fmt/std.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

namespace tb::mdl
{
namespace
{

int snapUp(const int value, const int snap)
{
  if (snap <= 1)
  {
    return std::max(1, value);
  }
  return std::max(snap, ((value + snap - 1) / snap) * snap);
}

std::string shortMaterialLabel(std::string_view materialName)
{
  const auto slash = materialName.find_last_of("/\\");
  if (slash != std::string_view::npos && slash + 1 < materialName.size())
  {
    return std::string{materialName.substr(slash + 1)};
  }
  return std::string{materialName};
}

void fillSolidRgba(
  img::Image& dst,
  const unsigned char r,
  const unsigned char g,
  const unsigned char b,
  const unsigned char a)
{
  dst.pixels.resize(dst.width * dst.height * 4u);
  for (size_t i = 0; i < dst.pixels.size(); i += 4u)
  {
    dst.pixels[i + 0] = r;
    dst.pixels[i + 1] = g;
    dst.pixels[i + 2] = b;
    dst.pixels[i + 3] = a;
  }
}

void blitRegionWithInsetPadding(
  img::Image& dst,
  const img::Image& src,
  const int dstX,
  const int dstY,
  const int regionW,
  const int regionH,
  const int insetU,
  const int insetV)
{
  const int dstW = static_cast<int>(dst.width);
  const int dstH = static_cast<int>(dst.height);
  const int srcW = static_cast<int>(src.width);
  const int srcH = static_cast<int>(src.height);
  if (srcW <= 0 || srcH <= 0 || regionW <= 0 || regionH <= 0)
  {
    return;
  }

  const int copyW = std::min(srcW, regionW);
  const int copyH = std::min(srcH, regionH);

  // Blit pixels without force-resizing (clamp any source larger than region)
  for (int y = 0; y < copyH; ++y)
  {
    const int ty = dstY + y;
    if (ty < 0 || ty >= dstH)
    {
      continue;
    }
    for (int x = 0; x < copyW; ++x)
    {
      const int tx = dstX + x;
      if (tx < 0 || tx >= dstW)
      {
        continue;
      }
      const size_t sIdx = (static_cast<size_t>(y) * src.width + static_cast<size_t>(x)) * 4u;
      const size_t dIdx = (static_cast<size_t>(ty) * dst.width + static_cast<size_t>(tx)) * 4u;
      std::memcpy(&dst.pixels[dIdx], &src.pixels[sIdx], 4u);
    }
  }

  // If the source is smaller than the region, edge-clamp the remainder inside the region
  // so no uninitialized bleed sits next to texels.
  for (int y = 0; y < regionH; ++y)
  {
    const int ty = dstY + y;
    if (ty < 0 || ty >= dstH)
    {
      continue;
    }
    const int sy = std::clamp(y, 0, copyH - 1);
    for (int x = 0; x < regionW; ++x)
    {
      if (x < copyW && y < copyH)
      {
        continue;
      }
      const int tx = dstX + x;
      if (tx < 0 || tx >= dstW)
      {
        continue;
      }
      const int sx = std::clamp(x, 0, copyW - 1);
      const size_t sIdx = (static_cast<size_t>(sy) * src.width + static_cast<size_t>(sx)) * 4u;
      const size_t dIdx = (static_cast<size_t>(ty) * dst.width + static_cast<size_t>(tx)) * 4u;
      std::memcpy(&dst.pixels[dIdx], &src.pixels[sIdx], 4u);
    }
  }

  // Extrude inner border by `insetU` / `insetV` texels into the outer margin of the
  // region along non-tiling axes so mip filtering does not bleed across adjacent regions
  // while TrimU / TrimV wrap seams stay crisp.
  const int padU = std::max(0, insetU);
  const int padV = std::max(0, insetV);
  const bool doPadU = padU > 0 && regionW > 2 * padU;
  const bool doPadV = padV > 0 && regionH > 2 * padV;
  if (doPadU || doPadV)
  {
    const int innerX0 = doPadU ? (dstX + padU) : dstX;
    const int innerY0 = doPadV ? (dstY + padV) : dstY;
    const int innerX1 = doPadU ? (dstX + regionW - padU - 1) : (dstX + regionW - 1);
    const int innerY1 = doPadV ? (dstY + regionH - padV - 1) : (dstY + regionH - 1);

    // Top and bottom strips (V axis)
    if (doPadV)
    {
      for (int p = 0; p < padV; ++p)
      {
        const int topY = dstY + p;
        const int botY = dstY + regionH - 1 - p;
        for (int x = dstX; x < dstX + regionW; ++x)
        {
          if (x < 0 || x >= dstW)
          {
            continue;
          }
          const int sx = std::clamp(x, innerX0, innerX1);
          if (topY >= 0 && topY < dstH && innerY0 >= 0 && innerY0 < dstH)
          {
            const size_t sIdx = (static_cast<size_t>(innerY0) * dst.width + static_cast<size_t>(sx)) * 4u;
            const size_t dIdx = (static_cast<size_t>(topY) * dst.width + static_cast<size_t>(x)) * 4u;
            std::memcpy(&dst.pixels[dIdx], &dst.pixels[sIdx], 4u);
          }
          if (botY >= 0 && botY < dstH && innerY1 >= 0 && innerY1 < dstH)
          {
            const size_t sIdx = (static_cast<size_t>(innerY1) * dst.width + static_cast<size_t>(sx)) * 4u;
            const size_t dIdx = (static_cast<size_t>(botY) * dst.width + static_cast<size_t>(x)) * 4u;
            std::memcpy(&dst.pixels[dIdx], &dst.pixels[sIdx], 4u);
          }
        }
      }
    }

    // Left and right strips (U axis)
    if (doPadU)
    {
      for (int y = dstY; y < dstY + regionH; ++y)
      {
        if (y < 0 || y >= dstH)
        {
          continue;
        }
        const int sy = std::clamp(y, innerY0, innerY1);
        for (int p = 0; p < padU; ++p)
        {
          const int leftX = dstX + p;
          const int rightX = dstX + regionW - 1 - p;
          if (leftX >= 0 && leftX < dstW && innerX0 >= 0 && innerX0 < dstW)
          {
            const size_t sIdx = (static_cast<size_t>(sy) * dst.width + static_cast<size_t>(innerX0)) * 4u;
            const size_t dIdx = (static_cast<size_t>(y) * dst.width + static_cast<size_t>(leftX)) * 4u;
            std::memcpy(&dst.pixels[dIdx], &dst.pixels[sIdx], 4u);
          }
          if (rightX >= 0 && rightX < dstW && innerX1 >= 0 && innerX1 < dstW)
          {
            const size_t sIdx = (static_cast<size_t>(sy) * dst.width + static_cast<size_t>(innerX1)) * 4u;
            const size_t dIdx = (static_cast<size_t>(y) * dst.width + static_cast<size_t>(rightX)) * 4u;
            std::memcpy(&dst.pixels[dIdx], &dst.pixels[sIdx], 4u);
          }
        }
      }
    }
  }
}

struct PolygonDilationMap
{
  int originX = 0;
  int originY = 0;
  int width = 0;
  int height = 0;
  std::vector<uint8_t> inOuter;
  std::vector<int32_t> seedX;
  std::vector<int32_t> seedY;
};

double minDistSqToPolygonEdges(const vm::vec2d& pt, const std::vector<vm::vec2i>& verts)
{
  double best = std::numeric_limits<double>::max();
  const size_t n = verts.size();
  for (size_t i = 0; i < n; ++i)
  {
    const double ax = static_cast<double>(verts[i].x());
    const double ay = static_cast<double>(verts[i].y());
    const double bx = static_cast<double>(verts[(i + 1) % n].x());
    const double by = static_cast<double>(verts[(i + 1) % n].y());
    const double abx = bx - ax;
    const double aby = by - ay;
    const double lenSq = abx * abx + aby * aby;
    double dSq = 0.0;
    if (lenSq <= 1e-18)
    {
      const double dx = pt.x() - ax;
      const double dy = pt.y() - ay;
      dSq = dx * dx + dy * dy;
    }
    else
    {
      const double t =
        std::clamp(((pt.x() - ax) * abx + (pt.y() - ay) * aby) / lenSq, 0.0, 1.0);
      const double dx = pt.x() - (ax + t * abx);
      const double dy = pt.y() - (ay + t * aby);
      dSq = dx * dx + dy * dy;
    }
    best = std::min(best, dSq);
  }
  return best;
}

PolygonDilationMap buildPolygonDilationMap(const HotspotIsland& island, const int inset)
{
  auto map = PolygonDilationMap{};
  map.originX = island.x;
  map.originY = island.y;
  map.width = std::max(0, island.width);
  map.height = std::max(0, island.height);
  const size_t count = static_cast<size_t>(map.width) * static_cast<size_t>(map.height);
  if (count == 0u || !island.isPolygon())
  {
    return map;
  }

  map.inOuter.assign(count, 0u);
  map.seedX.assign(count, -1);
  map.seedY.assign(count, -1);

  const int pad = std::max(0, inset);
  const double padSq = static_cast<double>(pad) * static_cast<double>(pad);

  size_t innerCount = 0u;

  for (int y = 0; y < map.height; ++y)
  {
    for (int x = 0; x < map.width; ++x)
    {
      const auto pt = vm::vec2d{
        static_cast<double>(map.originX + x) + 0.5,
        static_cast<double>(map.originY + y) + 0.5};
      if (!pointInHotspotPolygon(pt, island.vertices))
      {
        continue;
      }
      const size_t idx =
        static_cast<size_t>(y) * static_cast<size_t>(map.width) + static_cast<size_t>(x);
      map.inOuter[idx] = 1u;
      if (pad == 0 || minDistSqToPolygonEdges(pt, island.vertices) >= padSq)
      {
        map.seedX[idx] = x;
        map.seedY[idx] = y;
        ++innerCount;
      }
    }
  }

  // Fallback for very thin polygons narrower than 2*inset: treat all inOuter pixels as
  // seeds so nothing is left unwritten.
  if (innerCount == 0u)
  {
    for (int y = 0; y < map.height; ++y)
    {
      for (int x = 0; x < map.width; ++x)
      {
        const size_t idx =
          static_cast<size_t>(y) * static_cast<size_t>(map.width) + static_cast<size_t>(x);
        if (map.inOuter[idx])
        {
          map.seedX[idx] = x;
          map.seedY[idx] = y;
        }
      }
    }
    return map;
  }

  // With pad == 0, every inOuter pixel is already seeded above; no BFS dilation needed.
  if (pad == 0)
  {
    return map;
  }

  // 8-connected multi-source BFS outward dilation strictly clipped to inOuter.
  // Push ONLY boundary seed pixels (those adjacent to at least one unseeded inOuter pixel)
  // into a flat queue, preserving bit-identical frontier order without pushing deep interior pixels.
  static constexpr std::array<std::pair<int, int>, 8> Offsets = {
    {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}}};
  const int w = map.width;
  const int h = map.height;
  auto queue = std::vector<uint32_t>{};
  queue.reserve(std::min<size_t>(count, static_cast<size_t>(w + h) * static_cast<size_t>(pad + 2) * 2u));

  for (int y = 0; y < h; ++y)
  {
    const size_t rowBase = static_cast<size_t>(y) * static_cast<size_t>(w);
    for (int x = 0; x < w; ++x)
    {
      const size_t idx = rowBase + static_cast<size_t>(x);
      if (map.seedX[idx] < 0)
      {
        continue;
      }
      bool onFrontier = false;
      for (const auto& [dx, dy] : Offsets)
      {
        const int nx = x + dx;
        const int ny = y + dy;
        if (nx >= 0 && ny >= 0 && nx < w && ny < h)
        {
          const size_t nIdx =
            static_cast<size_t>(ny) * static_cast<size_t>(w) + static_cast<size_t>(nx);
          if (map.inOuter[nIdx] && map.seedX[nIdx] < 0)
          {
            onFrontier = true;
            break;
          }
        }
      }
      if (onFrontier)
      {
        queue.push_back(static_cast<uint32_t>(idx));
      }
    }
  }

  for (size_t head = 0u; head < queue.size(); ++head)
  {
    const size_t cIdx = static_cast<size_t>(queue[head]);
    const int cy = static_cast<int>(cIdx / static_cast<size_t>(w));
    const int cx = static_cast<int>(cIdx - static_cast<size_t>(cy) * static_cast<size_t>(w));
    const int sx = map.seedX[cIdx];
    const int sy = map.seedY[cIdx];
    for (const auto& [dx, dy] : Offsets)
    {
      const int nx = cx + dx;
      const int ny = cy + dy;
      if (nx < 0 || ny < 0 || nx >= w || ny >= h)
      {
        continue;
      }
      const size_t nIdx =
        static_cast<size_t>(ny) * static_cast<size_t>(w) + static_cast<size_t>(nx);
      if (map.inOuter[nIdx] && map.seedX[nIdx] < 0)
      {
        map.seedX[nIdx] = sx;
        map.seedY[nIdx] = sy;
        queue.push_back(static_cast<uint32_t>(nIdx));
      }
    }
  }

  return map;
}

void blitPolygonRegionWithInsetDilation(
  img::Image& dst, const img::Image& src, const PolygonDilationMap& map)
{
  const int dstW = static_cast<int>(dst.width);
  const int dstH = static_cast<int>(dst.height);
  const int srcW = static_cast<int>(src.width);
  const int srcH = static_cast<int>(src.height);
  if (srcW <= 0 || srcH <= 0 || map.width <= 0 || map.height <= 0)
  {
    return;
  }

  for (int y = 0; y < map.height; ++y)
  {
    const int ty = map.originY + y;
    if (ty < 0 || ty >= dstH)
    {
      continue;
    }
    for (int x = 0; x < map.width; ++x)
    {
      const int tx = map.originX + x;
      if (tx < 0 || tx >= dstW)
      {
        continue;
      }
      const size_t mIdx =
        static_cast<size_t>(y) * static_cast<size_t>(map.width) + static_cast<size_t>(x);
      if (!map.inOuter[mIdx])
      {
        continue;
      }
      const int sx = std::clamp(
        map.seedX[mIdx] >= 0 ? static_cast<int>(map.seedX[mIdx]) : x, 0, srcW - 1);
      const int sy = std::clamp(
        map.seedY[mIdx] >= 0 ? static_cast<int>(map.seedY[mIdx]) : y, 0, srcH - 1);
      const size_t sIdx =
        (static_cast<size_t>(sy) * src.width + static_cast<size_t>(sx)) * 4u;
      const size_t dIdx =
        (static_cast<size_t>(ty) * dst.width + static_cast<size_t>(tx)) * 4u;
      std::memcpy(&dst.pixels[dIdx], &src.pixels[sIdx], 4u);
    }
  }
}

img::Image cropSubImage(
  const img::Image& src, const int srcX, const int srcY, const int cropW, const int cropH)
{
  const int w = std::max(1, cropW);
  const int h = std::max(1, cropH);
  auto out = img::Image{
    static_cast<size_t>(w),
    static_cast<size_t>(h),
    std::vector<unsigned char>(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0u),
    src.alphaDomain};
  if (src.width == 0u || src.height == 0u)
  {
    return out;
  }
  const int maxX = static_cast<int>(src.width) - 1;
  const int maxY = static_cast<int>(src.height) - 1;
  for (int y = 0; y < h; ++y)
  {
    const int sy = std::clamp(srcY + y, 0, maxY);
    for (int x = 0; x < w; ++x)
    {
      const int sx = std::clamp(srcX + x, 0, maxX);
      const size_t sIdx = (static_cast<size_t>(sy) * src.width + static_cast<size_t>(sx)) * 4u;
      const size_t dIdx = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
      std::memcpy(&out.pixels[dIdx], &src.pixels[sIdx], 4u);
    }
  }
  return out;
}

void decodeRgb565(const uint16_t c, unsigned char& r, unsigned char& g, unsigned char& b)
{
  const unsigned r5 = (c >> 11u) & 0x1Fu;
  const unsigned g6 = (c >> 5u) & 0x3Fu;
  const unsigned b5 = c & 0x1Fu;
  r = static_cast<unsigned char>((r5 << 3u) | (r5 >> 2u));
  g = static_cast<unsigned char>((g6 << 2u) | (g6 >> 4u));
  b = static_cast<unsigned char>((b5 << 3u) | (b5 >> 2u));
}

void decodeDxtColorBlock(
  const unsigned char* block,
  const bool allowPunchThrough,
  std::array<std::array<unsigned char, 4>, 16>& outRgba)
{
  const uint16_t c0 = static_cast<uint16_t>(block[0]) | (static_cast<uint16_t>(block[1]) << 8u);
  const uint16_t c1 = static_cast<uint16_t>(block[2]) | (static_cast<uint16_t>(block[3]) << 8u);
  std::array<std::array<unsigned char, 4>, 4> palette{};
  decodeRgb565(c0, palette[0][0], palette[0][1], palette[0][2]);
  palette[0][3] = 255u;
  decodeRgb565(c1, palette[1][0], palette[1][1], palette[1][2]);
  palette[1][3] = 255u;

  if (!allowPunchThrough || c0 > c1)
  {
    for (int ch = 0; ch < 3; ++ch)
    {
      palette[2][static_cast<size_t>(ch)] = static_cast<unsigned char>(
        (2u * palette[0][static_cast<size_t>(ch)] + palette[1][static_cast<size_t>(ch)] + 1u)
        / 3u);
      palette[3][static_cast<size_t>(ch)] = static_cast<unsigned char>(
        (palette[0][static_cast<size_t>(ch)] + 2u * palette[1][static_cast<size_t>(ch)] + 1u)
        / 3u);
    }
    palette[2][3] = 255u;
    palette[3][3] = 255u;
  }
  else
  {
    for (int ch = 0; ch < 3; ++ch)
    {
      palette[2][static_cast<size_t>(ch)] = static_cast<unsigned char>(
        (palette[0][static_cast<size_t>(ch)] + palette[1][static_cast<size_t>(ch)]) / 2u);
      palette[3][static_cast<size_t>(ch)] = 0u;
    }
    palette[2][3] = 255u;
    palette[3][3] = 0u;
  }

  const uint32_t indices =
    static_cast<uint32_t>(block[4]) | (static_cast<uint32_t>(block[5]) << 8u)
    | (static_cast<uint32_t>(block[6]) << 16u) | (static_cast<uint32_t>(block[7]) << 24u);
  for (size_t i = 0u; i < 16u; ++i)
  {
    const size_t code = (indices >> (i * 2u)) & 0x3u;
    outRgba[i] = palette[code];
  }
}

std::optional<img::Image> textureToImgImage(const gl::Texture& tex)
{
  const auto& buffers = tex.buffersIfLoaded();
  if (buffers.empty() || tex.width() == 0u || tex.height() == 0u)
  {
    return std::nullopt;
  }

  const size_t w = tex.width();
  const size_t h = tex.height();
  const auto& buf = buffers.front();
  const auto* src = buf.data();
  const size_t srcSize = buf.size();
  const GLenum fmt = tex.format();

  auto out = img::Image{
    w, h, std::vector<unsigned char>(w * h * 4u, 255u), tex.alphaDomain()};

  if (fmt == GL_RGBA)
  {
    if (srcSize < w * h * 4u)
    {
      return std::nullopt;
    }
    std::memcpy(out.pixels.data(), src, w * h * 4u);
    return out;
  }
  if (fmt == GL_BGRA)
  {
    if (srcSize < w * h * 4u)
    {
      return std::nullopt;
    }
    for (size_t i = 0u; i < w * h; ++i)
    {
      out.pixels[i * 4u + 0u] = src[i * 4u + 2u];
      out.pixels[i * 4u + 1u] = src[i * 4u + 1u];
      out.pixels[i * 4u + 2u] = src[i * 4u + 0u];
      out.pixels[i * 4u + 3u] = src[i * 4u + 3u];
    }
    return out;
  }
  if (fmt == GL_RGB)
  {
    if (srcSize < w * h * 3u)
    {
      return std::nullopt;
    }
    for (size_t i = 0u; i < w * h; ++i)
    {
      out.pixels[i * 4u + 0u] = src[i * 3u + 0u];
      out.pixels[i * 4u + 1u] = src[i * 3u + 1u];
      out.pixels[i * 4u + 2u] = src[i * 3u + 2u];
      out.pixels[i * 4u + 3u] = 255u;
    }
    return out;
  }
  if (fmt == GL_BGR)
  {
    if (srcSize < w * h * 3u)
    {
      return std::nullopt;
    }
    for (size_t i = 0u; i < w * h; ++i)
    {
      out.pixels[i * 4u + 0u] = src[i * 3u + 2u];
      out.pixels[i * 4u + 1u] = src[i * 3u + 1u];
      out.pixels[i * 4u + 2u] = src[i * 3u + 0u];
      out.pixels[i * 4u + 3u] = 255u;
    }
    return out;
  }

  const bool isDxt1 = fmt == GL_COMPRESSED_RGBA_S3TC_DXT1_EXT;
  const bool isDxt3 = fmt == GL_COMPRESSED_RGBA_S3TC_DXT3_EXT;
  const bool isDxt5 = fmt == GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;

  if (!isDxt1 && !isDxt3 && !isDxt5)
  {
    return std::nullopt;
  }

  const size_t blocksX = (w + 3u) / 4u;
  const size_t blocksY = (h + 3u) / 4u;
  const size_t blockBytes = isDxt1 ? 8u : 16u;
  if (srcSize < blocksX * blocksY * blockBytes)
  {
    return std::nullopt;
  }

  for (size_t by = 0u; by < blocksY; ++by)
  {
    for (size_t bx = 0u; bx < blocksX; ++bx)
    {
      const unsigned char* block = src + (by * blocksX + bx) * blockBytes;
      std::array<std::array<unsigned char, 4>, 16> rgba{};

      if (isDxt1)
      {
        decodeDxtColorBlock(block, fmt == GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, rgba);
      }
      else if (isDxt3)
      {
        decodeDxtColorBlock(block + 8u, false, rgba);
        for (size_t i = 0u; i < 16u; ++i)
        {
          const unsigned byteVal = block[i / 2u];
          const unsigned nibble = (i % 2u == 0u) ? (byteVal & 0x0Fu) : ((byteVal >> 4u) & 0x0Fu);
          rgba[i][3] = static_cast<unsigned char>(nibble * 17u);
        }
      }
      else // DXT5
      {
        decodeDxtColorBlock(block + 8u, false, rgba);
        std::array<unsigned char, 8> alphas{};
        alphas[0] = block[0];
        alphas[1] = block[1];
        if (alphas[0] > alphas[1])
        {
          for (int k = 1; k <= 6; ++k)
          {
            alphas[static_cast<size_t>(k + 1)] = static_cast<unsigned char>(
              ((7 - k) * static_cast<int>(alphas[0]) + k * static_cast<int>(alphas[1]) + 3)
              / 7);
          }
        }
        else
        {
          for (int k = 1; k <= 4; ++k)
          {
            alphas[static_cast<size_t>(k + 1)] = static_cast<unsigned char>(
              ((5 - k) * static_cast<int>(alphas[0]) + k * static_cast<int>(alphas[1]) + 2)
              / 5);
          }
          alphas[6] = 0u;
          alphas[7] = 255u;
        }
        uint64_t alphaBits = 0u;
        for (int b = 0; b < 6; ++b)
        {
          alphaBits |= static_cast<uint64_t>(block[2 + b]) << (static_cast<unsigned>(b) * 8u);
        }
        for (size_t i = 0u; i < 16u; ++i)
        {
          const size_t code = static_cast<size_t>((alphaBits >> (i * 3u)) & 0x7u);
          rgba[i][3] = alphas[code];
        }
      }

      for (size_t py = 0u; py < 4u; ++py)
      {
        const size_t ty = by * 4u + py;
        if (ty >= h)
        {
          continue;
        }
        for (size_t px = 0u; px < 4u; ++px)
        {
          const size_t tx = bx * 4u + px;
          if (tx >= w)
          {
            continue;
          }
          const size_t dIdx = (ty * w + tx) * 4u;
          const auto& pxRgba = rgba[py * 4u + px];
          out.pixels[dIdx + 0u] = pxRgba[0];
          out.pixels[dIdx + 1u] = pxRgba[1];
          out.pixels[dIdx + 2u] = pxRgba[2];
          out.pixels[dIdx + 3u] = pxRgba[3];
        }
      }
    }
  }

  return out;
}

std::string stripDiffuseSuffix(std::string stem)
{
  static constexpr auto Suffixes = std::to_array<std::string_view>(
    {"_basecolor", "_diffuse", "_albedo", "_diff", "_d"});
  for (const auto suffix : Suffixes)
  {
    if (
      stem.size() > suffix.size()
      && kdl::ci::str_is_equal(
        std::string_view{stem}.substr(stem.size() - suffix.size()), suffix))
    {
      stem.resize(stem.size() - suffix.size());
      break;
    }
  }
  return stem;
}

bool imageHasNonTrivialAlpha(const img::Image& image)
{
  for (size_t i = 3; i < image.pixels.size(); i += 4u)
  {
    if (image.pixels[i] != 255u)
    {
      return true;
    }
  }
  return false;
}

std::filesystem::path normalizeRelativeTexturePath(std::string_view materialName)
{
  auto s = std::string{materialName};
  std::ranges::replace(s, '\\', '/');
  while (!s.empty() && s.front() == '/')
  {
    s.erase(s.begin());
  }
  return std::filesystem::path{s};
}

} // namespace

HotspotRegionFit checkRegionImageFit(
  const HotspotIsland& island, const int sourceWidth, const int sourceHeight)
{
  if (sourceWidth <= 0 || sourceHeight <= 0)
  {
    return HotspotRegionFit::Fits;
  }
  if (sourceWidth > island.width || sourceHeight > island.height)
  {
    return HotspotRegionFit::ExceedsRegion;
  }
  if (sourceWidth < island.width || sourceHeight < island.height)
  {
    return HotspotRegionFit::SmallerThanRegion;
  }
  return HotspotRegionFit::Fits;
}

HotspotPackResult packSourcesIntoHotspotLayout(
  const std::vector<HotspotPackSource>& sources,
  const int layoutWidth,
  const int layoutHeight,
  const int snap,
  const int /* inset */,
  const double density,
  const uint32_t startId)
{
  auto result = HotspotPackResult{};
  const int step = std::max(1, snap);
  (void)density;

  int cursorX = 0;
  int cursorY = 0;
  int shelfHeight = 0;
  uint32_t nextId = startId;

  for (const auto& src : sources)
  {
    const int slotW = snapUp(src.width, step);
    const int slotH = snapUp(src.height, step);

    if (slotW > layoutWidth || slotH > layoutHeight)
    {
      result.unfittableMaterials.push_back(src.materialName);
      continue;
    }

    if (cursorX + slotW > layoutWidth)
    {
      cursorX = 0;
      cursorY += shelfHeight;
      shelfHeight = 0;
    }

    if (cursorY + slotH > layoutHeight)
    {
      result.unfittableMaterials.push_back(src.materialName);
      continue;
    }

    auto island = HotspotIsland{};
    island.id = nextId++;
    island.x = cursorX;
    island.y = cursorY;
    island.width = slotW;
    island.height = slotH;
    island.kind = HotspotIslandKind::Island;
    // Leave worldWidth/worldHeight = 0 (Auto) so resizing or changing sheet density stays synced.
    island.worldWidth = 0.0;
    island.worldHeight = 0.0;
    island.allowTurns = true;
    island.allowMirror = true;
    island.weight = 1.0;
    island.seed = generateRandomHotspotSeed();
    island.name = shortMaterialLabel(src.materialName);
    island.sourceMaterial = src.materialName;
    result.islands.push_back(std::move(island));

    cursorX += slotW;
    shelfHeight = std::max(shelfHeight, slotH);
  }

  return result;
}

std::optional<HotspotIsland> findFirstFreeHotspotSlot(
  const std::vector<HotspotIsland>& existing,
  const std::string& materialName,
  const int sourceWidth,
  const int sourceHeight,
  const int layoutWidth,
  const int layoutHeight,
  const int snap,
  const double density,
  const uint32_t islandId)
{
  const int step = std::max(1, snap);
  const int slotW = snapUp(sourceWidth, step);
  const int slotH = snapUp(sourceHeight, step);
  if (slotW > layoutWidth || slotH > layoutHeight)
  {
    return std::nullopt;
  }

  (void)density;

  // Partition existing valid islands into x-sorted axis rects and polygons for interval skipping
  struct RectSpan
  {
    int64_t x0;
    int64_t x1;
    int64_t y0;
    int64_t y1;
  };
  auto rects = std::vector<RectSpan>{};
  auto polys = std::vector<const HotspotIsland*>{};
  rects.reserve(existing.size());
  for (const auto& other : existing)
  {
    if (other.width <= 0 || other.height <= 0)
    {
      continue;
    }
    if (other.isPolygon())
    {
      polys.push_back(&other);
    }
    else
    {
      rects.push_back(RectSpan{
        static_cast<int64_t>(other.x),
        static_cast<int64_t>(other.x) + static_cast<int64_t>(other.width),
        static_cast<int64_t>(other.y),
        static_cast<int64_t>(other.y) + static_cast<int64_t>(other.height)});
    }
  }
  std::ranges::sort(rects, [](const auto& a, const auto& b) {
    return a.x0 < b.x0 || (a.x0 == b.x0 && a.x1 < b.x1);
  });

  auto yActiveRects = std::vector<RectSpan>{};
  auto yActivePolys = std::vector<const HotspotIsland*>{};
  yActiveRects.reserve(rects.size());
  yActivePolys.reserve(polys.size());

  auto candidate = HotspotIsland{};
  candidate.width = slotW;
  candidate.height = slotH;

  const int maxX = layoutWidth - slotW;
  const int maxY = layoutHeight - slotH;

  for (int y = 0; y <= maxY; y += step)
  {
    const int64_t cy0 = static_cast<int64_t>(y);
    const int64_t cy1 = cy0 + static_cast<int64_t>(slotH);
    yActiveRects.clear();
    for (const auto& r : rects)
    {
      if (r.y0 < cy1 && r.y1 > cy0)
      {
        yActiveRects.push_back(r);
      }
    }
    yActivePolys.clear();
    for (const auto* p : polys)
    {
      const int64_t py0 = static_cast<int64_t>(p->y);
      const int64_t py1 = py0 + static_cast<int64_t>(p->height);
      if (py0 < cy1 && py1 > cy0)
      {
        yActivePolys.push_back(p);
      }
    }

    size_t rIdx = 0u;
    int x = 0;
    while (x <= maxX)
    {
      const int64_t cx0 = static_cast<int64_t>(x);
      const int64_t cx1 = cx0 + static_cast<int64_t>(slotW);
      while (rIdx < yActiveRects.size() && yActiveRects[rIdx].x1 <= cx0)
      {
        ++rIdx;
      }
      if (rIdx < yActiveRects.size() && yActiveRects[rIdx].x0 < cx1)
      {
        const int64_t endX = yActiveRects[rIdx].x1;
        const int64_t nextX =
          (endX > cx0)
            ? (((endX + static_cast<int64_t>(step) - 1) / static_cast<int64_t>(step))
               * static_cast<int64_t>(step))
            : (cx0 + static_cast<int64_t>(step));
        if (nextX > static_cast<int64_t>(maxX))
        {
          break;
        }
        x = static_cast<int>(nextX);
        ++rIdx;
        continue;
      }

      candidate.x = x;
      candidate.y = y;
      bool blockedByPoly = false;
      for (const auto* poly : yActivePolys)
      {
        if (hotspotIslandsOverlap(candidate, *poly))
        {
          blockedByPoly = true;
          break;
        }
      }
      if (!blockedByPoly)
      {
        auto island = HotspotIsland{};
        island.id = islandId;
        island.x = x;
        island.y = y;
        island.width = slotW;
        island.height = slotH;
        island.kind = HotspotIslandKind::Island;
        island.worldWidth = 0.0;
        island.worldHeight = 0.0;
        island.allowTurns = true;
        island.allowMirror = true;
        island.weight = 1.0;
        island.seed = generateRandomHotspotSeed();
        island.name = shortMaterialLabel(materialName);
        island.sourceMaterial = materialName;
        return island;
      }
      x += step;
    }
  }

  return std::nullopt;
}

std::optional<Palette> loadGamePalette(
  const fs::FileSystem& fs, const MaterialConfig& materialConfig)
{
  if (materialConfig.palette.empty())
  {
    return std::nullopt;
  }
  auto fileRes = fs.openFile(materialConfig.palette);
  if (fileRes.is_error())
  {
    return std::nullopt;
  }
  auto palRes = loadPalette(*fileRes.value(), materialConfig.palette);
  if (palRes.is_error())
  {
    return std::nullopt;
  }
  return std::move(palRes.value());
}

namespace
{

class SingleFileFs final : public fs::FileSystem
{
private:
  std::shared_ptr<fs::File> m_file;

public:
  explicit SingleFileFs(std::shared_ptr<fs::File> file)
    : m_file{std::move(file)}
  {
  }

  Result<std::filesystem::path> makeAbsolute(
    const std::filesystem::path& path) const override
  {
    return path;
  }

  fs::PathInfo pathInfo(const std::filesystem::path&) const override
  {
    return m_file ? fs::PathInfo::File : fs::PathInfo::Unknown;
  }

  Result<void> reload() override { return kdl::void_success; }

  const fs::FileSystemMetadata* metadata(
    const std::filesystem::path&, const std::string&) const override
  {
    return nullptr;
  }

protected:
  Result<std::vector<std::filesystem::path>> doFind(
    const std::filesystem::path&, const fs::TraversalMode&) const override
  {
    return std::vector<std::filesystem::path>{};
  }

  Result<std::shared_ptr<fs::File>> doOpenFile(
    const std::filesystem::path&) const override
  {
    if (!m_file)
    {
      return Error{"No file bound"};
    }
    return m_file;
  }
};

std::vector<std::filesystem::path> collectPbrImageCandidatePaths(
  const fs::FileSystem& fs,
  const std::filesystem::path& imagePath,
  const MaterialConfig* materialConfig)
{
  if (imagePath.empty())
  {
    return {};
  }

  auto normalizedStr = imagePath.generic_string();
  std::ranges::replace(normalizedStr, '\\', '/');
  while (!normalizedStr.empty() && normalizedStr.front() == '/')
  {
    normalizedStr.erase(normalizedStr.begin());
  }
  if (normalizedStr.empty())
  {
    return {};
  }
  if (kdl::ci::str_is_equal(normalizedStr, "_white"))
  {
    normalizedStr = "guis/assets/white";
  }
  else if (kdl::ci::str_is_equal(normalizedStr, "_black"))
  {
    normalizedStr = "textures/black";
  }

  const auto baseNormalized = std::filesystem::path{normalizedStr};

  auto extensions = std::vector<std::filesystem::path>{};
  auto seenExt = std::unordered_set<std::string>{};
  const auto addExt = [&](const std::filesystem::path& ext) {
    const auto lower = kdl::str_to_lower(ext.string());
    if (!lower.empty() && seenExt.insert(lower).second)
    {
      extensions.push_back(ext);
    }
  };
  if (materialConfig)
  {
    for (const auto& ext : materialConfig->extensions)
    {
      addExt(ext);
    }
  }
  for (const auto* ext :
       {".png", ".tga", ".jpg", ".jpeg", ".bmp", ".dds", ".wal", ".m8", ".m32", ".d", ".c"})
  {
    addExt(std::filesystem::path{ext});
  }

  auto candidates = std::vector<std::filesystem::path>{};
  auto seenCand = std::unordered_set<std::string>{};
  const auto addCandidate = [&](const std::filesystem::path& p) {
    if (p.empty())
    {
      return;
    }
    const auto key = kdl::str_to_lower(p.generic_string());
    if (seenCand.insert(key).second)
    {
      candidates.push_back(p);
    }
  };
  const auto addBaseAndExts = [&](const std::filesystem::path& p) {
    addCandidate(p);
    const auto stripped = p.has_extension() ? kdl::path_remove_extension(p) : p;
    for (const auto& ext : extensions)
    {
      auto swapped = stripped;
      swapped += ext;
      addCandidate(swapped);
    }
  };

  auto roots = std::vector<std::filesystem::path>{baseNormalized};
  if (materialConfig && !materialConfig->root.empty())
  {
    const auto rootPrefix = kdl::str_to_lower(materialConfig->root.generic_string()) + "/";
    if (!kdl::str_to_lower(normalizedStr).starts_with(rootPrefix))
    {
      roots.push_back(materialConfig->root / baseNormalized);
    }
  }

  auto searchPrefixes = std::vector<std::filesystem::path>{};
  auto seenPrefix = std::unordered_set<std::string>{};
  const auto addPrefix = [&](const std::filesystem::path& prefix) {
    const auto key = kdl::str_to_lower(prefix.generic_string());
    if (!key.empty() && seenPrefix.insert(key).second)
    {
      searchPrefixes.push_back(prefix);
    }
  };
  if (materialConfig)
  {
    for (const auto& sp : materialConfig->shaderImageSearchPaths)
    {
      addPrefix(sp);
    }
  }
  addPrefix(std::filesystem::path{"dds"});

  for (const auto& r : roots)
  {
    addBaseAndExts(r);
  }
  for (const auto& prefix : searchPrefixes)
  {
    for (const auto& r : roots)
    {
      addBaseAndExts(prefix / r);
    }
  }

  auto existing = std::vector<std::filesystem::path>{};
  for (const auto& cand : candidates)
  {
    if (fs.pathInfo(cand) == fs::PathInfo::File)
    {
      existing.push_back(cand);
    }
  }
  return existing;
}

std::optional<ResolvedMaterialImageFile> resolvePbrImageFileFromFs(
  const fs::FileSystem& fs,
  const std::filesystem::path& imagePath,
  const MaterialConfig* materialConfig,
  std::string_view materialName)
{
  for (const auto& cand : collectPbrImageCandidatePaths(fs, imagePath, materialConfig))
  {
    auto fileRes = fs.openFile(cand);
    if (fileRes.is_success() && fileRes.value() != nullptr)
    {
      return ResolvedMaterialImageFile{
        std::move(fileRes).value(), cand, std::string{materialName}};
    }
  }

  return std::nullopt;
}

std::vector<std::filesystem::path> collectMaterialPbrChannelPaths(
  const gl::Material& material, const std::string_view channel)
{
  const auto basePath = !material.diffuseMapPath().empty()   ? material.diffuseMapPath()
                        : !material.previewImagePath().empty() ? material.previewImagePath()
                        : !material.relativePath().empty()     ? material.relativePath()
                                                               : std::filesystem::path{material.name()};

  auto paths = std::vector<std::filesystem::path>{};
  if (kdl::ci::str_is_equal(channel, "normal") || kdl::ci::str_is_equal(channel, "bump"))
  {
    if (!material.bumpMapPath().empty())
    {
      paths.push_back(material.bumpMapPath());
    }
    if (!basePath.empty())
    {
      const auto stem = stripDiffuseSuffix(basePath.stem().string());
      for (const auto* suffix : {"_local", "_n", "_norm", "_normal"})
      {
        auto guess = basePath;
        guess.replace_filename(stem + suffix);
        paths.push_back(std::move(guess));
      }
    }
    return paths;
  }

  if (kdl::ci::str_is_equal(channel, "rmao") || kdl::ci::str_is_equal(channel, "specular"))
  {
    if (!material.specularMapPath().empty())
    {
      paths.push_back(material.specularMapPath());
    }
    if (!basePath.empty())
    {
      const auto stem = stripDiffuseSuffix(basePath.stem().string());
      for (const auto* suffix : {"_rmaod", "_rmao"})
      {
        auto guess = basePath;
        guess.replace_filename(stem + suffix);
        paths.push_back(std::move(guess));
      }
    }
    return paths;
  }

  for (const auto& cand : {
         material.previewImagePath(),
         material.diffuseMapPath(),
         material.relativePath(),
         std::filesystem::path{material.name()}})
  {
    if (!cand.empty())
    {
      paths.push_back(cand);
    }
  }
  return paths;
}

} // namespace

std::optional<img::Image> decodeResolvedPbrImageFile(
  const ResolvedMaterialImageFile& resolved, const std::optional<Palette>& palette)
{
  if (!resolved.file)
  {
    return std::nullopt;
  }
  try
  {
    const auto singleFs = SingleFileFs{resolved.file};
    if (auto texRes = loadTexture(
          resolved.virtualPath, resolved.materialName, singleFs, palette);
        texRes.is_success())
    {
      if (auto converted = textureToImgImage(texRes.value()))
      {
        return converted;
      }
    }
    auto reader = resolved.file->reader().buffer();
    auto decoded = img::decodeImage(
      reinterpret_cast<const unsigned char*>(reader.begin()), reader.size());
    if (decoded.is_success())
    {
      return std::move(decoded.value());
    }
  }
  catch (...)
  {
    return std::nullopt;
  }
  return std::nullopt;
}

std::optional<img::Image> decodeFirstResolvedPbrImageFile(
  const std::vector<ResolvedMaterialImageFile>& candidates,
  const std::optional<Palette>& palette)
{
  for (const auto& resolved : candidates)
  {
    if (auto img = decodeResolvedPbrImageFile(resolved, palette))
    {
      return img;
    }
  }
  return std::nullopt;
}

std::vector<ResolvedMaterialImageFile> resolveMaterialPbrChannelFiles(
  const gl::Material& material,
  const fs::FileSystem& fs,
  const std::string_view channel,
  const MaterialConfig* materialConfig)
{
  constexpr size_t MaxCandidatesPerMaterial = 4u;
  auto out = std::vector<ResolvedMaterialImageFile>{};
  auto seenPaths = std::unordered_set<std::string>{};
  for (const auto& baseCand : collectMaterialPbrChannelPaths(material, channel))
  {
    for (const auto& cand : collectPbrImageCandidatePaths(fs, baseCand, materialConfig))
    {
      const auto lowerKey = kdl::str_to_lower(cand.generic_string());
      if (!seenPaths.insert(lowerKey).second)
      {
        continue;
      }
      auto fileRes = fs.openFile(cand);
      if (fileRes.is_success() && fileRes.value() != nullptr)
      {
        out.push_back(ResolvedMaterialImageFile{
          std::move(fileRes).value(), cand, material.name()});
        if (out.size() >= MaxCandidatesPerMaterial)
        {
          return out;
        }
      }
    }
  }
  return out;
}

std::optional<ResolvedMaterialImageFile> resolveMaterialPbrChannelFile(
  const gl::Material& material,
  const fs::FileSystem& fs,
  const std::string_view channel,
  const MaterialConfig* materialConfig)
{
  for (const auto& cand : collectMaterialPbrChannelPaths(material, channel))
  {
    if (auto resolved =
          resolvePbrImageFileFromFs(fs, cand, materialConfig, material.name()))
    {
      return resolved;
    }
  }
  return std::nullopt;
}

std::optional<img::Image> loadPbrImageFromFs(
  const fs::FileSystem& fs,
  const std::filesystem::path& imagePath,
  const MaterialConfig* materialConfig,
  const std::optional<Palette>& palette,
  std::string_view materialName)
{
  for (const auto& cand : collectPbrImageCandidatePaths(fs, imagePath, materialConfig))
  {
    auto fileRes = fs.openFile(cand);
    if (fileRes.is_error() || fileRes.value() == nullptr)
    {
      continue;
    }
    const auto resolved = ResolvedMaterialImageFile{
      std::move(fileRes).value(), cand, std::string{materialName}};
    if (auto img = decodeResolvedPbrImageFile(resolved, palette))
    {
      return img;
    }
  }
  return std::nullopt;
}

std::optional<img::Image> loadMaterialPbrChannelImage(
  const gl::Material& material,
  const fs::FileSystem& fs,
  std::string_view channel,
  const MaterialConfig* materialConfig,
  const std::optional<Palette>& palette)
{
  for (const auto& cand : collectMaterialPbrChannelPaths(material, channel))
  {
    if (auto img = loadPbrImageFromFs(fs, cand, materialConfig, palette, material.name()))
    {
      return img;
    }
  }
  return std::nullopt;
}

Result<HotspotAtlasBakeResult> bakeHotspotAtlas(
  const HotspotSheet& sheet,
  const gl::MaterialManager& materialManager,
  const fs::FileSystem& fs,
  const HotspotAtlasBakeOptions& options)
{
  if (options.layoutWidth <= 0 || options.layoutHeight <= 0)
  {
    return Error{"Invalid atlas layout dimensions"};
  }
  if (options.layoutWidth > 8192 || options.layoutHeight > 8192)
  {
    return Error{"Atlas layout dimensions exceed maximum supported size (8192x8192)"};
  }
  if (options.materialName.empty())
  {
    return Error{"Atlas material name is empty"};
  }

  auto baseImg = img::Image{
    static_cast<size_t>(options.layoutWidth),
    static_cast<size_t>(options.layoutHeight),
    {},
    img::ImageAlphaDomain::Opaque};
  auto normalImg = baseImg;
  auto rmaoImg = baseImg;

  fillSolidRgba(baseImg, 128, 128, 128, 255);
  fillSolidRgba(normalImg, 128, 128, 255, 255);
  fillSolidRgba(rmaoImg, 200, 0, 255, 255);

  auto result = HotspotAtlasBakeResult{};
  bool anyDisplacementAlpha = false;

  const auto defaultMatName =
    sheet.materials.empty() ? std::string{} : sheet.materials.front();

  const auto cropIfSingleSource =
    [&](
      const img::Image& fullImg,
      const HotspotIsland& island,
      std::optional<img::Image>& tempCrop) -> const img::Image* {
    if (!sheet.looseMode && island.sourceMaterial.empty() && sheet.imageWidth > 0
        && sheet.imageHeight > 0)
    {
      const double sx =
        static_cast<double>(fullImg.width) / static_cast<double>(sheet.imageWidth);
      const double sy =
        static_cast<double>(fullImg.height) / static_cast<double>(sheet.imageHeight);
      const int cx = static_cast<int>(std::lround(island.x * sx));
      const int cy = static_cast<int>(std::lround(island.y * sy));
      const int cw = std::max(1, static_cast<int>(std::lround(island.width * sx)));
      const int ch = std::max(1, static_cast<int>(std::lround(island.height * sy)));
      if (
        cx == 0 && cy == 0 && static_cast<size_t>(cw) == fullImg.width
        && static_cast<size_t>(ch) == fullImg.height)
      {
        return &fullImg;
      }
      tempCrop = cropSubImage(fullImg, cx, cy, cw, ch);
      return &(*tempCrop);
    }
    return &fullImg;
  };

  // Pre-count material usage across islands so decoded PBR textures are cached across
  // shared islands (e.g. 40-island single-source atlas decodes once instead of 3*40 times)
  // and evicted immediately once a material's last island finishes (bounding peak RAM on
  // large multi-material loose atlases).
  auto remainingUses = std::unordered_map<const gl::Material*, size_t>{};
  remainingUses.reserve(sheet.islands.size());
  for (const auto& island : sheet.islands)
  {
    const auto& srcMatName =
      !island.sourceMaterial.empty() ? island.sourceMaterial : defaultMatName;
    if (!srcMatName.empty())
    {
      if (const auto* mat = materialManager.material(srcMatName))
      {
        ++remainingUses[mat];
      }
    }
  }

  struct CachedMaterialChannels
  {
    std::array<bool, 3> loaded = {false, false, false};
    std::array<std::optional<img::Image>, 3> images;
  };
  auto channelCache = std::unordered_map<const gl::Material*, CachedMaterialChannels>{};

  const auto loadCachedChannel =
    [&](const gl::Material* mat, const size_t chIdx, const std::string_view chName)
      -> const img::Image* {
    auto& entry = channelCache[mat];
    if (!entry.loaded[chIdx])
    {
      entry.loaded[chIdx] = true;
      entry.images[chIdx] = loadMaterialPbrChannelImage(
        *mat, fs, chName, options.materialConfig, options.palette);
    }
    return entry.images[chIdx] ? &(*entry.images[chIdx]) : nullptr;
  };

  for (const auto& island : sheet.islands)
  {
    const auto& srcMatName =
      !island.sourceMaterial.empty() ? island.sourceMaterial : defaultMatName;
    if (srcMatName.empty())
    {
      result.warnings.push_back(
        fmt::format("Region '{}' has no assigned source material", island.name));
      continue;
    }

    const auto* mat = materialManager.material(srcMatName);
    if (!mat)
    {
      result.warnings.push_back(
        fmt::format("Source material '{}' not found in material manager", srcMatName));
      continue;
    }

    const auto polyMap = island.isPolygon()
                           ? std::optional<PolygonDilationMap>{buildPolygonDilationMap(
                               island, options.inset)}
                           : std::nullopt;
    const int islandInsetU =
      (island.kind == HotspotIslandKind::TrimU) ? 0 : options.inset;
    const int islandInsetV =
      (island.kind == HotspotIslandKind::TrimV) ? 0 : options.inset;

    if (const auto* diff = loadCachedChannel(mat, 0u, "colour"))
    {
      auto tempCrop = std::optional<img::Image>{};
      const auto* cropped = cropIfSingleSource(*diff, island, tempCrop);
      const auto fit = checkRegionImageFit(
        island, static_cast<int>(cropped->width), static_cast<int>(cropped->height));
      if (fit == HotspotRegionFit::ExceedsRegion)
      {
        result.warnings.push_back(fmt::format(
          "Region '{}' source '{}' ({}x{}) exceeds region ({}x{}); clipped without "
          "resizing",
          island.name,
          srcMatName,
          cropped->width,
          cropped->height,
          island.width,
          island.height));
      }
      if (polyMap)
      {
        blitPolygonRegionWithInsetDilation(baseImg, *cropped, *polyMap);
      }
      else
      {
        blitRegionWithInsetPadding(
          baseImg,
          *cropped,
          island.x,
          island.y,
          island.width,
          island.height,
          islandInsetU,
          islandInsetV);
      }
    }
    else
    {
      result.warnings.push_back(
        fmt::format("Could not decode basecolor image for '{}'", srcMatName));
    }

    if (const auto* norm = loadCachedChannel(mat, 1u, "normal"))
    {
      auto tempCrop = std::optional<img::Image>{};
      const auto* cropped = cropIfSingleSource(*norm, island, tempCrop);
      if (polyMap)
      {
        blitPolygonRegionWithInsetDilation(normalImg, *cropped, *polyMap);
      }
      else
      {
        blitRegionWithInsetPadding(
          normalImg,
          *cropped,
          island.x,
          island.y,
          island.width,
          island.height,
          islandInsetU,
          islandInsetV);
      }
    }

    if (const auto* rmao = loadCachedChannel(mat, 2u, "rmao"))
    {
      auto tempCrop = std::optional<img::Image>{};
      const auto* cropped = cropIfSingleSource(*rmao, island, tempCrop);
      if (imageHasNonTrivialAlpha(*cropped))
      {
        anyDisplacementAlpha = true;
      }
      if (polyMap)
      {
        blitPolygonRegionWithInsetDilation(rmaoImg, *cropped, *polyMap);
      }
      else
      {
        blitRegionWithInsetPadding(
          rmaoImg,
          *cropped,
          island.x,
          island.y,
          island.width,
          island.height,
          islandInsetU,
          islandInsetV);
      }
    }

    if (const auto useIt = remainingUses.find(mat);
        useIt != remainingUses.end() && useIt->second > 0u)
    {
      if (--useIt->second == 0u)
      {
        channelCache.erase(mat);
      }
    }
  }

  const auto relBase = normalizeRelativeTexturePath(options.materialName);
  const auto baseStem = relBase.stem().string();
  const auto relDir = relBase.parent_path();

  const auto texOutDir =
    relDir.empty() ? options.outputTexturesDir : (options.outputTexturesDir / relDir);
  result.baseColorPath = (texOutDir / (baseStem + ".png")).lexically_normal();
  result.normalPath = (texOutDir / (baseStem + "_local.png")).lexically_normal();
  result.hasDisplacementAlpha = anyDisplacementAlpha;
  const auto rmaoSuffix = anyDisplacementAlpha ? "_rmaod.png" : "_rmao.png";
  result.rmaoPath = (texOutDir / (baseStem + rmaoSuffix)).lexically_normal();

  if (auto r = img::savePng(baseImg, result.baseColorPath); r.is_error())
  {
    return std::get<Error>(r.error());
  }
  if (auto r = img::savePng(normalImg, result.normalPath); r.is_error())
  {
    return std::get<Error>(r.error());
  }
  if (auto r = img::savePng(rmaoImg, result.rmaoPath); r.is_error())
  {
    return std::get<Error>(r.error());
  }

  // Write `.mtr` file with engine-standard Doom 3 BFG PBR stage paths
  auto mtrDir = options.outputMaterialsDir;
  if (!mtrDir.empty())
  {
    auto ec = std::error_code{};
    std::filesystem::create_directories(mtrDir, ec);
    if (ec)
    {
      return Error{fmt::format("Could not create materials dir {}: {}", mtrDir, ec.message())};
    }
  }

  result.mtrPath = (mtrDir / (baseStem + ".mtr")).lexically_normal();
  const auto matDeclPath = relBase.generic_string();
  const auto rmaoDeclSuffix = anyDisplacementAlpha ? "_rmaod" : "_rmao";
  const auto mtrText = fmt::format(
    "{}\n"
    "{{\n"
    "\tqer_editorimage\t{}\n"
    "\tbasecolormap\t{}\n"
    "\tbumpmap\t\t{}_local\n"
    "\tspecularmap\t{}{}\n"
    "}}\n",
    matDeclPath,
    matDeclPath,
    matDeclPath,
    matDeclPath,
    matDeclPath,
    rmaoDeclSuffix);

  auto out = std::ofstream{result.mtrPath, std::ios::binary | std::ios::trunc};
  if (!out.is_open())
  {
    return Error{fmt::format("Could not write material file {}", result.mtrPath)};
  }
  out.write(mtrText.data(), static_cast<std::streamsize>(mtrText.size()));
  out.flush();
  if (!out.good())
  {
    return Error{fmt::format("Failed writing material file {}", result.mtrPath)};
  }

  return result;
}

} // namespace tb::mdl
