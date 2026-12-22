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

#include <QObject>
#include <QString>

#include "base/NotifierConnection.h"
#include "base/Result.h"
#include "mdl/EntityAssetIndex.h"
#include "mdl/EntityBlueprint.h"
#include "mdl/EntityCapabilityCatalog.h"
#include "mdl/EntityCodeGenerator.h"
#include "mdl/EntityEditorDocument.h"
#include "mdl/EntityEditorPaths.h"
#include "mdl/EntityEditorSave.h"
#include "mdl/EntityFgdCollection.h"
#include "mdl/EntityFgdWriter.h"
#include "ui/EntityCollectionPane.h"
#include "ui/EntityPreviewWidget.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

class QTimer;

namespace tb::ui
{
class AppController;
class EntityAssetIndexService;
class MapDocument;

class EntityEditorController : public QObject
{
  Q_OBJECT
private:
  AppController& m_appController;
  MapDocument& m_document;

  mdl::EntityEditorPaths m_paths;
  bool m_hasPathsOverride = false;
  mdl::EntityCapabilityCatalog m_catalog;
  EntityAssetIndexService* m_assetIndexService = nullptr;

  std::vector<mdl::DiscoveredCollection> m_discoveredCollections;
  std::unordered_map<std::string, mdl::EntityFgdCollection> m_loadedCollections;
  std::filesystem::path m_currentCollectionPath;
  mdl::CollectionOrigin m_currentCollectionOrigin = mdl::CollectionOrigin::User;
  bool m_currentCollectionReadOnly = false;

  mdl::EntityEditorDocument m_editorDocument;
  std::string m_loadedClassName;
  bool m_lastEditWasCustomScriptOnly = false;
  mdl::GeneratedEntityCode m_generatedCode;
  EntityPreviewState m_previewState;

  QTimer* m_codeGenTimer = nullptr;
  QTimer* m_previewTimer = nullptr;
  NotifierConnection m_notifierConnection;

public:
  EntityEditorController(
    AppController& appController, MapDocument& document, QObject* parent = nullptr);
  ~EntityEditorController() override;

  MapDocument& document() const;
  const mdl::EntityEditorPaths& paths() const;
  void setPathsOverride(mdl::EntityEditorPaths paths);

  std::vector<std::pair<QString, std::filesystem::path>> availableTargetRoots() const;
  void setTargetModDir(const std::filesystem::path& modDir);

  const mdl::EntityCapabilityCatalog& catalog() const;
  void setCapabilityCatalog(mdl::EntityCapabilityCatalog catalog);
  std::shared_ptr<const mdl::EntityAssetIndex> assetIndex() const;
  bool isAssetIndexing() const;
  void refreshAssets(bool forceRefresh = true);

  void refreshCollections();
  const std::vector<mdl::DiscoveredCollection>& discoveredCollections() const;
  std::vector<CollectionPaneEntry> collectionPaneEntries() const;
  const mdl::EntityFgdCollection* currentCollection() const;
  const std::filesystem::path& currentCollectionPath() const;
  mdl::CollectionOrigin currentCollectionOrigin() const;
  bool isCurrentCollectionReadOnly() const;

  bool selectCollection(
    const std::filesystem::path& fgdPath, const std::string& preferredClassName = {});
  bool selectEntity(const std::string& className);

  Result<std::filesystem::path> createNewCollection(
    const QString& fileName,
    mdl::NewCollectionMode mode,
    const std::filesystem::path& sourceCollectionPath);

  void createNewEntity(
    const std::string& name,
    mdl::BlueprintClassKind kind,
    const std::string& baseClass);

  bool cloneEntity(
    const std::string& sourceName,
    const std::string& newName,
    const std::filesystem::path& targetCollectionPath,
    bool copyDefFields);

  const mdl::EntityEditorDocument& editorDocument() const;
  const mdl::EntityBlueprint& blueprint() const;
  bool lastEditWasCustomScriptOnly() const;
  std::vector<mdl::BlueprintProperty> inheritedProperties() const;
  const mdl::GeneratedEntityCode& generatedCode() const;
  const EntityPreviewState& previewState() const;

  void applyBlueprintEdit(const mdl::EntityBlueprint& nextBlueprint);
  void setCapabilityEnabled(const std::string& capabilityId, bool enabled);
  void setCustomScriptText(const std::string& scriptText);
  void enableCustomScript();
  void regenerateScriptFromFields();

  bool undo();
  bool redo();
  void revertCurrentEntity();

  void regenerateCodeNow();
  void updatePreviewNow();
  void prepareForClose();

  Result<mdl::EntitySaveReport> saveEntityTo(
    const std::filesystem::path& targetFgdPath, mdl::CollectionOrigin targetOrigin);

  void setActiveCollectionForMap(
    const std::filesystem::path& fgdPath, mdl::CollectionOrigin origin);

  std::vector<std::string> availableClassNames() const;

signals:
  void collectionsChanged();
  void currentCollectionChanged();
  void blueprintChanged();
  void generatedCodeChanged();
  void previewStateChanged();
  void assetIndexStateChanged(bool indexing);
  void statusMessage(const QString& message);

private:
  void rebuildPathsFromDocument();
  void reloadCapabilityCatalog();
  void handleDocumentOrModsChanged();
  void scheduleCodeRegen();
  void schedulePreviewUpdate();
  void emitBlueprintAndScheduleUpdates();
  Color defaultEntityColor() const;
  bool isCollectionActiveForMap(const std::filesystem::path& fgdPath) const;
  std::vector<std::filesystem::path> allowedIncludeRoots() const;
};

} // namespace tb::ui
