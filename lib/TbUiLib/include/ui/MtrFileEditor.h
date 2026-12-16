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

#include <QWidget>

#include "base/NotifierConnection.h"
#include "mdl/MaterialKeywords.h"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

class QCheckBox;
class QCloseEvent;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QScrollBar;
class QTimer;

namespace tb
{
namespace gl
{
class Material;
} // namespace gl

namespace ui
{
class AppController;
class MapDocument;
class MaterialBrowserView;
class Splitter;

/**
 * Non-modal window for editing the material declarations inside a single `.mtr` file.
 * Reuses `MaterialBrowserView` filtered to that `.mtr` file on the left, paired with
 * grouped keyword controls (from `MaterialKeywords.cfg` or the built-in table) and a
 * synchronized plain-text editor on the right. The `.mtr` text is the sole source of
 * truth; toggling controls performs byte-preserving edits on the declaration text.
 */
class MtrFileEditor : public QWidget
{
  Q_OBJECT
private:
  struct KeywordControl
  {
    size_t keywordIndex = 0;
    QCheckBox* checkBox = nullptr;
    QLineEdit* lineEdit = nullptr;
    QComboBox* comboBox = nullptr;
  };

  AppController& m_appController;
  MapDocument& m_document;
  std::filesystem::path m_declFile;
  std::filesystem::path m_diskPath;

  std::vector<mdl::MaterialKeywordDef> m_keywords;
  std::vector<KeywordControl> m_keywordControls;

  std::string m_loadedFileText;
  std::string m_currentDeclName;
  std::string m_loadedDeclText;
  std::string m_loadedDeclTextLf;
  bool m_dirty = false;
  bool m_updatingUi = false;
  bool m_forceClose = false;
  bool m_closing = false;

  Splitter* m_mainSplitter = nullptr;
  Splitter* m_rightSplitter = nullptr;

  // Left pane
  QLineEdit* m_searchBox = nullptr;
  MaterialBrowserView* m_view = nullptr;
  QScrollBar* m_scrollBar = nullptr;
  QPushButton* m_newButton = nullptr;
  QPushButton* m_duplicateButton = nullptr;
  QPushButton* m_deleteButton = nullptr;
  QPushButton* m_moveButton = nullptr;
  QPushButton* m_openAssemblerButton = nullptr;

  // Right pane
  QLabel* m_materialNameLabel = nullptr;
  QComboBox* m_declCombo = nullptr;
  QPushButton* m_keywordListButton = nullptr;
  QLabel* m_keywordConfigWarningLabel = nullptr;
  QScrollArea* m_keywordsScrollArea = nullptr;
  QWidget* m_keywordsContainer = nullptr;
  QPlainTextEdit* m_textEdit = nullptr;
  QLabel* m_statusLabel = nullptr;
  QPushButton* m_revertButton = nullptr;
  QPushButton* m_saveButton = nullptr;

  QTimer* m_textSyncTimer = nullptr;
  NotifierConnection m_notifierConnection;

public:
  MtrFileEditor(
    AppController& appController,
    MapDocument& document,
    std::filesystem::path declFile,
    std::filesystem::path diskPath,
    QWidget* parent = nullptr);
  ~MtrFileEditor() override;

  /**
   * Opens a non-modal `MtrFileEditor` for `(document, diskPath)` as a child window of
   * `parentWindow`, or raises and activates the already-open editor for that file.
   */
  static MtrFileEditor* openOrRaise(
    AppController& appController,
    MapDocument& document,
    const std::filesystem::path& declFile,
    const std::filesystem::path& diskPath,
    QWidget* parentWindow);

  static std::vector<MtrFileEditor*> editorsForDocument(const MapDocument* document);

  const std::filesystem::path& declFile() const;
  const std::filesystem::path& diskPath() const;
  const std::string& currentDeclName() const;
  bool isDirty() const;
  bool isClosing() const;

  MaterialBrowserView* browserView() const;

  bool selectMaterial(const gl::Material* material);
  bool selectDeclByName(const std::string& declName);

  bool saveCurrentMaterial(bool interactive = true);
  void revertCurrentMaterial();
  bool createNewMaterial(const std::string& newDeclPath);
  bool duplicateCurrentMaterial(const std::string& newDeclPath);
  bool deleteCurrentMaterial(bool confirmPrompt = true);
  bool moveCurrentMaterialToFile(const std::filesystem::path& targetMtrPath);
  void openCurrentInAssembler();

protected:
  void closeEvent(QCloseEvent* event) override;

private:
  void createGui();
  void connectObservers();
  void loadKeywordConfig();
  void rebuildKeywordControls();
  void reloadFileFromDisk(const std::optional<std::string>& preferredDecl = std::nullopt);
  void loadDeclIntoEditor(const std::string& declName);
  void clearEditorSelection();

  void syncKeywordControlsFromText();
  void applyKeywordEdit(size_t keywordIndex, bool enabled, std::string_view argText);

  bool confirmDiscardChanges();
  void updateActionStates();
  void updateWindowTitle();
  void setStatusMessage(const QString& message, bool isError = false);
  void clearStatusMessage();

  void onMaterialSelected(const gl::Material* material);
  void onNewClicked();
  void onDuplicateClicked();
  void onDeleteClicked();
  void onMoveClicked();
  void onOpenInAssemblerClicked();
  void onKeywordListClicked();

  std::optional<std::string> promptForMaterialName(
    const QString& title,
    const QString& prompt,
    const std::string& initialValue);

  std::filesystem::path resolveModRootForFile() const;
  std::string resolveDeclNameForMaterial(
    const gl::Material& material, std::string_view mtrText) const;
  const gl::Material* findBrowserMaterialForDecl(std::string_view declName) const;
  void syncBrowserSelection();
  void updateDeclSelector();
};

} // namespace ui
} // namespace tb
