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

#include <QMetaObject>
#include <QPointer>
#include <QTimer>

#include "ui/EntityEditorController.h"

#include "base/Color.h"
#include "base/Logger.h"
#include "gl/Material.h"
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "mdl/DeclTextDocument.h"
#include "mdl/EntityDefWriter.h"
#include "mdl/EntityScriptWriter.h"
#include "mdl/GameConfig.h"
#include "mdl/GameFileSystem.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "mdl/Map_Assets.h"
#include "mdl/Map_World.h"
#include "ui/AppController.h"
#include "ui/EntityAssetIndexService.h"
#include "ui/MapDocument.h"
#include "ui/QPathUtils.h"
#include "ui/SystemPaths.h"

#include "kd/result.h"
#include "kd/string_compare.h"
#include "kd/string_format.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <utility>

namespace tb::ui
{
namespace
{

std::string pathKey(const std::filesystem::path& path)
{
  auto ec = std::error_code{};
  const auto norm = std::filesystem::weakly_canonical(path, ec);
  auto str = (ec ? path.lexically_normal() : norm).generic_string();
#ifdef _WIN32
  str = kdl::str_to_lower(str);
#endif
  return str;
}

std::vector<std::filesystem::path> enabledModPaths(const mdl::Map& map)
{
  auto result = std::vector<std::filesystem::path>{};
  for (const auto& mod : mdl::enabledMods(map))
  {
    result.emplace_back(mod);
  }
  return result;
}

std::vector<std::string> collectMaterialNames(const mdl::Map& map)
{
  auto names = std::vector<std::string>{};
  for (const auto& col : map.materialManager().collections())
  {
    for (const auto& mat : col.materials())
    {
      names.push_back(mat.name());
    }
  }
  return names;
}

std::optional<std::string> readTextFileIfExists(const std::filesystem::path& path)
{
  if (path.empty())
  {
    return std::nullopt;
  }
  auto ec = std::error_code{};
  if (!std::filesystem::is_regular_file(path, ec))
  {
    return std::nullopt;
  }
  auto in = std::ifstream{path, std::ios::binary};
  if (!in.is_open())
  {
    return std::nullopt;
  }
  auto text = std::string{
    std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
  if (in.bad())
  {
    return std::nullopt;
  }
  return text;
}

std::string normalizeLineEndingsToLf(std::string text)
{
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0u; i < text.size(); ++i)
  {
    if (text[i] == '\r')
    {
      if (i + 1u < text.size() && text[i + 1u] == '\n')
      {
        ++i;
      }
      out.push_back('\n');
    }
    else
    {
      out.push_back(text[i]);
    }
  }
  return out;
}

} // namespace

EntityEditorController::EntityEditorController(
  AppController& appController, MapDocument& document, QObject* parent)
  : QObject{parent}
  , m_appController{appController}
  , m_document{document}
  , m_assetIndexService{new EntityAssetIndexService{this}}
  , m_codeGenTimer{new QTimer{this}}
  , m_previewTimer{new QTimer{this}}
{
  m_codeGenTimer->setSingleShot(true);
  m_codeGenTimer->setInterval(150);
  connect(m_codeGenTimer, &QTimer::timeout, this, &EntityEditorController::regenerateCodeNow);

  m_previewTimer->setSingleShot(true);
  m_previewTimer->setInterval(300);
  connect(m_previewTimer, &QTimer::timeout, this, &EntityEditorController::updatePreviewNow);

  connect(m_assetIndexService, &EntityAssetIndexService::indexingStarted, this, [this]() {
    emit assetIndexStateChanged(true);
  });
  connect(
    m_assetIndexService,
    &EntityAssetIndexService::indexReady,
    this,
    [this](std::shared_ptr<const mdl::EntityAssetIndex>) {
      emit assetIndexStateChanged(false);
      scheduleCodeRegen();
      schedulePreviewUpdate();
    });

  m_notifierConnection += m_editorDocument.didChangeNotifier.connect([this]() {
    emitBlueprintAndScheduleUpdates();
  });

  m_notifierConnection += m_document.entityDefinitionsDidChangeNotifier.connect([this]() {
    emit collectionsChanged();
  });
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([this]() {
    handleDocumentOrModsChanged();
  });
  m_notifierConnection += m_document.modsDidChangeNotifier.connect([this]() {
    handleDocumentOrModsChanged();
  });

  rebuildPathsFromDocument();
  reloadCapabilityCatalog();
  refreshCollections();

  // Select the map's active collection if discovered, otherwise the first available
  std::filesystem::path initialPath;
  if (const auto activeSpec = mdl::entityDefinitionFile(m_document.map()))
  {
    if (const auto resolved = m_paths.resolveCollectionSpec(*activeSpec))
    {
      initialPath = *resolved;
    }
  }
  if (!initialPath.empty() && selectCollection(initialPath))
  {
    // selected active collection
  }
  else if (!m_discoveredCollections.empty())
  {
    selectCollection(m_discoveredCollections.front().path);
  }
  else
  {
    regenerateCodeNow();
    updatePreviewNow();
  }

  refreshAssets(false);
}

EntityEditorController::~EntityEditorController() = default;

MapDocument& EntityEditorController::document() const
{
  return m_document;
}

const mdl::EntityEditorPaths& EntityEditorController::paths() const
{
  return m_paths;
}

void EntityEditorController::setPathsOverride(mdl::EntityEditorPaths paths)
{
  m_paths = std::move(paths);
  m_hasPathsOverride = true;
  refreshCollections();
}

std::vector<std::pair<QString, std::filesystem::path>>
EntityEditorController::availableTargetRoots() const
{
  auto roots = std::vector<std::pair<QString, std::filesystem::path>>{};
  const auto& map = m_document.map();
  const auto gamePath = map.gamePath();
  const auto defaultMod = map.gameInfo().gameConfig.fileSystemConfig.searchPath;

  if (!m_paths.modDir.empty())
  {
    roots.emplace_back(
      tr("Current (%1)").arg(pathAsQString(m_paths.modDir.filename())), m_paths.modDir);
  }

  if (!gamePath.empty())
  {
    for (const auto& mod : mdl::enabledMods(map))
    {
      const auto dir = gamePath / mod;
      if (dir != m_paths.modDir)
      {
        roots.emplace_back(
          tr("Mod: %1").arg(QString::fromStdString(mod)), dir);
      }
    }
    if (!defaultMod.empty())
    {
      const auto dir = gamePath / defaultMod;
      if (
        std::ranges::none_of(
          roots, [&](const auto& pair) { return pair.second == dir; }))
      {
        roots.emplace_back(
          tr("Base: %1").arg(pathAsQString(defaultMod)), dir);
      }
    }
  }

  if (!m_paths.userDataDir.empty())
  {
    if (
      std::ranges::none_of(
        roots, [&](const auto& pair) { return pair.second == m_paths.userDataDir; }))
    {
      roots.emplace_back(tr("User Data"), m_paths.userDataDir);
    }
  }
  return roots;
}

void EntityEditorController::setTargetModDir(const std::filesystem::path& modDir)
{
  if (modDir == m_paths.modDir)
  {
    return;
  }
  m_paths.modDir = modDir;
  m_hasPathsOverride = true;
  refreshCollections();
}

const mdl::EntityCapabilityCatalog& EntityEditorController::catalog() const
{
  return m_catalog;
}

void EntityEditorController::setCapabilityCatalog(mdl::EntityCapabilityCatalog catalog)
{
  m_catalog = std::move(catalog);
  emit blueprintChanged();
  regenerateCodeNow();
}

std::shared_ptr<const mdl::EntityAssetIndex> EntityEditorController::assetIndex() const
{
  return m_assetIndexService ? m_assetIndexService->currentIndex() : nullptr;
}

bool EntityEditorController::isAssetIndexing() const
{
  return m_assetIndexService && m_assetIndexService->isIndexing();
}

void EntityEditorController::refreshAssets(const bool forceRefresh)
{
  if (!m_assetIndexService)
  {
    return;
  }
  const auto& map = m_document.map();
  m_assetIndexService->requestIndex(
    m_appController.environmentConfig(),
    map.gameInfo().gameConfig,
    map.gamePath(),
    enabledModPaths(map),
    collectMaterialNames(map),
    forceRefresh);
}

void EntityEditorController::refreshCollections()
{
  if (!m_hasPathsOverride)
  {
    rebuildPathsFromDocument();
  }
  const auto& gameConfig = m_document.map().gameInfo().gameConfig;
  m_discoveredCollections = mdl::discoverCollections(m_paths, gameConfig);
  emit collectionsChanged();
}

const std::vector<mdl::DiscoveredCollection>&
EntityEditorController::discoveredCollections() const
{
  return m_discoveredCollections;
}

std::vector<CollectionPaneEntry> EntityEditorController::collectionPaneEntries() const
{
  auto result = std::vector<CollectionPaneEntry>{};
  result.reserve(m_discoveredCollections.size());

  for (const auto& col : m_discoveredCollections)
  {
    size_t count = 0;
    if (const auto it = m_loadedCollections.find(pathKey(col.path));
        it != m_loadedCollections.end())
    {
      count = static_cast<size_t>(std::ranges::count_if(
        it->second.classes(), [](const auto& c) { return !c.shadowed; }));
    }
    result.push_back(CollectionPaneEntry{
      .collection = col,
      .classCount = count,
      .isActiveForMap = isCollectionActiveForMap(col.path),
    });
  }
  return result;
}

const mdl::EntityFgdCollection* EntityEditorController::currentCollection() const
{
  if (m_currentCollectionPath.empty())
  {
    return nullptr;
  }
  const auto it = m_loadedCollections.find(pathKey(m_currentCollectionPath));
  return it != m_loadedCollections.end() ? &it->second : nullptr;
}

const std::filesystem::path& EntityEditorController::currentCollectionPath() const
{
  return m_currentCollectionPath;
}

mdl::CollectionOrigin EntityEditorController::currentCollectionOrigin() const
{
  return m_currentCollectionOrigin;
}

bool EntityEditorController::isCurrentCollectionReadOnly() const
{
  return m_currentCollectionReadOnly;
}

bool EntityEditorController::selectCollection(
  const std::filesystem::path& fgdPath, const std::string& preferredClassName)
{
  if (fgdPath.empty())
  {
    return false;
  }

  auto origin = mdl::CollectionOrigin::User;
  bool readOnly = false;
  for (const auto& col : m_discoveredCollections)
  {
    if (pathKey(col.path) == pathKey(fgdPath))
    {
      origin = col.origin;
      readOnly = col.readOnly;
      break;
    }
  }

  auto loaded =
    mdl::EntityFgdCollection::loadFromDisk(fgdPath, origin, allowedIncludeRoots());
  if (loaded.is_error())
  {
    emit statusMessage(tr("Failed to load collection: %1")
                         .arg(QString::fromStdString(std::get<Error>(loaded.error()).msg)));
    return false;
  }

  const auto key = pathKey(fgdPath);
  m_loadedCollections.insert_or_assign(key, std::move(loaded.value()));
  m_currentCollectionPath = fgdPath;
  m_currentCollectionOrigin = origin;
  m_currentCollectionReadOnly = readOnly;

  emit collectionsChanged();
  emit currentCollectionChanged();

  if (!preferredClassName.empty() && selectEntity(preferredClassName))
  {
    return true;
  }

  // Select first non-shadowed class if present
  if (const auto* col = currentCollection())
  {
    for (const auto& cls : col->classes())
    {
      if (!cls.shadowed)
      {
        selectEntity(cls.name);
        return true;
      }
    }
  }

  // Empty collection
  m_loadedClassName.clear();
  m_editorDocument.reset(mdl::EntityBlueprint{}, false);
  regenerateCodeNow();
  updatePreviewNow();
  return true;
}

bool EntityEditorController::selectEntity(const std::string& className)
{
  const auto* col = currentCollection();
  if (!col)
  {
    return false;
  }
  const auto* cls = col->findClass(className);
  if (!cls)
  {
    return false;
  }
  auto bpResult = col->blueprint(*cls, defaultEntityColor());
  if (bpResult.is_error())
  {
    emit statusMessage(
      tr("Failed to parse entity '%1': %2")
        .arg(
          QString::fromStdString(className),
          QString::fromStdString(std::get<Error>(bpResult.error()).msg)));
    return false;
  }

  auto bp = std::move(bpResult.value());

  // Preserve custom DoomScript on disk when re-opening a saved entity (Carbon #3)
  const auto scriptPath = !bp.scriptFile.empty()
                            ? m_paths.scriptFile(bp.scriptFile)
                            : (bp.script.mode == mdl::ScriptMode::Custom
                                 ? m_paths.defaultScriptFileForEntity(bp.name)
                                 : std::filesystem::path{});
  auto scriptEc = std::error_code{};
  const bool scriptExists =
    !scriptPath.empty() && std::filesystem::is_regular_file(scriptPath, scriptEc);
  if (bp.script.mode == mdl::ScriptMode::Custom || (!bp.scriptFile.empty() && scriptExists))
  {
    if (auto scriptText = readTextFileIfExists(scriptPath))
    {
      bp.script.customText = normalizeLineEndingsToLf(std::move(*scriptText));
    }
    else if (bp.script.mode == mdl::ScriptMode::Custom)
    {
      const auto displayFile = !bp.scriptFile.empty()
                                 ? bp.scriptFile
                                 : scriptPath.filename().generic_string();
      bp.script.customText =
        "// Missing custom script file: " + displayFile + "\n"
        "// Recreate it here or click 'Regenerate from Fields'.\n";
      emit statusMessage(tr("Custom script file not found on disk: %1")
                           .arg(QString::fromStdString(displayFile)));
    }
  }

  // Load any def-only key/values from the entity's .def file
  if (!bp.defFile.empty())
  {
    const auto defPath = m_paths.defFile(bp.defFile);
    if (const auto defText = readTextFileIfExists(defPath))
    {
      if (auto docRes = mdl::DeclTextDocument::parse(*defText); docRes.is_success())
      {
        const auto& doc = docRes.value();
        if (const auto* block = doc.find("entityDef", bp.name))
        {
          if (auto edRes = mdl::parseEntityDefBody(block->name, doc.body(*block));
              edRes.is_success())
          {
            for (const auto& [k, v] : edRes.value().entries)
            {
              const auto lower = kdl::str_to_lower(k);
              if (lower == "inherit" || lower.starts_with("editor_"))
              {
                continue;
              }
              if (mdl::findProperty(bp, k) != nullptr)
              {
                continue;
              }
              if (lower == "_color" && mdl::findProperty(bp, "color") != nullptr)
              {
                continue;
              }
              if (lower == "scriptobject")
              {
                if (bp.script.objectName.empty() && !v.empty())
                {
                  bp.script.objectName = v;
                }
                if (bp.script.mode != mdl::ScriptMode::Inherit)
                {
                  continue;
                }
              }
              if (!mdl::findDefOnlyValue(bp, k).has_value())
              {
                bp.defOnlyKeyValues.emplace_back(k, v);
              }
            }
          }
        }
      }
    }
  }

  if (bp.capabilities.empty())
  {
    bp.capabilities = m_catalog.detect(bp);
  }
  m_loadedClassName = bp.name;
  m_editorDocument.reset(std::move(bp), false);
  regenerateCodeNow();
  updatePreviewNow();
  return true;
}

Result<std::filesystem::path> EntityEditorController::createNewCollection(
  const QString& fileName,
  const mdl::NewCollectionMode mode,
  const std::filesystem::path& sourceCollectionPath)
{
  const auto fgdDir = m_paths.fgdDir();
  if (fgdDir.empty())
  {
    return Error{"No target FGD directory is configured."};
  }

  auto ec = std::error_code{};
  std::filesystem::create_directories(fgdDir, ec);
  if (ec)
  {
    return Error{"Could not create FGD directory: " + ec.message()};
  }

  const auto destPath = fgdDir / pathFromQString(fileName);
  auto existsEc = std::error_code{};
  if (std::filesystem::exists(destPath, existsEc))
  {
    return Error{"Collection file already exists: " + destPath.string()};
  }

  auto includeRoots = allowedIncludeRoots();
  if (!sourceCollectionPath.empty() && !sourceCollectionPath.parent_path().empty())
  {
    includeRoots.push_back(sourceCollectionPath.parent_path());
  }

  auto includeRel = std::string{};
  auto flattened = std::string{};
  if (mode == mdl::NewCollectionMode::Overlay && !sourceCollectionPath.empty())
  {
    const auto rel = sourceCollectionPath.lexically_relative(fgdDir);
    includeRel = (!rel.empty() ? rel : sourceCollectionPath).generic_string();
  }
  else if (mode == mdl::NewCollectionMode::StandaloneFork && !sourceCollectionPath.empty())
  {
    auto srcLoaded = mdl::EntityFgdCollection::loadFromDisk(
      sourceCollectionPath, mdl::CollectionOrigin::User, includeRoots);
    if (srcLoaded.is_error())
    {
      return Error{
        "Could not load source collection to fork: "
        + std::get<Error>(srcLoaded.error()).msg};
    }
    flattened = srcLoaded.value().flattenedText();
  }

  const auto content = mdl::makeNewFgdCollectionText(mode, includeRel, flattened);
  {
    auto out = std::ofstream{destPath, std::ios::binary | std::ios::trunc};
    if (!out)
    {
      return Error{"Could not write new collection file: " + destPath.string()};
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!out)
    {
      return Error{"Failed writing new collection file: " + destPath.string()};
    }
  }

  // Immediately verify the newly created collection loads cleanly; remove on failure.
  auto verifyLoaded = mdl::EntityFgdCollection::loadFromDisk(
    destPath, mdl::CollectionOrigin::User, includeRoots);
  if (verifyLoaded.is_error())
  {
    auto removeEc = std::error_code{};
    std::filesystem::remove(destPath, removeEc);
    return Error{
      "Created collection failed to load: "
      + std::get<Error>(verifyLoaded.error()).msg};
  }

  m_loadedCollections.insert_or_assign(pathKey(destPath), std::move(verifyLoaded.value()));
  refreshCollections();
  return destPath;
}

void EntityEditorController::createNewEntity(
  const std::string& name,
  const mdl::BlueprintClassKind kind,
  const std::string& baseClass)
{
  auto bp = mdl::EntityBlueprint{};
  bp.kind = kind;
  bp.name = name;
  if (!baseClass.empty())
  {
    bp.bases.push_back(baseClass);
  }
  bp.color = defaultEntityColor();
  if (kind == mdl::BlueprintClassKind::Point)
  {
    bp.size = vm::bbox3d{{-16.0, -16.0, 0.0}, {16.0, 16.0, 64.0}};
  }
  m_loadedClassName.clear();
  m_editorDocument.reset(std::move(bp), true);
  regenerateCodeNow();
  updatePreviewNow();
}

bool EntityEditorController::cloneEntity(
  const std::string& sourceName,
  const std::string& newName,
  const std::filesystem::path& targetCollectionPath,
  const bool copyDefFields)
{
  const auto* col = currentCollection();
  if (!col)
  {
    return false;
  }
  const auto* cls = col->findClass(sourceName);
  if (!cls)
  {
    return false;
  }
  auto bpResult = col->blueprint(*cls, defaultEntityColor());
  if (bpResult.is_error())
  {
    return false;
  }

  auto bp = std::move(bpResult.value());
  if (copyDefFields)
  {
    if (const auto idx = assetIndex())
    {
      if (const auto* def = idx->findEntityDef(sourceName))
      {
        bp = mdl::mergeEntityDefIntoBlueprint(std::move(bp), *def);
      }
    }
  }

  bp.name = newName;
  bp.defFile.clear();
  bp.scriptFile.clear();
  if (!bp.script.objectName.empty())
  {
    bp.script.objectName = newName;
  }
  if (bp.capabilities.empty())
  {
    bp.capabilities = m_catalog.detect(bp);
  }

  if (!targetCollectionPath.empty() && pathKey(targetCollectionPath) != pathKey(m_currentCollectionPath))
  {
    selectCollection(targetCollectionPath);
  }

  m_loadedClassName.clear();
  m_editorDocument.reset(std::move(bp), true);
  regenerateCodeNow();
  updatePreviewNow();
  return true;
}

const mdl::EntityEditorDocument& EntityEditorController::editorDocument() const
{
  return m_editorDocument;
}

const mdl::EntityBlueprint& EntityEditorController::blueprint() const
{
  return m_editorDocument.blueprint();
}

bool EntityEditorController::lastEditWasCustomScriptOnly() const
{
  return m_lastEditWasCustomScriptOnly;
}

std::vector<mdl::BlueprintProperty> EntityEditorController::inheritedProperties() const
{
  if (const auto* col = currentCollection())
  {
    return col->inheritedProperties(m_editorDocument.blueprint(), defaultEntityColor());
  }
  return {};
}

const mdl::GeneratedEntityCode& EntityEditorController::generatedCode() const
{
  return m_generatedCode;
}

const EntityPreviewState& EntityEditorController::previewState() const
{
  return m_previewState;
}

void EntityEditorController::applyBlueprintEdit(const mdl::EntityBlueprint& nextBlueprint)
{
  m_editorDocument.apply(nextBlueprint);
}

void EntityEditorController::setCapabilityEnabled(
  const std::string& capabilityId, const bool enabled)
{
  const auto& current = m_editorDocument.blueprint();
  auto next = enabled ? m_catalog.withCapability(current, capabilityId)
                      : m_catalog.withoutCapability(current, capabilityId);
  if (enabled && next.script.mode == mdl::ScriptMode::Inherit)
  {
    if (const auto* cap = m_catalog.find(capabilityId); cap && cap->script.has_value())
    {
      next.script.mode = mdl::ScriptMode::Generated;
      if (next.script.objectName.empty())
      {
        next.script.objectName = next.name;
      }
    }
  }
  m_editorDocument.apply(std::move(next));
}

void EntityEditorController::setCustomScriptText(const std::string& scriptText)
{
  m_lastEditWasCustomScriptOnly = true;
  m_editorDocument.setCustomScript(scriptText);
  m_lastEditWasCustomScriptOnly = false;
}

void EntityEditorController::enableCustomScript()
{
  auto next = m_editorDocument.blueprint();
  next.script.mode = mdl::ScriptMode::Generated;
  if (next.script.objectName.empty())
  {
    next.script.objectName = next.name;
  }
  m_editorDocument.apply(std::move(next));
}

void EntityEditorController::regenerateScriptFromFields()
{
  m_editorDocument.regenerateScript(m_catalog);
}

bool EntityEditorController::undo()
{
  return m_editorDocument.undo();
}

bool EntityEditorController::redo()
{
  return m_editorDocument.redo();
}

void EntityEditorController::revertCurrentEntity()
{
  const auto name =
    !m_loadedClassName.empty() ? m_loadedClassName : m_editorDocument.blueprint().name;
  if (!name.empty() && selectEntity(name))
  {
    emit statusMessage(tr("Reverted '%1'").arg(QString::fromStdString(name)));
  }
}

void EntityEditorController::regenerateCodeNow()
{
  m_codeGenTimer->stop();
  const auto idx = assetIndex();
  const auto ctx = mdl::EntityCodeContext{
    .catalog = &m_catalog,
    .assetIndex = idx.get(),
    .collection = currentCollection(),
    .defaultColor = defaultEntityColor(),
    .eol = "\n",
  };
  m_generatedCode = mdl::generateEntityCode(m_editorDocument.blueprint(), ctx);
  emit generatedCodeChanged();
}

void EntityEditorController::updatePreviewNow()
{
  m_previewTimer->stop();
  const auto& bp = m_editorDocument.blueprint();

  auto state = EntityPreviewState{};
  state.color = bp.color.value_or(defaultEntityColor());
  if (bp.size)
  {
    state.bounds = vm::bbox3f{vm::vec3f{bp.size->min}, vm::vec3f{bp.size->max}};
  }

  std::string modelKey;
  if (const auto* prop = mdl::findProperty(bp, "model"); prop && prop->defaultValue)
  {
    modelKey = *prop->defaultValue;
  }
  else if (const auto defVal = mdl::findDefOnlyValue(bp, "model"))
  {
    modelKey = *defVal;
  }
  else if (const auto* col = currentCollection())
  {
    if (const auto eff = col->effectiveDefault(bp, "model", defaultEntityColor()))
    {
      modelKey = *eff;
    }
  }

  if (!modelKey.empty())
  {
    const auto idx = assetIndex();
    const auto emptyIndex = mdl::EntityAssetIndex{};
    const auto& indexRef = idx ? *idx : emptyIndex;
    if (const auto resolved = mdl::resolvePreviewModelPath(
          indexRef, m_document.map().gameFileSystem(), modelKey))
    {
      state.model = mdl::ModelSpecification{*resolved, 0, 0};
    }
  }

  m_previewState = std::move(state);
  emit previewStateChanged();
}

void EntityEditorController::prepareForClose()
{
  if (m_codeGenTimer)
  {
    m_codeGenTimer->stop();
  }
  if (m_previewTimer)
  {
    m_previewTimer->stop();
  }
  if (m_assetIndexService)
  {
    m_assetIndexService->cancel();
  }
}

Result<mdl::EntitySaveReport> EntityEditorController::saveEntityTo(
  const std::filesystem::path& targetFgdPath, const mdl::CollectionOrigin targetOrigin)
{
  regenerateCodeNow();
  const auto idx = assetIndex();
  auto bp = m_editorDocument.blueprint();

  // If renaming an existing entity, re-target default script file and objectName so we
  // do not overwrite the original entity's .script on disk (Carbon H1).
  if (!m_loadedClassName.empty() && !kdl::ci::str_is_equal(bp.name, m_loadedClassName))
  {
    const auto oldDefaultScriptPath = m_paths.defaultScriptFileForEntity(m_loadedClassName);
    const auto oldDefaultRel =
      (std::filesystem::path{"script"} / oldDefaultScriptPath.filename()).generic_string();
    const auto currentScriptPath =
      !bp.scriptFile.empty() ? m_paths.scriptFile(bp.scriptFile) : std::filesystem::path{};
    if (
      !bp.scriptFile.empty()
      && (kdl::ci::str_is_equal(bp.scriptFile, oldDefaultRel)
          || (!currentScriptPath.empty()
              && pathKey(currentScriptPath) == pathKey(oldDefaultScriptPath))))
    {
      const auto newDefaultScriptPath = m_paths.defaultScriptFileForEntity(bp.name);
      bp.scriptFile =
        (std::filesystem::path{"script"} / newDefaultScriptPath.filename()).generic_string();
    }
    if (kdl::ci::str_is_equal(bp.script.objectName, m_loadedClassName))
    {
      bp.script.objectName = bp.name;
    }
    if (
      auto* scriptObjProp = mdl::findProperty(bp, "scriptobject");
      scriptObjProp && scriptObjProp->defaultValue
      && kdl::ci::str_is_equal(*scriptObjProp->defaultValue, m_loadedClassName))
    {
      *scriptObjProp->defaultValue = bp.name;
    }
  }

  const auto request = mdl::EntitySaveRequest{
    .blueprint = bp,
    .targetFgdPath = targetFgdPath,
    .targetFgdOrigin = targetOrigin,
    .paths = m_paths,
    .catalog = &m_catalog,
    .assetIndex = idx.get(),
    .collection = currentCollection(),
    .defaultColor = defaultEntityColor(),
    .writeDef = true,
    .writeScript = bp.script.mode != mdl::ScriptMode::Inherit,
  };

  return mdl::planEntitySave(request) | kdl::and_then([&](const auto& plan) {
           return mdl::commitEntitySave(plan);
         })
         | kdl::transform([&](auto report) {
             m_editorDocument.markSaved();
             const auto savedName = bp.name;
             refreshCollections();
             selectCollection(targetFgdPath, savedName);

             if (isCollectionActiveForMap(targetFgdPath))
             {
               auto self = QPointer<EntityEditorController>{this};
               QMetaObject::invokeMethod(
                 this,
                 [self]() {
                   if (self)
                   {
                     mdl::reloadEntityDefinitions(self->m_document.map());
                   }
                 },
                 Qt::QueuedConnection);
             }
             refreshAssets(true);
             emit statusMessage(
               tr("Saved '%1' (%2 files)")
                 .arg(QString::fromStdString(savedName))
                 .arg(report.writtenFiles.size()));
             return report;
           });
}

void EntityEditorController::setActiveCollectionForMap(
  const std::filesystem::path& fgdPath, const mdl::CollectionOrigin origin)
{
  const auto spec = m_paths.specForCollection(fgdPath, origin);
  mdl::setEntityDefinitionFile(m_document.map(), spec);
  emit collectionsChanged();
  emit statusMessage(
    tr("Active entity definition set to %1").arg(pathAsQString(fgdPath.filename())));
}

std::vector<std::string> EntityEditorController::availableClassNames() const
{
  auto names = std::vector<std::string>{};
  if (const auto* col = currentCollection())
  {
    names.reserve(col->classes().size());
    for (const auto& cls : col->classes())
    {
      if (!cls.shadowed)
      {
        names.push_back(cls.name);
      }
    }
  }
  return names;
}

void EntityEditorController::rebuildPathsFromDocument()
{
  const auto& map = m_document.map();
  m_paths = mdl::makeEntityEditorPaths(
    map.gameInfo().gameConfig,
    map.gamePath(),
    enabledModPaths(map),
    SystemPaths::userDataDirectory());
}

void EntityEditorController::reloadCapabilityCatalog()
{
  m_catalog = mdl::EntityCapabilityCatalog{};
  const auto& gameConfig = m_document.map().gameInfo().gameConfig;
  if (auto loadedCatalog = mdl::EntityCapabilityCatalog::loadForGame(gameConfig);
      loadedCatalog.is_success())
  {
    m_catalog = std::move(loadedCatalog.value());
  }
  if (m_catalog.capabilities().empty())
  {
    const auto fallbackPaths = std::vector<std::filesystem::path>{
      SystemPaths::findResourceFile(
        std::filesystem::path{"games"} / gameConfig.name / "EntityCapabilities.cfg"),
      SystemPaths::findResourceFile(
        std::filesystem::path{"games"} / "Doom3BFG" / "EntityCapabilities.cfg"),
    };
    for (const auto& candidate : fallbackPaths)
    {
      if (const auto text = readTextFileIfExists(candidate))
      {
        if (auto parsed = mdl::EntityCapabilityCatalog::parse(*text); parsed.is_success())
        {
          m_catalog = std::move(parsed.value());
          break;
        }
      }
    }
  }
}

void EntityEditorController::handleDocumentOrModsChanged()
{
  m_hasPathsOverride = false;
  m_loadedCollections.clear();
  rebuildPathsFromDocument();
  reloadCapabilityCatalog();
  refreshCollections();

  const bool currentStillDiscovered =
    !m_currentCollectionPath.empty()
    && std::ranges::any_of(m_discoveredCollections, [&](const auto& col) {
         return pathKey(col.path) == pathKey(m_currentCollectionPath);
       });

  if (currentStillDiscovered)
  {
    if (auto reloaded = mdl::EntityFgdCollection::loadFromDisk(
          m_currentCollectionPath, m_currentCollectionOrigin, allowedIncludeRoots());
        reloaded.is_success())
    {
      m_loadedCollections.insert_or_assign(
        pathKey(m_currentCollectionPath), std::move(reloaded.value()));
      emit collectionsChanged();
      emit currentCollectionChanged();
    }
    else if (!m_discoveredCollections.empty())
    {
      selectCollection(m_discoveredCollections.front().path);
    }
  }
  else
  {
    std::filesystem::path initialPath;
    if (const auto activeSpec = mdl::entityDefinitionFile(m_document.map()))
    {
      if (const auto resolved = m_paths.resolveCollectionSpec(*activeSpec))
      {
        initialPath = *resolved;
      }
    }

    if (!initialPath.empty() && selectCollection(initialPath))
    {
      // selected new map's active collection
    }
    else if (
      !m_discoveredCollections.empty()
      && selectCollection(m_discoveredCollections.front().path))
    {
      // selected first discovered collection
    }
    else
    {
      m_currentCollectionPath.clear();
      m_currentCollectionOrigin = mdl::CollectionOrigin::User;
      m_currentCollectionReadOnly = false;
      m_loadedClassName.clear();
      m_editorDocument.reset(mdl::EntityBlueprint{}, false);
      emit collectionsChanged();
      emit currentCollectionChanged();
      regenerateCodeNow();
      updatePreviewNow();
    }
  }

  refreshAssets(false);
}

void EntityEditorController::scheduleCodeRegen()
{
  m_codeGenTimer->start();
}

void EntityEditorController::schedulePreviewUpdate()
{
  m_previewTimer->start();
}

void EntityEditorController::emitBlueprintAndScheduleUpdates()
{
  emit blueprintChanged();
  scheduleCodeRegen();
  if (!m_lastEditWasCustomScriptOnly)
  {
    schedulePreviewUpdate();
  }
}

Color EntityEditorController::defaultEntityColor() const
{
  return m_document.map().gameInfo().gameConfig.entityConfig.defaultColor;
}

bool EntityEditorController::isCollectionActiveForMap(
  const std::filesystem::path& fgdPath) const
{
  if (fgdPath.empty())
  {
    return false;
  }
  const auto activeSpec = mdl::entityDefinitionFile(m_document.map());
  if (!activeSpec)
  {
    return false;
  }
  const auto resolvedActive = m_paths.resolveCollectionSpec(*activeSpec);
  if (!resolvedActive)
  {
    return false;
  }
  if (pathKey(*resolvedActive) == pathKey(fgdPath))
  {
    return true;
  }
  // Check if active collection @includes fgdPath
  if (const auto it = m_loadedCollections.find(pathKey(*resolvedActive));
      it != m_loadedCollections.end())
  {
    for (const auto& file : it->second.files())
    {
      if (pathKey(file.path) == pathKey(fgdPath))
      {
        return true;
      }
    }
  }
  return false;
}

std::vector<std::filesystem::path> EntityEditorController::allowedIncludeRoots() const
{
  auto roots = std::vector<std::filesystem::path>{};
  auto seen = std::vector<std::string>{};
  const auto addRoot = [&](const std::filesystem::path& p) {
    if (p.empty())
    {
      return;
    }
    const auto key = pathKey(p);
    if (std::ranges::find(seen, key) == seen.end())
    {
      seen.push_back(key);
      roots.push_back(p);
    }
  };

  addRoot(m_paths.gamePath);
  addRoot(m_paths.gameConfigDir);
  addRoot(m_paths.modDir);
  addRoot(m_paths.fgdDir());
  addRoot(m_paths.userDataDir);
  for (const auto& col : m_discoveredCollections)
  {
    addRoot(col.path.parent_path());
  }
  return roots;
}

} // namespace tb::ui
