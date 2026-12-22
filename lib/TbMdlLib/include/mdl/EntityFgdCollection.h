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

#include "base/Color.h"
#include "base/Result.h"
#include "mdl/EntityBlueprint.h"
#include "mdl/FgdDocument.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tb::mdl
{

enum class CollectionOrigin
{
  Builtin,
  EngineGenerated,
  User,
};

struct CollectionFile
{
  std::filesystem::path path;
  FgdDocument document;
};

struct CollectionClass
{
  std::string name;
  BlueprintClassKind kind = BlueprintClassKind::Point;
  size_t file = 0;
  size_t block = 0;
  bool shadowed = false;
};

struct CollectionGroup
{
  std::string name;
  std::string displayName;
  std::vector<const CollectionClass*> classes;
};

struct FgdMetadata
{
  std::vector<std::string> capabilities;
  std::string defFile;
  std::string scriptFile;
  std::optional<ScriptMode> scriptMode;

  bool operator==(const FgdMetadata&) const = default;
};

using ReadTextFileFn = std::function<Result<std::string>(const std::filesystem::path&)>;

/** Parses a `// @sinkbroom v1 ...` metadata comment block. */
std::optional<FgdMetadata> parseFgdMetadata(std::string_view commentText);

/**
 * Resolved FGD collection consisting of a root FGD file and its transitive `@include`
 * closure. Marks earlier duplicate class definitions as `shadowed = true`.
 */
class EntityFgdCollection
{
private:
  std::filesystem::path m_rootPath;
  CollectionOrigin m_origin = CollectionOrigin::User;
  uint64_t m_loadId = 0;
  std::vector<CollectionFile> m_files;
  std::vector<CollectionClass> m_classes;

public:
  EntityFgdCollection() = default;

  static Result<EntityFgdCollection> load(
    const std::filesystem::path& rootFile,
    CollectionOrigin origin,
    const ReadTextFileFn& readFile,
    const std::vector<std::filesystem::path>& allowedIncludeRoots = {});

  static Result<EntityFgdCollection> loadFromDisk(
    const std::filesystem::path& rootFile,
    CollectionOrigin origin,
    const std::vector<std::filesystem::path>& allowedIncludeRoots = {});

  const std::filesystem::path& rootPath() const;
  CollectionOrigin origin() const;
  const std::vector<CollectionFile>& files() const;
  const std::vector<CollectionClass>& classes() const;

  const CollectionClass* findClass(
    std::string_view name, bool includeShadowed = false) const;

  Result<EntityBlueprint> blueprint(
    const CollectionClass& cls, const Color& defaultColor) const;

  /** Walks `bp.bases` recursively (cycle-safe) returning inherited properties. */
  std::vector<BlueprintProperty> inheritedProperties(
    const EntityBlueprint& bp, const Color& defaultColor) const;

  /** Resolves the effective default value for `key` checking own properties,
   * `defOnlyKeyValues`, and then inherited base classes. */
  std::optional<std::string> effectiveDefault(
    const EntityBlueprint& bp, std::string_view key, const Color& defaultColor) const;

  /** Flattens all non-shadowed class blocks in load order (without `@include` lines) for
   * creating a standalone fork. */
  std::string flattenedText() const;
};

/** Groups classes by `entityGroupName`, filtering with case-insensitive multi-token
 * search (like EntityBrowserView). */
std::vector<CollectionGroup> groupCollectionClasses(
  const EntityFgdCollection& collection,
  std::string_view filter,
  bool rootOnly = false);

} // namespace tb::mdl
