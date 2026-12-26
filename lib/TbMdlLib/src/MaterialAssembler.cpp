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
#include "mdl/IdTech4MaterialName.h"

#include "kd/string_compare.h"
#include "kd/string_format.h"
#include "kd/string_utils.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <unordered_set>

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

// ---------------------------------------------------------------------------------------
// Decl lexer & splitter (mirrors Doom3MaterialParser's idDeclFile::LoadAndParse rules)
// ---------------------------------------------------------------------------------------

enum class MtrTokenKind
{
  Name,
  Number,
  String,
  Punct,
  Eof,
};

struct MtrToken
{
  MtrTokenKind kind = MtrTokenKind::Eof;
  std::string_view text;
  size_t rawStart = 0;
  size_t rawEnd = 0;
};

struct MtrDeclSpan
{
  std::string name;
  size_t start = 0;
  size_t end = 0;
  bool isMaterial = false;
  bool terminated = true;
};

// clang-format off
constexpr auto MtrDeclTypes = std::to_array<std::string_view>({
  "table", "material", "skin", "entityDef", "sound", "mapDef", "fx", "particle",
  "articulatedFigure", "pda", "email", "video", "audio", "model", "export",
});
// clang-format on

bool isMtrWhitespace(const char c)
{
  const auto u = static_cast<unsigned char>(c);
  return u <= ' ' || u >= 0x80;
}

bool isMtrDigit(const char c)
{
  return c >= '0' && c <= '9';
}

bool isMtrLetter(const char c)
{
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool isMtrNameChar(const char c)
{
  return isMtrLetter(c) || isMtrDigit(c) || c == '_' || c == '/' || c == '\\' || c == ':'
         || c == '.';
}

void skipMtrWhitespaceAndComments(
  const std::string_view str, size_t& pos, bool* unclosedBlockComment = nullptr)
{
  while (pos < str.size())
  {
    const auto c = str[pos];
    if (isMtrWhitespace(c))
    {
      ++pos;
    }
    else if (c == '/' && pos + 1 < str.size() && str[pos + 1] == '/')
    {
      pos += 2;
      while (pos < str.size() && str[pos] != '\n')
      {
        ++pos;
      }
    }
    else if (c == '/' && pos + 1 < str.size() && str[pos + 1] == '*')
    {
      auto p = pos + 3;
      while (p < str.size() && !(str[p] == '/' && str[p - 1] == '*'))
      {
        ++p;
      }
      if (p < str.size())
      {
        pos = p + 1;
      }
      else
      {
        if (unclosedBlockComment)
        {
          *unclosedBlockComment = true;
        }
        pos = str.size();
      }
    }
    else
    {
      break;
    }
  }
}

std::vector<MtrToken> tokenizeMtr(
  const std::string_view str, bool* hasUnclosedBlockComment = nullptr)
{
  auto tokens = std::vector<MtrToken>{};
  tokens.reserve(str.size() / 4 + 1);
  size_t pos = 0;

  while (true)
  {
    skipMtrWhitespaceAndComments(str, pos, hasUnclosedBlockComment);
    if (pos >= str.size())
    {
      tokens.push_back(MtrToken{MtrTokenKind::Eof, {}, str.size(), str.size()});
      return tokens;
    }

    const auto start = pos;
    const auto c = str[pos];
    const auto next = (pos + 1 < str.size()) ? str[pos + 1] : '\0';

    if (c == '"' || c == '\'')
    {
      const auto quote = c;
      ++pos;
      const auto textStart = pos;
      while (pos < str.size() && str[pos] != quote && str[pos] != '\n')
      {
        ++pos;
      }
      const auto textEnd = pos;
      if (pos < str.size() && str[pos] == quote)
      {
        ++pos;
      }
      tokens.push_back(MtrToken{
        MtrTokenKind::String, str.substr(textStart, textEnd - textStart), start, pos});
    }
    else if (isMtrDigit(c) || (c == '.' && isMtrDigit(next)))
    {
      while (
        pos < str.size()
        && (isMtrDigit(str[pos]) || str[pos] == '.' || isMtrLetter(str[pos])))
      {
        ++pos;
      }
      tokens.push_back(
        MtrToken{MtrTokenKind::Number, str.substr(start, pos - start), start, pos});
    }
    else if (isMtrLetter(c) || c == '_' || c == '/' || c == '\\' || c == '.')
    {
      ++pos;
      while (pos < str.size() && isMtrNameChar(str[pos]))
      {
        ++pos;
      }
      tokens.push_back(
        MtrToken{MtrTokenKind::Name, str.substr(start, pos - start), start, pos});
    }
    else
    {
      ++pos;
      tokens.push_back(MtrToken{MtrTokenKind::Punct, str.substr(start, 1), start, pos});
    }
  }
}

struct SkippedMtrSection
{
  size_t nextIndex;
  size_t closeBraceEnd;
  bool terminated;
};

SkippedMtrSection skipMtrBraced(
  const std::vector<MtrToken>& tokens, size_t i, int depth)
{
  do
  {
    const auto& tok = tokens[i];
    if (tok.kind == MtrTokenKind::Eof)
    {
      return {i, tok.rawEnd, false};
    }
    ++i;
    if (tok.kind == MtrTokenKind::Punct && tok.text == "{")
    {
      ++depth;
    }
    else if (tok.kind == MtrTokenKind::Punct && tok.text == "}")
    {
      --depth;
    }
  } while (depth != 0);

  return {i, tokens[i - 1].rawEnd, true};
}

std::vector<MtrDeclSpan> splitMtrDecls(
  const std::string_view mtrText,
  bool* hasUnterminatedBrace = nullptr,
  bool* hasUnclosedBlockComment = nullptr)
{
  const auto tokens = tokenizeMtr(mtrText, hasUnclosedBlockComment);
  auto result = std::vector<MtrDeclSpan>{};

  size_t i = 0;
  while (tokens[i].kind != MtrTokenKind::Eof)
  {
    const auto& first = tokens[i];
    const auto declStart = first.rawStart;
    const auto typeIt = std::ranges::find_if(MtrDeclTypes, [&](const auto& t) {
      return first.text.size() == t.size() && kdl::ci::str_is_equal(first.text, t);
    });
    if (typeIt != MtrDeclTypes.end())
    {
      ++i;
    }
    else if (first.text == "{")
    {
      const auto section = skipMtrBraced(tokens, i + 1, 1);
      if (!section.terminated && hasUnterminatedBrace)
      {
        *hasUnterminatedBrace = true;
      }
      i = section.nextIndex;
      continue;
    }

    const auto& nameToken = tokens[i];
    if (nameToken.kind == MtrTokenKind::Eof)
    {
      break;
    }
    ++i;

    if (nameToken.text == "{")
    {
      const auto section = skipMtrBraced(tokens, i, 1);
      if (!section.terminated && hasUnterminatedBrace)
      {
        *hasUnterminatedBrace = true;
      }
      i = section.nextIndex;
      continue;
    }

    if (typeIt != MtrDeclTypes.end() && *typeIt == "export")
    {
      const auto section = skipMtrBraced(tokens, i, 0);
      if (!section.terminated && hasUnterminatedBrace)
      {
        *hasUnterminatedBrace = true;
      }
      i = section.nextIndex;
      result.push_back(MtrDeclSpan{
        .name = std::string{nameToken.text},
        .start = declStart,
        .end = section.closeBraceEnd,
        .isMaterial = false,
        .terminated = section.terminated,
      });
      continue;
    }

    const auto& open = tokens[i];
    if (open.kind == MtrTokenKind::Eof)
    {
      break;
    }
    ++i;

    if (open.text != "{")
    {
      continue;
    }

    const auto section = open.kind == MtrTokenKind::Punct
                           ? skipMtrBraced(tokens, i, 1)
                           : SkippedMtrSection{i, open.rawEnd, true};
    if (!section.terminated && hasUnterminatedBrace)
    {
      *hasUnterminatedBrace = true;
    }
    i = section.nextIndex;

    const auto isMaterial = (typeIt == MtrDeclTypes.end() || *typeIt == "material");
    result.push_back(MtrDeclSpan{
      .name = std::string{nameToken.text},
      .start = declStart,
      .end = section.closeBraceEnd,
      .isMaterial = isMaterial,
      .terminated = section.terminated,
    });
  }

  return result;
}

Result<void> validateMtrTextForSave(
  const std::filesystem::path& mtrPath, const std::string_view mtrText)
{
  auto hasUnterminatedBrace = false;
  auto hasUnclosedBlockComment = false;
  (void)splitMtrDecls(mtrText, &hasUnterminatedBrace, &hasUnclosedBlockComment);
  if (hasUnclosedBlockComment)
  {
    return Error{fmt::format(
      "Cannot save into '{}': file ends inside an unclosed '/*' block comment",
      mtrPath.filename().string())};
  }
  if (hasUnterminatedBrace)
  {
    return Error{fmt::format(
      "Cannot save into '{}': file has an unterminated '{{' block",
      mtrPath.filename().string())};
  }
  return kdl::void_success;
}

std::string_view detectLineEnding(const std::string_view text)
{
  const auto nl = text.find('\n');
  if (nl != std::string_view::npos && nl > 0 && text[nl - 1] == '\r')
  {
    return "\r\n";
  }
  return "\n";
}

std::string normalizeLineEndings(const std::string_view text, const std::string_view eol)
{
  auto out = std::string{};
  out.reserve(text.size() + 32u);
  for (size_t i = 0; i < text.size(); ++i)
  {
    if (text[i] == '\r')
    {
      if (i + 1 < text.size() && text[i + 1] == '\n')
      {
        ++i;
      }
      out += eol;
    }
    else if (text[i] == '\n')
    {
      out += eol;
    }
    else
    {
      out.push_back(text[i]);
    }
  }
  return out;
}

std::string stripSingleTrailingNewline(std::string text)
{
  if (!text.empty() && text.back() == '\n')
  {
    text.pop_back();
    if (!text.empty() && text.back() == '\r')
    {
      text.pop_back();
    }
  }
  return text;
}

std::string joinTokenArgs(
  const std::vector<MtrToken>& tokens, const size_t firstIdx, const size_t endIdx)
{
  auto out = std::string{};
  for (size_t i = firstIdx; i < endIdx; ++i)
  {
    if (i > firstIdx && tokens[i].rawStart > tokens[i - 1].rawEnd)
    {
      out.push_back(' ');
    }
    out.append(tokens[i].text);
  }
  return out;
}

Result<std::string> readTextFile(const std::filesystem::path& path)
{
  auto in = std::ifstream{path, std::ios::binary};
  if (!in.is_open())
  {
    return Error{fmt::format("Could not open material file '{}'", path.string())};
  }
  return std::string{
    std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

Result<void> writeTextFileAtomic(
  const std::filesystem::path& path, const std::string_view text)
{
  auto tmpPath = path;
  tmpPath += ".tmp";

  auto cleanupTmp = [&]() {
    auto removeEc = std::error_code{};
    std::filesystem::remove(tmpPath, removeEc);
  };

  {
    auto out = std::ofstream{tmpPath, std::ios::binary | std::ios::trunc};
    if (!out.is_open())
    {
      return Error{
        fmt::format("Could not create temporary material file '{}'", tmpPath.string())};
    }
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    if (!out)
    {
      out.close();
      cleanupTmp();
      return Error{
        fmt::format("Failed writing temporary material file '{}'", tmpPath.string())};
    }
    out.close();
    if (out.fail())
    {
      cleanupTmp();
      return Error{
        fmt::format("Failed closing temporary material file '{}'", tmpPath.string())};
    }
  }

  auto ec = std::error_code{};
  std::filesystem::rename(tmpPath, path, ec);
  if (ec)
  {
    cleanupTmp();
    return Error{fmt::format(
      "Could not replace material file '{}': {}", path.string(), ec.message())};
  }

  return kdl::void_success;
}

bool isDirectlyInDirectory(
  const std::filesystem::path& filePath, const std::filesystem::path& dir)
{
  if (filePath.empty())
  {
    return false;
  }
  const auto normalized = filePath.lexically_normal();
  if (!normalized.has_parent_path())
  {
    return false;
  }
  const auto parent = normalized.parent_path();
  auto ec = std::error_code{};
  if (std::filesystem::equivalent(parent, dir, ec) && !ec)
  {
    return true;
  }

  ec.clear();
  auto absParent = std::filesystem::weakly_canonical(parent, ec);
  if (ec)
  {
    absParent = parent;
    ec.clear();
  }
  auto absDir = std::filesystem::weakly_canonical(dir, ec);
  if (ec)
  {
    absDir = dir.lexically_normal();
  }
  return absParent == absDir;
}

size_t declLineStart(const std::string_view mtrText, const size_t declStart)
{
  auto p = declStart;
  while (p > 0 && (mtrText[p - 1] == ' ' || mtrText[p - 1] == '\t'))
  {
    --p;
  }
  if (p == 0 || mtrText[p - 1] == '\n')
  {
    return p;
  }
  return declStart;
}

std::string normalizeLineForCompare(const std::string_view line)
{
  auto out = std::string{};
  out.reserve(line.size());
  bool inSpace = true;
  for (const char ch : line)
  {
    const auto u = static_cast<unsigned char>(ch);
    if (std::isspace(u))
    {
      if (!inSpace)
      {
        out.push_back(' ');
        inSpace = true;
      }
    }
    else
    {
      out.push_back(static_cast<char>(std::tolower(u)));
      inSpace = false;
    }
  }
  if (!out.empty() && out.back() == ' ')
  {
    out.pop_back();
  }
  return out;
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

std::string sanitizeMtrFileName(const std::string_view raw)
{
  auto trimmed = trimCopy(raw);
  if (trimmed.empty())
  {
    return {};
  }
  if (
    trimmed.find('/') != std::string::npos || trimmed.find('\\') != std::string::npos)
  {
    return {};
  }
  if (kdl::ci::str_is_suffix(trimmed, ".mtr"))
  {
    trimmed.resize(trimmed.size() - 4u);
  }

  auto stem = std::string{};
  stem.reserve(trimmed.size());
  for (const char ch : trimmed)
  {
    const auto u = static_cast<unsigned char>(ch);
    if (std::isalnum(u))
    {
      stem.push_back(static_cast<char>(std::tolower(u)));
    }
    else if (ch == '_' || ch == '-')
    {
      stem.push_back(ch);
    }
  }
  if (stem.empty())
  {
    return {};
  }
  return stem + ".mtr";
}

std::vector<std::string> listMaterialMtrFiles(const std::filesystem::path& modRoot)
{
  const auto matDir = modRoot / "materials";
  auto ec = std::error_code{};
  if (!std::filesystem::is_directory(matDir, ec))
  {
    return {};
  }

  auto files = std::vector<std::string>{};
  for (auto it = std::filesystem::directory_iterator{
         matDir, std::filesystem::directory_options::skip_permission_denied, ec};
       !ec && it != std::filesystem::directory_iterator{};
       it.increment(ec))
  {
    if (it->is_regular_file(ec))
    {
      const auto& p = it->path();
      if (kdl::ci::str_is_equal(p.extension().string(), ".mtr"))
      {
        files.push_back(p.filename().string());
      }
    }
  }

  std::ranges::sort(files, [](const auto& lhs, const auto& rhs) {
    const auto cmp = kdl::ci::str_compare(lhs, rhs);
    return cmp != 0 ? cmp < 0 : lhs < rhs;
  });
  return files;
}

std::vector<std::string> listMaterialDeclNames(const std::string_view mtrText)
{
  auto names = std::vector<std::string>{};
  auto seenCanonical = std::unordered_set<std::string>{};
  for (const auto& decl : splitMtrDecls(mtrText))
  {
    if (!decl.isMaterial)
    {
      continue;
    }
    if (seenCanonical.insert(canonicalIdTech4DeclName(decl.name)).second)
    {
      names.push_back(decl.name);
    }
  }
  return names;
}

std::optional<std::string> materialDeclText(
  const std::string_view mtrText, const std::string_view declPath)
{
  const auto targetCanonical = canonicalIdTech4DeclName(declPath);
  for (const auto& decl : splitMtrDecls(mtrText))
  {
    if (decl.isMaterial && canonicalIdTech4DeclName(decl.name) == targetCanonical)
    {
      const auto start = declLineStart(mtrText, decl.start);
      return std::string{mtrText.substr(start, decl.end - start)};
    }
  }
  return std::nullopt;
}

std::vector<std::string> materialDeclLinesLost(
  const std::string_view existingDeclText, const std::string_view newDeclText)
{
  auto visitLines = [](const std::string_view text, auto&& fn) {
    size_t pos = 0;
    while (pos <= text.size())
    {
      const auto nl = text.find('\n', pos);
      const auto end = (nl == std::string_view::npos) ? text.size() : nl;
      fn(text.substr(pos, end - pos));
      if (nl == std::string_view::npos)
      {
        break;
      }
      pos = nl + 1;
    }
  };

  auto newLines = std::unordered_set<std::string>{};
  visitLines(newDeclText, [&](const std::string_view line) {
    const auto norm = normalizeLineForCompare(line);
    if (!norm.empty())
    {
      newLines.insert(norm);
    }
  });

  auto lost = std::vector<std::string>{};
  visitLines(existingDeclText, [&](const std::string_view line) {
    auto trimmed = trimCopy(line);
    if (trimmed.empty() || trimmed == "{" || trimmed == "}")
    {
      return;
    }
    const auto norm = normalizeLineForCompare(trimmed);
    if (!newLines.contains(norm))
    {
      lost.push_back(std::move(trimmed));
    }
  });
  return lost;
}

std::string upsertMaterialDecl(
  const std::string_view mtrText,
  const std::string_view declPath,
  const std::string_view declText)
{
  const auto eol = detectLineEnding(mtrText);
  const auto decls = splitMtrDecls(mtrText);
  const auto targetCanonical = canonicalIdTech4DeclName(declPath);

  for (const auto& decl : decls)
  {
    if (decl.isMaterial && canonicalIdTech4DeclName(decl.name) == targetCanonical)
    {
      const auto replaceStart = declLineStart(mtrText, decl.start);
      const auto replacement =
        stripSingleTrailingNewline(normalizeLineEndings(declText, eol));
      auto out = std::string{};
      out.reserve(mtrText.size() + replacement.size());
      out.append(mtrText.substr(0, replaceStart));
      out.append(replacement);
      out.append(mtrText.substr(decl.end));
      return out;
    }
  }

  auto appended = normalizeLineEndings(declText, eol);
  if (!appended.empty() && !appended.ends_with(eol))
  {
    appended += eol;
  }

  if (mtrText.empty())
  {
    return appended;
  }

  const auto endsWithDoubleEol =
    (mtrText.size() >= 2 && mtrText[mtrText.size() - 1] == '\n'
     && (mtrText[mtrText.size() - 2] == '\n'
         || (mtrText.size() >= 4 && mtrText[mtrText.size() - 2] == '\r'
             && mtrText[mtrText.size() - 3] == '\n')));
  const auto endsWithSingleEol = mtrText.back() == '\n';

  auto out = std::string{};
  out.reserve(mtrText.size() + appended.size() + 4u);
  out.append(mtrText);
  if (!endsWithDoubleEol)
  {
    out.append(eol);
    if (!endsWithSingleEol)
    {
      out.append(eol);
    }
  }
  out.append(appended);
  return out;
}

std::string removeMaterialDecl(
  const std::string_view mtrText, const std::string_view declPath)
{
  const auto decls = splitMtrDecls(mtrText);
  const auto targetCanonical = canonicalIdTech4DeclName(declPath);

  for (const auto& decl : decls)
  {
    if (decl.isMaterial && canonicalIdTech4DeclName(decl.name) == targetCanonical)
    {
      auto removeStart = decl.start;
      auto p = removeStart;
      while (p > 0 && (mtrText[p - 1] == ' ' || mtrText[p - 1] == '\t'))
      {
        --p;
      }
      if (p == 0 || mtrText[p - 1] == '\n')
      {
        removeStart = p;
      }

      auto removeEnd = decl.end;
      auto q = removeEnd;
      while (q < mtrText.size() && (mtrText[q] == ' ' || mtrText[q] == '\t'))
      {
        ++q;
      }
      if (
        q < mtrText.size() && mtrText[q] == '\r' && q + 1 < mtrText.size()
        && mtrText[q + 1] == '\n')
      {
        removeEnd = q + 2;
      }
      else if (q < mtrText.size() && mtrText[q] == '\n')
      {
        removeEnd = q + 1;
      }
      else if (q == mtrText.size())
      {
        removeEnd = q;
      }

      auto removedLeadingBlank = false;
      if (removeStart > 0 && mtrText[removeStart - 1] == '\n')
      {
        auto blankStart = removeStart - 1;
        if (blankStart > 0 && mtrText[blankStart - 1] == '\r')
        {
          --blankStart;
        }
        while (blankStart > 0
               && (mtrText[blankStart - 1] == ' ' || mtrText[blankStart - 1] == '\t'))
        {
          --blankStart;
        }
        if (blankStart == 0 || mtrText[blankStart - 1] == '\n')
        {
          removeStart = blankStart;
          removedLeadingBlank = true;
        }
      }

      if (!removedLeadingBlank && removeStart == 0)
      {
        auto blankEnd = removeEnd;
        while (blankEnd < mtrText.size()
               && (mtrText[blankEnd] == ' ' || mtrText[blankEnd] == '\t'))
        {
          ++blankEnd;
        }
        if (
          blankEnd < mtrText.size() && mtrText[blankEnd] == '\r'
          && blankEnd + 1 < mtrText.size() && mtrText[blankEnd + 1] == '\n')
        {
          removeEnd = blankEnd + 2;
        }
        else if (blankEnd < mtrText.size() && mtrText[blankEnd] == '\n')
        {
          removeEnd = blankEnd + 1;
        }
      }

      auto out = std::string{};
      out.reserve(mtrText.size());
      out.append(mtrText.substr(0, removeStart));
      out.append(mtrText.substr(removeEnd));
      return out;
    }
  }

  return std::string{mtrText};
}

bool mtrTextHasNoDecl(const std::string_view mtrText)
{
  size_t pos = 0;
  skipMtrWhitespaceAndComments(mtrText, pos);
  return pos >= mtrText.size();
}

Result<std::string> readMtrTextFile(const std::filesystem::path& path)
{
  return readTextFile(path);
}

Result<void> writeMtrTextFileAtomic(
  const std::filesystem::path& path, const std::string_view text)
{
  return writeTextFileAtomic(path, text);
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
    packedResized =
      img::resizeImageArea(*packedRaw, outW, outH, /*isNormalMap=*/false, /*isSrgb=*/false);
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
    indivResized[slot] =
      img::resizeImageArea(*img, outW, outH, /*isNormalMap=*/false, /*isSrgb=*/false);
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
  const MaterialAssemblerImages& images,
  std::string mtrFileName)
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
  const auto mtrFilename = mtrFileName.empty()
                             ? materialMtrFilename(cleanFolder, cleanName)
                             : sanitizeMtrFileName(mtrFileName);
  if (mtrFilename.empty())
  {
    return Error{fmt::format(
      "Invalid material file name '{}': must use valid characters and no folder separators",
      mtrFileName)};
  }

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

  auto existingMtrText = std::string{};
  if (std::filesystem::is_regular_file(result.mtrPath, ec))
  {
    auto readRes = readTextFile(result.mtrPath);
    if (readRes.is_error())
    {
      return std::get<Error>(readRes.error());
    }
    existingMtrText = std::move(readRes.value());
    if (auto validRes = validateMtrTextForSave(result.mtrPath, existingMtrText);
        validRes.is_error())
    {
      return std::get<Error>(validRes.error());
    }
  }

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

  const auto updatedMtrText = upsertMaterialDecl(existingMtrText, declPath, mtrText);
  if (auto writeRes = writeTextFileAtomic(result.mtrPath, updatedMtrText);
      writeRes.is_error())
  {
    return std::get<Error>(writeRes.error());
  }

  if (!spec.loadedMtrPath.empty())
  {
    if (isDirectlyInDirectory(spec.loadedMtrPath, matDir))
    {
      const auto& oldMtrPath = spec.loadedMtrPath;
      auto eqEc = std::error_code{};
      const auto isSameFile =
        std::filesystem::equivalent(oldMtrPath, result.mtrPath, eqEc) && !eqEc;
      const auto isSameDecl =
        !spec.loadedDeclPath.empty()
        && canonicalIdTech4DeclName(spec.loadedDeclPath)
             == canonicalIdTech4DeclName(declPath);
      if (std::filesystem::is_regular_file(oldMtrPath, ec) && !isSameFile && isSameDecl)
      {
        auto oldReadRes = readTextFile(oldMtrPath);
        if (oldReadRes.is_error())
        {
          return std::get<Error>(oldReadRes.error());
        }
        const auto& oldText = oldReadRes.value();
        const auto trimmedOldText = removeMaterialDecl(oldText, declPath);
        if (trimmedOldText != oldText)
        {
          if (mtrTextHasNoDecl(trimmedOldText))
          {
            std::filesystem::remove(oldMtrPath, ec);
            if (ec)
            {
              return Error{fmt::format(
                "Could not delete empty material file '{}': {}",
                oldMtrPath.string(),
                ec.message())};
            }
          }
          else
          {
            if (auto oldWriteRes = writeTextFileAtomic(oldMtrPath, trimmedOldText);
                oldWriteRes.is_error())
            {
              return std::get<Error>(oldWriteRes.error());
            }
          }
          result.movedFromMtrPath = oldMtrPath;
        }
      }
    }
    else
    {
      result.untouchedSourceMtrPath = spec.loadedMtrPath;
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
  const std::filesystem::path& modRoot,
  const std::filesystem::path& mtrPath,
  std::optional<std::string> declName)
{
  auto readRes = readTextFile(mtrPath);
  if (readRes.is_error())
  {
    return std::get<Error>(readRes.error());
  }
  const auto& mtrText = readRes.value();

  const auto decls = splitMtrDecls(mtrText);
  const auto targetCanonical =
    declName.has_value()
      ? std::optional<std::string>{canonicalIdTech4DeclName(*declName)}
      : std::nullopt;
  const MtrDeclSpan* targetDecl = nullptr;
  for (const auto& decl : decls)
  {
    if (!decl.isMaterial)
    {
      continue;
    }
    if (!targetCanonical.has_value() || canonicalIdTech4DeclName(decl.name) == *targetCanonical)
    {
      targetDecl = &decl;
      break;
    }
  }
  if (!targetDecl)
  {
    if (declName.has_value())
    {
      return Error{fmt::format(
        "Material declaration '{}' not found in '{}'", *declName, mtrPath.string())};
    }
    return Error{fmt::format("No material declaration found in '{}'", mtrPath.string())};
  }

  const auto rawDeclStart = declLineStart(mtrText, targetDecl->start);
  const auto rawDeclText =
    std::string{mtrText.substr(rawDeclStart, targetDecl->end - rawDeclStart)};
  const auto declView = std::string_view{mtrText}.substr(
    targetDecl->start, targetDecl->end - targetDecl->start);
  const auto tokens = tokenizeMtr(declView);

  auto loaded = LoadedMaterialResult{};
  loaded.loadedDeclPath = targetDecl->name;
  loaded.loadedDeclText = rawDeclText;
  auto& spec = loaded.spec;
  auto& images = loaded.images;

  std::string declPath = targetDecl->name;
  std::string baseColorPath;
  std::string normalPath;
  std::string rmaoPath;
  std::string specularPath;
  std::string emissivePath;
  std::vector<std::string> advancedLines;

  int braceDepth = 0;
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

  auto processLineTokens = [&](const size_t lineFirst, const size_t lineEnd) {
    if (lineFirst >= lineEnd || braceDepth == 0)
    {
      return;
    }

    const auto tok = std::string{tokens[lineFirst].text};
    const auto rest =
      (lineEnd > lineFirst + 1u) ? joinTokenArgs(tokens, lineFirst + 1u, lineEnd) : std::string{};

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
        const auto rawLineStart = tokens[lineFirst].rawStart;
        const auto rawLineEnd = tokens[lineEnd - 1u].rawEnd;
        advancedLines.emplace_back(declView.substr(rawLineStart, rawLineEnd - rawLineStart));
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

  size_t ti = 0;
  while (tokens[ti].kind != MtrTokenKind::Eof)
  {
    if (tokens[ti].kind == MtrTokenKind::Punct && tokens[ti].text == "{")
    {
      braceDepth = 1;
      ++ti;
      break;
    }
    ++ti;
  }

  while (braceDepth > 0 && tokens[ti].kind != MtrTokenKind::Eof)
  {
    if (tokens[ti].kind == MtrTokenKind::Punct && tokens[ti].text == "{")
    {
      ++braceDepth;
      ++ti;
      continue;
    }
    if (tokens[ti].kind == MtrTokenKind::Punct && tokens[ti].text == "}")
    {
      if (braceDepth == 2)
      {
        flushStage();
      }
      --braceDepth;
      ++ti;
      continue;
    }

    const auto lineFirst = ti;
    auto lineEnd = ti + 1u;
    while (tokens[lineEnd].kind != MtrTokenKind::Eof)
    {
      if (
        tokens[lineEnd].kind == MtrTokenKind::Punct
        && (tokens[lineEnd].text == "{" || tokens[lineEnd].text == "}"))
      {
        break;
      }
      const auto gap = declView.substr(
        tokens[lineEnd - 1u].rawEnd, tokens[lineEnd].rawStart - tokens[lineEnd - 1u].rawEnd);
      if (gap.find('\n') != std::string_view::npos)
      {
        break;
      }
      ++lineEnd;
    }
    ti = lineEnd;
    processLineTokens(lineFirst, lineEnd);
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

  // Extract folder & name from canonical declPath ("textures/<folder>/<name>")
  auto stripped = canonicalIdTech4DeclName(declPath);
  if (stripped.starts_with("textures/"))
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

  auto fallbackRoot = std::filesystem::path{};
  if (
    const auto mtrParent = mtrPath.parent_path();
    !mtrParent.empty()
    && kdl::ci::str_is_equal(mtrParent.filename().string(), "materials")
    && mtrParent.has_parent_path())
  {
    fallbackRoot = mtrParent.parent_path();
  }

  auto tryLoadSlot = [&](const MaterialComponentSlot slot, const std::string& rel) {
    if (rel.empty())
    {
      return;
    }
    auto full = resolveImagePathInModRoot(modRoot, rel);
    if (!full && !fallbackRoot.empty())
    {
      full = resolveImagePathInModRoot(fallbackRoot, rel);
    }
    if (full)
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

  spec.loadedMtrPath = mtrPath;
  spec.loadedDeclPath = loaded.loadedDeclPath;
  spec.mtrFile = isDirectlyInDirectory(mtrPath, modRoot / "materials")
                   ? mtrPath.filename().string()
                   : std::string{};

  return loaded;
}

} // namespace tb::mdl
