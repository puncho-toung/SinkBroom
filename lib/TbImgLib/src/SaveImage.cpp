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

  try
  {
    InitFreeImage::initialize();

    auto buffer = image.pixels;
    if constexpr (nativeOrderIsBgra())
    {
      for (size_t i = 0; i < buffer.size(); i += 4)
      {
        std::swap(buffer[i], buffer[i + 2]);
      }
    }

    auto bitmap = kdl::resource{
      FreeImage_ConvertFromRawBits(
        buffer.data(),
        static_cast<int>(image.width),
        static_cast<int>(image.height),
        static_cast<int>(image.width * 4u),
        32,
        FI_RGBA_RED_MASK,
        FI_RGBA_GREEN_MASK,
        FI_RGBA_BLUE_MASK,
        TRUE),
      FreeImage_Unload};

    if (!bitmap)
    {
      return Error{"FreeImage could not build bitmap for PNG export"};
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
