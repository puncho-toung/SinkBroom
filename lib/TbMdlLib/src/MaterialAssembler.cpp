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

#include "mdl/MaterialAssembler.h"

#include "img/DecodeImage.h"
#include "img/SaveImage.h"

#include "kd/string_compare.h"
#include "kd/string_format.h"
#include "kd/string_utils.h"

#include <fmt/format.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>
#include <sstream>

namespace tb::mdl
{
namespace
{

constexpr size_t slotIdx(const MaterialComponentSlot slot)
{
  return static_cast<size_t>(slot);
}

constexpr size_t rmaoIdx(const RmaoChannel channel)
{
  return static_cast<size_t>(channel);
}

bool hasAnyRmaoChannelAdjustment(const MaterialAssemblerSpec& spec)
{
  for (size_t c = 0; c < 3u; ++c)
  {
    if (!spec.rmaoChannels[c].isIdentity())
    {
      return true;
    }
  }
  return spec.includeDisplacementAlpha && !spec.rmaoChannels[3u].isIdentity();
}

bool isValidImg(const std::optional<img::Image>& img)
{
  return img.has_value() && img->width > 0 && img->height > 0
         && img->pixels.size() >= img->width * img->height * 4;
}

std::string trimCopy(std::string_view sv)
{
  size_t b = 0;
  while (b < sv.size() && std::isspace(static_cast<unsigned char>(sv[b])))
  {
    ++b;
  }
  size_t e = sv.size();
  while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1])))
  {
    --e;
  }
  return std::string{sv.substr(b, e - b)};
}

std::string stripComment(std::string_view line)
{
  const auto pos = line.find("//");
  if (pos != std::string_view::npos)
  {
    return trimCopy(line.substr(0, pos));
  }
  return trimCopy(line);
}

std::optional<std::filesystem::path> resolveImagePathInModRoot(
  const std::filesystem::path& modRoot, std::string_view relPath)
{
  auto clean = std::string{relPath};
  std::replace(clean.begin(), clean.end(), '\\', '/');
  if (clean.empty())
  {
    return std::nullopt;
  }
  const auto base = modRoot / std::filesystem::path{clean};
  auto ec = std::error_code{};
  if (std::filesystem::is_regular_file(base, ec))
  {
    return base;
  }
  for (const auto* ext : {".png", ".tga", ".jpg", ".jpeg", ".dds", ".bmp"})
  {
    auto candidate = base;
    candidate += ext;
    if (std::filesystem::is_regular_file(candidate, ec))
    {
      return candidate;
    }
  }
  return std::nullopt;
}

} // namespace

bool MaterialAssemblerImages::hasSlot(const MaterialComponentSlot slot) const
{
  const auto idx = slotIdx(slot);
  return idx < MaterialComponentSlotCount && isValidImg(slotImages[idx]);
}

const img::Image* MaterialAssemblerImages::slotImage(
  const MaterialComponentSlot slot) const
{
  const auto idx = slotIdx(slot);
  if (idx < MaterialComponentSlotCount && isValidImg(slotImages[idx]))
  {
    return &(*slotImages[idx]);
  }
  return nullptr;
}

void MaterialAssemblerImages::setSlotImage(
  const MaterialComponentSlot slot, img::Image image)
{
  const auto idx = slotIdx(slot);
  if (idx < MaterialComponentSlotCount)
  {
    slotImages[idx] = std::move(image);
  }
}

void MaterialAssemblerImages::clearSlot(const MaterialComponentSlot slot)
{
  const auto idx = slotIdx(slot);
  if (idx < MaterialComponentSlotCount)
  {
    slotImages[idx].reset();
  }
}

void MaterialAssemblerImages::clearAll()
{
  for (auto& s : slotImages)
  {
    s.reset();
  }
}

bool MaterialAssemblerImages::hasAnyRmaoInput(const bool includeDisplacementAlpha) const
{
  return hasSlot(MaterialComponentSlot::RmaoPacked)
         || hasSlot(MaterialComponentSlot::Roughness)
         || hasSlot(MaterialComponentSlot::Metallic)
         || hasSlot(MaterialComponentSlot::AmbientOcclusion)
         || (includeDisplacementAlpha && hasSlot(MaterialComponentSlot::Displacement));
}

MaterialAssemblerPresence MaterialAssemblerImages::presence(
  const MaterialAssemblerSpec& spec) const
{
  return MaterialAssemblerPresence{
    .hasBaseColor = hasSlot(MaterialComponentSlot::BaseColor),
    .hasNormal = hasSlot(MaterialComponentSlot::Normal),
    .hasRmao = spec.workflow == MaterialWorkflowMode::PbrRmao
               && (hasAnyRmaoInput(spec.includeDisplacementAlpha)
                   || hasAnyRmaoChannelAdjustment(spec)),
    .hasEmissive = hasSlot(MaterialComponentSlot::Emissive),
    .hasLegacySpecular = spec.workflow == MaterialWorkflowMode::LegacySpecular
                         && hasSlot(MaterialComponentSlot::LegacySpecular),
  };
}

std::string_view materialComponentSlotLabel(const MaterialComponentSlot slot)
{
  switch (slot)
  {
    case MaterialComponentSlot::BaseColor:
      return "Base Color / Albedo";
    case MaterialComponentSlot::Normal:
      return "Normal Map (_local)";
    case MaterialComponentSlot::RmaoPacked:
      return "RMAO Packed (R=Rough, G=Metal, B=AO, A=Disp)";
    case MaterialComponentSlot::Roughness:
      return "Roughness (RMAO Red)";
    case MaterialComponentSlot::Metallic:
      return "Metallic (RMAO Green)";
    case MaterialComponentSlot::AmbientOcclusion:
      return "Ambient Occlusion (RMAO Blue)";
    case MaterialComponentSlot::Displacement:
      return "Height / Displacement (RMAO Alpha)";
    case MaterialComponentSlot::Emissive:
      return "Emissive / Glow (_glow)";
    case MaterialComponentSlot::LegacySpecular:
      return "Legacy Specular (_s)";
    case MaterialComponentSlot::Count:
      break;
  }
  return "Unknown";
}

MaterialComponentSlot slotForRmaoChannel(const RmaoChannel channel)
{
  switch (channel)
  {
    case RmaoChannel::Roughness:
      return MaterialComponentSlot::Roughness;
    case RmaoChannel::Metallic:
      return MaterialComponentSlot::Metallic;
    case RmaoChannel::AmbientOcclusion:
      return MaterialComponentSlot::AmbientOcclusion;
    case RmaoChannel::Height:
      return MaterialComponentSlot::Displacement;
  }
  return MaterialComponentSlot::Roughness;
}

std::optional<RmaoChannel> rmaoChannelForSlot(const MaterialComponentSlot slot)
{
  switch (slot)
  {
    case MaterialComponentSlot::Roughness:
      return RmaoChannel::Roughness;
    case MaterialComponentSlot::Metallic:
      return RmaoChannel::Metallic;
    case MaterialComponentSlot::AmbientOcclusion:
      return RmaoChannel::AmbientOcclusion;
    case MaterialComponentSlot::Displacement:
      return RmaoChannel::Height;
    case MaterialComponentSlot::BaseColor:
    case MaterialComponentSlot::Normal:
    case MaterialComponentSlot::RmaoPacked:
    case MaterialComponentSlot::Emissive:
    case MaterialComponentSlot::LegacySpecular:
    case MaterialComponentSlot::Count:
      break;
  }
  return std::nullopt;
}

std::string_view rmaoChannelLabel(const RmaoChannel channel)
{
  switch (channel)
  {
    case RmaoChannel::Roughness:
      return "Roughness";
    case RmaoChannel::Metallic:
      return "Metallic";
    case RmaoChannel::AmbientOcclusion:
      return "Ambient Occlusion";
    case RmaoChannel::Height:
      return "Height / Displacement";
  }
  return "Unknown";
}

std::string_view rmaoChannelShortLabel(const RmaoChannel channel)
{
  switch (channel)
  {
    case RmaoChannel::Roughness:
      return "Roughness";
    case RmaoChannel::Metallic:
      return "Metallic";
    case RmaoChannel::AmbientOcclusion:
      return "AO";
    case RmaoChannel::Height:
      return "Height";
  }
  return "Channel";
}

unsigned char rmaoChannelDefaultByte(const RmaoChannel channel)
{
  switch (channel)
  {
    case RmaoChannel::Roughness:
      return 204u;
    case RmaoChannel::Metallic:
      return 0u;
    case RmaoChannel::AmbientOcclusion:
      return 255u;
    case RmaoChannel::Height:
      return 128u;
  }
  return 0u;
}

RmaoChannelSource rmaoChannelSource(
  const MaterialAssemblerSpec& spec,
  const MaterialAssemblerImages& images,
  const RmaoChannel channel)
{
  if (channel == RmaoChannel::Height && !spec.includeDisplacementAlpha)
  {
    return RmaoChannelSource::Default;
  }
  if (images.hasSlot(slotForRmaoChannel(channel)))
  {
    return RmaoChannelSource::IndividualSlot;
  }
  if (images.hasSlot(MaterialComponentSlot::RmaoPacked))
  {
    return RmaoChannelSource::PackedChannel;
  }
  return RmaoChannelSource::Default;
}

bool bakeRmaoChannel(
  MaterialAssemblerSpec& spec, MaterialAssemblerImages& images, const RmaoChannel channel)
{
  const auto idx = rmaoIdx(channel);
  const auto& params = spec.rmaoChannels[idx];
  if (params.isIdentity())
  {
    return false;
  }

  const auto source = rmaoChannelSource(spec, images, channel);
  if (source == RmaoChannelSource::IndividualSlot)
  {
    const auto slot = slotForRmaoChannel(channel);
    const auto* src = images.slotImage(slot);
    if (!src)
    {
      return false;
    }
    auto baked = img::extractImageChannelGrayscale(*src, -1);
    img::applyChannelAdjustInPlace(baked, 0u, params);
    const size_t pixelCount = baked.width * baked.height;
    for (size_t i = 0; i < pixelCount; ++i)
    {
      const size_t o = i * 4u;
      const unsigned char v = baked.pixels[o + 0];
      baked.pixels[o + 1] = v;
      baked.pixels[o + 2] = v;
      baked.pixels[o + 3] = 255u;
    }
    images.setSlotImage(slot, std::move(baked));
    spec.rmaoChannels[idx] = img::ChannelAdjustParams{};
    return true;
  }

  if (source == RmaoChannelSource::PackedChannel)
  {
    const auto* packed = images.slotImage(MaterialComponentSlot::RmaoPacked);
    if (!packed)
    {
      return false;
    }
    auto baked = *packed;
    img::applyChannelAdjustInPlace(baked, idx, params);
    images.setSlotImage(MaterialComponentSlot::RmaoPacked, std::move(baked));
    spec.rmaoChannels[idx] = img::ChannelAdjustParams{};
    return true;
  }

  return false;
}

const std::vector<std::string>& materialSurfaceTypes()
{
  static const auto types = std::vector<std::string>{
    "",
    "metal",
    "stone",
    "flesh",
    "wood",
    "cardboard",
    "liquid",
    "glass",
    "plastic",
    "ricochet",
    "surftype10",
    "surftype11",
    "surftype12",
    "surftype13",
    "surftype14",
    "surftype15",
  };
  return types;
}

const std::vector<std::string>& materialSortOrders()
{
  static const auto orders = std::vector<std::string>{
    "",
    "subview",
    "opaque",
    "decal",
    "far",
    "medium",
    "close",
    "almostNearest",
    "nearest",
    "postProcess",
  };
  return orders;
}

std::string sanitizeMaterialIdentifier(const std::string_view raw)
{
  auto out = std::string{};
  out.reserve(raw.size());
  bool prevUnderscore = false;
  for (const char ch : raw)
  {
    const auto u = static_cast<unsigned char>(ch);
    if (std::isalnum(u))
    {
      out.push_back(static_cast<char>(std::tolower(u)));
      prevUnderscore = false;
    }
    else if (ch == '_' || ch == '-' || ch == ' ')
    {
      if (!out.empty() && !prevUnderscore)
      {
        out.push_back('_');
        prevUnderscore = true;
      }
    }
  }
  while (!out.empty() && out.back() == '_')
  {
    out.pop_back();
  }
  return out;
}

std::string sanitizeMaterialFolder(const std::string_view raw)
{
  auto segments = std::vector<std::string>{};
  auto current = std::string{};
  auto flush = [&]() {
    const auto seg = sanitizeMaterialIdentifier(current);
    if (!seg.empty())
    {
      segments.push_back(seg);
    }
    current.clear();
  };

  for (const char ch : raw)
  {
    if (ch == '/' || ch == '\\')
    {
      flush();
    }
    else
    {
      current.push_back(ch);
    }
  }
  flush();

  auto out = std::string{};
  for (size_t i = 0; i < segments.size(); ++i)
  {
    if (i > 0)
    {
      out.push_back('/');
    }
    out += segments[i];
  }
  return out;
}

std::string materialDeclPath(const std::string_view folder, const std::string_view name)
{
  const auto cleanFolder = sanitizeMaterialFolder(folder);
  const auto cleanName = sanitizeMaterialIdentifier(name);
  if (cleanName.empty())
  {
    return {};
  }
  if (cleanFolder.empty())
  {
    return "textures/" + cleanName;
  }
  return "textures/" + cleanFolder + "/" + cleanName;
}

std::string materialMtrFilename(const std::string_view folder, const std::string_view name)
{
  const auto cleanFolder = sanitizeMaterialFolder(folder);
  const auto cleanName = sanitizeMaterialIdentifier(name);
  if (cleanName.empty())
  {
    return {};
  }
  if (cleanFolder.empty())
  {
    return cleanName + ".mtr";
  }
  auto flat = cleanFolder;
  std::replace(flat.begin(), flat.end(), '/', '_');
  return flat + "_" + cleanName + ".mtr";
}

std::string materialTextureStagePath(
  const std::string_view folder,
  const std::string_view name,
  const std::string_view suffix)
{
  const auto decl = materialDeclPath(folder, name);
  if (decl.empty())
  {
    return {};
  }
  return decl + std::string{suffix};
}

std::string_view rmaoSuffix(const bool includeDisplacementAlpha)
{
  return includeDisplacementAlpha ? "_rmaod" : "_rmao";
}

std::optional<img::Image> resolveFilteredSlotImage(
  const MaterialAssemblerSpec& spec,
  const MaterialAssemblerImages& images,
  const MaterialComponentSlot slot)
{
  const auto* src = images.slotImage(slot);
  if (!src)
  {
    return std::nullopt;
  }
  if (slot == MaterialComponentSlot::RmaoPacked)
  {
    auto copy = *src;
    for (size_t c = 0; c < 3u; ++c)
    {
      img::applyChannelAdjustInPlace(copy, c, spec.rmaoChannels[c]);
    }
    if (spec.includeDisplacementAlpha)
    {
      img::applyChannelAdjustInPlace(copy, 3u, spec.rmaoChannels[3u]);
    }
    return copy;
  }
  if (const auto ch = rmaoChannelForSlot(slot))
  {
    const auto& params = spec.rmaoChannels[rmaoIdx(*ch)];
    if (params.isIdentity())
    {
      return *src;
    }
    auto gray = img::extractImageChannelGrayscale(*src, -1);
    img::applyChannelAdjustInPlace(gray, 0u, params);
    const size_t pixelCount = gray.width * gray.height;
    for (size_t i = 0; i < pixelCount; ++i)
    {
      const size_t o = i * 4u;
      const unsigned char v = gray.pixels[o + 0];
      gray.pixels[o + 1] = v;
      gray.pixels[o + 2] = v;
      gray.pixels[o + 3] = 255u;
    }
    return gray;
  }
  const bool isNormal = (slot == MaterialComponentSlot::Normal);
  return img::applyImageFilters(*src, spec.filters[slotIdx(slot)], isNormal);
}

std::optional<img::Image> resolveEffectiveRmaoImage(
  const MaterialAssemblerSpec& spec, const MaterialAssemblerImages& images)
{
  if (
    !images.hasAnyRmaoInput(spec.includeDisplacementAlpha)
    && !hasAnyRmaoChannelAdjustment(spec))
  {
    return std::nullopt;
  }

  // Read RAW source images for all RMAO-family inputs and apply each per-channel
  // adjustment strictly once on the final packed channel (no double-filtering).
  const auto validOrNull = [](const img::Image* img) -> const img::Image* {
    return (img && img->width > 0 && img->height > 0
            && img->pixels.size() >= img->width * img->height * 4u)
             ? img
             : nullptr;
  };

  const auto* packedRaw = validOrNull(images.slotImage(MaterialComponentSlot::RmaoPacked));
  const auto* roughRaw = validOrNull(images.slotImage(MaterialComponentSlot::Roughness));
  const auto* metalRaw = validOrNull(images.slotImage(MaterialComponentSlot::Metallic));
  const auto* aoRaw = validOrNull(images.slotImage(MaterialComponentSlot::AmbientOcclusion));
  const auto* dispRaw = spec.includeDisplacementAlpha
                          ? validOrNull(images.slotImage(MaterialComponentSlot::Displacement))
                          : nullptr;

  auto applyChannelAdjusts = [&](img::Image& out) {
    for (size_t c = 0; c < 3u; ++c)
    {
      img::applyChannelAdjustInPlace(out, c, spec.rmaoChannels[c]);
    }
    if (spec.includeDisplacementAlpha)
    {
      img::applyChannelAdjustInPlace(out, 3u, spec.rmaoChannels[3u]);
    }
  };

  // Fast path: packed RMAO is the sole input -> single allocation, zero channel copies.
  if (packedRaw && !roughRaw && !metalRaw && !aoRaw && !dispRaw)
  {
    auto out = *packedRaw;
    if (!spec.includeDisplacementAlpha)
    {
      const size_t byteEnd = out.width * out.height * 4u;
      for (size_t o = 3u; o < byteEnd; o += 4u)
      {
        out.pixels[o] = 255u;
      }
      out.alphaDomain = img::ImageAlphaDomain::Opaque;
    }
    applyChannelAdjusts(out);
    return out;
  }

  // Individual-only (or default-only) path: packRmaoImage uses zero-copy pointers.
  if (!packedRaw)
  {
    auto out =
      img::packRmaoImage(roughRaw, metalRaw, aoRaw, dispRaw, spec.includeDisplacementAlpha);
    applyChannelAdjusts(out);
    return out;
  }

  // Mixed path: packed RMAO + one or more individual overrides. Resize packedRaw at most once
  // and read its channels directly without allocating 4 grayscale copies.
  size_t outW = packedRaw->width;
  size_t outH = packedRaw->height;
  for (const img::Image* img : {roughRaw, metalRaw, aoRaw, dispRaw})
  {
    if (img)
    {
      outW = std::max(outW, img->width);
      outH = std::max(outH, img->height);
    }
  }

  std::optional<img::Image> packedResized;
  const img::Image* packedSrc = packedRaw;
  if (packedRaw->width != outW || packedRaw->height != outH)
  {
    packedResized = img::resizeImageBilinear(*packedRaw, outW, outH);
    packedSrc = &(*packedResized);
  }

  std::array<std::optional<img::Image>, 4> indivResized;
  const auto fitIndiv = [&](const img::Image* img, const size_t slot) -> const img::Image* {
    if (!img)
    {
      return nullptr;
    }
    if (img->width == outW && img->height == outH)
    {
      return img;
    }
    indivResized[slot] = img::resizeImageBilinear(*img, outW, outH);
    return &(*indivResized[slot]);
  };

  const img::Image* rSrc = fitIndiv(roughRaw, 0);
  const img::Image* mSrc = fitIndiv(metalRaw, 1);
  const img::Image* aSrc = fitIndiv(aoRaw, 2);
  const img::Image* dSrc = fitIndiv(dispRaw, 3);

  const auto sampleGray = [](const img::Image& img, const size_t o) -> unsigned char {
    const unsigned char rb = img.pixels[o + 0];
    const unsigned char gb = img.pixels[o + 1];
    const unsigned char bb = img.pixels[o + 2];
    if (rb == gb && gb == bb)
    {
      return rb;
    }
    const float luma =
      (0.2126f * static_cast<float>(rb) + 0.7152f * static_cast<float>(gb)
       + 0.0722f * static_cast<float>(bb));
    return static_cast<unsigned char>(std::clamp(std::lround(luma), 0l, 255l));
  };

  auto out = img::Image{};
  out.width = outW;
  out.height = outH;
  const size_t pixelCount = outW * outH;
  out.pixels.resize(pixelCount * 4u);

  bool allOpaque = true;
  bool anyIntermediate = false;
  for (size_t i = 0; i < pixelCount; ++i)
  {
    const size_t o = i * 4u;
    out.pixels[o + 0] = rSrc ? sampleGray(*rSrc, o) : packedSrc->pixels[o + 0];
    out.pixels[o + 1] = mSrc ? sampleGray(*mSrc, o) : packedSrc->pixels[o + 1];
    out.pixels[o + 2] = aSrc ? sampleGray(*aSrc, o) : packedSrc->pixels[o + 2];
    const unsigned char alpha =
      spec.includeDisplacementAlpha ? (dSrc ? sampleGray(*dSrc, o) : packedSrc->pixels[o + 3])
                                    : 255u;
    out.pixels[o + 3] = alpha;
    if (alpha != 255u)
    {
      allOpaque = false;
      if (alpha != 0u)
      {
        anyIntermediate = true;
      }
    }
  }
  out.alphaDomain = allOpaque
                      ? img::ImageAlphaDomain::Opaque
                      : (anyIntermediate ? img::ImageAlphaDomain::Graduated
                                         : img::ImageAlphaDomain::Binary);

  applyChannelAdjusts(out);
  return out;
}

std::string generateMaterialMtrBody(
  const MaterialAssemblerSpec& spec,
  const MaterialAssemblerPresence& presence,
  const std::string_view imagePathPrefixOverride)
{
  const auto basePrefix =
    imagePathPrefixOverride.empty()
      ? materialDeclPath(spec.folder, spec.name)
      : std::string{imagePathPrefixOverride};

  auto out = std::ostringstream{};
  out << "{\n";

  if (!basePrefix.empty())
  {
    out << "  qer_editorimage " << basePrefix << "\n";
  }

  const auto& kw = spec.keywords;
  if (!kw.surfaceType.empty())
  {
    out << "  " << kw.surfaceType << "\n";
  }
  if (kw.twoSided)
  {
    out << "  twoSided\n";
  }
  if (kw.translucent)
  {
    out << "  translucent\n";
  }
  if (kw.polygonOffset)
  {
    out << "  polygonOffset\n";
  }
  if (kw.noShadows)
  {
    out << "  noShadows\n";
  }
  if (kw.noSelfShadow)
  {
    out << "  noSelfShadow\n";
  }
  if (kw.nonsolid)
  {
    out << "  nonsolid\n";
  }
  if (!kw.sortOrder.empty())
  {
    out << "  sort " << kw.sortOrder << "\n";
  }

  if (!basePrefix.empty())
  {
    const bool isPbr = (spec.workflow == MaterialWorkflowMode::PbrRmao);
    const std::string_view colorStageKeyword = isPbr ? "basecolormap" : "diffusemap";

    if (presence.hasBaseColor)
    {
      if (kw.alphaTest)
      {
        const double clampedThresh = std::clamp(kw.alphaTestThreshold, 0.0, 1.0);
        out << "  {\n";
        out << "    blend " << colorStageKeyword << "\n";
        out << "    map " << basePrefix << "\n";
        out << "    alphaTest " << fmt::format("{:.3g}", clampedThresh) << "\n";
        out << "  }\n";
      }
      else
      {
        out << "  " << colorStageKeyword << " " << basePrefix << "\n";
      }
    }

    if (presence.hasNormal)
    {
      out << "  bumpmap " << basePrefix << "_local\n";
    }

    if (isPbr && presence.hasRmao)
    {
      out << "  rmaomap " << basePrefix << rmaoSuffix(spec.includeDisplacementAlpha) << "\n";
    }
    else if (!isPbr && presence.hasLegacySpecular)
    {
      out << "  specularmap " << basePrefix << "_s\n";
    }

    if (presence.hasEmissive)
    {
      out << "  {\n";
      out << "    blend add\n";
      out << "    map " << basePrefix << "_glow\n";
      out << "  }\n";
    }
  }

  if (!kw.advancedRawText.empty())
  {
    auto iss = std::istringstream{kw.advancedRawText};
    auto line = std::string{};
    while (std::getline(iss, line))
    {
      if (!line.empty() && line.back() == '\r')
      {
        line.pop_back();
      }
      if (!trimCopy(line).empty())
      {
        out << "  " << line << "\n";
      }
    }
  }

  out << "}\n";
  return out.str();
}

std::string generateMaterialMtrText(
  const MaterialAssemblerSpec& spec,
  const MaterialAssemblerPresence& presence,
  const std::string_view imagePathPrefixOverride)
{
  const auto declName =
    imagePathPrefixOverride.empty()
      ? materialDeclPath(spec.folder, spec.name)
      : std::string{imagePathPrefixOverride};
  if (declName.empty())
  {
    return {};
  }
  return declName + "\n"
         + generateMaterialMtrBody(spec, presence, imagePathPrefixOverride);
}

Result<img::Image> loadImageFromDiskPath(const std::filesystem::path& path)
{
  auto in = std::ifstream{path, std::ios::binary | std::ios::ate};
  if (!in.is_open())
  {
    return Error{fmt::format("Could not open image file '{}'", path.string())};
  }
  const auto endPos = in.tellg();
  if (endPos <= 0)
  {
    return Error{fmt::format("Image file '{}' is empty", path.string())};
  }
  auto bytes = std::vector<unsigned char>(static_cast<size_t>(endPos));
  in.seekg(0, std::ios::beg);
  in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  if (!in)
  {
    return Error{fmt::format("Failed to read image file '{}'", path.string())};
  }
  return img::decodeImage(bytes.data(), bytes.size());
}

Result<SavedMaterialResult> saveAssembledMaterial(
  const std::filesystem::path& modRoot,
  const MaterialAssemblerSpec& spec,
  const MaterialAssemblerImages& images)
{
  const auto cleanName = sanitizeMaterialIdentifier(spec.name);
  const auto cleanFolder = sanitizeMaterialFolder(spec.folder);
  if (cleanName.empty())
  {
    return Error{"Material name is empty or contains no valid identifier characters"};
  }
  if (!images.hasSlot(MaterialComponentSlot::BaseColor))
  {
    return Error{"A Base Color / Albedo image is required before saving"};
  }

  const auto declPath = materialDeclPath(cleanFolder, cleanName);
  const auto mtrFilename = materialMtrFilename(cleanFolder, cleanName);
  const auto texDir =
    cleanFolder.empty()
      ? (modRoot / "textures")
      : (modRoot / "textures" / std::filesystem::path{cleanFolder});
  const auto matDir = modRoot / "materials";

  auto ec = std::error_code{};
  std::filesystem::create_directories(texDir, ec);
  if (ec)
  {
    return Error{fmt::format("Could not create textures folder '{}': {}", texDir.string(), ec.message())};
  }
  std::filesystem::create_directories(matDir, ec);
  if (ec)
  {
    return Error{fmt::format("Could not create materials folder '{}': {}", matDir.string(), ec.message())};
  }

  auto result = SavedMaterialResult{};
  result.declPath = declPath;
  result.mtrPath = matDir / mtrFilename;

  auto saveStage = [&](const std::string& filename, const img::Image& image) -> Result<void> {
    const auto destPath = texDir / filename;
    auto saveRes = img::savePng(image, destPath);
    if (saveRes.is_error())
    {
      return saveRes;
    }
    result.writtenImagePaths.push_back(destPath);
    return kdl::void_success;
  };

  auto presence = MaterialAssemblerPresence{};

  if (const auto baseImg = resolveFilteredSlotImage(spec, images, MaterialComponentSlot::BaseColor))
  {
    if (auto res = saveStage(cleanName + ".png", *baseImg); res.is_error())
    {
      return std::get<Error>(res.error());
    }
    presence.hasBaseColor = true;
  }

  if (const auto normalImg = resolveFilteredSlotImage(spec, images, MaterialComponentSlot::Normal))
  {
    if (auto res = saveStage(cleanName + "_local.png", *normalImg); res.is_error())
    {
      return std::get<Error>(res.error());
    }
    presence.hasNormal = true;
  }

  if (spec.workflow == MaterialWorkflowMode::PbrRmao)
  {
    if (const auto rmaoImg = resolveEffectiveRmaoImage(spec, images))
    {
      const auto suffix = std::string{rmaoSuffix(spec.includeDisplacementAlpha)};
      if (auto res = saveStage(cleanName + suffix + ".png", *rmaoImg); res.is_error())
      {
        return std::get<Error>(res.error());
      }
      presence.hasRmao = true;
    }
  }
  else
  {
    if (const auto specImg =
          resolveFilteredSlotImage(spec, images, MaterialComponentSlot::LegacySpecular))
    {
      if (auto res = saveStage(cleanName + "_s.png", *specImg); res.is_error())
      {
        return std::get<Error>(res.error());
      }
      presence.hasLegacySpecular = true;
    }
  }

  if (const auto glowImg = resolveFilteredSlotImage(spec, images, MaterialComponentSlot::Emissive))
  {
    if (auto res = saveStage(cleanName + "_glow.png", *glowImg); res.is_error())
    {
      return std::get<Error>(res.error());
    }
    presence.hasEmissive = true;
  }

  const auto mtrText = generateMaterialMtrText(spec, presence);
  {
    auto out = std::ofstream{result.mtrPath, std::ios::binary | std::ios::trunc};
    if (!out.is_open())
    {
      return Error{fmt::format("Could not write material file '{}'", result.mtrPath.string())};
    }
    out.write(mtrText.data(), static_cast<std::streamsize>(mtrText.size()));
    if (!out)
    {
      return Error{fmt::format("Failed writing material file '{}'", result.mtrPath.string())};
    }
  }

  return result;
}

std::vector<std::string> listExistingMaterialFolders(const std::filesystem::path& modRoot)
{
  const auto texRoot = modRoot / "textures";
  auto ec = std::error_code{};
  if (!std::filesystem::is_directory(texRoot, ec))
  {
    return {};
  }

  auto folders = std::set<std::string>{};
  for (auto it = std::filesystem::recursive_directory_iterator{
         texRoot, std::filesystem::directory_options::skip_permission_denied, ec};
       !ec && it != std::filesystem::recursive_directory_iterator{};
       it.increment(ec))
  {
    if (it->is_directory(ec))
    {
      const auto rel = std::filesystem::relative(it->path(), texRoot, ec);
      if (!ec && !rel.empty())
      {
        auto s = rel.generic_string();
        if (!s.empty() && s != ".")
        {
          folders.insert(std::move(s));
        }
      }
    }
  }

  return std::vector<std::string>{folders.begin(), folders.end()};
}

Result<LoadedMaterialResult> loadAssembledMaterialFromMtr(
  const std::filesystem::path& modRoot, const std::filesystem::path& mtrPath)
{
  auto in = std::ifstream{mtrPath, std::ios::binary};
  if (!in.is_open())
  {
    return Error{fmt::format("Could not open material file '{}'", mtrPath.string())};
  }

  auto loaded = LoadedMaterialResult{};
  auto& spec = loaded.spec;
  auto& images = loaded.images;

  std::string declPath;
  std::string baseColorPath;
  std::string normalPath;
  std::string rmaoPath;
  std::string specularPath;
  std::string emissivePath;
  std::vector<std::string> advancedLines;

  int braceDepth = 0;
  bool seenHeader = false;
  bool seenBaseColorMap = false;
  bool seenDiffuseMap = false;
  bool seenRmaoMap = false;
  std::string currentStageBlend;
  std::string currentStageMap;
  std::optional<double> currentStageAlphaTest;

  const auto& surfTypes = materialSurfaceTypes();
  auto isSurfaceType = [&](const std::string& tok) {
    return !tok.empty()
           && std::ranges::any_of(surfTypes, [&](const auto& st) {
                return kdl::ci::str_is_equal(st, tok);
              });
  };

  auto hasRmaoSuffix = [](const std::string& pathVal, std::string_view suffix) {
    auto iss = std::istringstream{pathVal};
    auto firstTok = std::string{};
    iss >> firstTok;
    if (firstTok.empty())
    {
      return false;
    }
    auto stem = std::filesystem::path{firstTok}.replace_extension().generic_string();
    return kdl::ci::str_is_suffix(stem, suffix);
  };

  auto flushStage = [&]() {
    if (kdl::ci::str_is_equal(currentStageBlend, "basecolormap"))
    {
      seenBaseColorMap = true;
      if (!currentStageMap.empty())
      {
        baseColorPath = currentStageMap;
      }
      if (currentStageAlphaTest.has_value())
      {
        spec.keywords.alphaTest = true;
        spec.keywords.alphaTestThreshold = *currentStageAlphaTest;
      }
    }
    else if (kdl::ci::str_is_equal(currentStageBlend, "diffusemap"))
    {
      seenDiffuseMap = true;
      if (!currentStageMap.empty())
      {
        baseColorPath = currentStageMap;
      }
      if (currentStageAlphaTest.has_value())
      {
        spec.keywords.alphaTest = true;
        spec.keywords.alphaTestThreshold = *currentStageAlphaTest;
      }
    }
    else if (kdl::ci::str_is_equal(currentStageBlend, "bumpmap"))
    {
      if (!currentStageMap.empty())
      {
        normalPath = currentStageMap;
      }
    }
    else if (kdl::ci::str_is_equal(currentStageBlend, "rmaomap"))
    {
      seenRmaoMap = true;
      if (!currentStageMap.empty())
      {
        rmaoPath = currentStageMap;
      }
    }
    else if (kdl::ci::str_is_equal(currentStageBlend, "specularmap"))
    {
      if (!currentStageMap.empty())
      {
        specularPath = currentStageMap;
      }
    }
    else if (kdl::ci::str_is_equal(currentStageBlend, "add"))
    {
      if (!currentStageMap.empty())
      {
        emissivePath = currentStageMap;
      }
    }
    currentStageBlend.clear();
    currentStageMap.clear();
    currentStageAlphaTest.reset();
  };

  auto processSegment = [&](const std::string& segment) {
    const auto trimmed = trimCopy(segment);
    if (trimmed.empty())
    {
      return;
    }

    if (braceDepth == 0 && !seenHeader)
    {
      auto header = trimmed;
      if (kdl::ci::str_is_prefix(header, "material "))
      {
        header = trimCopy(header.substr(9));
      }
      if (!header.empty())
      {
        declPath = header;
        seenHeader = true;
      }
      return;
    }

    auto iss = std::istringstream{trimmed};
    auto tok = std::string{};
    iss >> tok;
    auto rest = std::string{};
    std::getline(iss, rest);
    rest = trimCopy(rest);

    if (braceDepth == 1)
    {
      if (kdl::ci::str_is_equal(tok, "qer_editorimage"))
      {
        if (baseColorPath.empty())
        {
          baseColorPath = rest;
        }
      }
      else if (kdl::ci::str_is_equal(tok, "basecolormap"))
      {
        seenBaseColorMap = true;
        baseColorPath = rest;
      }
      else if (kdl::ci::str_is_equal(tok, "diffusemap"))
      {
        seenDiffuseMap = true;
        baseColorPath = rest;
      }
      else if (kdl::ci::str_is_equal(tok, "bumpmap"))
      {
        normalPath = rest;
      }
      else if (kdl::ci::str_is_equal(tok, "rmaomap"))
      {
        seenRmaoMap = true;
        rmaoPath = rest;
      }
      else if (kdl::ci::str_is_equal(tok, "specularmap"))
      {
        specularPath = rest;
      }
      else if (kdl::ci::str_is_equal(tok, "twoSided"))
      {
        spec.keywords.twoSided = true;
      }
      else if (kdl::ci::str_is_equal(tok, "translucent"))
      {
        spec.keywords.translucent = true;
      }
      else if (kdl::ci::str_is_equal(tok, "polygonOffset"))
      {
        spec.keywords.polygonOffset = true;
      }
      else if (kdl::ci::str_is_equal(tok, "noShadows"))
      {
        spec.keywords.noShadows = true;
      }
      else if (kdl::ci::str_is_equal(tok, "noSelfShadow"))
      {
        spec.keywords.noSelfShadow = true;
      }
      else if (kdl::ci::str_is_equal(tok, "nonsolid"))
      {
        spec.keywords.nonsolid = true;
      }
      else if (kdl::ci::str_is_equal(tok, "sort"))
      {
        spec.keywords.sortOrder = rest;
      }
      else if (isSurfaceType(tok))
      {
        spec.keywords.surfaceType = kdl::str_to_lower(tok);
      }
      else if (!kdl::ci::str_is_equal(tok, "stage"))
      {
        advancedLines.push_back(trimmed);
      }
    }
    else if (braceDepth == 2)
    {
      if (kdl::ci::str_is_equal(tok, "blend"))
      {
        currentStageBlend = rest;
      }
      else if (kdl::ci::str_is_equal(tok, "map"))
      {
        currentStageMap = rest;
      }
      else if (kdl::ci::str_is_equal(tok, "alphaTest"))
      {
        try
        {
          currentStageAlphaTest = std::stod(rest);
        }
        catch (...)
        {
          currentStageAlphaTest = 0.5;
        }
      }
    }
  };

  auto rawLine = std::string{};
  bool doneMaterial = false;
  while (!doneMaterial && std::getline(in, rawLine))
  {
    const auto line = stripComment(rawLine);
    if (line.empty())
    {
      continue;
    }

    size_t pos = 0;
    while (pos < line.size())
    {
      const auto bracePos = line.find_first_of("{}", pos);
      if (bracePos == std::string::npos)
      {
        processSegment(line.substr(pos));
        break;
      }
      if (bracePos > pos)
      {
        processSegment(line.substr(pos, bracePos - pos));
      }
      if (line[bracePos] == '{')
      {
        ++braceDepth;
      }
      else
      {
        if (braceDepth == 2)
        {
          flushStage();
        }
        --braceDepth;
        if (braceDepth <= 0 && seenHeader)
        {
          doneMaterial = true;
          break; // load first material block
        }
      }
      pos = bracePos + 1u;
    }
  }

  if (declPath.empty())
  {
    return Error{fmt::format("No material declaration found in '{}'", mtrPath.string())};
  }

  const bool specIsRmao = !specularPath.empty()
                          && (hasRmaoSuffix(specularPath, "_rmao")
                              || hasRmaoSuffix(specularPath, "_rmaod"));
  const bool isPbr = seenRmaoMap || specIsRmao
                     || (seenBaseColorMap && specularPath.empty())
                     || (!seenDiffuseMap && specularPath.empty());
  if (isPbr)
  {
    spec.workflow = MaterialWorkflowMode::PbrRmao;
    if (rmaoPath.empty() && !specularPath.empty())
    {
      rmaoPath = std::move(specularPath);
      specularPath.clear();
    }
    spec.includeDisplacementAlpha = hasRmaoSuffix(rmaoPath, "_rmaod");
  }
  else
  {
    spec.workflow = MaterialWorkflowMode::LegacySpecular;
  }

  // Extract folder & name from declPath ("textures/<folder>/<name>")
  auto stripped = declPath;
  if (kdl::ci::str_is_prefix(stripped, "textures/"))
  {
    stripped = stripped.substr(9);
  }
  const auto lastSlash = stripped.rfind('/');
  if (lastSlash != std::string::npos)
  {
    spec.folder = sanitizeMaterialFolder(stripped.substr(0, lastSlash));
    spec.name = sanitizeMaterialIdentifier(stripped.substr(lastSlash + 1));
  }
  else
  {
    spec.folder.clear();
    spec.name = sanitizeMaterialIdentifier(stripped);
  }

  if (!advancedLines.empty())
  {
    auto joined = std::ostringstream{};
    for (size_t i = 0; i < advancedLines.size(); ++i)
    {
      if (i > 0)
      {
        joined << "\n";
      }
      joined << advancedLines[i];
    }
    spec.keywords.advancedRawText = joined.str();
  }

  auto tryLoadSlot = [&](const MaterialComponentSlot slot, const std::string& rel) {
    if (rel.empty())
    {
      return;
    }
    if (const auto full = resolveImagePathInModRoot(modRoot, rel))
    {
      if (auto imgRes = loadImageFromDiskPath(*full); imgRes.is_success())
      {
        images.setSlotImage(slot, std::move(imgRes.value()));
        spec.sourcePaths[slotIdx(slot)] = *full;
      }
    }
  };

  tryLoadSlot(MaterialComponentSlot::BaseColor, baseColorPath);
  tryLoadSlot(MaterialComponentSlot::Normal, normalPath);
  tryLoadSlot(MaterialComponentSlot::RmaoPacked, rmaoPath);
  tryLoadSlot(MaterialComponentSlot::LegacySpecular, specularPath);
  tryLoadSlot(MaterialComponentSlot::Emissive, emissivePath);

  return loaded;
}

} // namespace tb::mdl
