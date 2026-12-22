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

#include "mdl/EntityAssetIndex.h"

#include "fs/File.h"
#include "fs/FileSystem.h"
#include "fs/PathInfo.h"
#include "fs/PathMatcher.h"
#include "fs/Reader.h"
#include "fs/TraversalMode.h"

#include "kd/string_compare.h"
#include "kd/string_compare_natural.h"
#include "kd/string_format.h"

#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace tb::mdl
{
namespace
{

const std::vector<AssetEntry> EmptyEntries{};

std::vector<std::string> splitQueryTokens(const std::string_view query)
{
  auto tokens = std::vector<std::string>{};
  size_t i = 0u;
  while (i < query.size())
  {
    while (i < query.size() && std::isspace(static_cast<unsigned char>(query[i])) != 0)
    {
      ++i;
    }
    const auto start = i;
    while (i < query.size() && std::isspace(static_cast<unsigned char>(query[i])) == 0)
    {
      ++i;
    }
    if (i > start)
    {
      tokens.push_back(kdl::str_to_lower(query.substr(start, i - start)));
    }
  }
  return tokens;
}

std::string normalizeAssetPath(const std::filesystem::path& p)
{
  auto s = p.generic_string();
  while (!s.empty() && s.front() == '/')
  {
    s.erase(s.begin());
  }
  return s;
}

std::string readFsFileText(
  const fs::FileSystem& fileSystem, const std::filesystem::path& path)
{
  auto fileRes = fileSystem.openFile(path);
  if (fileRes.is_error())
  {
    return {};
  }
  auto reader = fileRes.value()->reader().buffer();
  return std::string{reader.stringView()};
}

std::vector<std::filesystem::path> safeFind(
  const fs::FileSystem& fs,
  const std::filesystem::path& dir,
  const fs::TraversalMode& mode,
  const fs::PathMatcher& matcher)
{
  if (fs.pathInfo(dir) != fs::PathInfo::Directory)
  {
    return {};
  }
  auto res = fs.find(dir, mode, matcher);
  if (res.is_error())
  {
    return {};
  }
  return std::move(res.value());
}

void scanDeclFilesForKind(
  const fs::FileSystem& fs,
  const std::vector<std::filesystem::path>& files,
  const std::string_view expectedDeclType,
  const EntityAssetKind kind,
  EntityAssetIndex& index,
  AssetIndexProgress* progress)
{
  for (const auto& filePath : files)
  {
    if (progress != nullptr && progress->cancelled.load())
    {
      return;
    }
    const auto text = readFsFileText(fs, filePath);
    if (progress != nullptr)
    {
      progress->filesScanned.fetch_add(1u);
    }
    if (text.empty())
    {
      continue;
    }
    auto docRes = DeclTextDocument::parse(text);
    if (docRes.is_error())
    {
      continue;
    }
    const auto srcStr = normalizeAssetPath(filePath);
    for (const auto& block : docRes.value().blocks())
    {
      if (
        expectedDeclType.empty() || kdl::ci::str_is_equal(block.type, expectedDeclType)
        || block.type.empty())
      {
        if (!block.name.empty())
        {
          index.addEntry(kind, AssetEntry{block.name, srcStr, {}});
        }
      }
    }
  }
}

void seedBuiltInDefaults(EntityAssetIndex& index)
{
  static const char* const DefaultAas[] = {
    "aas48",
    "aas96",
    "aas_cyberdemon",
    "aas_guardian",
    "aas_mancubus",
    "aas_sabaoth",
    "aas_vagary",
  };
  for (const auto* aas : DefaultAas)
  {
    index.addEntry(EntityAssetKind::Aas, AssetEntry{aas, "engine", "AAS size"});
  }

  static const char* const DefaultSpawnClasses[] = {
    "idAI",
    "idAnimated",
    "idAnimatedEntity",
    "idAFEntity_Generic",
    "idAFEntity_WithAttachedHead",
    "idDoor",
    "idEntity",
    "idFuncEmitter",
    "idFuncSmoke",
    "idItem",
    "idLight",
    "idMoveable",
    "idMover",
    "idPlayerStart",
    "idProjectile",
    "idSound",
    "idStaticEntity",
    "idTarget",
    "idTrigger_Multi",
    "idWorldspawn",
  };
  for (const auto* sc : DefaultSpawnClasses)
  {
    index.addEntry(EntityAssetKind::SpawnClass, AssetEntry{sc, "engine", "C++ class"});
  }
}

} // namespace

void EntityAssetIndex::addEntry(const EntityAssetKind kind, AssetEntry entry)
{
  if (kind == EntityAssetKind::None || entry.name.empty())
  {
    return;
  }
  m_entries[kind].push_back(std::move(entry));
}

void EntityAssetIndex::addEntityDef(Doom3EntityDef def)
{
  if (def.name.empty())
  {
    return;
  }
  const auto key = kdl::str_to_lower(def.name);
  m_entityDefs[key] = std::move(def);
}

void EntityAssetIndex::addModelDef(Doom3ModelDef def)
{
  if (def.name.empty())
  {
    return;
  }
  const auto key = kdl::str_to_lower(def.name);
  m_modelDefs[key] = std::move(def);
}

void EntityAssetIndex::addScriptObject(Doom3ScriptObject obj)
{
  if (obj.name.empty())
  {
    return;
  }
  const auto key = kdl::str_to_lower(obj.name);
  m_scriptObjects[key] = std::move(obj);
}

void EntityAssetIndex::finalize()
{
  for (auto& [kind, vec] : m_entries)
  {
    std::sort(vec.begin(), vec.end(), [](const AssetEntry& a, const AssetEntry& b) {
      if (const auto cmp = kdl::ci::str_compare_natural(a.name, b.name); cmp != 0)
      {
        return cmp < 0;
      }
      return a.source < b.source;
    });

    // Deduplicate case-insensitively keeping the entry with richer detail/source
    auto deduped = std::vector<AssetEntry>{};
    deduped.reserve(vec.size());
    for (auto& entry : vec)
    {
      if (
        !deduped.empty() && kdl::ci::str_is_equal(deduped.back().name, entry.name))
      {
        if (deduped.back().detail.empty() && !entry.detail.empty())
        {
          deduped.back().detail = std::move(entry.detail);
        }
        if (deduped.back().source == "mined" && entry.source != "mined")
        {
          deduped.back().source = std::move(entry.source);
        }
      }
      else
      {
        deduped.push_back(std::move(entry));
      }
    }
    vec = std::move(deduped);
  }
}

const std::vector<AssetEntry>& EntityAssetIndex::entries(
  const EntityAssetKind kind) const
{
  if (const auto it = m_entries.find(kind); it != m_entries.end())
  {
    return it->second;
  }
  return EmptyEntries;
}

std::vector<const AssetEntry*> EntityAssetIndex::search(
  const EntityAssetKind kind,
  const std::string_view query,
  const size_t maxResults) const
{
  const auto& all = entries(kind);
  const auto tokens = splitQueryTokens(query);

  auto results = std::vector<const AssetEntry*>{};
  results.reserve(std::min(all.size(), maxResults));

  for (const auto& entry : all)
  {
    if (!tokens.empty())
    {
      const auto lowerName = kdl::str_to_lower(entry.name);
      bool ok = true;
      for (const auto& tok : tokens)
      {
        if (lowerName.find(tok) == std::string::npos)
        {
          ok = false;
          break;
        }
      }
      if (!ok)
      {
        continue;
      }
    }
    results.push_back(&entry);
    if (results.size() >= maxResults)
    {
      break;
    }
  }

  return results;
}

bool EntityAssetIndex::contains(
  const EntityAssetKind kind, const std::string_view name) const
{
  const auto& all = entries(kind);
  return std::ranges::any_of(
    all, [&](const auto& e) { return kdl::ci::str_is_equal(e.name, name); });
}

const Doom3EntityDef* EntityAssetIndex::findEntityDef(const std::string_view name) const
{
  if (const auto it = m_entityDefs.find(kdl::str_to_lower(name));
      it != m_entityDefs.end())
  {
    return &it->second;
  }
  return nullptr;
}

const Doom3ModelDef* EntityAssetIndex::findModelDef(const std::string_view name) const
{
  if (const auto it = m_modelDefs.find(kdl::str_to_lower(name)); it != m_modelDefs.end())
  {
    return &it->second;
  }
  return nullptr;
}

const Doom3ScriptObject* EntityAssetIndex::findScriptObject(
  const std::string_view name) const
{
  if (const auto it = m_scriptObjects.find(kdl::str_to_lower(name));
      it != m_scriptObjects.end())
  {
    return &it->second;
  }
  return nullptr;
}

std::vector<std::string> EntityAssetIndex::animationsForModel(
  const std::string_view modelName) const
{
  auto anims = std::vector<std::string>{};
  auto seenAnims = std::unordered_set<std::string>{};
  auto visitedModels = std::unordered_set<std::string>{};

  auto current = std::string{modelName};
  while (!current.empty())
  {
    const auto lower = kdl::str_to_lower(current);
    if (visitedModels.contains(lower))
    {
      break;
    }
    visitedModels.insert(lower);

    const auto* modelDef = findModelDef(current);
    if (modelDef == nullptr)
    {
      break;
    }
    for (const auto& [animName, _] : modelDef->anims)
    {
      const auto lowerAnim = kdl::str_to_lower(animName);
      if (!seenAnims.contains(lowerAnim))
      {
        seenAnims.insert(lowerAnim);
        anims.push_back(animName);
      }
    }
    current = modelDef->inherit;
  }

  return anims;
}

EntityAssetIndex buildEntityAssetIndex(
  const fs::FileSystem& fileSystem,
  const AssetIndexOptions& options,
  AssetIndexProgress* progress)
{
  auto index = EntityAssetIndex{};
  seedBuiltInDefaults(index);

  for (const auto& mat : options.materialNames)
  {
    index.addEntry(EntityAssetKind::Material, AssetEntry{mat, "materials", {}});
  }
  for (const auto& sc : options.extraSpawnClasses)
  {
    index.addEntry(EntityAssetKind::SpawnClass, AssetEntry{sc, "config", {}});
  }

  const auto isCancelled = [&]() {
    return progress != nullptr && progress->cancelled.load();
  };

  if (isCancelled())
  {
    return index;
  }
  const auto defFiles = safeFind(
    fileSystem,
    "def",
    fs::TraversalMode::Recursive,
    fs::makeExtensionPathMatcher({".def"}));
  if (isCancelled())
  {
    return index;
  }
  const auto sndFiles = safeFind(
    fileSystem,
    "sound",
    fs::TraversalMode::Recursive,
    fs::makeExtensionPathMatcher({".sndshd"}));
  if (isCancelled())
  {
    return index;
  }
  const auto prtFiles = safeFind(
    fileSystem,
    "particles",
    fs::TraversalMode::Recursive,
    fs::makeExtensionPathMatcher({".prt"}));
  if (isCancelled())
  {
    return index;
  }
  const auto fxFiles = safeFind(
    fileSystem,
    "fx",
    fs::TraversalMode::Recursive,
    fs::makeExtensionPathMatcher({".fx"}));
  if (isCancelled())
  {
    return index;
  }
  const auto skinFiles = safeFind(
    fileSystem,
    "skins",
    fs::TraversalMode::Recursive,
    fs::makeExtensionPathMatcher({".skin"}));
  if (isCancelled())
  {
    return index;
  }
  const auto afFiles = safeFind(
    fileSystem,
    "af",
    fs::TraversalMode::Recursive,
    fs::makeExtensionPathMatcher({".af"}));
  if (isCancelled())
  {
    return index;
  }
  const auto guiFiles = safeFind(
    fileSystem,
    "guis",
    fs::TraversalMode::Recursive,
    fs::makeExtensionPathMatcher({".gui"}));
  if (isCancelled())
  {
    return index;
  }
  const auto modelFiles = safeFind(
    fileSystem,
    "models",
    fs::TraversalMode::Recursive,
    fs::makeExtensionPathMatcher({".lwo", ".ase", ".md5mesh", ".obj", ".gltf", ".glb"}));
  if (isCancelled())
  {
    return index;
  }
  const auto scriptFiles = safeFind(
    fileSystem,
    "script",
    fs::TraversalMode::Recursive,
    fs::makeExtensionPathMatcher({".script"}));

  if (progress != nullptr)
  {
    progress->filesTotal.store(
      defFiles.size() + sndFiles.size() + prtFiles.size() + fxFiles.size()
      + skinFiles.size() + afFiles.size() + scriptFiles.size());
  }

  // 1. Scan def/*.def for entityDef + model decls, and mine referenced asset values!
  for (const auto& defPath : defFiles)
  {
    if (isCancelled())
    {
      return index;
    }
    const auto text = readFsFileText(fileSystem, defPath);
    if (progress != nullptr)
    {
      progress->filesScanned.fetch_add(1u);
    }
    if (text.empty())
    {
      continue;
    }
    auto docRes = DeclTextDocument::parse(text);
    if (docRes.is_error())
    {
      continue;
    }
    const auto srcStr = normalizeAssetPath(defPath);
    const auto& doc = docRes.value();

    for (const auto& block : doc.blocks())
    {
      if (kdl::ci::str_is_equal(block.type, "entityDef"))
      {
        auto edRes = parseEntityDefBody(block.name, doc.body(block));
        if (edRes.is_success())
        {
          auto ed = std::move(edRes.value());
          index.addEntry(EntityAssetKind::EntityDef, AssetEntry{ed.name, srcStr, {}});

          // Mine values from existing entityDef entries so assets inside .resources are
          // still offered in searchable dropdowns
          for (const auto& [k, v] : ed.entries)
          {
            if (v.empty() || k.starts_with("editor_"))
            {
              continue;
            }
            const auto assetKind = assetKindForKey(k);
            if (assetKind != EntityAssetKind::None && assetKind != EntityAssetKind::EntityDef)
            {
              index.addEntry(assetKind, AssetEntry{v, "mined", {}});
            }
          }

          index.addEntityDef(std::move(ed));
        }
      }
      else if (kdl::ci::str_is_equal(block.type, "model"))
      {
        auto modelDef = parseModelDefBody(block.name, doc.body(block));
        index.addEntry(
          EntityAssetKind::Model, AssetEntry{modelDef.name, srcStr, modelDef.mesh});
        for (const auto& [animName, _] : modelDef.anims)
        {
          index.addEntry(
            EntityAssetKind::Animation, AssetEntry{animName, modelDef.name, {}});
        }
        index.addModelDef(std::move(modelDef));
      }
    }
  }

  // 2. Scan sound, particles, fx, skins, af decls
  if (isCancelled())
  {
    return index;
  }
  scanDeclFilesForKind(
    fileSystem, sndFiles, "", EntityAssetKind::Sound, index, progress);
  if (isCancelled())
  {
    return index;
  }
  scanDeclFilesForKind(
    fileSystem, prtFiles, "particle", EntityAssetKind::Particle, index, progress);
  if (isCancelled())
  {
    return index;
  }
  scanDeclFilesForKind(fileSystem, fxFiles, "fx", EntityAssetKind::Fx, index, progress);
  if (isCancelled())
  {
    return index;
  }
  scanDeclFilesForKind(
    fileSystem, skinFiles, "skin", EntityAssetKind::Skin, index, progress);
  if (isCancelled())
  {
    return index;
  }
  scanDeclFilesForKind(
    fileSystem, afFiles, "articulatedFigure", EntityAssetKind::Ragdoll, index, progress);

  // 3. Direct file lists for guis and models
  for (const auto& guiPath : guiFiles)
  {
    if (isCancelled())
    {
      return index;
    }
    const auto p = normalizeAssetPath(guiPath);
    index.addEntry(EntityAssetKind::Gui, AssetEntry{p, "guis", {}});
  }
  for (const auto& modelPath : modelFiles)
  {
    if (isCancelled())
    {
      return index;
    }
    const auto p = normalizeAssetPath(modelPath);
    index.addEntry(EntityAssetKind::Model, AssetEntry{p, "models", {}});
  }

  // 4. Scan script/*.script for script objects
  for (const auto& scriptPath : scriptFiles)
  {
    if (isCancelled())
    {
      return index;
    }
    const auto text = readFsFileText(fileSystem, scriptPath);
    if (progress != nullptr)
    {
      progress->filesScanned.fetch_add(1u);
    }
    if (text.empty())
    {
      continue;
    }
    const auto srcStr = normalizeAssetPath(scriptPath);
    for (auto& obj : scanScriptObjects(text, scriptPath))
    {
      index.addEntry(
        EntityAssetKind::ScriptObject, AssetEntry{obj.name, srcStr, obj.base});
      index.addScriptObject(std::move(obj));
    }
  }

  if (isCancelled())
  {
    return index;
  }
  index.finalize();
  return index;
}

std::optional<std::filesystem::path> resolvePreviewModelPath(
  const EntityAssetIndex& index,
  const fs::FileSystem& fileSystem,
  const std::string_view modelKeyOrPath)
{
  if (modelKeyOrPath.empty())
  {
    return std::nullopt;
  }

  auto tryPath = [&](const std::string_view candidate) -> std::optional<std::filesystem::path> {
    if (candidate.empty())
    {
      return std::nullopt;
    }
    const auto rel = std::filesystem::path{candidate};
    if (fileSystem.pathInfo(rel) == fs::PathInfo::File)
    {
      return rel;
    }
    return std::nullopt;
  };

  if (auto direct = tryPath(modelKeyOrPath))
  {
    return direct;
  }

  // Follow model decl inherit chain to find its `mesh` path
  auto visited = std::unordered_set<std::string>{};
  auto current = std::string{modelKeyOrPath};
  while (!current.empty())
  {
    const auto lower = kdl::str_to_lower(current);
    if (visited.contains(lower))
    {
      break;
    }
    visited.insert(lower);

    const auto* modelDef = index.findModelDef(current);
    if (modelDef == nullptr)
    {
      break;
    }
    if (!modelDef->mesh.empty())
    {
      if (auto meshPath = tryPath(modelDef->mesh))
      {
        return meshPath;
      }
      // Return mesh path even if only packaged externally so caller can still try
      return std::filesystem::path{modelDef->mesh};
    }
    current = modelDef->inherit;
  }

  return std::nullopt;
}

} // namespace tb::mdl
