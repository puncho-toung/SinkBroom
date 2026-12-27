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

#include "ui/ProblemCategories.h"

#include "mdl/Validator.h"

#include <array>
#include <cstddef>
#include <string_view>

namespace tb::ui
{
namespace
{

constexpr size_t LowerBufferSize = 4096;
constexpr size_t LowerHeadSize = 3072;
constexpr size_t LowerTailSize = LowerBufferSize - LowerHeadSize - 1;

constexpr char asciiToLowerChar(const char ch)
{
  const auto uch = static_cast<unsigned char>(ch);
  return (uch >= static_cast<unsigned char>('A')
          && uch <= static_cast<unsigned char>('Z'))
           ? static_cast<char>(uch + 32u)
           : ch;
}

constexpr bool isWordChar(const char ch)
{
  const auto uch = static_cast<unsigned char>(ch);
  return (uch >= static_cast<unsigned char>('a')
          && uch <= static_cast<unsigned char>('z'))
         || (uch >= static_cast<unsigned char>('0')
             && uch <= static_cast<unsigned char>('9'))
         || uch >= static_cast<unsigned char>(0x80u);
}

std::string_view toLowerAscii(
  const std::string_view input, std::array<char, LowerBufferSize>& buffer)
{
  if (input.size() <= buffer.size())
  {
    for (size_t i = 0; i < input.size(); ++i)
    {
      buffer[i] = asciiToLowerChar(input[i]);
    }
    return std::string_view{buffer.data(), input.size()};
  }

  for (size_t i = 0; i < LowerHeadSize; ++i)
  {
    buffer[i] = asciiToLowerChar(input[i]);
  }
  buffer[LowerHeadSize] = ' ';
  const auto tailOffset = input.size() - LowerTailSize;
  for (size_t i = 0; i < LowerTailSize; ++i)
  {
    buffer[LowerHeadSize + 1 + i] = asciiToLowerChar(input[tailOffset + i]);
  }
  return std::string_view{buffer.data(), buffer.size()};
}

bool containsWord(const std::string_view lower, const std::string_view word)
{
  if (word.empty() || word.size() > lower.size())
  {
    return false;
  }

  size_t pos = 0;
  while (pos <= lower.size() - word.size())
  {
    const auto found = lower.find(word, pos);
    if (found == std::string_view::npos)
    {
      return false;
    }

    const auto leftBoundary = (found == 0) || !isWordChar(lower[found - 1]);
    const auto rightIndex = found + word.size();
    const auto rightBoundary =
      (rightIndex == lower.size()) || !isWordChar(lower[rightIndex]);
    if (leftBoundary && rightBoundary)
    {
      return true;
    }

    pos = found + 1;
  }
  return false;
}

bool containsExtension(const std::string_view lower, const std::string_view ext)
{
  if (ext.empty() || ext.size() > lower.size())
  {
    return false;
  }

  size_t pos = 0;
  while (pos <= lower.size() - ext.size())
  {
    const auto found = lower.find(ext, pos);
    if (found == std::string_view::npos)
    {
      return false;
    }

    const auto rightIndex = found + ext.size();
    const auto rightBoundary =
      (rightIndex == lower.size()) || !isWordChar(lower[rightIndex]);
    if (rightBoundary)
    {
      return true;
    }

    pos = found + 1;
  }
  return false;
}

template <size_t N>
bool containsAnySubstring(
  const std::string_view lower, const std::array<std::string_view, N>& needles)
{
  for (const auto needle : needles)
  {
    if (lower.find(needle) != std::string_view::npos)
    {
      return true;
    }
  }
  return false;
}

template <size_t N>
bool containsAnyWord(
  const std::string_view lower, const std::array<std::string_view, N>& words)
{
  for (const auto word : words)
  {
    if (containsWord(lower, word))
    {
      return true;
    }
  }
  return false;
}

template <size_t N>
bool containsAnyExtension(
  const std::string_view lower, const std::array<std::string_view, N>& extensions)
{
  for (const auto ext : extensions)
  {
    if (containsExtension(lower, ext))
    {
      return true;
    }
  }
  return false;
}

constexpr auto LitPreviewKeywords = std::array<std::string_view, 12>{
  "lit preview",
  "render bridge",
  "sink bridge",
  "sink_render_bridge",
  "nvrhi",
  "vulkan",
  "gpu device",
  "opengl",
  "qopenglcontext",
  "qsurfaceformat",
  "render thread",
  "frame log",
};

constexpr auto ModelsAndSkinsKeywords = std::array<std::string_view, 15>{
  "entity model",
  "could not load model",
  "model format",
  "model renderer",
  "assimp",
  "material index",
  "vertex index",
  "uv index",
  "could not load skin",
  "md2 model",
  "md3 model",
  "mdl model",
  "mdx model",
  "spr type",
  "spr render mode",
};

constexpr auto ModelsAndSkinsExtensions = std::array<std::string_view, 16>{
  ".skin",
  ".ase",
  ".lwo",
  ".md2",
  ".md3",
  ".md5",
  ".md5mesh",
  ".md5anim",
  ".mdl",
  ".mdx",
  ".obj",
  ".fbx",
  ".gltf",
  ".glb",
  ".dae",
  ".spr",
};

constexpr auto EntitiesAndDefinitionsKeywords = std::array<std::string_view, 19>{
  "entity definition",
  "entity classname",
  "classname",
  "class info",
  "solid entity",
  "point entity",
  "property definition",
  "found multiple base",
  "found multiple color",
  "found multiple size",
  "found multiple model",
  "found multiple decal",
  "numeric default value for string property",
  "float default value for integer property",
  "default value",
  "super class",
  "generated fgd",
  "entity editor",
  "spawnarg",
};

constexpr auto EntitiesAndDefinitionsExtensions = std::array<std::string_view, 3>{
  ".fgd",
  ".def",
  ".ent",
};

constexpr auto MaterialsAndShadersKeywords = std::array<std::string_view, 13>{
  "shader",
  "material",
  "texture",
  "wad file",
  "palette",
  "hotspot",
  "auto-uv",
  "rotate uv",
  "wrap uv",
  "face attributes",
  "missing decl name",
  "type without definition",
  "declares table",
};

constexpr auto MaterialsAndShadersExtensions = std::array<std::string_view, 2>{
  ".mtr",
  ".shader",
};

constexpr auto AasTerrainPrefabKeywords = std::array<std::string_view, 3>{
  "terrain",
  "prefab",
  "thumbnail",
};

constexpr auto MapAndGeometryExtensions = std::array<std::string_view, 1>{
  ".map",
};

constexpr auto MapAndGeometryKeywords = std::array<std::string_view, 28>{
  "brush",
  "bevel",
  "clip brush",
  "could not clip",
  "extrude",
  "hollow",
  "subtract",
  "intersect",
  "sculpt",
  "sweep",
  "visportal",
  "portal file",
  "linked group",
  "link groups",
  "light volume",
  "light preset",
  "aim the light",
  "select the light",
  "autosave",
  "save document",
  "revert document",
  "could not export",
  "clipboard",
  "vertex",
  "vertices",
  "transaction",
  "compact transform",
  "selection",
};

constexpr auto MapAndGeometryWords = std::array<std::string_view, 6>{
  "patch",
  "patches",
  "edge",
  "edges",
  "face",
  "faces",
};

constexpr auto ValidatorEntityKeywords = std::array<std::string_view, 6>{
  "classname",
  "definition",
  "brush entity",
  "point entity",
  "entity name",
  "entity rotation",
};

constexpr auto ValidatorPropertyKeywords = std::array<std::string_view, 3>{
  "link source",
  "link target",
  "property",
};

constexpr auto ValidatorGeometryKeywords = std::array<std::string_view, 3>{
  "vertic",
  "coplanar",
  "brush content",
};

constexpr auto ValidatorBoundsAndPathKeywords = std::array<std::string_view, 4>{
  "bounds",
  "mod directory",
  "path",
  "slash",
};

constexpr auto ValidatorGroupKeywords = std::array<std::string_view, 1>{
  "group",
};

} // namespace

std::string_view consoleCategoryLabel(const ConsoleCategory category)
{
  switch (category)
  {
  case ConsoleCategory::MaterialsAndShaders:
    return "Materials & Shaders";
  case ConsoleCategory::ModelsAndSkins:
    return "Models & Skins";
  case ConsoleCategory::EntitiesAndDefinitions:
    return "Entities & FGD";
  case ConsoleCategory::MapAndGeometry:
    return "Map & Geometry";
  case ConsoleCategory::LitPreview:
    return "Lit Preview & Renderer";
  case ConsoleCategory::AasTerrainPrefabs:
    return "AAS / Terrain / Prefabs";
  case ConsoleCategory::Other:
  case ConsoleCategory::Count:
    return "Other";
  }
  return "Other";
}

std::string_view consoleFilterLabel(const ConsoleFilter filter)
{
  switch (filter)
  {
  case ConsoleFilter::AllMessages:
    return "All Messages";
  case ConsoleFilter::AllWarningsAndErrors:
    return "All Warnings & Errors";
  case ConsoleFilter::MaterialsAndShaders:
    return consoleCategoryLabel(ConsoleCategory::MaterialsAndShaders);
  case ConsoleFilter::ModelsAndSkins:
    return consoleCategoryLabel(ConsoleCategory::ModelsAndSkins);
  case ConsoleFilter::EntitiesAndDefinitions:
    return consoleCategoryLabel(ConsoleCategory::EntitiesAndDefinitions);
  case ConsoleFilter::MapAndGeometry:
    return consoleCategoryLabel(ConsoleCategory::MapAndGeometry);
  case ConsoleFilter::LitPreview:
    return consoleCategoryLabel(ConsoleCategory::LitPreview);
  case ConsoleFilter::AasTerrainPrefabs:
    return consoleCategoryLabel(ConsoleCategory::AasTerrainPrefabs);
  case ConsoleFilter::Other:
    return consoleCategoryLabel(ConsoleCategory::Other);
  }
  return consoleCategoryLabel(ConsoleCategory::Other);
}

ConsoleCategory classifyConsoleMessage(const std::string_view message)
{
  std::array<char, LowerBufferSize> buffer;
  const auto lower = toLowerAscii(message, buffer);

  if (containsAnySubstring(lower, LitPreviewKeywords))
  {
    return ConsoleCategory::LitPreview;
  }
  if (
    containsAnySubstring(lower, ModelsAndSkinsKeywords)
    || containsAnyExtension(lower, ModelsAndSkinsExtensions))
  {
    return ConsoleCategory::ModelsAndSkins;
  }
  if (
    containsAnySubstring(lower, EntitiesAndDefinitionsKeywords)
    || containsAnyExtension(lower, EntitiesAndDefinitionsExtensions))
  {
    return ConsoleCategory::EntitiesAndDefinitions;
  }
  if (
    containsAnySubstring(lower, MaterialsAndShadersKeywords)
    || containsAnyExtension(lower, MaterialsAndShadersExtensions))
  {
    return ConsoleCategory::MaterialsAndShaders;
  }
  if (
    containsWord(lower, "aas") || lower.find(".aas") != std::string_view::npos
    || containsAnySubstring(lower, AasTerrainPrefabKeywords))
  {
    return ConsoleCategory::AasTerrainPrefabs;
  }
  if (
    containsAnyExtension(lower, MapAndGeometryExtensions)
    || containsAnySubstring(lower, MapAndGeometryKeywords)
    || containsAnyWord(lower, MapAndGeometryWords))
  {
    return ConsoleCategory::MapAndGeometry;
  }
  return ConsoleCategory::Other;
}

bool consoleEntryMatchesFilter(
  const LogLevel level, const ConsoleCategory category, const ConsoleFilter filter)
{
  if (filter == ConsoleFilter::AllMessages)
  {
    return true;
  }
  if (!isConsoleProblemLevel(level))
  {
    return false;
  }
  if (filter == ConsoleFilter::AllWarningsAndErrors)
  {
    return true;
  }
  return consoleFilterForCategory(category) == filter;
}

size_t consoleCountForFilter(
  const ConsoleCategoryCounts& counts, const ConsoleFilter filter)
{
  switch (filter)
  {
  case ConsoleFilter::AllMessages:
    return counts.totalMessages;
  case ConsoleFilter::AllWarningsAndErrors:
    return counts.totalProblems;
  case ConsoleFilter::MaterialsAndShaders:
    return counts.byCategory[static_cast<size_t>(ConsoleCategory::MaterialsAndShaders)];
  case ConsoleFilter::ModelsAndSkins:
    return counts.byCategory[static_cast<size_t>(ConsoleCategory::ModelsAndSkins)];
  case ConsoleFilter::EntitiesAndDefinitions:
    return counts
      .byCategory[static_cast<size_t>(ConsoleCategory::EntitiesAndDefinitions)];
  case ConsoleFilter::MapAndGeometry:
    return counts.byCategory[static_cast<size_t>(ConsoleCategory::MapAndGeometry)];
  case ConsoleFilter::LitPreview:
    return counts.byCategory[static_cast<size_t>(ConsoleCategory::LitPreview)];
  case ConsoleFilter::AasTerrainPrefabs:
    return counts.byCategory[static_cast<size_t>(ConsoleCategory::AasTerrainPrefabs)];
  case ConsoleFilter::Other:
    return counts.byCategory[static_cast<size_t>(ConsoleCategory::Other)];
  }
  return 0;
}

std::string_view issueCategoryLabel(const IssueCategory category)
{
  switch (category)
  {
  case IssueCategory::EntitiesAndDefinitions:
    return "Entities & Definitions";
  case IssueCategory::PropertiesAndLinks:
    return "Properties & Links";
  case IssueCategory::GeometryAndUv:
    return "Geometry & UV";
  case IssueCategory::MapBoundsAndPaths:
    return "Map Bounds & Paths";
  case IssueCategory::Groups:
    return "Groups";
  case IssueCategory::Other:
  case IssueCategory::Count:
    return "Other";
  }
  return "Other";
}

std::string_view issueFilterLabel(const IssueFilter filter)
{
  switch (filter)
  {
  case IssueFilter::AllIssues:
    return "All Issues";
  case IssueFilter::EntitiesAndDefinitions:
    return issueCategoryLabel(IssueCategory::EntitiesAndDefinitions);
  case IssueFilter::PropertiesAndLinks:
    return issueCategoryLabel(IssueCategory::PropertiesAndLinks);
  case IssueFilter::GeometryAndUv:
    return issueCategoryLabel(IssueCategory::GeometryAndUv);
  case IssueFilter::MapBoundsAndPaths:
    return issueCategoryLabel(IssueCategory::MapBoundsAndPaths);
  case IssueFilter::Groups:
    return issueCategoryLabel(IssueCategory::Groups);
  case IssueFilter::Other:
    return issueCategoryLabel(IssueCategory::Other);
  }
  return issueCategoryLabel(IssueCategory::Other);
}

IssueCategory classifyValidatorDescription(const std::string_view description)
{
  std::array<char, LowerBufferSize> buffer;
  const auto lower = toLowerAscii(description, buffer);

  if (containsAnySubstring(lower, ValidatorEntityKeywords))
  {
    return IssueCategory::EntitiesAndDefinitions;
  }
  if (containsAnySubstring(lower, ValidatorPropertyKeywords))
  {
    return IssueCategory::PropertiesAndLinks;
  }
  if (
    containsAnySubstring(lower, ValidatorGeometryKeywords) || containsWord(lower, "uv"))
  {
    return IssueCategory::GeometryAndUv;
  }
  if (containsAnySubstring(lower, ValidatorBoundsAndPathKeywords))
  {
    return IssueCategory::MapBoundsAndPaths;
  }
  if (containsAnySubstring(lower, ValidatorGroupKeywords))
  {
    return IssueCategory::Groups;
  }
  return IssueCategory::Other;
}

IssueCategoryMasks buildIssueCategoryMasks(
  const std::vector<const mdl::Validator*>& validators)
{
  auto masks = IssueCategoryMasks{};
  for (const auto* validator : validators)
  {
    if (!validator)
    {
      continue;
    }
    const auto category = classifyValidatorDescription(validator->description());
    const auto index = static_cast<size_t>(category);
    if (index < IssueCategoryCount)
    {
      masks[index] |= validator->type();
    }
  }
  return masks;
}

IssueCategory issueCategoryForType(
  const mdl::IssueType type, const IssueCategoryMasks& masks)
{
  for (size_t i = 0; i < IssueCategoryCount; ++i)
  {
    if ((type & masks[i]) != 0)
    {
      return static_cast<IssueCategory>(i);
    }
  }
  return IssueCategory::Other;
}

bool issueMatchesFilter(
  const mdl::IssueType type, const IssueFilter filter, const IssueCategoryMasks& masks)
{
  if (filter == IssueFilter::AllIssues)
  {
    return true;
  }
  return issueFilterForCategory(issueCategoryForType(type, masks)) == filter;
}

size_t issueCountForFilter(const IssueCategoryCounts& counts, const IssueFilter filter)
{
  switch (filter)
  {
  case IssueFilter::AllIssues:
    return counts.total;
  case IssueFilter::EntitiesAndDefinitions:
    return counts
      .byCategory[static_cast<size_t>(IssueCategory::EntitiesAndDefinitions)];
  case IssueFilter::PropertiesAndLinks:
    return counts.byCategory[static_cast<size_t>(IssueCategory::PropertiesAndLinks)];
  case IssueFilter::GeometryAndUv:
    return counts.byCategory[static_cast<size_t>(IssueCategory::GeometryAndUv)];
  case IssueFilter::MapBoundsAndPaths:
    return counts.byCategory[static_cast<size_t>(IssueCategory::MapBoundsAndPaths)];
  case IssueFilter::Groups:
    return counts.byCategory[static_cast<size_t>(IssueCategory::Groups)];
  case IssueFilter::Other:
    return counts.byCategory[static_cast<size_t>(IssueCategory::Other)];
  }
  return 0;
}

} // namespace tb::ui
