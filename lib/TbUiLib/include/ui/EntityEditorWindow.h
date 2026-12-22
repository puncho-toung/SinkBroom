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

class QAction;
class QCloseEvent;
class QComboBox;
class QLabel;
class QPushButton;
class QShowEvent;

namespace tb::ui
{
class AppController;
class CollapsibleBladePane;
class EntityCollectionPane;
class EntityEditorController;
class EntityGroupPane;
class EntityPreviewWidget;
class EntityScriptWorkspace;
class EntityValueEditor;
class MapDocument;
class Splitter;

class EntityEditorWindow : public QMainWindow
{
  Q_OBJECT
private:
  AppController& m_appController;
  MapDocument& m_document;
  EntityEditorController* m_controller = nullptr;

  EntityCollectionPane* m_collectionPane = nullptr;
  EntityGroupPane* m_groupPane = nullptr;
  EntityValueEditor* m_valueEditor = nullptr;
  CollapsibleBladePane* m_previewBladePane = nullptr;
  EntityPreviewWidget* m_previewWidget = nullptr;
  EntityScriptWorkspace* m_scriptWorkspace = nullptr;

  Splitter* m_rootSplitter = nullptr;
  Splitter* m_workSplitter = nullptr;
  Splitter* m_topSplitter = nullptr;

  QComboBox* m_targetRootCombo = nullptr;
  QAction* m_saveAction = nullptr;
  QAction* m_revertAction = nullptr;
  QAction* m_undoAction = nullptr;
  QAction* m_redoAction = nullptr;
  QAction* m_setActiveAction = nullptr;
  QAction* m_refreshAssetsAction = nullptr;
  QLabel* m_statusInfoLabel = nullptr;

  int m_savedCollectionWidth = 210;
  int m_savedGroupWidth = 250;
  bool m_stateRestored = false;
  bool m_isClosing = false;

public:
  EntityEditorWindow(
    AppController& appController, MapDocument& document, QWidget* parent = nullptr);
  ~EntityEditorWindow() override;

  MapDocument& document() const;
  bool isClosing() const;

  EntityEditorController* controller() const;
  EntityCollectionPane* collectionPane() const;
  EntityGroupPane* groupPane() const;
  EntityValueEditor* valueEditor() const;
  CollapsibleBladePane* previewBladePane() const;
  EntityPreviewWidget* previewWidget() const;
  EntityScriptWorkspace* scriptWorkspace() const;

protected:
  void showEvent(QShowEvent* event) override;
  void closeEvent(QCloseEvent* event) override;

private:
  void createMenusAndToolbar();
  void createCentralLayout();
  void bindSignals();

  void refreshTargetRootCombo();
  void syncCollections();
  void syncCurrentCollection();
  void syncBlueprint();
  void syncGeneratedCode();
  void updateWindowTitleAndActions();
  void updateStatusBar();

  void commitPendingEdits();
  bool confirmDiscardIfModified();
  void onNewCollection();
  void onDuplicateAsFork();
  void onNewEntity();
  void onCloneEntity();
  void onSave();
  void onSetActiveForMap();
  void applyPaneCollapsed(int paneIndex, bool collapsed);
};

} // namespace tb::ui
