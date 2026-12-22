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

#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QChildEvent>
#include <QCloseEvent>
#include <QComboBox>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPalette>
#include <QPlainTextEdit>
#include <QResizeEvent>
#include <QSettings>
#include <QShowEvent>
#include <QStatusBar>
#include <QString>
#include <QStringList>
#include <QTabBar>
#include <QTableWidget>
#include <QTextEdit>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>
#include <QtGlobal>

#include "ui/MapWindow.h"
#include "MapWindow_local.h"

#include "base/PreferenceManager.h"
#include "gl/GlManager.h"
#include "gl/ResourceManager.h"
#include "mdl/Autosaver.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/EntityNode.h"
#include "mdl/GameInfo.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Node.h"
#include "mdl/PatchNode.h"
#include "mdl/VisualEffect.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "ui/Action.h"
#include "ui/ActionBuilder.h"
#include "ui/ActionExecutionContext.h"
#include "ui/ActionManager.h"
#include "ui/AppController.h"
#include "ui/AssembleBrushTool.h"
#include "ui/AssemblePatchTool.h"
#include "ui/BendTool.h"
#include "ui/BevelTool.h"
#include "ui/BooleanTool.h"
#include "ui/BrushToolPalette.h"
#include "ui/ClipTool.h"
#include "ui/ColorButton.h"
#include "ui/CompilationDialog.h"
#include "ui/Console.h"
#include "ui/ControlPointTool.h"
#include "ui/CurveShapeTool.h"
#include "ui/EdgeTool.h"
#include "ui/EntityPropertiesDialog.h"
#include "ui/ExtrudeTool.h"
#include "ui/FaceTool.h"
#include "ui/GeometryToolsPalette.h"
#include "ui/EntityEditorRegistry.h"
#include "ui/EntityEditorWindow.h"
#include "ui/HotspotEditorRegistry.h"
#include "ui/HotspotLibraryController.h"
#include "ui/LightVolumeTool.h"
#include "ui/MapDocument.h"
#include "ui/MapViewBase.h"
#include "ui/MapViewToolBox.h"
#include "ui/MapWindowManager.h"
#include "ui/MarqueeSelectTool.h"
#include "ui/MaterialAssemblerWidget.h"
#include "ui/MtrFileEditor.h"
#include "ui/PatchToolPalette.h"
#include "ui/QPathUtils.h"
#include "ui/QuickCompileDialog.h"
#include "ui/RecentDocuments.h"
#include "ui/RenderView.h"
#include "ui/RotateTool.h"
#include "ui/ScaleTool.h"
#include "ui/SculptPaintPalette.h"
#include "ui/SculptPaintTool.h"
#include "ui/ShearTool.h"
#include "ui/SidebarManager.h"
#include "ui/SidebarPanel.h"
#include "ui/SignalDelayer.h"
#include "ui/SweepTool.h"
#include "ui/SwitchableMapViewContainer.h"
#include "ui/TextureDocWindow.h"
#include "ui/ToolSidebar.h"
#include "ui/TwistTool.h"
#include "ui/VertexTool.h"
#include "ui/WadUtils.h"
#include "ui/WidgetState.h"

#include "kd/const_overload.h"
#include "kd/contracts.h"
#include "kd/overload.h"
#include "kd/ranges/to.h"
#include "kd/vector_utils.h"

#include <fmt/format.h>
#include <fmt/std.h>

#include <algorithm>
#include <chrono>
#include <iterator>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace tb::ui
{
using namespace map_window_detail;

namespace
{

bool isGeometryTool(const MapViewToolBox& tb, const Tool* tool)
{
  return tool != nullptr
         && (tool == &tb.shearTool() || tool == &tb.sweepTool()
             || tool == &tb.bevelTool() || tool == &tb.twistTool()
             || tool == &tb.bendTool() || tool == &tb.clipTool()
             || tool == &tb.booleanSubtractTool() || tool == &tb.booleanUnionTool()
             || tool == &tb.booleanIntersectTool());
}

bool isBrushDockTool(const MapViewToolBox& tb, const Tool* tool)
{
  return tool != nullptr
         && (tool == &tb.assembleBrushTool() || tool == &tb.curveShapeTool());
}

/**
 * R1-pf3-1: a prefab editor saves and restores its own geometry and layout under this
 * name, not under the map windows' "MapWindow".
 */
const auto PrefabEditorObjectName = QString{"PrefabEditorWindow"};

} // namespace

using namespace std::chrono_literals;

MapWindow::MapWindow(
  AppController& appController,
  std::unique_ptr<MapDocument> document,
  const bool prefabEditor)
  : m_appController{appController}
  , m_document{std::move(document)}
  , m_prefabEditor{prefabEditor}
  , m_lastInputTime{std::chrono::system_clock::now()}
  , m_autosaveTimer{new QTimer{this}}
  , m_dockCloseClampTimer{new QTimer{this}}
  , m_updateTitleSignalDelayer{new SignalDelayer{500ms, this}}
  , m_updateActionStateSignalDelayer{new SignalDelayer{this}}
  , m_updateStatusBarSignalDelayer{new SignalDelayer{500ms, this}}
{
  contract_pre(m_document != nullptr);

  setAttribute(Qt::WA_DeleteOnClose);
  // R1-pf3-1: a prefab editor's layout is its own
  setObjectName(m_prefabEditor ? PrefabEditorObjectName : QString{"MapWindow"});
  if (m_prefabEditor)
  {
    // H-F5-1, R8-app-6, H-F8-1: and so is every state its widgets read and write, while
    // it is open and when they are deleted, so that none of it reaches the map windows
    setWidgetSettingsScope(this, PrefabEditorObjectName);
  }

  installEventFilter(this);

  m_dockCloseClampTimer->setSingleShot(true);
  connect(m_dockCloseClampTimer, &QTimer::timeout, this, [this]() {
    if (m_pendingDockCloseClamp)
    {
      clampToAvailableScreenGeometry(m_dockCloseSizeCap);
      m_pendingDockCloseClamp = false;
      m_dockCloseSizeCap = {};
      m_dockCloseClampSource.clear();
      if (
        isVisible() && !isMaximized() && !isFullScreen() && !isMinimized()
        && !windowOverflowsAvailableScreen())
      {
        m_lastNormalSize = size();
      }
    }
  });

  m_hotspotLibraryController = new HotspotLibraryController{*m_document, this};

  createGui();
  createMenus();
  createToolBar();
  createToolSidebar();
  createStatusBar();

  updateShortcuts();
  updateActionState();
  updateUndoRedoActions();
  updateToolBarWidgets();
  loadLastCompilationProfileName();

  m_document->setTargetLogger(m_console);

  // H-PF3-3: the backups of a prefab would land in an autosave folder in the library,
  // which lists them as prefabs
  if (!m_prefabEditor)
  {
    m_autosaveTimer->start(1000);
  }

  connectObservers();
  bindEvents();
  bindMapSaveCallback();

  restoreWidgetGeometry(this);
  restoreWindowState();
  clampToAvailableScreenGeometry();
  if (!isMaximized() && !isFullScreen() && !isMinimized())
  {
    m_lastNormalSize = size();
  }

  setAcceptDrops(true);

  // act as if the document was loaded to update the UI
  m_document->documentWasLoadedNotifier();
}

MapWindow::~MapWindow()
{
  m_clampingGeometry = true;
  m_updatingTopToolbarAlignment = true;
  m_topToolbarPanelActions.clear();
  m_pendingDockCloseClamp = false;
  if (m_dockCloseClampTimer)
  {
    m_dockCloseClampTimer->stop();
  }
  if (m_toolSidebar)
  {
    m_toolSidebar->clearEntries();
  }

  disconnect(qApp, &QApplication::focusChanged, this, &MapWindow::focusChange);

  // Stop the autosave timer
  m_autosaveTimer->stop();

  // Search for a RenderView (QOpenGLWindow subclass) and make it current in order to
  // allow for calling OpenGL methods in destructors.
  auto renderView = QPointer<RenderView>{m_mapView ? m_mapView->findChild<RenderView*>() : nullptr};
  if (renderView)
  {
    renderView->makeCurrent();
  }

  // The MapDocument's CachingLogger has a pointer to m_console, which
  // is about to be destroyed with its dock below. Clear the pointer
  // so we don't try to log to a dangling pointer (#1885).
  m_document->setTargetLogger(nullptr);

  m_mapView->toolBox().deactivateAllTools();

  // Delete the sidebar docks, and with them their panels, while the document and the tool
  // box that the panels observe still exist, and before the snapshot of the children
  // below, which deletes a child twice if one of its siblings destroys it first. They are
  // hidden first: deleting the second to last dock of a floating tab group makes Qt float
  // the last one on its own and show it again unless it is hidden, which would create a
  // GL context for a panel that is about to go. Hiding them only queues an action state
  // update on a child of this window, which goes with it.
  const auto docks = m_sidebarManager->docks();
  for (auto* dock : docks)
  {
    dock->hide();
  }
  for (auto* dock : docks)
  {
    delete dock;
  }
  if (m_sculptPaintDock)
  {
    m_sculptPaintDock->hideFromTool();
    delete m_sculptPaintDock;
    m_sculptPaintDock = nullptr;
  }
  if (m_geometryToolsDock)
  {
    m_geometryToolsDock->hideFromTool();
    delete m_geometryToolsDock;
    m_geometryToolsDock = nullptr;
  }
  if (m_brushToolDock)
  {
    m_brushToolDock->hideFromTool();
    delete m_brushToolDock;
    m_brushToolDock = nullptr;
  }
  if (m_patchToolDock)
  {
    m_patchToolDock->hideFromTool();
    delete m_patchToolDock;
    m_patchToolDock = nullptr;
  }

  // Clear async save callback and join any worker threads before tearing down widgets
  m_document->map().setOnSaveCompletedCallback({});
  cancelAsyncLoad(false);
  cancelAsyncPaste();
  if (m_quickCompileDialog)
  {
    m_quickCompileDialog->stopCompilation();
  }
  m_notifierConnection.disconnect();
  while (m_busyCursorDepth > 0u)
  {
    --m_busyCursorDepth;
    QApplication::restoreOverrideCursor();
  }
  removeRecentDocumentsMenu();

  // The order of deletion here is important because both the document and the children
  // need the context manager (and its embedded VBO) to clean up their resources.

  if (m_entityPropertiesDialog)
  {
    delete m_entityPropertiesDialog.data();
    m_entityPropertiesDialog = nullptr;
  }

  // Close/destroy any free-floating (parentless) TextureDoc windows attached to this
  // document BEFORE releasing m_document and m_hotspotLibraryController.
  auto textureDocWindows = std::vector<QPointer<TextureDocWindow>>{};
  for (auto* win :
       HotspotEditorRegistry::instance().textureDocWindowsForDocument(m_document.get()))
  {
    textureDocWindows.emplace_back(win);
  }
  for (const auto& win : textureDocWindows)
  {
    if (win)
    {
      delete win.data();
    }
  }

  auto entityEditorWindows = std::vector<QPointer<EntityEditorWindow>>{};
  for (auto* win :
       EntityEditorRegistry::instance().windowsForDocument(m_document.get()))
  {
    entityEditorWindows.emplace_back(win);
  }
  for (const auto& win : entityEditorWindows)
  {
    if (win)
    {
      delete win.data();
    }
  }

  auto mtrFileEditors = std::vector<QPointer<MtrFileEditor>>{};
  for (auto* editor : MtrFileEditor::editorsForDocument(m_document.get()))
  {
    mtrFileEditors.emplace_back(editor);
  }
  for (const auto& editor : mtrFileEditors)
  {
    if (editor)
    {
      delete editor.data();
    }
  }

  // Deleting satellite windows with QOpenGLWidgets clears the current GL context;
  // make this window's RenderView current again before deleting children.
  if (renderView)
  {
    renderView->makeCurrent();
  }

  // Destroy the children first because they might still access document resources.
  // The children must be deleted in reverse order! Not the tab bars of the dock tab
  // groups, though: the main window's layout refers to them until it is deleted and shows
  // them whenever a child that it lays out is removed or one of their geometry animations
  // ends, which deleting a tab bar does to its own, so deleting them here would leave it
  // with dangling tab bars. QWidget's destructor deletes them after the layout.
  auto children = this->children();
  children.removeIf(
    [](const auto* child) { return qobject_cast<const QTabBar*>(child) != nullptr; });
  qDeleteAll(std::rbegin(children), std::rend(children));

  // let's trigger a final autosave before releasing the document; a prefab editor makes
  // no backups (H-PF3-3)
  if (!m_prefabEditor)
  {
    m_document->triggerAutosave();
  }
  (void)m_document->map().waitForPendingSaves();
  m_document.reset();

  // FIXME: m_contextManager is deleted via smart pointer; it may release openGL resources
  // in its destructor
}

void MapWindow::saveWindowState()
{
  saveWidgetGeometry(this);
  saveWidgetState(this);

  // the saved state knows every dock, so the next restore arranges none of them
  QSettings{}.setValue(widgetSettingsPath(this, DockLayoutVersionKey), DockLayoutVersion);
}

bool MapWindow::isPrefabEditor() const
{
  return m_prefabEditor;
}

void MapWindow::positionOnScreen(QWidget* reference)
{
  restoreWidgetGeometry(this);
  restoreWindowState();
  if (reference)
  {
    const auto offset = QApplication::style()->pixelMetric(QStyle::PM_TitleBarHeight);
    move(reference->pos() + QPoint(offset, offset));
  }
  clampToAvailableScreenGeometry();
  if (!isMaximized() && !isFullScreen() && !isMinimized())
  {
    m_lastNormalSize = size();
  }
}

const MapDocument& MapWindow::document() const
{
  return *m_document;
}

MapDocument& MapWindow::document()
{
  return KDL_CONST_OVERLOAD(document());
}

const MapViewToolBox& MapWindow::toolBox() const
{
  return m_mapView->toolBox();
}

MapViewToolBox& MapWindow::toolBox()
{
  return KDL_CONST_OVERLOAD(toolBox());
}

Logger& MapWindow::logger() const
{
  return *m_console;
}

QAction* MapWindow::findAction(const std::filesystem::path& path)
{
  const auto& actionManager = m_appController.actionManager();
  auto& actionsMap = actionManager.actionsMap();
  if (const auto iAction = actionsMap.find(path); iAction != std::end(actionsMap))
  {
    const auto& action = iAction->second;
    if (const auto iQAction = m_actionMap.find(&action);
        iQAction != std::end(m_actionMap))
    {
      return iQAction->second;
    }
  }
  return nullptr;
}

void MapWindow::updateTitle()
{
  if (m_asyncLoadPath)
  {
    setWindowModified(false);
    setWindowTitle(
      tr("Loading %1... - TrenchBroom").arg(pathAsQString(m_asyncLoadPath->filename())));
    setWindowFilePath(pathAsQPath(*m_asyncLoadPath));
    return;
  }

  const auto& map = m_document->map();
  setWindowModified(map.modified());
  setWindowTitle(
    m_prefabEditor ? tr("%1[*] [Prefab] - TrenchBroom").arg(pathAsQString(map.filename()))
                   : tr("%1[*] - TrenchBroom").arg(pathAsQString(map.filename())));
  setWindowFilePath(pathAsQPath(map.path()));
}

void MapWindow::updateTitleDelayed()
{
  m_updateTitleSignalDelayer->queueSignal();
}

void MapWindow::createMenus()
{
  auto createMenuResult = populateMenuBar(
    m_appController.actionManager(), *menuBar(), m_actionMap, [&](const Action& action) {
      auto context = ActionExecutionContext{m_appController, this, currentMapViewBase()};
      action.execute(context);
    });

  m_recentDocumentsMenu = createMenuResult.recentDocumentsMenu;
  m_undoAction = createMenuResult.undoAction;
  m_redoAction = createMenuResult.redoAction;
  m_rerunAction = createMenuResult.rerunAction;

  // The toggle actions belong to the docks and are not in m_actionMap, so
  // updateActionState leaves them alone; each dock keeps its own action checked.
  contract_assert(createMenuResult.sidebarMenu != nullptr);
  // in the order of the tool sidebar's buttons, so that both list the panels alike
  auto toggleActions =
    m_sidebarManager->docks()
    | std::views::transform([](const auto* dock) { return dock->toggleViewAction(); })
    | kdl::ranges::to<std::vector>();
  std::ranges::stable_sort(toggleActions, [](const auto* lhs, const auto* rhs) {
    return toolSidebarEntryLess(*lhs, *rhs);
  });
  for (auto* toggleAction : toggleActions)
  {
    createMenuResult.sidebarMenu->addAction(toggleAction);
  }

  addRecentDocumentsMenu();
  refreshShortcutPrefPaths();
}

void MapWindow::refreshShortcutPrefPaths()
{
  m_shortcutPrefPaths.clear();
  for (const auto& [tbAction, qtAction] : m_actionMap)
  {
    unused(qtAction);
    m_shortcutPrefPaths.insert(tbAction->preference().path);
  }
}

void MapWindow::updateShortcuts()
{
  for (auto [tbAction, qtAction] : m_actionMap)
  {
    updateActionKeySequence(*qtAction, *tbAction);
  }
}

void MapWindow::updateActionState()
{
  const bool loading = isLoadingDocument();
  if (m_gridChoice)
  {
    m_gridChoice->setEnabled(!loading);
  }
  if (m_toolBar)
  {
    m_toolBar->setEnabled(!loading);
  }
  if (m_toolSidebar)
  {
    m_toolSidebar->setEnabled(!loading);
  }
  if (m_sidebarManager)
  {
    for (auto* dock : m_sidebarManager->docks())
    {
      dock->setEnabled(!loading);
    }
  }
  if (m_sculptPaintDock)
  {
    m_sculptPaintDock->setEnabled(!loading);
  }
  if (m_geometryToolsDock)
  {
    m_geometryToolsDock->setEnabled(!loading);
  }
  if (m_brushToolDock)
  {
    m_brushToolDock->setEnabled(!loading);
  }
  if (m_patchToolDock)
  {
    m_patchToolDock->setEnabled(!loading);
  }
  if (m_quickCompileDialog)
  {
    m_quickCompileDialog->setEnabled(!loading);
  }
  if (m_compilationDialog)
  {
    m_compilationDialog->setEnabled(!loading);
  }

  auto context = ActionExecutionContext{m_appController, this, currentMapViewBase()};
  for (auto [tAction, qAction] : m_actionMap)
  {
    if (qAction == m_undoAction || qAction == m_redoAction)
    {
      // These are handled specially for performance reasons.
      continue;
    }
    if (loading)
    {
      qAction->setEnabled(false);
      continue;
    }
    qAction->setEnabled(tAction->enabled(context));
    if (qAction->isCheckable())
    {
      qAction->setChecked(tAction->checked(context));
    }
  }
}

void MapWindow::updateActionStateDelayed()
{
  m_updateActionStateSignalDelayer->queueSignal();
}

void MapWindow::updateUndoRedoActions()
{
  if (isLoadingDocument())
  {
    if (m_undoAction)
    {
      m_undoAction->setText("Undo");
      m_undoAction->setEnabled(false);
    }
    if (m_redoAction)
    {
      m_redoAction->setText("Redo");
      m_redoAction->setEnabled(false);
    }
    return;
  }

  const auto& map = m_document->map();
  if (m_undoAction)
  {
    const auto* toolUndoName =
      m_mapView ? m_mapView->toolBox().toolUndoCommandName() : nullptr;
    if (const auto* undoCommandName = toolUndoName ? toolUndoName : map.undoCommandName())
    {
      const auto text = "Undo " + *undoCommandName;
      m_undoAction->setText(QString::fromStdString(text));
      m_undoAction->setEnabled(true);
    }
    else
    {
      m_undoAction->setText("Undo");
      m_undoAction->setEnabled(false);
    }
  }
  if (m_redoAction)
  {
    const auto* toolRedoName = (m_mapView && !m_mapView->toolBox().dragging())
                                 ? m_mapView->toolBox().toolRedoCommandName()
                                 : nullptr;
    if (const auto* redoCommandName = toolRedoName ? toolRedoName : map.redoCommandName())
    {
      const auto text = "Redo " + *redoCommandName;
      m_redoAction->setText(QString::fromStdString(text));
      m_redoAction->setEnabled(true);
    }
    else
    {
      m_redoAction->setText("Redo");
      m_redoAction->setEnabled(false);
    }
  }
}

void MapWindow::addRecentDocumentsMenu()
{
  m_appController.recentDocuments().addMenu(*m_recentDocumentsMenu);
}

void MapWindow::removeRecentDocumentsMenu()
{
  m_appController.recentDocuments().removeMenu(*m_recentDocumentsMenu);
}

void MapWindow::updateRecentDocumentsMenu()
{
  const auto& map = m_document->map();
  const auto path = map.path();
  // a prefab is not a recent map: opened from the list, it would replace a map window's
  // document (H-PF3-4)
  if (path.is_absolute() && !m_prefabEditor)
  {
    m_appController.recentDocuments().updatePath(path);
  }
}

void MapWindow::connectObservers()
{
  auto& prefs = PreferenceManager::instance();
  m_notifierConnection +=
    prefs.preferenceDidChangeNotifier.connect(this, &MapWindow::preferenceDidChange);

  auto& resourceManager = m_appController.glManager().resourceManager();
  m_notifierConnection += resourceManager.resourcesWereProcessedNotifier.connect(
    this, &MapWindow::resourcesWereProcessed);

  m_notifierConnection +=
    m_document->documentWasLoadedNotifier.connect(this, &MapWindow::documentWasLoaded);
  m_notifierConnection +=
    m_document->documentWasSavedNotifier.connect(this, &MapWindow::documentWasSaved);
  m_notifierConnection +=
    m_document->documentSaveFailedNotifier.connect(this, &MapWindow::documentSaveFailed);
  m_notifierConnection += m_document->nudgeCommandDidFinishNotifier.connect(
    this, &MapWindow::nudgeCommandDidFinish);

  m_notifierConnection +=
    m_document->pointFileWasLoadedNotifier.connect(this, &MapWindow::pointFileDidChange);
  m_notifierConnection += m_document->pointFileWasUnloadedNotifier.connect(
    this, &MapWindow::pointFileDidChange);
  m_notifierConnection += m_document->portalFileWasLoadedNotifier.connect(
    this, &MapWindow::portalFileDidChange);
  m_notifierConnection += m_document->portalFileWasUnloadedNotifier.connect(
    this, &MapWindow::portalFileDidChange);

  m_notifierConnection += m_document->modificationStateDidChangeNotifier.connect(
    this, &MapWindow::mapModificationStateDidChange);
  m_notifierConnection +=
    m_document->selectionDidChangeNotifier.connect(this, &MapWindow::selectionDidChange);
  m_notifierConnection += m_document->dragPreviewDidChangeNotifier.connect(
    this, &MapWindow::dragPreviewDidChange);
  m_notifierConnection +=
    m_document->busyStateDidChangeNotifier.connect(this, &MapWindow::busyStateDidChange);
  m_notifierConnection +=
    m_document->nodesWereAddedNotifier.connect(this, &MapWindow::nodesWereAdded);
  m_notifierConnection += m_document->nodesWillBeRemovedNotifier.connect(
    this, &MapWindow::nodesWillBeRemoved);
  m_notifierConnection +=
    m_document->nodesWereRemovedNotifier.connect(this, &MapWindow::nodesWereRemoved);
  m_notifierConnection +=
    m_document->nodesDidChangeNotifier.connect(this, &MapWindow::nodesDidChange);
  m_notifierConnection += m_document->currentLayerDidChangeNotifier.connect(
    this, &MapWindow::currentLayerDidChange);
  m_notifierConnection +=
    m_document->groupWasOpenedNotifier.connect(this, &MapWindow::groupWasOpened);
  m_notifierConnection +=
    m_document->groupWasClosedNotifier.connect(this, &MapWindow::groupWasClosed);
  m_notifierConnection += m_document->nodeVisibilityDidChangeNotifier.connect(
    this, &MapWindow::nodeVisibilityDidChange);
  m_notifierConnection += m_document->editorContextDidChangeNotifier.connect(
    this, &MapWindow::editorContextDidChange);
  m_notifierConnection += m_document->triggerVisualEffectNotifier.connect(
    this, &MapWindow::triggerVisualEffect);

  m_notifierConnection +=
    m_document->transactionDoneNotifier.connect(this, &MapWindow::transactionDone);
  m_notifierConnection +=
    m_document->transactionUndoneNotifier.connect(this, &MapWindow::transactionUndone);

  m_notifierConnection +=
    m_document->gridDidChangeNotifier.connect(this, &MapWindow::gridDidChange);

  m_notifierConnection +=
    m_mapView->toolBox().toolActivatedNotifier.connect(this, &MapWindow::toolActivated);
  // the first click after a pick button is already a pick
  const auto pickModeDidChange = [this](const bool on) {
    if (on)
    {
      m_mapView->activateAndFocus();
    }
  };
  m_notifierConnection +=
    m_document->aasEdgePickModeDidChangeNotifier.connect(pickModeDidChange);
  m_notifierConnection +=
    m_document->aasAreaPickModeDidChangeNotifier.connect(pickModeDidChange);
  m_notifierConnection += m_mapView->toolBox().toolDeactivatedNotifier.connect(
    this, &MapWindow::toolDeactivated);
  m_notifierConnection += m_mapView->toolBox().toolHandleSelectionChangedNotifier.connect(
    this, &MapWindow::toolHandleSelectionChanged);
  m_notifierConnection += m_mapView->toolBox().dragDidEndNotifier.connect([this]() {
    updateActionStateDelayed();
    updateUndoRedoActions();
  });
  m_notifierConnection += m_mapView->toolBox().defaultToolModeDidChangeNotifier.connect(
    [this](const DefaultToolMode) {
      updateDefaultToolAction();
      updateActionStateDelayed();
    });
  m_notifierConnection +=
    m_mapView->toolBox().marqueeSelectTool().encloseModeDidChangeNotifier.connect(
      [this](const bool) { updateActionStateDelayed(); });
  m_notifierConnection +=
    m_mapView->toolBox().assembleBrushTool().undoStateDidChangeNotifier.connect(
      [this]() { updateUndoRedoActions(); });
  m_notifierConnection +=
    m_mapView->toolBox().assemblePatchTool().undoStateDidChangeNotifier.connect(
      [this]() { updateUndoRedoActions(); });
  m_notifierConnection +=
    m_mapView->toolBox().curveShapeTool().undoStateDidChangeNotifier.connect(
      [this]() { updateUndoRedoActions(); });
  m_notifierConnection +=
    m_mapView->toolBox().clipTool().undoStateDidChangeNotifier.connect([this]() {
      updateUndoRedoActions();
      updateActionStateDelayed();
    });
  m_notifierConnection +=
    m_mapView->toolBox().clipTool().volumeDidChangeNotifier.connect(
      [this]() { updateActionStateDelayed(); });
}

void MapWindow::bindMapSaveCallback()
{
  m_document->map().setOnSaveCompletedCallback([self = QPointer<MapWindow>{this}]() {
    if (self)
    {
      QMetaObject::invokeMethod(self, "processCompletedSaves", Qt::QueuedConnection);
    }
  });
}

void MapWindow::processCompletedSaves()
{
  if (m_document)
  {
    m_document->map().processCompletedSaves();
  }
}

void MapWindow::documentWasLoaded()
{
  bindMapSaveCallback();
  m_cachedHiddenCounts = std::nullopt;
  updateTitle();
  updateActionState();
  updateUndoRedoActions();
  updateToolBarWidgets();
  updateRecentDocumentsMenu();
  loadLastCompilationProfileName();
  if (m_compilationDialog)
  {
    m_compilationDialog->stopCompilation();
    m_compilationDialog->saveProfile();
    m_compilationDialog->close();
    m_compilationDialog->deleteLater();
    m_compilationDialog = nullptr;
  }
  if (m_quickCompileDialog)
  {
    m_quickCompileDialog->reloadForDocument();
  }
}

void MapWindow::documentWasSaved()
{
  updateTitle();
  updateActionState();
  updateUndoRedoActions();
  updateRecentDocumentsMenu();

  if (m_prefabEditor)
  {
    // R1-pf3-10: grabbing the 3D view paints it, which processes the input recorded
    // since its last paint, so it is not done while the save notifies its observers
    m_pendingPrefabSavePath = m_document->map().path();
    QTimer::singleShot(0, this, [this]() { finishPrefabSave(); });
  }
}

void MapWindow::documentSaveFailed(const std::filesystem::path& path, const Error& error)
{
  updateTitle();
  QMetaObject::invokeMethod(
    this,
    [self = QPointer<MapWindow>{this}, path, msg = error.msg]() {
      if (self)
      {
        QMessageBox::critical(
          self,
          "",
          QString::fromStdString(fmt::format("Error while saving {}: {}", path, msg)),
          QMessageBox::Ok);
      }
    },
    Qt::QueuedConnection);
}

void MapWindow::nudgeCommandDidFinish(const std::chrono::milliseconds elapsed)
{
  if (elapsed >= std::chrono::milliseconds{30})
  {
    m_dropAutoRepeatKeys = true;
    QTimer::singleShot(0, this, [this]() { m_dropAutoRepeatKeys = false; });
  }
}

void MapWindow::mapModificationStateDidChange()
{
  updateTitleDelayed();
}

void MapWindow::transactionDone(const std::string&, const bool, const bool)
{
  QTimer::singleShot(0, this, [this]() {
    // FIXME: Delaying this with QTimer::singleShot is a hack to work around the lack of
    // a notification that's called _after_ the CommandProcessor undo/redo stacks are
    // modified.
    //
    // The current transactionDoneNotifier is called after the transaction executes, but
    // before it's pushed onto the undo stack, but we need to read the undo stack in
    // updateUndoRedoActions(), so this QTimer::singleShot is needed for now.
    updateUndoRedoActions();
  });
}

void MapWindow::transactionUndone(const std::string&, const bool, const bool)
{
  QTimer::singleShot(0, this, [this]() {
    // FIXME: see MapWindow::transactionDone
    updateUndoRedoActions();
  });
}

void MapWindow::preferenceDidChange(const std::filesystem::path& path)
{
  if (path == Preferences::MapViewLayout.path)
  {
    m_mapView->switchToMapView(
      static_cast<MapViewLayout>(pref(Preferences::MapViewLayout)));
  }

  if (path == Preferences::TopToolbarLayout.path)
  {
    rebuildTopToolbarCustomActions();
  }

  if (path == Preferences::ShowLightVolumes.path)
  {
    // the View > Light Volumes actions are not exclusive; only this corrects their
    // check marks
    updateActionStateDelayed();
  }

  if (m_shortcutPrefPaths.empty() || m_shortcutPrefPaths.contains(path))
  {
    updateShortcuts();
  }
}

void MapWindow::resourcesWereProcessed(const std::vector<gl::ResourceId>&)
{
  updateActionStateDelayed();
}

void MapWindow::gridDidChange()
{
  updateActionStateDelayed();
  updateToolBarWidgets();
}

void MapWindow::toolActivated(Tool& tool)
{
  if (m_sculptPaintDock && &tool == &m_mapView->toolBox().sculptPaintTool())
  {
    if (m_sculptPaintDock->isFloating() && !m_sculptDockPositioned)
    {
      m_sculptDockPositioned = true;
      const auto topLeft =
        mapToGlobal(QPoint{std::max(16, width() - m_sculptPaintDock->sizeHint().width() - 32), 72});
      m_sculptPaintDock->move(topLeft);
    }
    m_sculptPaintDock->showFromTool();
    if (isVisible())
    {
      activateWindow();
    }
    m_mapView->activateAndFocus();
  }
  if (m_geometryToolsDock && isGeometryTool(m_mapView->toolBox(), &tool))
  {
    if (m_geometryToolsDock->isFloating() && !m_geometryDockPositioned)
    {
      m_geometryDockPositioned = true;
      const auto topLeft = mapToGlobal(QPoint{
        std::max(16, width() - m_geometryToolsDock->sizeHint().width() - 32), 72});
      m_geometryToolsDock->move(topLeft);
    }
    m_geometryToolsDock->showFromTool();
    if (isVisible())
    {
      activateWindow();
    }
    m_mapView->activateAndFocus();
  }
  else if (
    m_geometryToolsDock && m_geometryToolsDock->isVisible()
    && !m_geometryToolsDock->openedManuallyByUser())
  {
    auto& tb = m_mapView->toolBox();
    const bool isNonGeometryModalTool =
      &tool == &tb.assembleBrushTool() || &tool == &tb.assemblePatchTool()
      || &tool == &tb.curveShapeTool() || &tool == &tb.sculptPaintTool()
      || &tool == &tb.rotateTool()
      || &tool == &tb.scaleTool() || &tool == &tb.vertexTool()
      || &tool == &tb.edgeTool() || &tool == &tb.faceTool()
      || &tool == &tb.controlPointTool() || tb.modalExtrudeToolActive()
      || &tool == &tb.lightVolumeTool();
    if (isNonGeometryModalTool)
    {
      m_geometryToolsDock->hideFromTool();
    }
  }
  if (m_brushToolDock && isBrushDockTool(m_mapView->toolBox(), &tool))
  {
    if (m_brushToolDock->isFloating() && !m_brushDockPositioned)
    {
      m_brushDockPositioned = true;
      const auto topLeft =
        mapToGlobal(QPoint{std::max(16, width() - m_brushToolDock->sizeHint().width() - 32), 72});
      m_brushToolDock->move(topLeft);
    }
    m_brushToolDock->showManually();
    if (isVisible())
    {
      activateWindow();
    }
    m_mapView->activateAndFocus();
  }
  else if (
    m_brushToolDock && m_brushToolDock->isFloating() && m_brushToolDock->isVisible())
  {
    auto& tb = m_mapView->toolBox();
    const bool isCompetingFloatingDockTool =
      &tool == &tb.sculptPaintTool() || &tool == &tb.assemblePatchTool()
      || isGeometryTool(tb, &tool);
    if (isCompetingFloatingDockTool)
    {
      m_brushToolDock->hideFromTool();
    }
  }
  if (m_patchToolDock && &tool == &m_mapView->toolBox().assemblePatchTool())
  {
    if (m_patchToolDock->isFloating() && !m_patchDockPositioned)
    {
      m_patchDockPositioned = true;
      const auto topLeft =
        mapToGlobal(QPoint{std::max(16, width() - m_patchToolDock->sizeHint().width() - 32), 72});
      m_patchToolDock->move(topLeft);
    }
    m_patchToolDock->showFromTool();
    if (isVisible())
    {
      activateWindow();
    }
    m_mapView->activateAndFocus();
  }
  updateActionStateDelayed();
  updateUndoRedoActions();
}

void MapWindow::toolDeactivated(Tool& tool)
{
  if (
    m_sculptPaintDock && &tool == &m_mapView->toolBox().sculptPaintTool()
    && !m_sculptPaintDock->openedManuallyByUser())
  {
    m_sculptPaintDock->hideFromTool();
  }
  if (
    m_geometryToolsDock && isGeometryTool(m_mapView->toolBox(), &tool)
    && !isGeometryTool(m_mapView->toolBox(), m_mapView->toolBox().activatingTool())
    && !m_geometryToolsDock->openedManuallyByUser())
  {
    m_geometryToolsDock->hideFromTool();
  }
  if (
    m_patchToolDock && &tool == &m_mapView->toolBox().assemblePatchTool()
    && !m_patchToolDock->openedManuallyByUser())
  {
    m_patchToolDock->hideFromTool();
  }
  updateActionStateDelayed();
  updateUndoRedoActions();
}

void MapWindow::toolHandleSelectionChanged(Tool&)
{
  updateActionStateDelayed();
}

void MapWindow::selectionDidChange(const mdl::SelectionChange&)
{
  if (m_document->map().editorContext().hasGlobalVisibilityFilter())
  {
    m_cachedHiddenCounts = std::nullopt;
  }
  updateActionStateDelayed();
  updateStatusBarDelayed();
}

void MapWindow::dragPreviewDidChange()
{
  updateStatusBar();
}

void MapWindow::busyStateDidChange(const bool busy)
{
  if (busy)
  {
    ++m_busyCursorDepth;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    if (!isProgressVisible())
    {
      beginProgress(tr("Working..."), false);
      m_busyOwnsProgress = true;
      if (statusBar())
      {
        statusBar()->repaint();
      }
    }
  }
  else if (m_busyCursorDepth > 0u)
  {
    --m_busyCursorDepth;
    QApplication::restoreOverrideCursor();
    if (m_busyCursorDepth == 0u && m_busyOwnsProgress)
    {
      endProgress();
    }
  }
}

void MapWindow::nodesWereAdded(const std::vector<mdl::Node*>& nodes)
{
  if (!m_cachedHiddenCounts)
  {
    return;
  }
  const auto& editorContext = m_document->map().editorContext();
  mdl::Node::visitAll(
    nodes,
    kdl::overload(
      [](auto&& thisLambda, const mdl::WorldNode& worldNode) {
        worldNode.visitChildren(thisLambda);
      },
      [](auto&& thisLambda, const mdl::LayerNode& layerNode) {
        layerNode.visitChildren(thisLambda);
      },
      [&](auto&& thisLambda, const mdl::GroupNode& groupNode) {
        if (!editorContext.visible(groupNode))
        {
          ++m_cachedHiddenCounts->groups;
        }
        groupNode.visitChildren(thisLambda);
      },
      [&](auto&& thisLambda, const mdl::EntityNode& entityNode) {
        if (!editorContext.visible(entityNode))
        {
          ++m_cachedHiddenCounts->entities;
        }
        entityNode.visitChildren(thisLambda);
      },
      [&](const mdl::BrushNode& brushNode) {
        if (!editorContext.visible(brushNode))
        {
          ++m_cachedHiddenCounts->brushes;
        }
      },
      [&](const mdl::PatchNode& patchNode) {
        if (!editorContext.visible(patchNode))
        {
          ++m_cachedHiddenCounts->patches;
        }
      }));
}

void MapWindow::nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes)
{
  if (!m_cachedHiddenCounts)
  {
    return;
  }
  const auto dec = [](size_t& count) {
    if (count > 0u)
    {
      --count;
    }
  };
  const auto& editorContext = m_document->map().editorContext();
  mdl::Node::visitAll(
    nodes,
    kdl::overload(
      [](auto&& thisLambda, const mdl::WorldNode& worldNode) {
        worldNode.visitChildren(thisLambda);
      },
      [](auto&& thisLambda, const mdl::LayerNode& layerNode) {
        layerNode.visitChildren(thisLambda);
      },
      [&](auto&& thisLambda, const mdl::GroupNode& groupNode) {
        if (!editorContext.visible(groupNode))
        {
          dec(m_cachedHiddenCounts->groups);
        }
        groupNode.visitChildren(thisLambda);
      },
      [&](auto&& thisLambda, const mdl::EntityNode& entityNode) {
        if (!editorContext.visible(entityNode))
        {
          dec(m_cachedHiddenCounts->entities);
        }
        entityNode.visitChildren(thisLambda);
      },
      [&](const mdl::BrushNode& brushNode) {
        if (!editorContext.visible(brushNode))
        {
          dec(m_cachedHiddenCounts->brushes);
        }
      },
      [&](const mdl::PatchNode& patchNode) {
        if (!editorContext.visible(patchNode))
        {
          dec(m_cachedHiddenCounts->patches);
        }
      }));
}

void MapWindow::nodesWereRemoved(const std::vector<mdl::Node*>&) {}

void MapWindow::nodesDidChange(const std::vector<mdl::Node*>&)
{
  const auto& map = m_document->map();
  if (
    map.editorContext().hasGlobalVisibilityFilter()
    && map.lastNodesChangeAffectedVisibilityFilters())
  {
    m_cachedHiddenCounts = std::nullopt;
  }
}

void MapWindow::currentLayerDidChange()
{
  updateStatusBarDelayed();
}

void MapWindow::groupWasOpened()
{
  updateStatusBarDelayed();
}

void MapWindow::groupWasClosed()
{
  updateStatusBarDelayed();
}

void MapWindow::nodeVisibilityDidChange(const std::vector<mdl::Node*>&)
{
  m_cachedHiddenCounts = std::nullopt;
  updateStatusBarDelayed();
}

void MapWindow::editorContextDidChange()
{
  // e.g. changing the view filters may cause the number of hidden brushes/entities to
  // change
  m_cachedHiddenCounts = std::nullopt;
  updateStatusBarDelayed();
}

void MapWindow::triggerVisualEffect(const mdl::VisualEffect visualEffect)
{
  switch (visualEffect)
  {
  case mdl::VisualEffect::FlashSelection:
    m_mapView->flashSelection();
    break;
  }
}

void MapWindow::pointFileDidChange()
{
  updateActionStateDelayed();
}

void MapWindow::portalFileDidChange()
{
  updateActionStateDelayed();
}

void MapWindow::focusChange(QWidget* /* oldFocus */, QWidget* newFocus)
{
  if (auto* newMapView = dynamic_cast<MapViewBase*>(newFocus))
  {
    m_currentMapView = newMapView;
  }

  updateActionState();
  updateUndoRedoActions();
}

MapViewBase* MapWindow::currentMapViewBase()
{
  if (!m_currentMapView)
  {
    // This happens when the current map view is deleted (e.g. 4-pane to 1-pane layout)
    m_currentMapView = m_mapView->firstMapViewBase();

    // SwitchableMapViewContainer should have constructed a MapViewBase
    contract_assert(m_currentMapView != nullptr);
  }
  return m_currentMapView;
}

QMenu* MapWindow::createPopupMenu()
{
  auto* menu = QMainWindow::createPopupMenu();
  if (menu)
  {
    // Qt lists the docks in the order they were created, then a separator and the
    // toolbars; list the docks in the order of the tool sidebar and View > Sidebar
    const auto actions = menu->actions();
    const auto iSeparator = std::ranges::find_if(
      actions, [](const auto* action) { return action->isSeparator(); });
    if (iSeparator != actions.end())
    {
      auto dockActions = std::vector<QAction*>{};
      dockActions.reserve(static_cast<size_t>(std::distance(actions.begin(), iSeparator)));
      auto* sculptAction =
        m_sculptPaintDock ? m_sculptPaintDock->toggleViewAction() : nullptr;
      auto* geometryAction =
        m_geometryToolsDock ? m_geometryToolsDock->toggleViewAction() : nullptr;
      auto* brushAction =
        m_brushToolDock ? m_brushToolDock->toggleViewAction() : nullptr;
      auto* patchAction =
        m_patchToolDock ? m_patchToolDock->toggleViewAction() : nullptr;
      for (auto it = actions.begin(); it != iSeparator; ++it)
      {
        menu->removeAction(*it);
        if (*it != sculptAction && *it != geometryAction && *it != brushAction
            && *it != patchAction)
        {
          dockActions.push_back(*it);
        }
      }
      std::ranges::stable_sort(dockActions, [](const auto* lhs, const auto* rhs) {
        return toolSidebarEntryLess(*lhs, *rhs);
      });
      menu->insertActions(
        *iSeparator, QList<QAction*>(dockActions.begin(), dockActions.end()));
    }
  }
  return menu;
}

void MapWindow::dragEnterEvent(QDragEnterEvent* event)
{
  if (event->mimeData()->hasUrls())
  {
    const auto urls = event->mimeData()->urls();
    const bool hasAnyImage =
      !urls.empty() && std::ranges::any_of(urls, [](const auto& url) {
        return url.isLocalFile()
               && MaterialAssemblerWidget::isSupportedMaterialImagePath(
                 pathFromQString(url.toLocalFile()));
      });
    if (hasAnyImage)
    {
      event->acceptProposedAction();
      return;
    }
  }

  const auto& map = m_document->map();
  if (
    map.gameInfo().gameConfig.materialConfig.property && event->mimeData()->hasUrls()
    && std::ranges::all_of(event->mimeData()->urls(), [](const auto& url) {
         if (!url.isLocalFile())
         {
           return false;
         }

         const auto fileInfo = QFileInfo{url.toLocalFile()};
         return fileInfo.isFile() && fileInfo.fileName().toLower().endsWith(".wad");
       }))
  {
    event->accept();
  }
}

void MapWindow::dropEvent(QDropEvent* event)
{
  const auto urls = event->mimeData()->urls();
  if (urls.empty())
  {
    return;
  }

  auto imagePaths = std::vector<std::filesystem::path>{};
  for (const auto& url : urls)
  {
    if (url.isLocalFile())
    {
      const auto path = pathFromQString(url.toLocalFile());
      if (MaterialAssemblerWidget::isSupportedMaterialImagePath(path))
      {
        imagePaths.push_back(path);
      }
    }
  }
  if (!imagePaths.empty())
  {
    event->acceptProposedAction();
    QTimer::singleShot(
      0,
      this,
      [self = QPointer<MapWindow>{this}, paths = std::move(imagePaths)]() {
        if (self)
        {
          self->importDroppedMaterialImages(paths);
        }
      });
    return;
  }

  auto pathQStrs = QStringList{};
  pathQStrs.reserve(urls.size());
  for (const auto& url : urls)
  {
    pathQStrs.push_back(url.toLocalFile());
  }

  if (addWadPaths(pathQStrs, m_document->map(), this))
  {
    event->acceptProposedAction();
  }
}

bool MapWindow::event(QEvent* event)
{
  const auto result = QMainWindow::event(event);
  if (event && event->type() == QEvent::LayoutRequest)
  {
    if (
      !m_clampingGeometry && !m_userSizingWindow && !isMaximized() && !isFullScreen()
      && !isMinimized() && m_pendingDockCloseClamp)
    {
      clampToAvailableScreenGeometry(m_dockCloseSizeCap);
    }
    scheduleTopToolbarViewportAlignment();
  }
  return result;
}

bool MapWindow::nativeEvent(
  const QByteArray& eventType, void* message, qintptr* result)
{
#ifdef Q_OS_WIN
  if (
    message != nullptr
    && (eventType == "windows_generic_MSG" || eventType == "windows_dispatcher_MSG"))
  {
    const auto* msg = static_cast<const MSG*>(message);
    if (msg->message == WM_ENTERSIZEMOVE)
    {
      m_userSizingWindow = true;
      m_pendingDockCloseClamp = false;
      m_dockCloseSizeCap = {};
      m_dockCloseClampSource.clear();
      if (m_dockCloseClampTimer)
      {
        m_dockCloseClampTimer->stop();
      }
    }
    else if (msg->message == WM_EXITSIZEMOVE)
    {
      m_userSizingWindow = false;
      if (isVisible() && !isMaximized() && !isFullScreen() && !isMinimized())
      {
        m_lastNormalSize = size();
      }
    }
  }
#else
  Q_UNUSED(eventType);
  Q_UNUSED(message);
  Q_UNUSED(result);
#endif
  return QMainWindow::nativeEvent(eventType, message, result);
}

void MapWindow::showEvent(QShowEvent* event)
{
  QMainWindow::showEvent(event);
  updateTopToolbarViewportAlignment();
  scheduleTopToolbarViewportAlignment();
  if (!m_initialShowClampDone)
  {
    m_initialShowClampDone = true;
    QTimer::singleShot(0, this, [self = QPointer<MapWindow>{this}]() {
      if (
        self && self->isVisible() && !self->isMaximized() && !self->isFullScreen()
        && !self->isMinimized())
      {
        self->clampToAvailableScreenGeometry();
        if (!self->m_pendingDockCloseClamp)
        {
          self->m_lastNormalSize = self->size();
        }
      }
      if (self && self->isVisible())
      {
        self->updateTopToolbarViewportAlignment();
      }
    });
  }
}

void MapWindow::resizeEvent(QResizeEvent* event)
{
  QMainWindow::resizeEvent(event);

  if (m_clampingGeometry)
  {
    scheduleTopToolbarViewportAlignment();
    return;
  }

#ifdef Q_OS_WIN
  const bool userDraggingResize = m_userSizingWindow;
#else
  const bool userDraggingResize =
    event && event->spontaneous() && QGuiApplication::mouseButtons() != Qt::NoButton;
#endif

  if (userDraggingResize)
  {
    m_pendingDockCloseClamp = false;
    m_dockCloseSizeCap = {};
    m_dockCloseClampSource.clear();
    if (m_dockCloseClampTimer)
    {
      m_dockCloseClampTimer->stop();
    }
  }

  if (
    !userDraggingResize && !isMaximized() && !isFullScreen() && !isMinimized()
    && m_pendingDockCloseClamp)
  {
    clampToAvailableScreenGeometry(m_dockCloseSizeCap);
  }

  if (
    !m_pendingDockCloseClamp && !isMaximized() && !isFullScreen() && !isMinimized()
    && (userDraggingResize || !windowOverflowsAvailableScreen()))
  {
    m_lastNormalSize = size();
  }

  scheduleTopToolbarViewportAlignment();
}

void MapWindow::changeEvent(QEvent*)
{
  if (m_mapView)
  {
    m_mapView->windowActivationStateChanged(isActiveWindow());
  }
}

void MapWindow::closeEvent(QCloseEvent* event)
{
  cancelAsyncLoad(false);
  cancelAsyncPaste();
  (void)m_document->map().waitForPendingSaves();

  if (!closeCompileDialog() || !closeQuickCompileDialog() || !confirmOrDiscardChanges())
  {
    event->ignore();
    return;
  }

  auto textureDocWindows = std::vector<QPointer<TextureDocWindow>>{};
  for (auto* win :
       HotspotEditorRegistry::instance().textureDocWindowsForDocument(m_document.get()))
  {
    textureDocWindows.emplace_back(win);
  }
  for (const auto& win : textureDocWindows)
  {
    if (win && !win->isClosing() && !win->close())
    {
      event->ignore();
      return;
    }
  }

  auto entityEditorWindows = std::vector<QPointer<EntityEditorWindow>>{};
  for (auto* win :
       EntityEditorRegistry::instance().windowsForDocument(m_document.get()))
  {
    entityEditorWindows.emplace_back(win);
  }
  for (const auto& win : entityEditorWindows)
  {
    if (win && !win->isClosing() && !win->close())
    {
      event->ignore();
      return;
    }
  }

  auto mtrFileEditors = std::vector<QPointer<MtrFileEditor>>{};
  for (auto* editor : MtrFileEditor::editorsForDocument(m_document.get()))
  {
    mtrFileEditors.emplace_back(editor);
  }
  for (const auto& editor : mtrFileEditors)
  {
    if (editor && !editor->isClosing() && !editor->close())
    {
      event->ignore();
      return;
    }
  }

  // R1-pf3-10: the thumbnail of a save that the close asked for, while the window is
  // still shown
  finishPrefabSave();

  disconnect(qApp, &QApplication::focusChanged, this, &MapWindow::focusChange);

  saveWindowState();

  m_appController.mapWindowManager().removeMapWindow(this);
  event->accept();
  // Don't call superclass implementation
}

template <typename F>
static void applyRecursively(QObject* object, const F& f)
{
  f(object);
  for (auto* child : object->children())
  {
    applyRecursively(child, f);
  }
}

bool MapWindow::eventFilter(QObject* target, QEvent* event)
{
  if (event->type() == QEvent::KeyPress)
  {
    m_lastInputTime = std::chrono::system_clock::now();
    auto* keyEvent = static_cast<QKeyEvent*>(event);
    if (m_document && m_document->isNudgeCommandRunning())
    {
      return true;
    }
    if (m_dropAutoRepeatKeys)
    {
      if (keyEvent->isAutoRepeat())
      {
        return true;
      }
      m_dropAutoRepeatKeys = false;
    }

    // Window-wide progressive Esc routing: never close widgets/docks/modeless windows;
    // progressively back out of tool operations / de-arm tools from anywhere in MapWindow.
    if (
      keyEvent->key() == Qt::Key_Escape && keyEvent->modifiers() == Qt::NoModifier
      && QApplication::activePopupWidget() == nullptr
      && QApplication::activeModalWidget() == nullptr)
    {
      auto* targetWidget = qobject_cast<QWidget*>(target);
      auto* targetWindow = targetWidget ? targetWidget->window() : nullptr;
      const bool inMapWindowOrDock =
        targetWindow == this || qobject_cast<QDockWidget*>(targetWindow) != nullptr;
      if (!inMapWindowOrDock)
      {
        return QMainWindow::eventFilter(target, event);
      }

      // Let inline item-view cell editors (e.g. EntityPropertyTable) cancel their own edit.
      bool inItemViewEditor = false;
      for (auto* w = targetWidget; w != nullptr; w = w->parentWidget())
      {
        if (auto* view = qobject_cast<QAbstractItemView*>(w))
        {
          if (targetWidget != view && targetWidget != view->viewport())
          {
            inItemViewEditor = true;
          }
          break;
        }
      }

      if (!inItemViewEditor && targetWidget != nullptr)
      {
        const bool isMapView = qobject_cast<MapViewBase*>(targetWidget) != nullptr;
        if (!isMapView)
        {
          const bool isTextOrSpin =
            qobject_cast<QLineEdit*>(targetWidget) != nullptr
            || qobject_cast<QAbstractSpinBox*>(targetWidget) != nullptr
            || qobject_cast<QPlainTextEdit*>(targetWidget) != nullptr
            || qobject_cast<QTextEdit*>(targetWidget) != nullptr;
          if (isTextOrSpin)
          {
            targetWidget->clearFocus();
            if (inMapWindowOrDock && m_mapView)
            {
              m_mapView->activateAndFocus();
            }
            keyEvent->accept();
            return true;
          }

          if (auto* mapView = currentMapViewBase())
          {
            mapView->cancel();
          }
          else if (m_mapView)
          {
            if (auto* firstView = m_mapView->firstMapViewBase())
            {
              firstView->cancel();
            }
          }
          keyEvent->accept();
          return true;
        }
      }
    }
  }
  else if (
    event->type() == QEvent::MouseButtonPress
    || event->type() == QEvent::MouseButtonRelease
    || event->type() == QEvent::MouseButtonDblClick || event->type() == QEvent::MouseMove
    || event->type() == QEvent::KeyRelease)
  {
    m_lastInputTime = std::chrono::system_clock::now();
  }
  else if (
    (target == m_mapView || target == m_toolBar.data())
    && (event->type() == QEvent::Move || event->type() == QEvent::Resize))
  {
    scheduleTopToolbarViewportAlignment();
  }
  else if (event->type() == QEvent::Hide)
  {
    if (
      auto* dock = qobject_cast<QDockWidget*>(target);
      dock && dock->parentWidget() == this && dock->isHidden() && !dock->isFloating()
      && isVisible() && !isMinimized() && !m_clampingGeometry)
    {
      onDockHidden(dock);
    }
  }
  else if (event->type() == QEvent::ChildAdded)
  {
    auto* childEvent = static_cast<QChildEvent*>(event);
    applyRecursively(
      childEvent->child(), [&](auto* object) { object->installEventFilter(this); });
  }
  else if (event->type() == QEvent::ChildRemoved)
  {
    auto* childEvent = static_cast<QChildEvent*>(event);
    applyRecursively(
      childEvent->child(), [&](auto* object) { object->removeEventFilter(this); });
  }
  return QMainWindow::eventFilter(target, event);
}

void MapWindow::triggerAutosave()
{
  using namespace std::chrono_literals;
  if (
    QGuiApplication::mouseButtons() == Qt::NoButton
    && std::chrono::system_clock::now() - m_lastInputTime > 2s)
  {
    m_document->triggerAutosave();
  }
}

// DebugPaletteWindow

DebugPaletteWindow::DebugPaletteWindow(QWidget* parent)
  : QDialog(parent)
{
  setWindowTitle(tr("Palette"));

  const auto roles = std::vector<std::pair<QPalette::ColorRole, QString>>{
    {QPalette::Window, "Window"},
    {QPalette::WindowText, "WindowText"},
    {QPalette::Base, "Base"},
    {QPalette::AlternateBase, "AlternateBase"},
    {QPalette::ToolTipBase, "ToolTipBase"},
    {QPalette::ToolTipText, "ToolTipText"},
    {QPalette::PlaceholderText, "PlaceholderText"},
    {QPalette::Text, "Text"},
    {QPalette::Button, "Button"},
    {QPalette::ButtonText, "ButtonText"},
    {QPalette::BrightText, "BrightText"},
    {QPalette::Light, "Light"},
    {QPalette::Midlight, "Midlight"},
    {QPalette::Dark, "Dark"},
    {QPalette::Mid, "Mid"},
    {QPalette::Shadow, "Shadow"},
    {QPalette::Highlight, "Highlight"},
    {QPalette::HighlightedText, "HighlightedText"}};

  const auto groups = std::vector<std::pair<QPalette::ColorGroup, QString>>{
    {QPalette::Disabled, "Disabled"},
    {QPalette::Active, "Active"},
    {QPalette::Inactive, "Inactive"}};

  auto verticalHeaderLabels = QStringList{};
  for (const auto& [role, roleLabel] : roles)
  {
    verticalHeaderLabels.append(roleLabel);
  }

  auto horizontalHeaderLabels = QStringList{};
  for (const auto& [group, groupLabel] : groups)
  {
    horizontalHeaderLabels.append(groupLabel);
  }

  auto* table = new QTableWidget{int(roles.size()), int(groups.size())};
  table->setHorizontalHeaderLabels(horizontalHeaderLabels);
  table->setVerticalHeaderLabels(verticalHeaderLabels);

  for (int x = 0; x < table->columnCount(); ++x)
  {
    for (int y = 0; y < table->rowCount(); ++y)
    {
      const auto role = roles.at(size_t(y)).first;
      const auto group = groups.at(size_t(x)).first;

      auto* button = new ColorButton{};
      table->setCellWidget(y, x, button);

      button->setColor(qApp->palette().color(group, role));

      connect(button, &ColorButton::colorChangedByUser, this, [=](const QColor& color) {
        auto palette = qApp->palette();
        palette.setColor(group, role, color);
        qApp->setPalette(palette);
      });
    }
  }

  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  layout->addWidget(table);
  setLayout(layout);
}

DebugPaletteWindow::~DebugPaletteWindow() = default;

void DebugPaletteWindow::keyPressEvent(QKeyEvent* event)
{
  if (event && (event->key() == Qt::Key_Escape || event->matches(QKeySequence::Cancel)))
  {
    event->accept();
    return;
  }
  QDialog::keyPressEvent(event);
}

} // namespace tb::ui
