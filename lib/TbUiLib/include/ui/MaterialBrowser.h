/*
 Copyright (C) 2010 Kristian Duske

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

#include <QWidget>

#include "base/NotifierConnection.h"
#include "ui/MaterialBrowserScope.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class QPushButton;
class QComboBox;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPoint;
class QScrollBar;

namespace tb
{
namespace gl
{
class Material;
} // namespace gl

namespace ui
{
class AppController;
class CollapsibleBladePane;
class MapDocument;
class MaterialBrowserView;
class Splitter;
enum class MaterialSortOrder;

/**
 * Returns whether a material file name matches the file list's search text. Every
 * space-separated word in filterText must appear anywhere in fileName, ignoring case.
 */
bool matchesMaterialFileFilter(std::string_view fileName, std::string_view filterText);

class MaterialBrowser : public QWidget
{
  Q_OBJECT
private:
  struct DeclFileEntry
  {
    std::filesystem::path declFile;
    std::string displayName;
    size_t count = 0;

    bool operator==(const DeclFileEntry&) const = default;
  };

  AppController& m_appController;
  MapDocument& m_document;
  MaterialBrowserScope m_scope;
  QComboBox* m_sortOrderChoice = nullptr;
  QPushButton* m_groupButton = nullptr;
  QPushButton* m_usedButton = nullptr;
  QPushButton* m_missingButton = nullptr;
  QLineEdit* m_filterBox = nullptr;
  Splitter* m_splitter = nullptr;
  CollapsibleBladePane* m_fileBladePane = nullptr;
  QWidget* m_filePanel = nullptr;
  QLineEdit* m_fileFilterBox = nullptr;
  QListWidget* m_fileList = nullptr;
  QScrollBar* m_scrollBar = nullptr;
  MaterialBrowserView* m_view = nullptr;

  std::optional<std::filesystem::path> m_activeDeclFile;
  std::optional<std::string> m_enabledMaterialCollectionsProp;
  std::vector<DeclFileEntry> m_fileEntries;
  size_t m_totalMaterialCount = 0;
  size_t m_noDeclFileCount = 0;
  bool m_hasShaderFiles = false;

  NotifierConnection m_notifierConnection;

public:
  MaterialBrowser(
    AppController& appController,
    MapDocument& document,
    MaterialBrowserScope scope = MaterialBrowserScope::All,
    QWidget* parent = nullptr);

  const gl::Material* selectedMaterial() const;
  void setSelectedMaterial(const gl::Material* selectedMaterial);
  void revealMaterial(const gl::Material* material);

  void setSortOrder(MaterialSortOrder sortOrder);
  void setGroup(bool group);
  void setHideUnused(bool hideUnused);
  void setFilterText(const std::string& filterText);
  void setDndEnabled(bool enabled);
  CollapsibleBladePane* fileBladePane() const;
signals:
  void materialSelected(const gl::Material* material);
  void materialActivated(const gl::Material* material);

private:
  void createGui(AppController& appController, MaterialBrowserScope scope);
  void bindEvents();

  void connectObservers();

  void reload();
  void reloadWithFileList();
  std::optional<std::string> enabledMaterialCollectionsProp() const;
  void updateSelectedMaterial();
  void rebuildFileList();
  void populateFileListWidget();
  void updateFileListStyle();
  void updateSplitterForGame(bool forceInitial);
  bool isActiveDeclFile(const std::optional<std::filesystem::path>& declFile) const;
  void setActiveDeclFile(std::optional<std::filesystem::path> declFile);
  void onFileItemActivated(QListWidgetItem* item);
  void onFileListContextMenu(const QPoint& pos);
  void openMtrFileEditor(const std::filesystem::path& declFile);
};

} // namespace ui
} // namespace tb
