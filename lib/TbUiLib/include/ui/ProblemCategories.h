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

#include "base/Logger.h"
#include "mdl/IssueType.h"

#include <array>
#include <cstddef>
#include <string_view>
#include <vector>

namespace tb::mdl
{
class Validator;
}

namespace tb::ui
{

enum class ConsoleCategory : size_t
{
  MaterialsAndShaders = 0,
  ModelsAndSkins,
  EntitiesAndDefinitions,
  MapAndGeometry,
  LitPreview,
  AasTerrainPrefabs,
  Other,
  Count
};

inline constexpr size_t ConsoleCategoryCount =
  static_cast<size_t>(ConsoleCategory::Count);

enum class ConsoleFilter : int
{
  AllMessages = 0,
  AllWarningsAndErrors = 1,
  MaterialsAndShaders = 2,
  ModelsAndSkins = 3,
  EntitiesAndDefinitions = 4,
  MapAndGeometry = 5,
  LitPreview = 6,
  AasTerrainPrefabs = 7,
  Other = 8
};

inline constexpr size_t ConsoleFilterCount = ConsoleCategoryCount + 2;

struct ConsoleCategoryCounts
{
  size_t totalMessages = 0;
  size_t totalProblems = 0;
  std::array<size_t, ConsoleCategoryCount> byCategory{};

  bool operator==(const ConsoleCategoryCounts&) const = default;
};

constexpr bool isConsoleProblemLevel(const LogLevel level)
{
  return level == LogLevel::Warn || level == LogLevel::Error;
}

constexpr ConsoleFilter consoleFilterForCategory(const ConsoleCategory category)
{
  return static_cast<ConsoleFilter>(static_cast<int>(category) + 2);
}

std::string_view consoleCategoryLabel(ConsoleCategory category);
std::string_view consoleFilterLabel(ConsoleFilter filter);
ConsoleCategory classifyConsoleMessage(std::string_view message);
bool consoleEntryMatchesFilter(
  LogLevel level, ConsoleCategory category, ConsoleFilter filter);
size_t consoleCountForFilter(const ConsoleCategoryCounts& counts, ConsoleFilter filter);

enum class IssueCategory : size_t
{
  EntitiesAndDefinitions = 0,
  PropertiesAndLinks,
  GeometryAndUv,
  MapBoundsAndPaths,
  Groups,
  Other,
  Count
};

inline constexpr size_t IssueCategoryCount =
  static_cast<size_t>(IssueCategory::Count);

enum class IssueFilter : int
{
  AllIssues = 0,
  EntitiesAndDefinitions = 1,
  PropertiesAndLinks = 2,
  GeometryAndUv = 3,
  MapBoundsAndPaths = 4,
  Groups = 5,
  Other = 6
};

inline constexpr size_t IssueFilterCount = IssueCategoryCount + 1;

using IssueCategoryMasks = std::array<mdl::IssueType, IssueCategoryCount>;

struct IssueCategoryCounts
{
  size_t total = 0;
  std::array<size_t, IssueCategoryCount> byCategory{};

  bool operator==(const IssueCategoryCounts&) const = default;
};

constexpr IssueFilter issueFilterForCategory(const IssueCategory category)
{
  return static_cast<IssueFilter>(static_cast<int>(category) + 1);
}

std::string_view issueCategoryLabel(IssueCategory category);
std::string_view issueFilterLabel(IssueFilter filter);
IssueCategory classifyValidatorDescription(std::string_view description);
IssueCategoryMasks buildIssueCategoryMasks(
  const std::vector<const mdl::Validator*>& validators);
IssueCategory issueCategoryForType(
  mdl::IssueType type, const IssueCategoryMasks& masks);
bool issueMatchesFilter(
  mdl::IssueType type, IssueFilter filter, const IssueCategoryMasks& masks);
size_t issueCountForFilter(const IssueCategoryCounts& counts, IssueFilter filter);

} // namespace tb::ui
