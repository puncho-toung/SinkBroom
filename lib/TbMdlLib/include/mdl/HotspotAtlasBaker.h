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

#include "base/Result.h"
#include "img/Image.h"
#include "mdl/HotspotSheet.h"
#include "mdl/Palette.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tb
{
namespace fs
{
class File;
class FileSystem;
} // namespace fs

namespace gl
{
class Material;
class MaterialManager;
} // namespace gl

namespace mdl
{
struct MaterialConfig;

enum class HotspotRegionFit
{
  Fits,
  SmallerThanRegion,
  ExceedsRegion,
};

struct HotspotPackSource
{
  std::string materialName;
  int width = 256;
  int height = 256;
};

struct HotspotPackResult
{
  std::vector<HotspotIsland> islands;
  std::vector<std::string> unfittableMaterials;
};

struct HotspotAtlasBakeOptions
{
  // Directory where <atlasName>.mtr is written (e.g. <mod>/materials)
  std::filesystem::path outputMaterialsDir;
  // Directory where <atlasName>.png, _local.png, _rmao(d).png are written
  std::filesystem::path outputTexturesDir;
  // Material / texture relative base name, e.g. "textures/hotspots/my_sheet"
  std::string materialName;
  int layoutWidth = 2048;
  int layoutHeight = 2048;
  int inset = HotspotDefaultInset;
  const MaterialConfig* materialConfig = nullptr;
  std::optional<Palette> palette;
};

struct HotspotAtlasBakeResult
{
  std::filesystem::path baseColorPath;
  std::filesystem::path normalPath;
  std::filesystem::path rmaoPath;
  std::filesystem::path mtrPath;
  bool hasDisplacementAlpha = false;
  std::vector<std::string> warnings;
};

/**
 * Checks whether a source texture of `(sourceWidth, sourceHeight)` fits inside `island`
 * without force-resizing (D28 bake-flow ruling).
 */
HotspotRegionFit checkRegionImageFit(
  const HotspotIsland& island, int sourceWidth, int sourceHeight);

/**
 * Deterministically packs source textures into a layout top-to-bottom, snapping every
 * region corner to `snap` (64 texels by default). Preserves native source dimensions
 * (never force-resizes). Sources that cannot fit are returned in `unfittableMaterials`.
 */
HotspotPackResult packSourcesIntoHotspotLayout(
  const std::vector<HotspotPackSource>& sources,
  int layoutWidth,
  int layoutHeight,
  int snap = HotspotDefaultSnap,
  int inset = HotspotDefaultInset,
  double density = HotspotDefaultDensity,
  uint32_t startId = 1);

/**
 * Finds the first non-overlapping snapped slot in `[0, layoutWidth) x [0, layoutHeight)`
 * for a single new material without moving or modifying any existing islands.
 * Returns `std::nullopt` if no slot fits.
 */
std::optional<HotspotIsland> findFirstFreeHotspotSlot(
  const std::vector<HotspotIsland>& existing,
  const std::string& materialName,
  int sourceWidth,
  int sourceHeight,
  int layoutWidth,
  int layoutHeight,
  int snap = HotspotDefaultSnap,
  double density = HotspotDefaultDensity,
  uint32_t islandId = 1);

/**
 * Loads the game's palette from `fs` if `materialConfig.palette` is configured.
 */
std::optional<Palette> loadGamePalette(
  const fs::FileSystem& fs, const MaterialConfig& materialConfig);

/**
 * Resolves and decodes an image path from `fs` (searching `materialConfig` extensions,
 * `shaderImageSearchPaths` such as `_tb/`, classic `dds/` mirrors, and legacy formats
 * via `loadTexture` + S3TC DXT1/DXT3/DXT5 software decompression).
 */
std::optional<img::Image> loadPbrImageFromFs(
  const fs::FileSystem& fs,
  const std::filesystem::path& imagePath,
  const MaterialConfig* materialConfig = nullptr,
  const std::optional<Palette>& palette = std::nullopt,
  std::string_view materialName = {});

/**
 * Resolves and decodes a PBR channel image (`"colour"`, `"normal"`, `"rmao"`) for a
 * material from `fs`.
 */
std::optional<img::Image> loadMaterialPbrChannelImage(
  const gl::Material& material,
  const fs::FileSystem& fs,
  std::string_view channel,
  const MaterialConfig* materialConfig = nullptr,
  const std::optional<Palette>& palette = std::nullopt);

/**
 * Self-contained file handle opened on the GUI/owner thread so image decoding can run
 * safely on a background worker thread without touching FileSystem, MaterialManager,
 * or gl::Material.
 */
struct ResolvedMaterialImageFile
{
  std::shared_ptr<fs::File> file;
  std::filesystem::path virtualPath;
  std::string materialName;
};

std::optional<ResolvedMaterialImageFile> resolveMaterialPbrChannelFile(
  const gl::Material& material,
  const fs::FileSystem& fs,
  std::string_view channel,
  const MaterialConfig* materialConfig = nullptr);

std::vector<ResolvedMaterialImageFile> resolveMaterialPbrChannelFiles(
  const gl::Material& material,
  const fs::FileSystem& fs,
  std::string_view channel,
  const MaterialConfig* materialConfig = nullptr);

std::optional<img::Image> decodeResolvedPbrImageFile(
  const ResolvedMaterialImageFile& resolved,
  const std::optional<Palette>& palette = std::nullopt);

std::optional<img::Image> decodeFirstResolvedPbrImageFile(
  const std::vector<ResolvedMaterialImageFile>& candidates,
  const std::optional<Palette>& palette = std::nullopt);

/**
 * Bakes all regions of `sheet` (Basecolor, Normal `_local`, and RMAO `_rmao`/`_rmaod`)
 * into a single unified PBR atlas + `.mtr` file. Never force-resizes source textures;
 * oversized sources are clipped with a warning.
 */
Result<HotspotAtlasBakeResult> bakeHotspotAtlas(
  const HotspotSheet& sheet,
  const gl::MaterialManager& materialManager,
  const fs::FileSystem& fs,
  const HotspotAtlasBakeOptions& options);

} // namespace mdl
} // namespace tb
