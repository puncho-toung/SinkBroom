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

#include "mdl/EntityFgdCollection.h"

#include "base/Logger.h"
#include "base/ParserStatus.h"
#include "mdl/EntityDefinitionClassInfo.h"
#include "mdl/FgdParser.h"
#include "mdl/PropertyDefinition.h"

#include "kd/overload.h"
#include "kd/string_compare.h"
#include "kd/string_compare_natural.h"
#include "kd/string_format.h"
#include "kd/string_utils.h"

#include <fmt/format.h>
#include <fmt/std.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace tb::mdl
{
namespace
{

class SilentParserStatus : public ParserStatus
{
private:
  struct DiscardLogger : public Logger
  {
    void doLog(LogLevel, std::string_view) override {}
  };
  static DiscardLogger& discardLogger()
  {
    static auto logger = DiscardLogger{};
    return logger;
  }

public:
  SilentParserStatus()
    : ParserStatus{discardLogger(), ""}
  {
  }

protected:
  void doProgress(double) override {}
  void doLog(LogLevel, const std::string&) override {}
};

Result<std::string> readCollectionFileFromDisk(const std::filesystem::path& path)
{
  auto stream = std::ifstream{path, std::ios::binary};
  if (!stream.is_open())
  {
    return Error{fmt::format("Failed to open FGD file '{}'", path)};
  }
  auto content = std::string{
    std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
  if (stream.bad())
  {
    return Error{fmt::format("Failed to read FGD file '{}'", path)};
  }
  return content;
}

std::filesystem::path normalizeForRootComparison(const std::filesystem::path& p)
{
  auto norm = p.lexically_normal();
#ifdef _WIN32
  norm = std::filesystem::path{kdl::str_to_lower(norm.generic_string())};
#endif
  return norm;
}

bool isPathInsideDir(
  const std::filesystem::path& candidate, const std::filesystem::path& hostDir)
{
  if (hostDir.empty())
  {
    return false;
  }
  const auto normHost = normalizeForRootComparison(hostDir);
  const auto normCand = normalizeForRootComparison(candidate);
  const auto rel = normCand.lexically_relative(normHost);
  if (rel.empty())
  {
    return false;
  }
  for (const auto& part : rel)
  {
    if (part == "..")
    {
      return false;
    }
    break; // only the leading component can escape once lexically_normal
  }
  return !rel.is_absolute();
}

bool isPathInsideAnyRoot(
  const std::filesystem::path& candidate,
  const std::filesystem::path& hostDir,
  const std::vector<std::filesystem::path>& allowedRoots)
{
  const auto checkRoot = [&](const std::filesystem::path& root) {
    if (root.empty())
    {
      return false;
    }
    if (isPathInsideDir(candidate, root))
    {
      return true;
    }
    auto ec1 = std::error_code{};
    auto ec2 = std::error_code{};
    const auto canonCand = std::filesystem::weakly_canonical(candidate, ec1);
    const auto canonRoot = std::filesystem::weakly_canonical(root, ec2);
    return !ec1 && !ec2 && isPathInsideDir(canonCand, canonRoot);
  };

  if (checkRoot(hostDir))
  {
    return true;
  }
  for (const auto& root : allowedRoots)
  {
    if (checkRoot(root))
    {
      return true;
    }
  }
  return false;
}

uint64_t nextCollectionLoadId()
{
  static auto counter = std::atomic<uint64_t>{1u};
  return counter.fetch_add(1u, std::memory_order_relaxed);
}

std::string normalizeKeyPath(const std::filesystem::path& p)
{
  return kdl::str_to_lower(p.lexically_normal().generic_string());
}

BlueprintProperty propertyFromDefinition(const PropertyDefinition& def)
{
  auto prop = BlueprintProperty{};
  prop.key = def.key;
  prop.description =
    !def.shortDescription.empty() ? def.shortDescription : def.longDescription;
  prop.readOnly = def.readOnly;

  std::visit(
    kdl::overload(
      [&](const PropertyValueTypes::LinkTarget&) {
        prop.type = BlueprintValueType::TargetDestination;
      },
      [&](const PropertyValueTypes::LinkSource&) {
        prop.type = BlueprintValueType::TargetSource;
      },
      [&](const PropertyValueTypes::String& s) {
        prop.type = BlueprintValueType::String;
        prop.defaultValue = s.defaultValue;
      },
      [&](const PropertyValueTypes::Boolean& b) {
        prop.type = BlueprintValueType::Boolean;
        if (b.defaultValue)
        {
          prop.defaultValue = *b.defaultValue ? "1" : "0";
        }
      },
      [&](const PropertyValueTypes::Integer& i) {
        prop.type = BlueprintValueType::Integer;
        if (i.defaultValue)
        {
          prop.defaultValue = fmt::format("{}", *i.defaultValue);
        }
      },
      [&](const PropertyValueTypes::Float& f) {
        prop.type = BlueprintValueType::Float;
        if (f.defaultValue)
        {
          prop.defaultValue = fmt::format("{}", *f.defaultValue);
        }
      },
      [&](const PropertyValueTypes::Choice& c) {
        prop.type = BlueprintValueType::Choices;
        prop.defaultValue = c.defaultValue;
        for (const auto& opt : c.options)
        {
          prop.choices.push_back(BlueprintChoice{opt.value, opt.description});
        }
      },
      [&](const PropertyValueTypes::Flags& fl) {
        prop.type = BlueprintValueType::Flags;
        for (const auto& flag : fl.flags)
        {
          prop.flags.push_back(BlueprintFlag{
            flag.value,
            !flag.shortDescription.empty() ? flag.shortDescription : flag.longDescription,
            fl.isDefault(flag.value)});
        }
      },
      [&](const PropertyValueTypes::Origin& o) {
        prop.type = BlueprintValueType::Origin;
        prop.defaultValue = o.defaultValue;
      },
      [&](const PropertyValueTypes::Color<RgbF>& c) {
        prop.type = BlueprintValueType::Color1;
        prop.defaultValue = c.defaultValue;
      },
      [&](const PropertyValueTypes::Color<RgbB>& c) {
        prop.type = BlueprintValueType::Color255;
        prop.defaultValue = c.defaultValue;
      },
      [&](const PropertyValueTypes::Color<Rgb>& c) {
        prop.type = BlueprintValueType::Color255;
        prop.defaultValue = c.defaultValue;
      },
      [&](const PropertyValueTypes::Input&) {
        prop.type = BlueprintValueType::Raw;
        prop.rawType = "input";
      },
      [&](const PropertyValueTypes::Output&) {
        prop.type = BlueprintValueType::Raw;
        prop.rawType = "output";
      },
      [&](const PropertyValueTypes::Unknown& u) {
        prop.type = BlueprintValueType::Raw;
        prop.defaultValue = u.defaultValue;
      }),
    def.valueType);

  return prop;
}

std::vector<std::string> splitSearchTokens(const std::string_view filter)
{
  auto tokens = std::vector<std::string>{};
  size_t i = 0u;
  while (i < filter.size())
  {
    while (i < filter.size() && std::isspace(static_cast<unsigned char>(filter[i])) != 0)
    {
      ++i;
    }
    const auto start = i;
    while (i < filter.size() && std::isspace(static_cast<unsigned char>(filter[i])) == 0)
    {
      ++i;
    }
    if (i > start)
    {
      tokens.push_back(kdl::str_to_lower(filter.substr(start, i - start)));
    }
  }
  return tokens;
}

struct CollectionLookupCache
{
  uint64_t loadId = 0u;
  std::unordered_map<std::string, size_t> visibleClassIndex;
  std::unordered_map<std::string, size_t> allClassIndex;
  std::unordered_map<std::string, std::vector<BlueprintProperty>> inheritedByBasesKey;
};

std::mutex& collectionCacheMutex()
{
  static auto mtx = std::mutex{};
  return mtx;
}

std::vector<CollectionLookupCache>& collectionCaches()
{
  static auto caches = std::vector<CollectionLookupCache>{};
  return caches;
}

CollectionLookupCache& getOrBuildLookupCache(
  const uint64_t loadId, const std::vector<CollectionClass>& classes)
{
  auto& caches = collectionCaches();
  if (loadId != 0u)
  {
    for (auto& entry : caches)
    {
      if (entry.loadId == loadId)
      {
        return entry;
      }
    }
  }

  auto entry = CollectionLookupCache{};
  entry.loadId = loadId;
  entry.visibleClassIndex.reserve(classes.size());
  entry.allClassIndex.reserve(classes.size());
  for (size_t i = 0u; i < classes.size(); ++i)
  {
    const auto lowerName = kdl::str_to_lower(classes[i].name);
    entry.allClassIndex[lowerName] = i;
    if (!classes[i].shadowed)
    {
      entry.visibleClassIndex[lowerName] = i;
    }
  }

  constexpr size_t MaxCachedCollections = 64u;
  if (caches.size() >= MaxCachedCollections)
  {
    caches.erase(caches.begin());
  }
  caches.push_back(std::move(entry));
  return caches.back();
}

std::string makeInheritedCacheKey(
  const std::string_view selfName,
  const std::vector<std::string>& bases,
  const Color& defaultColor)
{
  const auto rgba = defaultColor.to<RgbaF>();
  auto key = kdl::str_to_lower(selfName);
  key += fmt::format(
    "|{:.4f},{:.4f},{:.4f},{:.4f}|",
    rgba.get<ColorChannel::r>(),
    rgba.get<ColorChannel::g>(),
    rgba.get<ColorChannel::b>(),
    rgba.get<ColorChannel::a>());
  for (const auto& base : bases)
  {
    key += kdl::str_to_lower(base);
    key.push_back(',');
  }
  return key;
}

} // namespace

std::optional<FgdMetadata> parseFgdMetadata(const std::string_view commentText)
{
  if (commentText.empty())
  {
    return std::nullopt;
  }

  auto meta = FgdMetadata{};
  bool foundTag = false;

  size_t pos = 0u;
  while (pos < commentText.size())
  {
    auto lineEnd = commentText.find('\n', pos);
    if (lineEnd == std::string_view::npos)
    {
      lineEnd = commentText.size();
    }
    auto line = commentText.substr(pos, lineEnd - pos);
    pos = (lineEnd < commentText.size()) ? lineEnd + 1u : lineEnd;

    if (!line.empty() && line.back() == '\r')
    {
      line.remove_suffix(1u);
    }

    const auto markerPos = line.find("@sinkbroom");
    if (markerPos == std::string_view::npos)
    {
      continue;
    }
    foundTag = true;

    auto rest = line.substr(markerPos + std::string_view{"@sinkbroom"}.size());
    // Tokenize space-separated key=value pairs (ignoring version token like "v1")
    size_t i = 0u;
    while (i < rest.size())
    {
      while (i < rest.size() && std::isspace(static_cast<unsigned char>(rest[i])) != 0)
      {
        ++i;
      }
      if (i >= rest.size())
      {
        break;
      }
      const auto tokStart = i;
      while (i < rest.size() && std::isspace(static_cast<unsigned char>(rest[i])) == 0)
      {
        ++i;
      }
      const auto tok = rest.substr(tokStart, i - tokStart);
      const auto eq = tok.find('=');
      if (eq == std::string_view::npos)
      {
        continue;
      }
      const auto key = tok.substr(0u, eq);
      const auto val = tok.substr(eq + 1u);
      if (key == "caps")
      {
        size_t cPos = 0u;
        while (cPos < val.size())
        {
          auto comma = val.find(',', cPos);
          if (comma == std::string_view::npos)
          {
            comma = val.size();
          }
          const auto cap = val.substr(cPos, comma - cPos);
          if (!cap.empty())
          {
            meta.capabilities.emplace_back(cap);
          }
          cPos = (comma < val.size()) ? comma + 1u : comma;
        }
      }
      else if (key == "def")
      {
        meta.defFile = std::string{val};
      }
      else if (key == "script")
      {
        meta.scriptFile = std::string{val};
      }
      else if (key == "mode")
      {
        if (kdl::ci::str_is_equal(val, "inherit"))
        {
          meta.scriptMode = ScriptMode::Inherit;
        }
        else if (kdl::ci::str_is_equal(val, "generated"))
        {
          meta.scriptMode = ScriptMode::Generated;
        }
        else if (kdl::ci::str_is_equal(val, "custom"))
        {
          meta.scriptMode = ScriptMode::Custom;
        }
      }
    }
  }

  if (!foundTag)
  {
    return std::nullopt;
  }
  return meta;
}

Result<EntityFgdCollection> EntityFgdCollection::load(
  const std::filesystem::path& rootFile,
  const CollectionOrigin origin,
  const ReadTextFileFn& readFile,
  const std::vector<std::filesystem::path>& allowedIncludeRoots)
{
  auto collection = EntityFgdCollection{};
  collection.m_rootPath = rootFile;
  collection.m_origin = origin;
  collection.m_loadId = nextCollectionLoadId();

  const auto hostDir = rootFile.parent_path().lexically_normal();
  auto activeStack = std::vector<std::string>{};
  auto loadedPaths = std::unordered_set<std::string>{};

  std::function<Result<void>(const std::filesystem::path&)> loadFile =
    [&](const std::filesystem::path& filePath) -> Result<void> {
    const auto normKey = normalizeKeyPath(filePath);
    if (std::ranges::find(activeStack, normKey) != activeStack.end())
    {
      return Error{fmt::format("Cyclic @include detected for '{}'", filePath)};
    }
    if (loadedPaths.contains(normKey))
    {
      return kdl::void_success;
    }

    auto textResult = readFile(filePath);
    if (textResult.is_error())
    {
      return std::get<Error>(textResult.error());
    }

    auto docResult = FgdDocument::parse(std::move(textResult.value()));
    if (docResult.is_error())
    {
      return Error{fmt::format(
        "Error parsing '{}': {}", filePath, std::get<Error>(docResult.error()).msg)};
    }

    activeStack.push_back(normKey);
    loadedPaths.insert(normKey);

    const auto fileIndex = collection.m_files.size();
    collection.m_files.push_back(CollectionFile{filePath, std::move(docResult.value())});

    // Note: keep a copy of blocks because recursive loadFile may reallocate m_files!
    const auto blocksCopy = collection.m_files[fileIndex].document.blocks();
    const auto currentDir = filePath.parent_path();

    for (size_t bIdx = 0u; bIdx < blocksCopy.size(); ++bIdx)
    {
      const auto& block = blocksCopy[bIdx];
      if (block.kind == FgdBlock::Kind::Include)
      {
        const auto incRel = std::filesystem::path{block.name};
        std::filesystem::path incPath;
        if (incRel.is_absolute())
        {
          incPath = incRel.lexically_normal();
          if (!isPathInsideAnyRoot(incPath, hostDir, allowedIncludeRoots))
          {
            activeStack.pop_back();
            return Error{fmt::format(
              "Absolute @include path '{}' in '{}' is outside permitted roots",
              block.name,
              filePath)};
          }
        }
        else
        {
          incPath = (currentDir / incRel).lexically_normal();
          if (!hostDir.empty() || !allowedIncludeRoots.empty())
          {
            if (!isPathInsideAnyRoot(incPath, hostDir, allowedIncludeRoots))
            {
              activeStack.pop_back();
              return Error{fmt::format(
                "@include '{}' in '{}' escapes permitted collection directories",
                block.name,
                filePath)};
            }
          }
          else
          {
            for (const auto& part : incPath)
            {
              if (part == "..")
              {
                activeStack.pop_back();
                return Error{fmt::format(
                  "@include '{}' in '{}' escapes collection host directory",
                  block.name,
                  filePath)};
              }
              break;
            }
          }
        }
        if (auto res = loadFile(incPath); res.is_error())
        {
          activeStack.pop_back();
          return std::get<Error>(res.error());
        }
      }
      else if (const auto bpKind = blueprintKindFromFgdBlockKind(block.kind))
      {
        collection.m_classes.push_back(CollectionClass{
          block.name,
          *bpKind,
          fileIndex,
          bIdx,
          false,
        });
      }
    }

    activeStack.pop_back();
    return kdl::void_success;
  };

  if (auto res = loadFile(rootFile); res.is_error())
  {
    return std::get<Error>(res.error());
  }

  // Mark earlier duplicate class names as shadowed (last definition wins)
  auto seenNames = std::unordered_set<std::string>{};
  for (auto it = collection.m_classes.rbegin(); it != collection.m_classes.rend(); ++it)
  {
    const auto lowerName = kdl::str_to_lower(it->name);
    if (seenNames.contains(lowerName))
    {
      it->shadowed = true;
    }
    else
    {
      seenNames.insert(lowerName);
    }
  }

  return collection;
}

Result<EntityFgdCollection> EntityFgdCollection::loadFromDisk(
  const std::filesystem::path& rootFile,
  const CollectionOrigin origin,
  const std::vector<std::filesystem::path>& allowedIncludeRoots)
{
  return load(rootFile, origin, readCollectionFileFromDisk, allowedIncludeRoots);
}

const std::filesystem::path& EntityFgdCollection::rootPath() const
{
  return m_rootPath;
}

CollectionOrigin EntityFgdCollection::origin() const
{
  return m_origin;
}

const std::vector<CollectionFile>& EntityFgdCollection::files() const
{
  return m_files;
}

const std::vector<CollectionClass>& EntityFgdCollection::classes() const
{
  return m_classes;
}

const CollectionClass* EntityFgdCollection::findClass(
  const std::string_view name, const bool includeShadowed) const
{
  if (m_classes.empty() || name.empty())
  {
    return nullptr;
  }

  auto lock = std::lock_guard{collectionCacheMutex()};
  const auto& cache = getOrBuildLookupCache(m_loadId, m_classes);
  const auto& map = includeShadowed ? cache.allClassIndex : cache.visibleClassIndex;
  if (const auto it = map.find(kdl::str_to_lower(name));
      it != map.end() && it->second < m_classes.size())
  {
    return &m_classes[it->second];
  }
  return nullptr;
}

Result<EntityBlueprint> EntityFgdCollection::blueprint(
  const CollectionClass& cls, const Color& defaultColor) const
{
  if (cls.file >= m_files.size())
  {
    return Error{"CollectionClass file index out of range"};
  }
  const auto& file = m_files[cls.file];
  const auto& blocks = file.document.blocks();
  if (cls.block >= blocks.size())
  {
    return Error{"CollectionClass block index out of range"};
  }
  const auto& block = blocks[cls.block];
  const auto text = file.document.blockText(block);

  auto status = SilentParserStatus{};
  auto parser = FgdParser{text, defaultColor};
  std::vector<EntityDefinitionClassInfo> infos;
  try
  {
    infos = parser.parseClassInfosOnly(status);
  }
  catch (const std::exception& e)
  {
    return Error{
      fmt::format("Failed to parse FGD class '{}': {}", cls.name, e.what())};
  }

  if (infos.empty())
  {
    return Error{fmt::format("No class info parsed for '{}'", cls.name)};
  }

  const auto& info = infos.back();
  auto bp = EntityBlueprint{};
  bp.kind = cls.kind;
  bp.name = info.name;
  bp.bases = info.superClasses;
  bp.description = info.description.value_or("");
  bp.color = info.color;
  bp.size = info.size;
  bp.modelExpression = block.rawModelExpression;
  bp.extraHeaderAttributes = block.extraHeaderAttributes;

  for (const auto& propDef : info.propertyDefinitions)
  {
    bp.properties.push_back(propertyFromDefinition(propDef));
  }

  if (const auto meta = parseFgdMetadata(block.metaComment))
  {
    bp.capabilities = meta->capabilities;
    bp.defFile = meta->defFile;
    bp.scriptFile = meta->scriptFile;
    if (meta->scriptMode)
    {
      bp.script.mode = *meta->scriptMode;
    }
  }

  // If scriptobject property exists, keep blueprint.script.objectName in sync
  if (const auto* scriptObjProp = findProperty(bp, "scriptobject");
      scriptObjProp != nullptr && scriptObjProp->defaultValue
      && !scriptObjProp->defaultValue->empty())
  {
    bp.script.objectName = *scriptObjProp->defaultValue;
  }

  return bp;
}

std::vector<BlueprintProperty> EntityFgdCollection::inheritedProperties(
  const EntityBlueprint& bp, const Color& defaultColor) const
{
  if (bp.bases.empty())
  {
    return {};
  }

  const auto basesKey = makeInheritedCacheKey(bp.name, bp.bases, defaultColor);
  std::optional<std::vector<BlueprintProperty>> cachedBaseProps;
  {
    auto lock = std::lock_guard{collectionCacheMutex()};
    const auto& cache = getOrBuildLookupCache(m_loadId, m_classes);
    if (const auto it = cache.inheritedByBasesKey.find(basesKey);
        it != cache.inheritedByBasesKey.end())
    {
      cachedBaseProps = it->second;
    }
  }

  if (!cachedBaseProps)
  {
    auto baseResult = std::vector<BlueprintProperty>{};
    auto seenBaseKeys = std::unordered_set<std::string>{};
    auto visitedClasses = std::unordered_set<std::string>{};
    visitedClasses.insert(kdl::str_to_lower(bp.name));

    std::function<void(const std::vector<std::string>&)> visitBases =
      [&](const std::vector<std::string>& bases) {
        for (const auto& baseName : bases)
        {
          const auto lowerBase = kdl::str_to_lower(baseName);
          if (visitedClasses.contains(lowerBase))
          {
            continue;
          }
          visitedClasses.insert(lowerBase);

          const auto* baseCls = findClass(baseName, false);
          if (baseCls == nullptr)
          {
            continue;
          }
          auto baseBpRes = blueprint(*baseCls, defaultColor);
          if (baseBpRes.is_error())
          {
            continue;
          }
          const auto& baseBp = baseBpRes.value();
          for (const auto& prop : baseBp.properties)
          {
            const auto lowerKey = kdl::str_to_lower(prop.key);
            if (!seenBaseKeys.contains(lowerKey))
            {
              seenBaseKeys.insert(lowerKey);
              baseResult.push_back(prop);
            }
          }
          visitBases(baseBp.bases);
        }
      };

    visitBases(bp.bases);

    {
      auto lock = std::lock_guard{collectionCacheMutex()};
      auto& cache = getOrBuildLookupCache(m_loadId, m_classes);
      constexpr size_t MaxMemoizedBases = 256u;
      if (cache.inheritedByBasesKey.size() >= MaxMemoizedBases)
      {
        cache.inheritedByBasesKey.clear();
      }
      cache.inheritedByBasesKey[basesKey] = baseResult;
    }
    cachedBaseProps = std::move(baseResult);
  }

  if (bp.properties.empty())
  {
    return std::move(*cachedBaseProps);
  }

  auto ownKeys = std::unordered_set<std::string>{};
  ownKeys.reserve(bp.properties.size());
  for (const auto& own : bp.properties)
  {
    ownKeys.insert(kdl::str_to_lower(own.key));
  }

  auto result = std::vector<BlueprintProperty>{};
  result.reserve(cachedBaseProps->size());
  for (auto& prop : *cachedBaseProps)
  {
    if (!ownKeys.contains(kdl::str_to_lower(prop.key)))
    {
      result.push_back(std::move(prop));
    }
  }
  return result;
}

std::optional<std::string> EntityFgdCollection::effectiveDefault(
  const EntityBlueprint& bp,
  const std::string_view key,
  const Color& defaultColor) const
{
  if (const auto* prop = findProperty(bp, key); prop != nullptr && prop->defaultValue)
  {
    return prop->defaultValue;
  }
  if (auto defVal = findDefOnlyValue(bp, key))
  {
    return defVal;
  }
  const auto inherited = inheritedProperties(bp, defaultColor);
  for (const auto& prop : inherited)
  {
    if (kdl::ci::str_is_equal(prop.key, key) && prop.defaultValue)
    {
      return prop.defaultValue;
    }
  }
  return std::nullopt;
}

std::string EntityFgdCollection::flattenedText() const
{
  const auto eol =
    !m_files.empty() ? std::string{m_files.front().document.lineEnding()} : "\n";
  std::string out;
  for (const auto& cls : m_classes)
  {
    if (cls.shadowed || cls.file >= m_files.size())
    {
      continue;
    }
    const auto& doc = m_files[cls.file].document;
    const auto& blocks = doc.blocks();
    if (cls.block >= blocks.size())
    {
      continue;
    }
    if (!out.empty())
    {
      out.append(eol);
      out.append(eol);
    }
    out.append(doc.blockTextWithMeta(blocks[cls.block]));
  }
  if (!out.empty())
  {
    out.append(eol);
  }
  return out;
}

std::vector<CollectionGroup> groupCollectionClasses(
  const EntityFgdCollection& collection,
  const std::string_view filter,
  const bool rootOnly)
{
  const auto tokens = splitSearchTokens(filter);
  auto groupsByName = std::unordered_map<std::string, CollectionGroup>{};

  for (const auto& cls : collection.classes())
  {
    if (cls.shadowed)
    {
      continue;
    }
    if (rootOnly && cls.file != 0u)
    {
      continue;
    }

    if (!tokens.empty())
    {
      const auto lowerName = kdl::str_to_lower(cls.name);
      bool allMatch = true;
      for (const auto& tok : tokens)
      {
        if (lowerName.find(tok) == std::string::npos)
        {
          allMatch = false;
          break;
        }
      }
      if (!allMatch)
      {
        continue;
      }
    }

    const auto groupName = entityGroupName(cls.name);
    auto& group = groupsByName[groupName];
    if (group.displayName.empty())
    {
      group.name = groupName;
      group.displayName = entityGroupDisplayName(groupName);
    }
    group.classes.push_back(&cls);
  }

  auto groups = std::vector<CollectionGroup>{};
  groups.reserve(groupsByName.size());
  for (auto& [_, group] : groupsByName)
  {
    std::sort(
      group.classes.begin(),
      group.classes.end(),
      [](const CollectionClass* a, const CollectionClass* b) {
        return kdl::ci::str_compare_natural(a->name, b->name) < 0;
      });
    groups.push_back(std::move(group));
  }

  std::sort(
    groups.begin(),
    groups.end(),
    [](const CollectionGroup& a, const CollectionGroup& b) {
      if (const auto cmp = kdl::ci::str_compare_natural(a.displayName, b.displayName);
          cmp != 0)
      {
        return cmp < 0;
      }
      return kdl::cs::str_compare(a.name, b.name) < 0;
    });

  return groups;
}

} // namespace tb::mdl
