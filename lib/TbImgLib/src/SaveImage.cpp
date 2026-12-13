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

#include "img/SaveImage.h"

#include "FreeImage.h"
#include "InitFreeImage.h"

#include "kd/resource.h"

#include <fmt/format.h>
#include <fmt/std.h>

#include <cstring>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

namespace tb::img
{
namespace
{

constexpr bool nativeOrderIsBgra()
{
  if constexpr (
    FI_RGBA_RED == 0 && FI_RGBA_GREEN == 1 && FI_RGBA_BLUE == 2 && FI_RGBA_ALPHA == 3)
  {
    return false;
  }

  if constexpr (
    FI_RGBA_BLUE == 0 && FI_RGBA_GREEN == 1 && FI_RGBA_RED == 2 && FI_RGBA_ALPHA == 3)
  {
    return true;
  }

  throw std::runtime_error{"Expected FreeImage to use RGBA or BGRA"};
}

} // namespace

Result<void> savePng(const Image& image, const std::filesystem::path& path)
{
  if (image.width == 0 || image.height == 0)
  {
    return Error{fmt::format("Cannot save empty image ({}x{})", image.width, image.height)};
  }

  const auto expectedBytes = image.width * image.height * 4u;
  if (image.pixels.size() != expectedBytes)
  {
    return Error{fmt::format(
      "Image pixel buffer size mismatch: expected {}, got {}",
      expectedBytes,
      image.pixels.size())};
  }

  if (const auto parent = path.parent_path(); !parent.empty())
  {
    auto ec = std::error_code{};
    std::filesystem::create_directories(parent, ec);
    if (ec)
    {
      return Error{fmt::format("Could not create directory {}: {}", parent, ec.message())};
    }
  }

  if (
    image.width > static_cast<size_t>(std::numeric_limits<int>::max() / 4)
    || image.height > static_cast<size_t>(std::numeric_limits<int>::max()))
  {
    return Error{fmt::format("Image dimensions too large ({}x{})", image.width, image.height)};
  }

  try
  {
    InitFreeImage::initialize();

    const int w = static_cast<int>(image.width);
    const int h = static_cast<int>(image.height);
    auto bitmap = kdl::resource{
      FreeImage_Allocate(w, h, 32, FI_RGBA_RED_MASK, FI_RGBA_GREEN_MASK, FI_RGBA_BLUE_MASK),
      FreeImage_Unload};

    if (!bitmap)
    {
      return Error{"FreeImage could not build bitmap for PNG export"};
    }

    // Stream top-down RGBA8 rows directly into FreeImage's bottom-up scanlines,
    // eliminating both the full-image RGBA->BGRA copy and FreeImage_FlipVertical.
    const size_t rowBytes = image.width * 4u;
    const unsigned char* const srcPixels = image.pixels.data();
    for (int y = 0; y < h; ++y)
    {
      const unsigned char* const srcRow = srcPixels + static_cast<size_t>(y) * rowBytes;
      unsigned char* const dstRow = FreeImage_GetScanLine(*bitmap, h - 1 - y);
      if constexpr (nativeOrderIsBgra())
      {
        for (size_t x = 0; x < rowBytes; x += 4u)
        {
          dstRow[x + 0] = srcRow[x + 2];
          dstRow[x + 1] = srcRow[x + 1];
          dstRow[x + 2] = srcRow[x + 0];
          dstRow[x + 3] = srcRow[x + 3];
        }
      }
      else
      {
        std::memcpy(dstRow, srcRow, rowBytes);
      }
    }

#ifdef _WIN32
    const auto ok = FreeImage_SaveU(FIF_PNG, *bitmap, path.wstring().c_str(), 0) == TRUE;
#else
    const auto ok = FreeImage_Save(FIF_PNG, *bitmap, path.string().c_str(), 0) == TRUE;
#endif
    if (!ok)
    {
      return Error{fmt::format("FreeImage failed to write PNG: {}", path)};
    }

    return kdl::void_success;
  }
  catch (const std::exception& e)
  {
    return Error{e.what()};
  }
}

} // namespace tb::img
