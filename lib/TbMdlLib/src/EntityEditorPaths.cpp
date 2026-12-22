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

#include "mdl/EntityEditorPaths.h"

#include "mdl/GameConfig.h"

#include "kd/string_compare.h"
#include "kd/string_compare_natural.h"
#include "kd/string_format.h"

#include <fmt/format.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <unordered_set>

namespace tb::mdl
{
namespace
{

std::string readFirstLine(const std::filesystem::path& path)
{
  auto stream = std::ifstream{path, std::ios::binary};
  if (!stream.is_open())
  {
    return {};
  }
  std::string line;
  std::getline(stream, line);
  if (!line.empty() && line.back() == '\r')
  {
    line.pop_back();
  }
  return line;
}

std::string sanitizeFileStem(const std::string_view name)
{
  std::string out;
  out.reserve(name.size());
  for (const char c : name)
  {
    const auto uc = static_cast<unsigned char>(c);
    if (std::isalnum(uc) != 0 || c == '_' || c == '-')
    {
      out.push_back(static_cast<char>(std::tolower(uc)));
    }
    else
    {
      out.push_back('_');
    }
  }
  return !out.empty() ? out : std::string{"custom_entity"};
}

bool hasFgdExtension(const std::filesystem::path& path)
{
  return kdl::ci::str_is_equal(path.extension().string(), ".fgd");
}

bool isSafeRelativeSubpath(const std::filesystem::path& path)
{
  if (path.empty() || path.is_absolute() || path.has_root_name() || path.has_root_directory())
  {
    return false;
  }
  for (const auto& part : path)
  {
    if (part == "..")
    {
      return false;
    }
  }
  const auto norm = path.lexically_normal();
  if (norm.empty() || norm == ".")
  {
    return false;
  }
  for (const auto& part : norm)
  {
    if (part == "..")
    {
      return false;
    }
  }
  return true;
}

} // namespace

std::filesystem::path EntityEditorPaths::fgdDir() const
{
  if (!modDir.empty())
  {
    return modDir / "fgd";
  }
  if (!userDataDir.empty())
  {
    return userDataDir / "fgd";
  }
  return gameConfigDir;
}

std::filesystem::path EntityEditorPaths::defDir() const
{
  return !modDir.empty() ? (modDir / "def") : (userDataDir / "def");
}

std::filesystem::path EntityEditorPaths::scriptDir() const
{
  return !modDir.empty() ? (modDir / "script") : (userDataDir / "script");
}

std::filesystem::path EntityEditorPaths::defFile(
  const std::string_view relativeOrName) const
{
  const auto p = std::filesystem::path{relativeOrName};
  if (!isSafeRelativeSubpath(p))
  {
    return {};
  }
  auto norm = p.lexically_normal();
  const auto str = norm.generic_string();
  if (str.starts_with("def/"))
  {
    const auto base = !modDir.empty() ? modDir : userDataDir;
    return base.empty() ? std::filesystem::path{} : (base / norm);
  }
  if (!kdl::ci::str_is_equal(norm.extension().string(), ".def"))
  {
    norm += ".def";
  }
  const auto dir = defDir();
  return dir.empty() ? std::filesystem::path{} : (dir / norm);
}

std::filesystem::path EntityEditorPaths::scriptFile(
  const std::string_view relativeOrName) const
{
  const auto p = std::filesystem::path{relativeOrName};
  if (!isSafeRelativeSubpath(p))
  {
    return {};
  }
  auto norm = p.lexically_normal();
  const auto str = norm.generic_string();
  if (str.starts_with("script/"))
  {
    const auto base = !modDir.empty() ? modDir : userDataDir;
    return base.empty() ? std::filesystem::path{} : (base / norm);
  }
  if (!kdl::ci::str_is_equal(norm.extension().string(), ".script"))
  {
    norm += ".script";
  }
  const auto dir = scriptDir();
  return dir.empty() ? std::filesystem::path{} : (dir / norm);
}

std::filesystem::path EntityEditorPaths::defaultDefFileForEntity(
  const std::string_view entityName) const
{
  const auto group = entityGroupName(entityName);
  const auto stem = !group.empty()
                      ? fmt::format("custom_{}.def", sanitizeFileStem(group))
                      : std::string{"custom_entities.def"};
  return defDir() / stem;
}

std::filesystem::path EntityEditorPaths::defaultScriptFileForEntity(
  const std::string_view entityName) const
{
  return scriptDir() / fmt::format("ai_{}.script", sanitizeFileStem(entityName));
}

EntityDefinitionFileSpec EntityEditorPaths::specForCollection(
  const std::filesystem::path& fgdPath, const CollectionOrigin origin) const
{
  if (origin == CollectionOrigin::Builtin)
  {
    return EntityDefinitionFileSpec::makeBuiltin(fgdPath.filename());
  }
  return EntityDefinitionFileSpec::makeExternal(fgdPath);
}

std::optional<std::filesystem::path> EntityEditorPaths::resolveCollectionSpec(
  const EntityDefinitionFileSpec& spec) const
{
  auto ec = std::error_code{};
  if (spec.type == EntityDefinitionFileSpec::Type::Builtin)
  {
    const auto candidate = gameConfigDir / spec.path;
    if (std::filesystem::is_regular_file(candidate, ec))
    {
      return candidate;
    }
    return candidate;
  }

  if (spec.path.is_absolute())
  {
    return spec.path;
  }

  if (!modDir.empty())
  {
    const auto candidate = modDir / spec.path;
    if (std::filesystem::is_regular_file(candidate, ec))
    {
      return candidate;
    }
  }
  if (!gamePath.empty())
  {
    const auto candidate = gamePath / spec.path;
    if (std::filesystem::is_regular_file(candidate, ec))
    {
      return candidate;
    }
  }
  return spec.path;
}

EntityEditorPaths makeEntityEditorPaths(
  const GameConfig& gameConfig,
  const std::filesystem::path& gamePath,
  const std::vector<std::filesystem::path>& enabledMods,
  const std::filesystem::path& userDataDir)
{
  auto paths = EntityEditorPaths{};
  paths.gamePath = gamePath;
  paths.gameConfigDir = gameConfig.path.parent_path();
  paths.userDataDir = userDataDir;

  if (!gamePath.empty())
  {
    if (!enabledMods.empty() && !enabledMods.back().empty())
    {
      const auto& lastMod = enabledMods.back();
      paths.modDir = lastMod.is_absolute() ? lastMod : (gamePath / lastMod);
    }
    else if (!gameConfig.fileSystemConfig.searchPath.empty())
    {
      paths.modDir = gamePath / gameConfig.fileSystemConfig.searchPath;
    }
    else
    {
      paths.modDir = gamePath;
    }
  }

  return paths;
}

bool isReadOnlyCollection(
  const std::filesystem::path& path,
  const CollectionOrigin origin,
  const std::string_view firstLine)
{
  if (origin == CollectionOrigin::Builtin || origin == CollectionOrigin::EngineGenerated)
  {
    return true;
  }

  const auto fileName = path.filename().string();
  if (kdl::ci::str_is_prefix(fileName, "DOOM-3-"))
  {
    return true;
  }

  if (!firstLine.empty())
  {
    const auto lowerLine = kdl::str_to_lower(firstLine);
    if (lowerLine.find("generated by") != std::string::npos)
    {
      return true;
    }
  }

  return false;
}

std::vector<DiscoveredCollection> discoverCollections(
  const EntityEditorPaths& paths, const GameConfig& gameConfig)
{
  auto result = std::vector<DiscoveredCollection>{};
  auto seenPaths = std::unordered_set<std::string>{};
  auto ec = std::error_code{};

  auto addIfNew = [&](
                    const std::filesystem::path& filePath,
                    const CollectionOrigin origin,
                    const EntityDefinitionFileSpec& spec) {
    const auto key = kdl::str_to_lower(filePath.lexically_normal().generic_string());
    if (seenPaths.contains(key))
    {
      return;
    }
    seenPaths.insert(key);

    const auto firstLine = readFirstLine(filePath);
    const auto effectiveOrigin =
      (origin == CollectionOrigin::User
       && isReadOnlyCollection(filePath, CollectionOrigin::User, firstLine))
        ? CollectionOrigin::EngineGenerated
        : origin;
    const auto readOnly = isReadOnlyCollection(filePath, effectiveOrigin, firstLine);

    result.push_back(DiscoveredCollection{
      filePath.filename().string(),
      filePath,
      effectiveOrigin,
      spec,
      readOnly,
    });
  };

  // 1. User FGD directory (<modDir>/fgd or <userDataDir>/fgd)
  const auto scanDir = [&](const std::filesystem::path& dir, const CollectionOrigin origin) {
    if (dir.empty() || !std::filesystem::is_directory(dir, ec))
    {
      return;
    }
    auto iterEc = std::error_code{};
    auto it = std::filesystem::directory_iterator{dir, iterEc};
    const auto end = std::filesystem::directory_iterator{};
    while (!iterEc && it != end)
    {
      auto entryEc = std::error_code{};
      if (it->is_regular_file(entryEc) && !entryEc && hasFgdExtension(it->path()))
      {
        const auto spec = paths.specForCollection(it->path(), origin);
        addIfNew(it->path(), origin, spec);
      }
      it.increment(iterEc);
    }
  };

  scanDir(paths.fgdDir(), CollectionOrigin::User);

  // 2. Also scan modDir root, modDir/_tb(/fgd), and gamePath/_tb(/fgd) for engine-generated FGDs
  if (!paths.modDir.empty())
  {
    scanDir(paths.modDir, CollectionOrigin::User);
    scanDir(paths.modDir / "_tb", CollectionOrigin::User);
    scanDir(paths.modDir / "_tb" / "fgd", CollectionOrigin::User);
  }
  if (!paths.gamePath.empty())
  {
    scanDir(paths.gamePath / "_tb", CollectionOrigin::User);
    scanDir(paths.gamePath / "_tb" / "fgd", CollectionOrigin::User);
  }

  // 3. Built-in game config entity definitions
  for (const auto& defRelPath : gameConfig.entityConfig.defFilePaths)
  {
    if (!hasFgdExtension(defRelPath))
    {
      continue;
    }
    const auto fullPath = gameConfig.findConfigFile(defRelPath);
    if (!fullPath.empty() && std::filesystem::is_regular_file(fullPath, ec))
    {
      addIfNew(
        fullPath,
        CollectionOrigin::Builtin,
        EntityDefinitionFileSpec::makeBuiltin(defRelPath));
    }
  }

  // Sort: User editable first, then EngineGenerated, then Builtin; naturally by name
  std::sort(
    result.begin(),
    result.end(),
    [](const DiscoveredCollection& a, const DiscoveredCollection& b) {
      auto rank = [](const DiscoveredCollection& c) {
        if (!c.readOnly)
        {
          return 0;
        }
        if (c.origin == CollectionOrigin::EngineGenerated)
        {
          return 1;
        }
        return 2;
      };
      const auto ra = rank(a);
      const auto rb = rank(b);
      if (ra != rb)
      {
        return ra < rb;
      }
      return kdl::ci::str_compare_natural(a.displayName, b.displayName) < 0;
    });

  return result;
}

} // namespace tb::mdl
