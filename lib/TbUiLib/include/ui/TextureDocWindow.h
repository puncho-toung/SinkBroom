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

#include <QMainWindow>
#include <QPointer>

#include "mdl/HotspotSheet.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

class QAction;
class QCloseEvent;
class QMoveEvent;
class QShowEvent;
class QTabWidget;

namespace tb::ui
{
class AppController;
class HotspotLibraryController;
class HotspotSheetEditorWidget;
class MapDocument;
class MaterialAssemblerPreviewWindow;
class MaterialAssemblerWidget;

/**
 * Top-level TextureDoc authoring suite window (opened from the vertical side toolbar).
 * Hosts a QTabWidget suite with Tab 0 = Hotspot Sheet editor and Tab 1 = Material
 * Assembler. Owns the independent MaterialAssemblerPreviewWindow companion window when
 * the Material Assembler is undocked (default when shown).
 */
class TextureDocWindow : public QMainWindow
{
  Q_OBJECT
private:
  AppController& m_appController;
  MapDocument& m_document;
  HotspotLibraryController* m_libraryController = nullptr;

  QTabWidget* m_tabs = nullptr;
  HotspotSheetEditorWidget* m_hotspotEditor = nullptr;
  MaterialAssemblerWidget* m_materialAssembler = nullptr;
  QPointer<MaterialAssemblerPreviewWindow> m_assemblerPreviewWindow;

  QAction* m_undoAction = nullptr;
  QAction* m_redoAction = nullptr;
  QAction* m_saveAsAction = nullptr;
  QAction* m_bakeAction = nullptr;
  QAction* m_duplicateAction = nullptr;
  QAction* m_deleteAction = nullptr;
  QAction* m_splitAction = nullptr;
  QAction* m_zoomFitAction = nullptr;
  QAction* m_multiSourceAction = nullptr;
  QAction* m_dockPreviewAction = nullptr;
  bool m_closing = false;
  bool m_initialLayoutApplied = false;
  bool m_previewGeometryPlaced = false;
  bool m_mainGeometryUserOrSaved = false;
  bool m_placingProgrammatically = false;

public:
  TextureDocWindow(
    AppController& appController,
    MapDocument& document,
    HotspotLibraryController* libraryController,
    QWidget* parent = nullptr);
  ~TextureDocWindow() override;

  const MapDocument& document() const;
  QTabWidget* tabWidget() const;
  HotspotSheetEditorWidget* hotspotEditor() const;
  MaterialAssemblerWidget* materialAssembler() const;
  MaterialAssemblerPreviewWindow* materialAssemblerPreviewWindow() const;
  bool isMaterialAssemblerTabActive() const;
  bool isClosing() const;

  void openNewSingleSource(
    const std::string& baseMaterialName, std::optional<double> defaultDensity = std::nullopt);
  void openNewMultiSource(mdl::HotspotLayoutPreset preset);
  bool openExistingSheet(const std::filesystem::path& path);
  void openMaterialAssembler(bool startNew = false);
  bool openMaterialInAssembler(
    const std::filesystem::path& mtrPath,
    const std::optional<std::string>& declName = std::nullopt);
  void importImagesToMaterialAssembler(
    const std::vector<std::filesystem::path>& paths, bool startNew);

protected:
  void showEvent(QShowEvent* event) override;
  void moveEvent(QMoveEvent* event) override;
  void closeEvent(QCloseEvent* event) override;

private:
  void createMenus();
  void updateWindowTitle();
  void updateUndoRedoActions();
  void updateTabActionStates();
  bool confirmCloseHotspotEditor();
  void syncPreviewWindowVisibility();
  void applyInitialWindowLayout();
  void positionSideBySide();
  void positionPreviewBesideMain();
  void ensureTitleBarOnScreen(QWidget* win) const;
  void saveWindowSettings();
};

} // namespace tb::ui
