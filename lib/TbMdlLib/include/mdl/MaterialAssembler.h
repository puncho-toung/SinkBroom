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
#include "img/ImageFilters.h"
#include "mdl/HotspotSheet.h"

#include <array>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tb::mdl
{

enum class MaterialComponentSlot : size_t
{
  BaseColor = 0,
  Normal = 1,
  RmaoPacked = 2,
  Roughness = 3,
  Metallic = 4,
  AmbientOcclusion = 5,
  Displacement = 6,
  Emissive = 7,
  LegacySpecular = 8,
  Count = 9,
};

constexpr size_t MaterialComponentSlotCount =
  static_cast<size_t>(MaterialComponentSlot::Count);

enum class RmaoChannel : size_t
{
  Roughness = 0,
  Metallic = 1,
  AmbientOcclusion = 2,
  Height = 3,
};

constexpr size_t RmaoChannelCount = 4;

enum class RmaoChannelSource
{
  IndividualSlot,
  PackedChannel,
  Default,
};

enum class MaterialWorkflowMode
{
  PbrRmao,
  LegacySpecular,
};

struct MaterialShaderKeywords
{
  std::string surfaceType; // "" = None, or one of materialSurfaceTypes()
  bool twoSided = false;
  bool translucent = false;
  bool alphaTest = false;
  double alphaTestThreshold = 0.5;
  bool polygonOffset = false; // Decal / polygonOffset
  bool noShadows = false;
  bool noSelfShadow = false;
  bool nonsolid = false;
  std::string sortOrder;       // "" = default, or subview/opaque/decal/far/medium/close/...
  std::string advancedRawText; // verbatim lines appended inside material block

  bool operator==(const MaterialShaderKeywords&) const = default;
};

struct MaterialAssemblerSpec
{
  std::string name;
  std::string folder; // relative under textures/, e.g. "crypt/walls"
  MaterialWorkflowMode workflow = MaterialWorkflowMode::PbrRmao;
  bool includeDisplacementAlpha = false; // checkbox in front of RMAO alpha channel
  double defaultDensity = HotspotDefaultDensity; // 12.0 px/in
  MaterialShaderKeywords keywords;
  std::array<img::ImageFilterParams, MaterialComponentSlotCount> filters;
  std::array<img::ChannelAdjustParams, RmaoChannelCount> rmaoChannels;
  std::array<std::filesystem::path, MaterialComponentSlotCount> sourcePaths;

  bool operator==(const MaterialAssemblerSpec&) const = default;
};

struct MaterialAssemblerPresence
{
  bool hasBaseColor = false;
  bool hasNormal = false;
  bool hasRmao = false;
  bool hasEmissive = false;
  bool hasLegacySpecular = false;
};

struct MaterialAssemblerImages
{
  std::array<std::optional<img::Image>, MaterialComponentSlotCount> slotImages;

  bool hasSlot(MaterialComponentSlot slot) const;
  const img::Image* slotImage(MaterialComponentSlot slot) const;
  void setSlotImage(MaterialComponentSlot slot, img::Image image);
  void clearSlot(MaterialComponentSlot slot);
  void clearAll();

  bool hasAnyRmaoInput(bool includeDisplacementAlpha) const;
  MaterialAssemblerPresence presence(const MaterialAssemblerSpec& spec) const;
};

struct SavedMaterialResult
{
  std::filesystem::path mtrPath;
  std::string declPath; // e.g. "textures/crypt/walls/stone"
  std::vector<std::filesystem::path> writtenImagePaths;
};

struct LoadedMaterialResult
{
  MaterialAssemblerSpec spec;
  MaterialAssemblerImages images;
};

/**
 * Display name for a component slot (for dialogs and inspector headers).
 */
std::string_view materialComponentSlotLabel(MaterialComponentSlot slot);

MaterialComponentSlot slotForRmaoChannel(RmaoChannel channel);
std::optional<RmaoChannel> rmaoChannelForSlot(MaterialComponentSlot slot);
std::string_view rmaoChannelLabel(RmaoChannel channel);
std::string_view rmaoChannelShortLabel(RmaoChannel channel);
unsigned char rmaoChannelDefaultByte(RmaoChannel channel);
RmaoChannelSource rmaoChannelSource(
  const MaterialAssemblerSpec& spec,
  const MaterialAssemblerImages& images,
  RmaoChannel channel);
bool bakeRmaoChannel(
  MaterialAssemblerSpec& spec, MaterialAssemblerImages& images, RmaoChannel channel);

/**
 * Engine-recognized surface types from RBDOOM-3-BFG Material.cpp (empty string = None).
 */
const std::vector<std::string>& materialSurfaceTypes();

/**
 * Valid Doom 3 / RBDOOM `sort` order keywords (empty string = default/unspecified).
 */
const std::vector<std::string>& materialSortOrders();

/**
 * Sanitizes a material leaf name to lowercase `[a-z0-9_]`.
 */
std::string sanitizeMaterialIdentifier(std::string_view raw);

/**
 * Sanitizes a relative folder under `textures/` to forward-slash separated identifiers.
 */
std::string sanitizeMaterialFolder(std::string_view raw);

/**
 * Returns the full Doom 3 material decl path: `"textures/<folder>/<name>"`
 * (or `"textures/<name>"` when folder is empty).
 */
std::string materialDeclPath(std::string_view folder, std::string_view name);

/**
 * Returns the flat `.mtr` filename stored directly under `<modRoot>/materials/`.
 * Both RBDOOM-3-BFG and TrenchBroom scan `materials/` non-recursively.
 */
std::string materialMtrFilename(std::string_view folder, std::string_view name);

/**
 * Returns the relative texture path (without `.png` extension) for a suffixed image.
 */
std::string materialTextureStagePath(
  std::string_view folder, std::string_view name, std::string_view suffix);

/**
 * Returns the suffix used for the RMAO map (`"_rmaod"` if displacement alpha is enabled,
 * `"_rmao"` otherwise).
 */
std::string_view rmaoSuffix(bool includeDisplacementAlpha);

/**
 * Computes the filtered image for a single slot (or nullopt if the slot has no image).
 */
std::optional<img::Image> resolveFilteredSlotImage(
  const MaterialAssemblerSpec& spec,
  const MaterialAssemblerImages& images,
  MaterialComponentSlot slot);

/**
 * Computes the effective RMAO / RMAOD packed image from `RmaoPacked` and/or individual
 * Roughness, Metallic, AmbientOcclusion, and Displacement slots, applying per-slot filters
 * and honoring `spec.includeDisplacementAlpha`.
 */
std::optional<img::Image> resolveEffectiveRmaoImage(
  const MaterialAssemblerSpec& spec, const MaterialAssemblerImages& images);

/**
 * Generates the `{ ... }` material declaration body (with leading `{` and trailing `}`).
 * When `imagePathPrefixOverride` is non-empty, stage image paths use that prefix instead
 * of `materialDeclPath(spec.folder, spec.name)` (used by the live lit preview).
 */
std::string generateMaterialMtrBody(
  const MaterialAssemblerSpec& spec,
  const MaterialAssemblerPresence& presence,
  std::string_view imagePathPrefixOverride = {});

/**
 * Generates the complete `.mtr` file text (`<declPath>\n{\n...\n}\n`) with LF line endings.
 */
std::string generateMaterialMtrText(
  const MaterialAssemblerSpec& spec,
  const MaterialAssemblerPresence& presence,
  std::string_view imagePathPrefixOverride = {});

/**
 * Decodes an image file from disk into a canonical RGBA8 `img::Image`.
 */
Result<img::Image> loadImageFromDiskPath(const std::filesystem::path& path);

/**
 * Bakes all active component images (with filters applied and RMAO packed) into
 * auto-named PNG files under `<modRoot>/textures/<folder>/` and writes the `.mtr`
 * declaration flat under `<modRoot>/materials/<flat_name>.mtr`.
 * Never modifies external source files referenced in `spec.sourcePaths`.
 */
Result<SavedMaterialResult> saveAssembledMaterial(
  const std::filesystem::path& modRoot,
  const MaterialAssemblerSpec& spec,
  const MaterialAssemblerImages& images);

/**
 * Lists existing relative subfolders under `<modRoot>/textures/` (sorted, forward-slashed).
 */
std::vector<std::string> listExistingMaterialFolders(const std::filesystem::path& modRoot);

/**
 * Loads an existing `.mtr` file and its referenced textures back into a spec + image set.
 */
Result<LoadedMaterialResult> loadAssembledMaterialFromMtr(
  const std::filesystem::path& modRoot, const std::filesystem::path& mtrPath);

} // namespace tb::mdl
