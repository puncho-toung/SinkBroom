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

#include "ui/MapWindow.h"

#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QChildEvent>
#include <QClipboard>
#include <QComboBox>
#include <QDataStream>
#include <QDockWidget>
#include <QFileDialog>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QSaveFile>
#include <QScreen>
#include <QSettings>
#include <QStatusBar>
#include <QString>
#include <QStringList>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextEdit>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>
#include <QVariant>
#include <QtGlobal>

#include "base/PreferenceManager.h"
#include "base/SimpleParserStatus.h"
#include "gl/GlManager.h"
#include "gl/PerspectiveCamera.h"
#include "gl/ResourceManager.h"
#include "mdl/Autosaver.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceReader.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityNodeBase.h"
#include "mdl/EnvironmentConfig.h"
#include "mdl/ExportOptions.h"
#include "mdl/GameInfo.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Assets.h"
#include "mdl/Map_Brushes.h"
#include "mdl/Map_CopyPaste.h"
#include "mdl/Map_Entities.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Hotspots.h"
#include "mdl/Map_NodeVisibility.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Patches.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/NodeContents.h"
#include "mdl/NodeReader.h"
#include "mdl/PasteType.h"
#include "mdl/PatchNode.h"
#include "mdl/PrefabFile.h"
#include "mdl/PrefabLibrary.h"
#include "mdl/Transaction.h"
#include "mdl/UvWrap.h"
#include "mdl/VisualEffect.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "ui/Action.h"
#include "ui/ActionBuilder.h"
#include "ui/ActionExecutionContext.h"
#include "ui/AasPanel.h"
#include "ui/ActionManager.h"
#include "ui/AppController.h"
#include "ui/AssembleBrushTool.h"
#include "ui/AssemblePatchTool.h"
#include "ui/BooleanTool.h"
#include "ui/BrushToolPalette.h"
#include "ui/ChoosePathTypeDialog.h"
#include "ui/ClipTool.h"
#include "ui/ColorButton.h"
#include "ui/CompilationDialog.h"
#include "ui/Console.h"
#include "ui/ControlPointTool.h"
#include "ui/ExtrudeTool.h"
#include "ui/CrashReporter.h"
#include "ui/CreatePrefabTool.h"
#include "ui/CurveShapeTool.h"
#include "ui/EdgeTool.h"
#include "ui/EntityInspector.h"
#include "ui/EntityPropertiesDialog.h"
#include "ui/BendTool.h"
#include "ui/BevelTool.h"
#include "ui/FaceInspector.h"
#include "ui/FaceTool.h"
#include "ui/GeometryToolsPalette.h"
#include "ui/HotspotInspector.h"
#include "ui/HotspotEditorRegistry.h"
#include "ui/HotspotLibraryController.h"
#include "ui/MaterialAssemblerWidget.h"
#include "ui/TextureDocStartDialog.h"
#include "ui/TextureDocWindow.h"
#include "ui/ImageUtils.h"
#include "ui/ShearTool.h"
#include "ui/SweepTool.h"
#include "ui/TwistTool.h"
#include "ui/IssueBrowser.h"
#include "ui/LaunchGameEngineDialog.h"
#include "ui/LightVolumeTool.h"
#include "ui/MapDocument.h"
#include "ui/MapInspector.h"
#include "ui/MapView2D.h"
#include "ui/MapView3D.h"
#include "ui/MapViewBase.h"
#include "ui/MapViewToolBox.h"
#include "ui/MapWindowManager.h"
#include "ui/MarqueeSelectTool.h"
#include "ui/MtrFileEditor.h"
#include "ui/ObjExportDialog.h"
#include "ui/PatchCollision.h"
#include "ui/PatchToolPalette.h"
#include "ui/PrefabPanel.h"
#include "ui/QPathUtils.h"
#include "ui/QStringUtils.h"
#include "ui/QStyleUtils.h"
#include "ui/QVecUtils.h"
#include "ui/QuickCompileDialog.h"
#include "ui/RecentDocuments.h"
#include "ui/RenderView.h"
#include "ui/RotateTool.h"
#include "ui/ScaleTool.h"
#include "ui/ReplaceMaterialDialog.h"
#include "ui/SculptPaintPalette.h"
#include "ui/SculptPaintTool.h"
#include "ui/SidebarManager.h"
#include "ui/SidebarPanel.h"
#include "ui/SidebarPanels.h"
#include "ui/SignalDelayer.h"
#include "ui/SwitchableMapViewContainer.h"
#include "ui/TerrainPanel.h"
#include "ui/ToolSidebar.h"
#include "ui/ToolSidebarConfig.h"
#include "ui/VertexTool.h"
#include "ui/ViewUtils.h"
#include "ui/WadUtils.h"
#include "ui/WidgetState.h"
#include "update/Updater.h"

#ifdef TB_ENABLE_LIT_PREVIEW
#include "ui/LitPreviewPanel.h"
#endif

#include "kd/const_overload.h"
#include "kd/contracts.h"
#include "kd/invoke.h"
#include "kd/k.h"
#include "kd/overload.h"
#include "kd/path_utils.h"
#include "kd/ranges/to.h"
#include "kd/set_temp.h"
#include "kd/string_format.h"
#include "kd/string_utils.h"
#include "kd/vector_utils.h"

#include "vm/vec.h"
#include "vm/vec_io.h"

#include <fmt/format.h>
#include <fmt/std.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iterator>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>
#include <variant>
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

class ViewportAlignSpacer : public QWidget
{
private:
  int m_width = 0;

public:
  explicit ViewportAlignSpacer(QWidget* parent = nullptr)
    : QWidget{parent}
  {
    setObjectName("MapWindow_TopToolbarViewportSpacer");
    setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_TransparentForMouseEvents);
  }

  int spacerWidth() const { return m_width; }

  void setSpacerWidth(const int width)
  {
    const int clamped = std::max(0, width);
    if (clamped == m_width)
    {
      return;
    }
    m_width = clamped;
    updateGeometry();
  }

  QSize minimumSizeHint() const override { return QSize{0, 0}; }

  QSize sizeHint() const override { return QSize{m_width, 0}; }
};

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

void showModelessDialog(QDialog* dialog)
{
  // https://doc.qt.io/qt-5/qdialog.html#code-examples
  dialog->show();
  dialog->raise();
  dialog->activateWindow();
}

bool widgetOrChildHasFocus(const QWidget* widget)
{
  contract_pre(widget != nullptr);

  const auto* focusWidget = QApplication::focusWidget();
  return widget == focusWidget || widget->isAncestorOf(focusWidget);
}

QString lastCompilationProfileSettingsKey(const std::string& gameName)
{
  return QString::fromLatin1("Compilation/LastProfile/%1")
    .arg(QString::fromStdString(gameName));
}

/**
 * The version of the dock layout that saveWindowState writes next to the window state. A
 * saved state of an older version lacks docks that restoreWindowState then arranges once:
 * 1 = the Map, Entity and Face inspectors are docks; 2 = the Console and Issues panels
 * are docks.
 */
constexpr auto DockLayoutVersion = 2;

/**
 * The suffix of the dock layout version's settings key, beside the window's State.
 */
constexpr auto DockLayoutVersionKey = "DockLayoutVersion";

/**
 * The longer side of a prefab thumbnail at most: the prefab panel's cells show it at up
 * to 128 pixels, and this leaves room for a larger cell or a high-DPI screen.
 */
constexpr auto ThumbnailSize = 256;

/**
 * DD-38: the PNG text key and value that mark a thumbnail as the prefab editor's own,
 * which a later save may replace.
 */
const auto ThumbnailMarkerKey = QString{"Software"};
const auto ThumbnailMarkerValue = QString{"SinkBroom prefab editor"};

/**
 * The inspector panels in the order of their tabs.
 */
std::vector<QString> inspectorPanelIds()
{
  return {
    QString::fromLatin1(MapInspector::PanelId),
    QString::fromLatin1(EntityInspector::PanelId),
    QString::fromLatin1(FaceInspector::PanelId),
  };
}

/**
 * The panels of the old info panel in the order of their tabs.
 */
std::vector<QString> infoPanelIds()
{
  return {
    QString::fromLatin1(Console::PanelId),
    QString::fromLatin1(IssueBrowser::PanelId),
  };
}

QDockWidget* findSidebarDock(const SidebarManager& sidebarManager, const QString& panelId)
{
  // a dock is the parent of the panel it shows
  auto* panel = sidebarManager.panel(panelId);
  return panel ? qobject_cast<QDockWidget*>(panel->parentWidget()) : nullptr;
}

QDockWidget* sidebarDock(const SidebarManager& sidebarManager, const QString& panelId)
{
  auto* dock = findSidebarDock(sidebarManager, panelId);
  contract_assert(dock != nullptr);
  return dock;
}

/**
 * The page that a tab book of a layout saved before its pages were docks showed, read
 * from the given key: the inspector's (Map, Entity, Face) or the info panel's (Console,
 * Issues).
 */
QString oldTabBookPage(const QString& key, const std::vector<QString>& panelIds)
{
  // TabBook::saveState wrote the index of the current page as one int; the first page
  // when the key is absent or unreadable
  const auto state = QSettings{}.value(key).toByteArray();
  auto stream = QDataStream{state};
  auto page = 0;
  stream >> page;

  return stream.status() == QDataStream::Ok && page >= 0 && page < int(panelIds.size())
           ? panelIds[size_t(page)]
           : panelIds.front();
}

/**
 * Whether the inspector or the info panel of a layout saved before their pages were docks
 * was visible, read from the given key.
 */
bool oldPanelVisible(const QString& key)
{
  // Inspector::saveState and InfoPanel::saveState wrote whether the panel was visible as
  // one bool; visible when the key is absent or unreadable
  const auto state = QSettings{}.value(key).toByteArray();
  auto stream = QDataStream{state};
  auto visible = true;
  stream >> visible;
  return stream.status() != QDataStream::Ok || visible;
}

/**
 * R1-pf3-1: a prefab editor saves and restores its own geometry and layout under this
 * name, not under the map windows' "MapWindow".
 */
const auto PrefabEditorObjectName = QString{"PrefabEditorWindow"};

/**
 * The one node that the body of a prefab holds, in any layer, or nullptr if it holds
 * none or more than one.
 */
const mdl::Node* singleBodyNode(mdl::WorldNode& worldNode)
{
  auto bodyNodes = std::vector<const mdl::Node*>{};
  for (const auto* layerNode : worldNode.allLayers())
  {
    for (const auto* node : layerNode->children())
    {
      bodyNodes.push_back(node);
    }
  }
  return bodyNodes.size() == 1 ? bodyNodes.front() : nullptr;
}

class PasteBufferedLogger : public Logger
{
public:
  std::vector<std::pair<LogLevel, std::string>> messages;

private:
  void doLog(const LogLevel level, const std::string_view message) override
  {
    messages.emplace_back(level, std::string{message});
  }
};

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
  auto* renderView = m_mapView->findChild<RenderView*>();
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

void MapWindow::createGui()
{
  setWindowIconTB(this);
  setWindowTitle("TrenchBroom");

  m_mapView = new SwitchableMapViewContainer{m_appController, document()};
  m_currentMapView = m_mapView->firstMapViewBase();

  // SwitchableMapViewContainer should have constructed a MapViewBase
  contract_assert(m_currentMapView);

  // the map views fill the window between the docks; the console and the issue browser
  // under them are docks too
  m_mapView->setMinimumSize(100, 100);
  setCentralWidget(m_mapView);

  // Any dock can be dropped on another to tab them. With grouped dragging, a group's
  // title bar moves the whole group and a single tab is dragged out of its tab bar. Qt
  // wants the options set before the first dock is added.
  setDockOptions(
    QMainWindow::AnimatedDocks | QMainWindow::AllowTabbedDocks
    | QMainWindow::GroupedDragging);

  // the tab bar of a dock tab group sits at its top, as the old inspector's did
  setTabPosition(Qt::AllDockWidgetAreas, QTabWidget::North);

  // the side edges own the corners, so a group at a side spans the window's height as the
  // inspector did, and a group at the bottom sits under the map views only
  setCorner(Qt::TopLeftCorner, Qt::LeftDockWidgetArea);
  setCorner(Qt::BottomLeftCorner, Qt::LeftDockWidgetArea);
  setCorner(Qt::TopRightCorner, Qt::RightDockWidgetArea);
  setCorner(Qt::BottomRightCorner, Qt::RightDockWidgetArea);

  // The docks must exist before createMenus lists them in View > Sidebar and before the
  // window state that places them is restored.
  m_sidebarManager = new SidebarManager{*this};
  const auto sidebarContext = SidebarContext{
    m_appController,
    document(),
    m_mapView->toolBox(),
    m_mapView->cameraDidChangeNotifier};
  for (auto& panel : createSidebarPanels(sidebarContext))
  {
    auto* dock = m_sidebarManager->registerPanel(std::move(panel));
    connectDockGeometryGuard(dock);
  }
  connect(
    qobject_cast<TerrainPanel*>(m_sidebarManager->panel(TerrainPanel::PanelId)),
    &TerrainPanel::brushesCreated,
    this,
    &MapWindow::terrainCreated);
  if (auto* hotspotInspector = qobject_cast<HotspotInspector*>(
        m_sidebarManager->panel(HotspotInspector::PanelId)))
  {
    connect(
      hotspotInspector,
      &HotspotInspector::createHotspotRequested,
      this,
      &MapWindow::openTextureDoc);
    connect(
      hotspotInspector,
      &HotspotInspector::editHotspotSheetRequested,
      this,
      &MapWindow::openHotspotSheetInTextureDoc);
  }
#ifdef TB_ENABLE_LIT_PREVIEW
  // the view container notified its first camera before the panels existed
  m_mapView->cameraDidChangeNotifier(m_mapView->perspectiveCamera());
#endif

  // DD-28, DD-29: a prefab holds no placements of prefabs (RQ21), neither from its own
  // panel nor from a drag out of another window's panel
  if (m_prefabEditor)
  {
    auto* prefabPanel =
      qobject_cast<PrefabPanel*>(m_sidebarManager->panel(PrefabPanel::PanelId));
    contract_assert(prefabPanel != nullptr);
    prefabPanel->setPlacementEnabled(false);
    m_mapView->toolBox().createPrefabTool().setPlacementEnabled(false);

#ifdef TB_ENABLE_LIT_PREVIEW
    // no lit preview in a prefab editor
    auto* litPreviewPanel =
      qobject_cast<LitPreviewPanel*>(m_sidebarManager->panel(LitPreviewPanel::PanelId));
    contract_assert(litPreviewPanel != nullptr);
    litPreviewPanel->setPrefabEditor(true);
#endif
  }

  // the constructor makes the console the document's logger
  m_console = qobject_cast<Console*>(m_sidebarManager->panel(Console::PanelId));
  contract_assert(m_console != nullptr);

  // where the inspector and the info panel were, on their first pages; a restored window
  // state overrides this
  arrangeInspectorDocks(QString::fromLatin1(MapInspector::PanelId));
  arrangeInfoDocks(QString::fromLatin1(Console::PanelId));

  m_sculptPaintDock = new SculptPaintDockWidget{this};
  auto* sculptPalette =
    new SculptPaintPalette{document(), m_mapView->toolBox().sculptPaintTool(), m_sculptPaintDock};
  m_sculptPaintDock->setWidget(sculptPalette);
  addDockWidget(Qt::RightDockWidgetArea, m_sculptPaintDock);
  m_sculptPaintDock->setFloating(true);
  m_sculptPaintDock->hideFromTool();
  connect(
    sculptPalette,
    &SculptPaintPalette::requestMapViewFocus,
    this,
    [this]() {
      if (m_mapView && isVisible())
      {
        activateWindow();
        m_mapView->activateAndFocus();
      }
    });
  connect(
    m_sculptPaintDock,
    &SculptPaintDockWidget::closedByUser,
    this,
    [this]() {
      if (m_mapView && m_mapView->toolBox().dragging())
      {
        if (auto* view = currentMapViewBase())
        {
          view->cancel();
        }
        else if (auto* firstView = m_mapView->firstMapViewBase())
        {
          firstView->cancel();
        }
      }
      if (m_mapView && m_mapView->toolBox().sculptPaintToolActive())
      {
        m_mapView->toolBox().toggleSculptPaintTool();
      }
      if (m_mapView)
      {
        m_mapView->activateAndFocus();
      }
    });

  m_geometryToolsDock = new GeometryToolsDockWidget{this};
  auto* geometryPalette =
    new GeometryToolsPalette{document(), m_mapView->toolBox(), m_geometryToolsDock};
  m_geometryToolsDock->setWidget(geometryPalette);
  addDockWidget(Qt::RightDockWidgetArea, m_geometryToolsDock);
  m_geometryToolsDock->setFloating(true);
  m_geometryToolsDock->hideFromTool();
  connect(
    geometryPalette,
    &GeometryToolsPalette::requestMapViewFocus,
    this,
    [this]() {
      if (m_mapView && isVisible())
      {
        activateWindow();
        m_mapView->activateAndFocus();
      }
    });
  connect(
    m_geometryToolsDock,
    &GeometryToolsDockWidget::closedByUser,
    this,
    [this]() {
      if (m_mapView && m_mapView->toolBox().dragging())
      {
        if (auto* view = currentMapViewBase())
        {
          view->cancel();
        }
        else if (auto* firstView = m_mapView->firstMapViewBase())
        {
          firstView->cancel();
        }
      }
      if (m_mapView && m_mapView->toolBox().anyGeometryToolActive())
      {
        m_mapView->toolBox().deactivateGeometryTools();
      }
      if (m_mapView)
      {
        m_mapView->activateAndFocus();
      }
      updateActionStateDelayed();
    });

  m_brushToolDock = new BrushToolDockWidget{this};
  auto* brushPalette =
    new BrushToolPalette{document(), m_mapView->toolBox(), m_brushToolDock};
  m_brushToolDock->setWidget(brushPalette);
  addDockWidget(Qt::RightDockWidgetArea, m_brushToolDock);
  m_brushToolDock->setFloating(true);
  m_brushToolDock->hideFromTool();
  connect(
    brushPalette,
    &BrushToolPalette::requestMapViewFocus,
    this,
    [this]() {
      if (m_mapView && isVisible())
      {
        activateWindow();
        m_mapView->activateAndFocus();
      }
    });
  connect(
    m_brushToolDock,
    &BrushToolDockWidget::closedByUser,
    this,
    [this]() {
      if (m_mapView)
      {
        if (m_mapView->toolBox().dragging())
        {
          if (auto* view = currentMapViewBase())
          {
            view->cancel();
          }
          else if (auto* firstView = m_mapView->firstMapViewBase())
          {
            firstView->cancel();
          }
        }
        if (m_mapView->toolBox().assembleBrushToolActive())
        {
          m_mapView->toolBox().toggleAssembleBrushTool();
        }
        else if (m_mapView->toolBox().curveShapeToolActive())
        {
          m_mapView->toolBox().toggleCurveShapeTool();
        }
        m_mapView->activateAndFocus();
      }
      updateActionStateDelayed();
    });

  m_patchToolDock = new PatchToolDockWidget{this};
  auto* patchPalette =
    new PatchToolPalette{document(), m_mapView->toolBox().assemblePatchTool(), m_patchToolDock};
  m_patchToolDock->setWidget(patchPalette);
  addDockWidget(Qt::RightDockWidgetArea, m_patchToolDock);
  m_patchToolDock->setFloating(true);
  m_patchToolDock->hideFromTool();
  connect(
    patchPalette,
    &PatchToolPalette::requestMapViewFocus,
    this,
    [this]() {
      if (m_mapView && isVisible())
      {
        activateWindow();
        m_mapView->activateAndFocus();
      }
    });
  connect(
    m_patchToolDock,
    &PatchToolDockWidget::closedByUser,
    this,
    [this]() {
      if (m_mapView && m_mapView->toolBox().dragging())
      {
        if (auto* view = currentMapViewBase())
        {
          view->cancel();
        }
        else if (auto* firstView = m_mapView->firstMapViewBase())
        {
          firstView->cancel();
        }
      }
      if (m_mapView && m_mapView->toolBox().assemblePatchToolActive())
      {
        m_mapView->toolBox().toggleAssemblePatchTool();
      }
      if (m_mapView)
      {
        m_mapView->activateAndFocus();
      }
      updateActionStateDelayed();
    });

  connectDockGeometryGuard(m_sculptPaintDock);
  connectDockGeometryGuard(m_geometryToolsDock);
  connectDockGeometryGuard(m_brushToolDock);
  connectDockGeometryGuard(m_patchToolDock);
}

void MapWindow::connectDockGeometryGuard(QDockWidget* dock)
{
  if (!dock)
  {
    return;
  }
  connect(
    dock,
    &QDockWidget::visibilityChanged,
    this,
    [this, dockPtr = QPointer<QDockWidget>{dock}](const bool visible) {
      if (!visible)
      {
        // Only guard against layout expansion when a docked widget is actually closed
        // (hidden), not when it is merely tabbed behind another dock or floating.
        if (dockPtr && dockPtr->isHidden() && !dockPtr->isFloating())
        {
          onDockHidden(dockPtr.data());
        }
      }
      else if (
        m_pendingDockCloseClamp
        && (!m_dockCloseClampSource || dockPtr == m_dockCloseClampSource))
      {
        m_pendingDockCloseClamp = false;
        m_dockCloseSizeCap = {};
        m_dockCloseClampSource.clear();
        if (m_dockCloseClampTimer)
        {
          m_dockCloseClampTimer->stop();
        }
        if (
          isVisible() && !isMaximized() && !isFullScreen() && !isMinimized()
          && !windowOverflowsAvailableScreen())
        {
          m_lastNormalSize = size();
        }
      }
      scheduleTopToolbarViewportAlignment();
    });
  connect(
    dock,
    &QDockWidget::dockLocationChanged,
    this,
    [this](const Qt::DockWidgetArea) { scheduleTopToolbarViewportAlignment(); });
}

void MapWindow::onDockHidden(QDockWidget* sourceDock)
{
  // Synchronously clear the top-toolbar left-dock spacer (including when maximized) so
  // m_toolBar->sizeHint() never retains a stale spacer width during dock hide.
  if (m_topToolbarViewportSpacer)
  {
    m_topToolbarViewportSpacer->setSpacerWidth(0);
  }
  scheduleTopToolbarViewportAlignment();

  if (m_clampingGeometry || !isVisible() || isMaximized() || isFullScreen() || isMinimized())
  {
    return;
  }

  if (sourceDock)
  {
    m_dockCloseClampSource = sourceDock;
  }

  const auto currentCap = m_lastNormalSize.isValid() ? m_lastNormalSize : size();
  if (!m_pendingDockCloseClamp || !m_dockCloseSizeCap.isValid())
  {
    m_dockCloseSizeCap = currentCap;
  }
  else
  {
    m_dockCloseSizeCap = QSize{
      std::min(m_dockCloseSizeCap.width(), currentCap.width()),
      std::min(m_dockCloseSizeCap.height(), currentCap.height())};
  }
  m_pendingDockCloseClamp = true;

  clampToAvailableScreenGeometry(m_dockCloseSizeCap);

  QTimer::singleShot(0, this, [self = QPointer<MapWindow>{this}]() {
    if (self && self->m_pendingDockCloseClamp)
    {
      self->clampToAvailableScreenGeometry(self->m_dockCloseSizeCap);
    }
  });
  QTimer::singleShot(150, this, [self = QPointer<MapWindow>{this}]() {
    if (self && self->m_pendingDockCloseClamp)
    {
      self->clampToAvailableScreenGeometry(self->m_dockCloseSizeCap);
    }
  });

  if (m_dockCloseClampTimer)
  {
    m_dockCloseClampTimer->start(500);
  }
}

bool MapWindow::windowOverflowsAvailableScreen() const
{
  const auto* targetScreen = QGuiApplication::screenAt(frameGeometry().center());
  if (!targetScreen)
  {
    targetScreen = screen();
  }
  if (!targetScreen)
  {
    targetScreen = QGuiApplication::primaryScreen();
  }
  if (!targetScreen)
  {
    return false;
  }

  const auto avail = targetScreen->availableGeometry();
  if (!avail.isValid() || avail.width() <= 0 || avail.height() <= 0)
  {
    return false;
  }

  const auto frameGeom = frameGeometry();
  return frameGeom.width() > avail.width() || frameGeom.height() > avail.height()
         || frameGeom.right() > avail.right() || frameGeom.bottom() > avail.bottom();
}

void MapWindow::clampToAvailableScreenGeometry(const QSize& maxSize)
{
  if (m_clampingGeometry || isMaximized() || isFullScreen() || isMinimized())
  {
    return;
  }

  const auto* targetScreen = QGuiApplication::screenAt(frameGeometry().center());
  if (!targetScreen)
  {
    targetScreen = screen();
  }
  if (!targetScreen)
  {
    targetScreen = QGuiApplication::primaryScreen();
  }
  if (!targetScreen)
  {
    return;
  }

  const auto avail = targetScreen->availableGeometry();
  if (!avail.isValid() || avail.width() <= 0 || avail.height() <= 0)
  {
    return;
  }

  const auto clientGeom = geometry();
  const auto frameGeom = frameGeometry();
  const int leftFrame = std::max(0, clientGeom.left() - frameGeom.left());
  int topFrame = std::max(0, clientGeom.top() - frameGeom.top());
  const int rightFrame = std::max(0, frameGeom.right() - clientGeom.right());
  const int bottomFrame = std::max(0, frameGeom.bottom() - clientGeom.bottom());
  if (!isVisible() && topFrame == 0 && bottomFrame == 0)
  {
    topFrame = std::max(0, QApplication::style()->pixelMetric(QStyle::PM_TitleBarHeight));
  }
  const int frameExtraW = leftFrame + rightFrame;
  const int frameExtraH = topFrame + bottomFrame;

  const int maxAvailClientW = std::max(1, avail.width() - frameExtraW);
  const int maxAvailClientH = std::max(1, avail.height() - frameExtraH);

  int targetW = width();
  int targetH = height();
  if (maxSize.isValid())
  {
    targetW = std::min(targetW, maxSize.width());
    targetH = std::min(targetH, maxSize.height());
  }
  targetW = std::min(targetW, maxAvailClientW);
  targetH = std::min(targetH, maxAvailClientH);

  const bool widthChanged = (targetW != width());
  const bool heightChanged = (targetH != height());
  const bool sizeChanged = widthChanged || heightChanged;

  const int newFrameW = targetW + frameExtraW;
  const int newFrameH = targetH + frameExtraH;
  int newFrameX = frameGeom.x();
  int newFrameY = frameGeom.y();

  // When clamping after a dock hide (maxSize.isValid()), avoid repositioning axes that
  // did not grow or overflow the right/bottom edges so Windows Aero Snap / intentional
  // negative DWM border offsets are preserved.
  const bool clampLeftTop = !maxSize.isValid();
  if (newFrameX + newFrameW - 1 > avail.right())
  {
    newFrameX = avail.right() - newFrameW + 1;
  }
  if (newFrameY + newFrameH - 1 > avail.bottom())
  {
    newFrameY = avail.bottom() - newFrameH + 1;
  }
  if ((clampLeftTop || widthChanged) && newFrameX < avail.left())
  {
    newFrameX = avail.left();
  }
  if ((clampLeftTop || heightChanged) && newFrameY < avail.top())
  {
    newFrameY = avail.top();
  }

  const bool posChanged = (newFrameX != frameGeom.x() || newFrameY != frameGeom.y());
  if (!sizeChanged && !posChanged)
  {
    return;
  }

  const auto guard = kdl::set_temp{m_clampingGeometry};
  if (sizeChanged)
  {
    resize(targetW, targetH);
  }
  if (posChanged)
  {
    move(newFrameX, newFrameY);
  }
}

void MapWindow::restoreWindowState()
{
  // The saved window state is applied once per window, although the app calls this twice
  // (the constructor, then positionOnScreen). Qt builds a new window for each floating
  // tab group on every restore and moves the docks into it one by one; when the old
  // group is down to its last dock, it lets that dock go as a floating dock, so a second
  // restore splits every floating group, and saving keeps the split.
  if (!m_windowStateRestored)
  {
    restoreWidgetState(this);
    m_windowStateRestored = true;
    if (m_sculptPaintDock && !m_sculptPaintDock->pos().isNull())
    {
      m_sculptDockPositioned = true;
    }
    if (m_geometryToolsDock && !m_geometryToolsDock->pos().isNull())
    {
      m_geometryDockPositioned = true;
    }
    if (m_brushToolDock && !m_brushToolDock->pos().isNull())
    {
      m_brushDockPositioned = true;
    }
    if (m_patchToolDock && !m_patchToolDock->pos().isNull())
    {
      m_patchDockPositioned = true;
    }
  }

  // A layout saved before some panels were docks does not know their docks, so Qt leaves
  // them where createGui put them, side by side. They take the place of the panel that
  // held them: tabbed, on its page, and hidden if it was hidden. The app restores twice
  // (the constructor, then positionOnScreen), so this runs again until the window is
  // closed and its layout saved with the version.
  const auto hideDockGroup = [&](
                               const std::vector<QString>& panelIds,
                               const QString& oldPage,
                               DockGroupRestoreSet& restoreSet) {
    auto otherPages = std::vector<QString>{};
    for (const auto& panelId : panelIds)
    {
      sidebarDock(*m_sidebarManager, panelId)->hide();
      if (panelId != oldPage)
      {
        otherPages.push_back(panelId);
      }
    }

    // a group whose docks are all hidden forgets its current tab when it is laid out, so
    // the group's toggle brings the old page to the front
    restoreSet = {.front = {oldPage}, .behind = std::move(otherPages)};
  };

  const auto version =
    QSettings{}.value(widgetSettingsPath(this, DockLayoutVersionKey), 0).toInt();
  if (version < 1)
  {
    // the inspector's pages
    const auto panelIds = inspectorPanelIds();
    const auto oldPage = oldTabBookPage("Windows/Inspector_TabBook/State", panelIds);
    arrangeInspectorDocks(oldPage);
    if (!oldPanelVisible("Windows/Inspector/State"))
    {
      hideDockGroup(panelIds, oldPage, m_inspectorPanelsToRestore);
    }
  }
  if (version < 2)
  {
    // the info panel's pages
    const auto panelIds = infoPanelIds();
    const auto oldPage = oldTabBookPage("Windows/InfoPanel_TabBook/State", panelIds);
    arrangeInfoDocks(oldPage);
    if (!oldPanelVisible("Windows/MapWindow_InfoPanel/State"))
    {
      hideDockGroup(panelIds, oldPage, m_infoPanelsToRestore);
    }
  }

  m_sidebarManager->redockOffScreenDocks();
  m_sidebarManager->syncHiddenSizePolicies();
  if (m_sculptPaintDock && (!m_mapView || !m_mapView->toolBox().sculptPaintToolActive()))
  {
    m_sculptPaintDock->hideFromTool();
  }
  if (m_geometryToolsDock && (!m_mapView || !m_mapView->toolBox().anyGeometryToolActive()))
  {
    m_geometryToolsDock->hideFromTool();
  }
  if (
    m_brushToolDock
    && (!m_mapView
        || (!m_mapView->toolBox().assembleBrushToolActive()
            && !m_mapView->toolBox().curveShapeToolActive())))
  {
    m_brushToolDock->hideFromTool();
  }
  if (m_patchToolDock && (!m_mapView || !m_mapView->toolBox().assemblePatchToolActive()))
  {
    m_patchToolDock->hideFromTool();
  }
}

void MapWindow::arrangeInspectorDocks(const QString& raisedPanelId)
{
  const auto panelIds = inspectorPanelIds();
  auto* mapDock = sidebarDock(*m_sidebarManager, panelIds[0]);
  auto* entityDock = sidebarDock(*m_sidebarManager, panelIds[1]);
  auto* faceDock = sidebarDock(*m_sidebarManager, panelIds[2]);

  // tabifyDockWidget takes the second dock out of wherever it is, a tab group or the
  // place that a closed dock keeps, and appends it to the first dock's group, so
  // arranging the docks again leaves them as they are
  tabifyDockWidget(mapDock, entityDock);
  tabifyDockWidget(entityDock, faceDock);

  if (auto* raisedDock = findSidebarDock(*m_sidebarManager, raisedPanelId))
  {
    raisedDock->raise();
  }

  // as wide as the old inspector started
  resizeDocks({mapDock}, {350}, Qt::Horizontal);
}

void MapWindow::arrangeInfoDocks(const QString& raisedPanelId)
{
  const auto panelIds = infoPanelIds();
  auto* consoleDock = sidebarDock(*m_sidebarManager, panelIds[0]);
  auto* issuesDock = sidebarDock(*m_sidebarManager, panelIds[1]);

  // like the inspector docks: tabifyDockWidget appends the second dock to the first
  // dock's group from wherever it is, so arranging the docks again leaves them as they
  // are
  tabifyDockWidget(consoleDock, issuesDock);

  if (auto* raisedDock = findSidebarDock(*m_sidebarManager, raisedPanelId))
  {
    raisedDock->raise();
  }

  // as tall as the old info panel started
  resizeDocks({consoleDock}, {100}, Qt::Vertical);
}

FaceInspector* MapWindow::faceInspector() const
{
  auto* faceInspector =
    qobject_cast<FaceInspector*>(m_sidebarManager->panel(FaceInspector::PanelId));
  contract_assert(faceInspector != nullptr);
  return faceInspector;
}

void MapWindow::createToolBar()
{
  m_toolBar = addToolBar("Toolbar");
  m_toolBar->setObjectName("MapWindowToolBar");
  m_toolBar->setFloatable(false);
  m_toolBar->setMovable(false);
  // macOS Qt bug: with the 32x32 default icon size, 24x24 highdpi icons get scaled up to
  // 32x32. We expect them to be drawn at 24x24 logical pixels centered in a 32x32 box, as
  // is the case with non-highdpi icons. As a workaround, just lower the toolbar size to
  // 24x24 (we could alternatively render the icons at 32x32).
  m_toolBar->setIconSize(QSize(24, 24));

  populateToolBar(
    m_appController.actionManager(), *m_toolBar, m_actionMap, [&](const auto& tbAction) {
      auto context = ActionExecutionContext{m_appController, this, currentMapViewBase()};
      tbAction.execute(context);
    });

  // Track initial populated items so rebuildTopToolbarCustomActions() can swap them cleanly
  m_customTopToolbarActions.clear();
  m_customTopToolbarSeparators.clear();
  for (auto* act : m_toolBar->actions())
  {
    m_customTopToolbarActions.emplace_back(act);
    if (act && act->isSeparator())
    {
      m_customTopToolbarSeparators.emplace_back(act);
    }
  }

  m_selectToolIcon = loadSVGIcon("SelectTool.svg");
  m_drawShapeToolIcon = loadSVGIcon("NoTool.svg");
  m_defaultToolAction = findAction("Controls/Map view/Deactivate current tool");
  updateDefaultToolAction();

  m_gridChoice = new QComboBox{};
  m_gridChoice->setObjectName("MapWindow_GridChoice");
  for (int i = mdl::Grid::MinSize; i <= mdl::Grid::MaxSize; ++i)
  {
    const auto gridSize = mdl::Grid::actualSize(i);
    const auto gridSizeStr = tr("Grid %1").arg(QString::number(gridSize, 'g'));
    m_gridChoice->addItem(gridSizeStr, QVariant(i));
  }

  m_gridChoiceAction = m_toolBar->addWidget(m_gridChoice);
  m_toolBar->addSeparator();
  if (auto* compileAndLaunchAction = findAction("Menu/Run/Compile and Launch"))
  {
    m_toolBar->addAction(compileAndLaunchAction);
  }
  if (auto* compileOptionsAction = findAction("Menu/Run/Compile and Launch Options..."))
  {
    m_toolBar->addAction(compileOptionsAction);
  }

  m_topToolbarViewportSpacer = new ViewportAlignSpacer{m_toolBar};
  m_topToolbarViewportSpacerAction = m_toolBar->addWidget(m_topToolbarViewportSpacer);
  m_topToolbarViewportSeparator = m_toolBar->addSeparator();
  m_topToolbarPanelActions.clear();
  if (m_sidebarManager)
  {
    for (const auto& panelId : topToolbarPanelIds())
    {
      if (auto* toggleAction = m_sidebarManager->toggleAction(panelId))
      {
        m_toolBar->addAction(toggleAction);
        m_topToolbarPanelActions.push_back(toggleAction);
      }
    }
  }
  rebuildTopToolbarCustomActions();
  refreshShortcutPrefPaths();
}

void MapWindow::rebuildTopToolbarCustomActions()
{
  if (!m_toolBar || !m_gridChoiceAction)
  {
    return;
  }

  for (auto& act : m_customTopToolbarActions)
  {
    if (act)
    {
      m_toolBar->removeAction(act.data());
    }
  }
  for (auto& sep : m_customTopToolbarSeparators)
  {
    if (sep)
    {
      delete sep.data();
    }
  }
  m_customTopToolbarActions.clear();
  m_customTopToolbarSeparators.clear();

  const auto catalog = defaultTopToolbarCatalog();
  std::unordered_map<QString, TopToolbarEntryMeta> metaById;
  metaById.reserve(catalog.size());
  for (const auto& entry : catalog)
  {
    metaById.emplace(entry.id, entry);
  }

  const auto layout = parseTopToolbarLayout(pref(Preferences::TopToolbarLayout));

  std::optional<int> lastGroup;
  bool insertedAny = false;
  for (const auto& id : layout.order)
  {
    if (isTopToolbarEntryHidden(layout, id))
    {
      continue;
    }
    const auto it = metaById.find(id);
    if (it == metaById.end())
    {
      continue;
    }
    const auto& meta = it->second;
    auto* qAct = findAction(pathFromQString(meta.actionPrefPath));
    if (!qAct)
    {
      continue;
    }
    if (qAct->icon().isNull() && !meta.iconFile.isEmpty())
    {
      qAct->setIcon(loadSVGIcon(pathFromQString(meta.iconFile)));
    }
    if (lastGroup && *lastGroup != meta.group)
    {
      auto* sep = m_toolBar->insertSeparator(m_gridChoiceAction);
      m_customTopToolbarActions.emplace_back(sep);
      m_customTopToolbarSeparators.emplace_back(sep);
    }
    m_toolBar->insertAction(m_gridChoiceAction, qAct);
    m_customTopToolbarActions.emplace_back(qAct);
    lastGroup = meta.group;
    insertedAny = true;
  }

  if (insertedAny)
  {
    auto* trailingSep = m_toolBar->insertSeparator(m_gridChoiceAction);
    m_customTopToolbarActions.emplace_back(trailingSep);
    m_customTopToolbarSeparators.emplace_back(trailingSep);
  }

  updateDefaultToolAction();
  scheduleTopToolbarViewportAlignment();
}

void MapWindow::createToolSidebar()
{
  m_toolSidebar = new ToolSidebar{this};
  addToolBar(Qt::LeftToolBarArea, m_toolSidebar);

  m_toolSidebar->beginBatchUpdate();
  const auto finishBatch = kdl::invoke_later{[this] {
    if (m_toolSidebar)
    {
      m_toolSidebar->endBatchUpdate();
    }
  }};

  // Add sidebar panels except the inspector/info panels hosted on the top toolbar.
  for (auto* panel : m_sidebarManager->panels())
  {
    const auto panelId = panel->panelId();
    if (isTopToolbarPanelId(panelId))
    {
      continue;
    }
    if (auto* toggleAction = m_sidebarManager->toggleAction(panelId))
    {
      m_toolSidebar->addEntry(panelId, toggleAction);
    }
  }

  populateToolSidebar(
    m_appController.actionManager(),
    *m_toolSidebar,
    m_actionMap,
    [&](const auto& tbAction) {
      auto context = ActionExecutionContext{m_appController, this, currentMapViewBase()};
      tbAction.execute(context);
    });
  refreshShortcutPrefPaths();
}

void MapWindow::updateToolBarWidgets()
{
  const auto& map = m_document->map();
  const auto& grid = map.grid();
  const auto sizeIndex = grid.size() - mdl::Grid::MinSize;
  m_gridChoice->setCurrentIndex(sizeIndex);
}

void MapWindow::updateDefaultToolAction()
{
  if (!m_defaultToolAction || !m_mapView)
  {
    return;
  }

  const auto mode = m_mapView->toolBox().defaultToolMode();
  if (m_lastDefaultToolMode == mode)
  {
    return;
  }
  m_lastDefaultToolMode = mode;

  const bool isSelect = mode == DefaultToolMode::Select;
  m_defaultToolAction->setIcon(isSelect ? m_selectToolIcon : m_drawShapeToolIcon);
  m_defaultToolAction->setToolTip(
    isSelect ? tr("Select Tool (Esc backs out of tools and selections)")
             : tr("Draw Shape Mode (Esc returns to Select Tool)"));
}

void MapWindow::updateTopToolbarViewportAlignment()
{
  if (
    !m_toolBar || !m_mapView || !m_topToolbarViewportSpacer
    || !m_topToolbarViewportSpacerAction || !m_toolBar->isVisible()
    || !m_mapView->isVisible() || m_toolBar->width() <= 0
    || m_updatingTopToolbarAlignment)
  {
    return;
  }

  const auto guard = kdl::set_temp{m_updatingTopToolbarAlignment};

  const int viewportLeftInWindow = m_mapView->mapTo(this, QPoint{0, 0}).x();
  const int toolbarLeftInWindow = m_toolBar->mapTo(this, QPoint{0, 0}).x();
  const int viewportLeftInToolbar = viewportLeftInWindow - toolbarLeftInWindow;

  const auto* tbLayout = m_toolBar->layout();
  const int spacing = tbLayout ? std::max(0, tbLayout->spacing()) : 0;

  int leftContentRight = 0;
  bool anyLeftOverflowed = false;
  for (auto* action : m_toolBar->actions())
  {
    if (action == m_topToolbarViewportSpacerAction)
    {
      break;
    }
    if (!action || !action->isVisible())
    {
      continue;
    }
    auto* widget = m_toolBar->widgetForAction(action);
    if (!widget || !widget->isVisible() || widget->geometry().isEmpty())
    {
      anyLeftOverflowed = true;
      continue;
    }
    leftContentRight =
      std::max(leftContentRight, widget->geometry().right() + 1 + spacing);
  }

  int rightGroupWidth = 0;
  int visibleRightItems = 0;
  const auto addRightActionWidth = [&](QAction* action) {
    if (!action || !action->isVisible())
    {
      return;
    }
    if (auto* widget = m_toolBar->widgetForAction(action))
    {
      const int w =
        widget->sizeHint().isValid() ? widget->sizeHint().width() : widget->width();
      if (w > 0)
      {
        rightGroupWidth += w;
        ++visibleRightItems;
      }
    }
  };

  addRightActionWidth(m_topToolbarViewportSeparator.data());
  for (const auto& action : m_topToolbarPanelActions)
  {
    addRightActionWidth(action.data());
  }
  if (visibleRightItems > 1)
  {
    rightGroupWidth += (visibleRightItems - 1) * spacing;
  }

  const int rightMargin = tbLayout ? std::max(0, tbLayout->contentsMargins().right()) : 4;
  const int postSpacerSpacing = visibleRightItems > 0 ? spacing : 0;
  const int desiredSpacer = computeTopToolbarViewportSpacerWidth(
    viewportLeftInToolbar,
    m_toolBar->width(),
    leftContentRight,
    anyLeftOverflowed,
    rightGroupWidth,
    postSpacerSpacing,
    rightMargin);

  if (desiredSpacer != m_topToolbarViewportSpacer->spacerWidth())
  {
    m_topToolbarViewportSpacer->setSpacerWidth(desiredSpacer);
    if (auto* layout = m_toolBar->layout())
    {
      layout->invalidate();
      layout->activate();
    }
  }
}

void MapWindow::scheduleTopToolbarViewportAlignment()
{
  if (
    m_topToolbarAlignmentScheduled || !m_toolBar || !m_mapView
    || !m_topToolbarViewportSpacer)
  {
    return;
  }

  m_topToolbarAlignmentScheduled = true;
  QTimer::singleShot(0, this, [self = QPointer<MapWindow>{this}]() {
    if (!self)
    {
      return;
    }
    self->m_topToolbarAlignmentScheduled = false;
    self->updateTopToolbarViewportAlignment();
  });
}

void MapWindow::createStatusBar()
{
  m_statusBarLabel = new QLabel{};
  m_statusBarLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  statusBar()->addWidget(m_statusBarLabel, 1);

  m_progressContainer = new QWidget{};
  m_progressContainer->setObjectName("MapWindow_ProgressContainer");
  auto* progressLayout = new QHBoxLayout{};
  progressLayout->setContentsMargins(0, 0, 0, 0);
  progressLayout->setSpacing(6);

  m_progressLabel = new QLabel{};
  m_progressLabel->setMaximumWidth(320);
  m_progressBar = new QProgressBar{};
  m_progressBar->setFixedWidth(160);
  m_progressBar->setTextVisible(false);

  m_progressCancelButton = new QPushButton{tr("Cancel")};
  m_progressCancelButton->setObjectName("MapWindow_ProgressCancelButton");
  connect(
    m_progressCancelButton, &QPushButton::clicked, this, &MapWindow::cancelActiveProgress);

  progressLayout->addWidget(m_progressLabel);
  progressLayout->addWidget(m_progressBar);
  progressLayout->addWidget(m_progressCancelButton);
  m_progressContainer->setLayout(progressLayout);
  m_progressContainer->hide();

  statusBar()->addPermanentWidget(m_progressContainer);
  statusBar()->addWidget(m_appController.updater().createUpdateIndicator());
}

uint64_t MapWindow::beginProgress(
  const QString& label, const bool determinate, std::function<void()> onCancel)
{
  m_busyOwnsProgress = false;
  const auto token = ++m_progressToken;
  m_progressLabel->setText(label);
  if (determinate)
  {
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(0);
  }
  else
  {
    m_progressBar->setRange(0, 0);
  }
  m_progressCancelCallback = std::move(onCancel);
  m_progressCancelButton->setVisible(static_cast<bool>(m_progressCancelCallback));
  m_progressContainer->show();
  return token;
}

void MapWindow::updateProgress(const int percent, const QString& label)
{
  if (!m_progressBar)
  {
    return;
  }
  if (!label.isEmpty())
  {
    m_progressLabel->setText(label);
  }
  if (m_progressBar->maximum() > 0)
  {
    m_progressBar->setValue(std::clamp(percent, 0, 100));
  }
}

void MapWindow::updateProgress(
  const uint64_t token, const int percent, const QString& label)
{
  if (token != m_progressToken)
  {
    return;
  }
  updateProgress(percent, label);
}

void MapWindow::endProgress()
{
  m_progressCancelCallback = {};
  m_busyOwnsProgress = false;
  if (m_progressContainer)
  {
    m_progressContainer->hide();
  }
}

void MapWindow::endProgress(const uint64_t token)
{
  if (token == m_progressToken)
  {
    endProgress();
  }
}

bool MapWindow::isProgressVisible() const
{
  return m_progressContainer && !m_progressContainer->isHidden();
}

void MapWindow::cancelActiveProgress()
{
  if (auto cb = m_progressCancelCallback)
  {
    cb();
  }
}

void MapWindow::beginAsyncLoad(
  const mdl::GameInfo& gameInfo,
  const mdl::MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  std::filesystem::path path,
  const bool closeOnCancelOrError)
{
  if (!closeOnCancelOrError)
  {
    if (const auto saveRes = m_document->map().waitForPendingSaves(); !saveRes)
    {
      QMessageBox::critical(
        this,
        "TrenchBroom",
        QString::fromStdString(fmt::format(
          "Cannot open {}: pending save failed ({})",
          path,
          std::get<Error>(saveRes.error()).msg)),
        QMessageBox::Ok);
      return;
    }
  }

  cancelAsyncLoad(false);
  cancelAsyncPaste();
  if (m_compilationDialog)
  {
    m_compilationDialog->stopCompilation();
  }
  if (m_quickCompileDialog)
  {
    m_quickCompileDialog->stopCompilation();
  }

  m_asyncLoadPath = path;
  m_asyncLoadCloseOnFail = closeOnCancelOrError;
  const auto gen = ++m_asyncLoadGeneration;
  auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
  m_asyncLoadCancel = cancelFlag;

  if (m_mapView)
  {
    m_mapView->hide();
  }
  updateTitle();
  updateActionState();
  updateUndoRedoActions();

  const auto progressToken = beginProgress(
    tr("Opening %1...").arg(pathAsQString(path.filename())),
    true,
    [self = QPointer<MapWindow>{this}]() {
      if (self)
      {
        self->cancelAsyncLoad(true);
      }
    });
  m_asyncLoadProgressToken = progressToken;

  const auto& envConfig = m_appController.environmentConfig();
  const auto gamePath = pref(gameInfo.gamePathPreference);
  auto& taskManager = m_appController.taskManager();
  auto self = QPointer<MapWindow>{this};

  m_asyncLoadThread = std::thread([self,
                                   gen,
                                   progressToken,
                                   &envConfig,
                                   &gameInfo,
                                   gamePath,
                                   mapFormat,
                                   worldBounds,
                                   path = std::move(path),
                                   &taskManager,
                                   cancelFlag]() mutable {
    auto lastPct = std::atomic<int>{-1};
    const auto progress = mdl::MapReadProgress{
      cancelFlag.get(),
      [self, gen, progressToken, &lastPct](const int pct) {
        int prev = lastPct.load(std::memory_order_relaxed);
        while (pct > prev && !lastPct.compare_exchange_weak(prev, pct, std::memory_order_relaxed))
        {
        }
        if (pct > prev && self)
        {
          QMetaObject::invokeMethod(
            self,
            [self, gen, progressToken, pct]() {
              if (self && gen == self->m_asyncLoadGeneration && self->isLoadingDocument())
              {
                self->updateProgress(progressToken, pct);
              }
            },
            Qt::QueuedConnection);
        }
      }};

    Result<mdl::PreparedMapLoad> preparedResult = Error{"Failed to load map"};
    try
    {
      preparedResult = mdl::Map::prepareLoadMap(
        envConfig,
        gameInfo,
        std::move(gamePath),
        mapFormat,
        worldBounds,
        std::move(path),
        taskManager,
        progress);
    }
    catch (const std::exception& e)
    {
      preparedResult = Error{e.what()};
    }
    catch (...)
    {
      preparedResult = Error{"Unknown exception while loading map"};
    }

    if (self)
    {
      auto sharedResult =
        std::make_shared<Result<mdl::PreparedMapLoad>>(std::move(preparedResult));
      QMetaObject::invokeMethod(
        self,
        [self, gen, progressToken, cancelFlag, sharedResult]() {
          if (!self || gen != self->m_asyncLoadGeneration)
          {
            return;
          }
          if (self->m_asyncLoadThread.joinable())
          {
            self->m_asyncLoadThread.join();
          }

          const bool closeOnFail = self->m_asyncLoadCloseOnFail;
          self->m_asyncLoadPath.reset();
          self->m_asyncLoadCloseOnFail = false;
          self->m_asyncLoadCancel.reset();
          self->endProgress(progressToken);

          if (self->m_mapView)
          {
            self->m_mapView->show();
          }
          self->updateActionState();
          self->updateUndoRedoActions();

          if (cancelFlag->load(std::memory_order_relaxed))
          {
            if (closeOnFail)
            {
              if (self->m_appController.mapWindowManager().mapWindows().size() <= 1u)
              {
                self->m_appController.showWelcomeWindow();
              }
              self->close();
            }
            else
            {
              self->updateTitle();
            }
            return;
          }

          if (!sharedResult->is_success())
          {
            QMessageBox::critical(
              self,
              "TrenchBroom",
              QString::fromStdString(std::get<Error>(sharedResult->error()).msg),
              QMessageBox::Ok);
            if (closeOnFail)
            {
              if (self->m_appController.mapWindowManager().mapWindows().size() <= 1u)
              {
                self->m_appController.showWelcomeWindow();
              }
              self->close();
            }
            else
            {
              self->updateTitle();
            }
            return;
          }

          if (self->m_compilationDialog)
          {
            self->m_compilationDialog->stopCompilation();
            self->m_compilationDialog->saveProfile();
          }
          if (self->m_quickCompileDialog)
          {
            self->m_quickCompileDialog->stopCompilation();
            self->m_quickCompileDialog->flushPendingEdits();
          }
          auto map = mdl::Map::finishLoadMap(
            std::move(*sharedResult).value(),
            self->m_appController.taskManager(),
            self->m_appController.glManager().resourceManager(),
            self->m_document->logger());
          self->m_document->installLoadedMap(std::move(map));
        },
        Qt::QueuedConnection);
    }
  });
}

bool MapWindow::isLoadingDocument() const
{
  return m_asyncLoadPath.has_value();
}

const std::optional<std::filesystem::path>& MapWindow::loadingPath() const
{
  return m_asyncLoadPath;
}

void MapWindow::cancelAsyncLoad(const bool closeIfOwned)
{
  if (!m_asyncLoadPath && !m_asyncLoadThread.joinable())
  {
    return;
  }

  const bool shouldClose = closeIfOwned && m_asyncLoadCloseOnFail;
  ++m_asyncLoadGeneration;
  if (m_asyncLoadCancel)
  {
    m_asyncLoadCancel->store(true, std::memory_order_relaxed);
  }
  if (m_asyncLoadThread.joinable())
  {
    m_asyncLoadThread.join();
  }
  m_asyncLoadPath.reset();
  m_asyncLoadCloseOnFail = false;
  m_asyncLoadCancel.reset();
  endProgress(m_asyncLoadProgressToken);
  if (m_mapView)
  {
    m_mapView->show();
  }
  updateTitle();
  updateActionState();
  updateUndoRedoActions();

  if (shouldClose)
  {
    if (m_appController.mapWindowManager().mapWindows().size() <= 1u)
    {
      m_appController.showWelcomeWindow();
    }
    close();
  }
}

void MapWindow::cancelAsyncPaste()
{
  if (!m_asyncPasteCancel && !m_asyncPasteThread.joinable())
  {
    return;
  }

  ++m_asyncPasteGeneration;
  if (m_asyncPasteCancel)
  {
    m_asyncPasteCancel->store(true, std::memory_order_relaxed);
  }
  if (m_asyncPasteThread.joinable())
  {
    m_asyncPasteThread.join();
  }
  m_asyncPasteCancel.reset();
  endProgress(m_asyncPasteProgressToken);
}

bool MapWindow::isPastingDocument() const
{
  return static_cast<bool>(m_asyncPasteCancel);
}

bool MapWindow::isDroppingAutoRepeatKeys() const
{
  return m_dropAutoRepeatKeys;
}

namespace
{
template <typename T>
const mdl::EntityNodeBase* commonEntityForNodeList(const std::vector<T*>& nodes)
{
  return !nodes.empty()
             && std::ranges::all_of(
               nodes,
               [&](const auto* node) {
                 return node->entity() == nodes.front()->entity();
               })
           ? nodes.front()->entity()
           : nullptr;
}

std::optional<std::string> commonClassnameForEntityList(
  const std::vector<mdl::EntityNode*>& nodes)
{
  return !nodes.empty()
             && std::ranges::all_of(
               nodes,
               [&](const auto* entityNode) {
                 return entityNode->entity().classname()
                        == nodes.front()->entity().classname();
               })
           ? std::optional{nodes.front()->entity().classname()}
           : std::nullopt;
}

std::string numberWithSuffix(
  size_t count, const std::string& singular, const std::string& plural)
{
  return std::to_string(count) + " " + kdl::str_plural(count, singular, plural);
}

QString describeSelection(
  const mdl::Map& map,
  const size_t hiddenGroups,
  const size_t hiddenEntities,
  const size_t hiddenBrushes,
  const size_t hiddenPatches)
{
  const auto& editorContext = map.editorContext();

  const auto Arrow = QString(" ") + QString(QChar(0x203A)) + QString(" ");

  auto pipeSeparatedSections = QStringList{};

  pipeSeparatedSections << QString::fromStdString(map.gameInfo().gameConfig.name)
                        << QString::fromStdString(
                             mdl::formatName(map.worldNode().mapFormat()))
                        << QString::fromStdString(editorContext.currentLayer()->name());

  // open groups
  auto groups = std::vector<mdl::GroupNode*>{};
  for (auto* group = editorContext.currentGroup(); group != nullptr;
       group = group->containingGroup())
  {
    groups.push_back(group);
  }

  if (!groups.empty())
  {
    auto openGroups = QStringList{};

    // groups vector is sorted from innermost to outermost, so visit it in reverse order
    for (auto it = groups.rbegin(); it != groups.rend(); ++it)
    {
      const auto* group = *it;
      openGroups << QString::fromStdString(group->name());
    }

    const auto openGroupsString =
      QObject::tr("Open groups: %1").arg(openGroups.join(Arrow));
    pipeSeparatedSections << openGroupsString;
  }

  // build a vector of strings describing the things that are selected
  auto tokens = std::vector<std::string>{};

  const auto& selection = map.selection();

  // selected brushes
  if (selection.hasBrushes())
  {
    const auto* commonEntityNode = selection.commonBrushEntity();

    // if all selected brushes are from the same entity, print the entity name
    auto token = numberWithSuffix(selection.brushes.size(), "brush", "brushes");
    token += commonEntityNode ? " (" + commonEntityNode->entity().classname() + ")"
                              : " (multiple entities)";
    tokens.push_back(token);
  }

  // selected patches
  if (selection.hasPatches())
  {
    const auto* commonEntityNode = selection.commonPatchEntity();

    // if all selected patches are from the same entity, print the entity name
    auto token = numberWithSuffix(selection.patches.size(), "patch", "patches");
    token += commonEntityNode ? " (" + commonEntityNode->entity().classname() + ")"
                              : " (multiple entities)";
    tokens.push_back(token);
  }

  // selected brush faces
  if (map.selection().hasBrushFaces())
  {
    const auto token =
      numberWithSuffix(map.selection().brushFaces.size(), "face", "faces");
    tokens.push_back(token);
  }

  // selected patch faces
  if (map.selection().hasPatchFaces())
  {
    const auto token = numberWithSuffix(
      map.selection().patchFaces.size(), "patch face", "patch faces");
    tokens.push_back(token);
  }

  // entities
  if (selection.hasEntities())
  {
    const auto commonClassname = commonClassnameForEntityList(selection.entities);

    auto token = numberWithSuffix(selection.entities.size(), "entity", "entities");
    token += " (" + commonClassname.value_or("multiple classnames") + ") ";
    tokens.push_back(token);
  }

  // groups
  if (selection.hasGroups())
  {
    tokens.push_back(numberWithSuffix(selection.groups.size(), "group", "groups"));
  }

  // get the layers of the selected nodes
  const auto selectedObjectLayers = selection.containingLayersUserSorted();
  auto layersDescription = QString{};
  if (selectedObjectLayers.size() == 1)
  {
    auto* layer = selectedObjectLayers.front();
    layersDescription =
      QObject::tr(" in layer \"%1\"").arg(QString::fromStdString(layer->name()));
  }
  else if (selectedObjectLayers.size() > 1)
  {
    layersDescription = QObject::tr(" in %1 layers").arg(selectedObjectLayers.size());
  }

  // now, turn `tokens` into a comma-separated string
  if (!tokens.empty())
  {
    pipeSeparatedSections << QObject::tr("%1%2 selected")
                               .arg(QString::fromStdString(
                                 kdl::str_join(tokens, ", ", ", and ", " and ")))
                               .arg(layersDescription);
  }

  // print hidden objects
  if (hiddenGroups > 0 || hiddenEntities > 0 || hiddenBrushes > 0)
  {
    auto hiddenDescriptors = std::vector<std::string>{};

    if (hiddenGroups > 0)
    {
      hiddenDescriptors.push_back(numberWithSuffix(hiddenGroups, "group", "groups"));
    }
    if (hiddenEntities > 0)
    {
      hiddenDescriptors.push_back(numberWithSuffix(hiddenEntities, "entity", "entities"));
    }
    if (hiddenBrushes > 0)
    {
      hiddenDescriptors.push_back(numberWithSuffix(hiddenBrushes, "brush", "brushes"));
    }
    if (hiddenPatches > 0)
    {
      hiddenDescriptors.push_back(numberWithSuffix(hiddenPatches, "patch", "patches"));
    }

    pipeSeparatedSections << QObject::tr("%1 hidden")
                               .arg(QString::fromStdString(kdl::str_join(
                                 hiddenDescriptors, ", ", ", and ", " and ")));
  }

  if (map.dragPreviewTransform().has_value())
  {
    pipeSeparatedSections << QObject::tr("Picture preview (release to apply)");
  }

  return QString::fromLatin1("   ")
         + pipeSeparatedSections.join(QLatin1String("   |   "));
}

} // namespace

void MapWindow::updateStatusBar()
{
  const auto& map = m_document->map();
  if (!m_cachedHiddenCounts)
  {
    const auto& editorContext = map.editorContext();
    auto counts = HiddenObjectCounts{};
    map.worldNode().accept(kdl::overload(
      [](auto&& thisLambda, const mdl::WorldNode& worldNode) {
        worldNode.visitChildren(thisLambda);
      },
      [](auto&& thisLambda, const mdl::LayerNode& layerNode) {
        layerNode.visitChildren(thisLambda);
      },
      [&](auto&& thisLambda, const mdl::GroupNode& groupNode) {
        if (!editorContext.visible(groupNode))
        {
          ++counts.groups;
        }
        groupNode.visitChildren(thisLambda);
      },
      [&](auto&& thisLambda, const mdl::EntityNode& entityNode) {
        if (!editorContext.visible(entityNode))
        {
          ++counts.entities;
        }
        entityNode.visitChildren(thisLambda);
      },
      [&](const mdl::BrushNode& brushNode) {
        if (!editorContext.visible(brushNode))
        {
          ++counts.brushes;
        }
      },
      [&](const mdl::PatchNode& patchNode) {
        if (!editorContext.visible(patchNode))
        {
          ++counts.patches;
        }
      }));
    m_cachedHiddenCounts = counts;
  }

  m_statusBarLabel->setText(QString{describeSelection(
    map,
    m_cachedHiddenCounts->groups,
    m_cachedHiddenCounts->entities,
    m_cachedHiddenCounts->brushes,
    m_cachedHiddenCounts->patches)});
}

void MapWindow::updateStatusBarDelayed()
{
  m_updateStatusBarSignalDelayer->queueSignal();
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

void MapWindow::bindEvents()
{
  connect(m_autosaveTimer, &QTimer::timeout, this, &MapWindow::triggerAutosave);
  connect(qApp, &QApplication::focusChanged, this, &MapWindow::focusChange);
  connect(
    m_gridChoice,
    QOverload<int>::of(&QComboBox::activated),
    this,
    [this](const int index) { setGridSize(index + mdl::Grid::MinSize); });
  connect(QApplication::clipboard(), &QClipboard::dataChanged, this, [this]() {
    // update the "Paste" menu items
    this->updateActionState();
  });
  connect(
    m_toolBar.data(),
    &QToolBar::visibilityChanged,
    this,
    [this](const bool /* visible */) {
      // update the "Toggle Toolbar" menu item
      this->updateActionState();
    });
  connect(
    m_toolSidebar.data(),
    &QToolBar::visibilityChanged,
    this,
    [this](const bool /* visible */) {
      // update the "Toggle Tool Sidebar" menu item
      this->updateActionState();
    });
  auto groupedPanelIds = inspectorPanelIds();
  std::ranges::copy(infoPanelIds(), std::back_inserter(groupedPanelIds));
  for (const auto& panelId : groupedPanelIds)
  {
    // update the "Toggle Inspector" and "Toggle Info Panel" menu items when a dock is
    // closed from its title bar, its tool sidebar button or View > Sidebar
    connect(
      sidebarDock(*m_sidebarManager, panelId),
      &QDockWidget::visibilityChanged,
      this,
      &MapWindow::updateActionStateDelayed);
  }

  connect(
    m_updateTitleSignalDelayer,
    &SignalDelayer::processSignal,
    this,
    &MapWindow::updateTitle);
  connect(
    m_updateActionStateSignalDelayer,
    &SignalDelayer::processSignal,
    this,
    &MapWindow::updateActionState);
  connect(
    m_updateStatusBarSignalDelayer,
    &SignalDelayer::processSignal,
    this,
    &MapWindow::updateStatusBar);
}

bool MapWindow::saveDocument(const bool waitForCompletion)
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return false;
  }

  auto& map = m_document->map();

  if (map.persistent())
  {
    if (m_prefabEditor)
    {
      // DD-38: an unmodified save writes the file as it was, and no thumbnail
      m_prefabSaveWritesThumbnail = map.modified();
      updatePrefabMetadata();
    }

    if (m_prefabEditor || waitForCompletion)
    {
      const auto startTime = std::chrono::high_resolution_clock::now();
      return map.save() | kdl::transform([&]() {
               const auto endTime = std::chrono::high_resolution_clock::now();

               logger().info() << "Saved " << map.path() << " in "
                               << std::chrono::duration_cast<std::chrono::milliseconds>(
                                    endTime - startTime)
                                    .count()
                               << "ms";
             })
             | kdl::transform_error([&](const auto& e) {
                 QMessageBox::critical(
                   this,
                   "",
                   QString::fromStdString(
                     fmt::format("Error while saving {}: {}", map.path(), e.msg)),
                   QMessageBox::Ok);
               })
             | kdl::is_success();
    }

    return map.saveAsync() | kdl::transform_error([&](const auto& e) {
             QMessageBox::critical(
               this,
               "",
               QString::fromStdString(
                 fmt::format("Error while saving {}: {}", map.path(), e.msg)),
               QMessageBox::Ok);
           })
           | kdl::is_success();
  }
  return saveDocumentAs(waitForCompletion);
}

bool MapWindow::saveDocumentAs(const bool waitForCompletion)
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return false;
  }

  auto& map = m_document->map();

  const auto defaultPath = map.persistent()
                             ? map.path()
                             : m_appController.environmentConfig().userDataFolderPath;

  const auto newFileName = QFileDialog::getSaveFileName(
    this, tr("Save map file"), pathAsQPath(defaultPath), "Map files (*.map)");
  if (newFileName.isEmpty())
  {
    return false;
  }

  const auto path = pathFromQString(newFileName);

  if (m_prefabEditor)
  {
    // a file of another name has no thumbnail of this prefab yet
    m_prefabSaveWritesThumbnail = true;
    updatePrefabMetadata();
  }

  if (m_prefabEditor || waitForCompletion)
  {
    const auto startTime = std::chrono::high_resolution_clock::now();
    return map.saveAs(path) | kdl::transform([&]() {
             const auto endTime = std::chrono::high_resolution_clock::now();

             logger().info() << "Saved " << map.path() << " in "
                             << std::chrono::duration_cast<std::chrono::milliseconds>(
                                  endTime - startTime)
                                  .count()
                             << "ms";
           })
           | kdl::transform_error([&](const auto& e) {
               QMessageBox::critical(
                 this,
                 "",
                 QString::fromStdString(
                   fmt::format("Error while saving {}: {}", path, e.msg)),
                 QMessageBox::Ok);
             })
           | kdl::is_success();
  }

  return map.saveAsAsync(path) | kdl::transform_error([&](const auto& e) {
           QMessageBox::critical(
             this,
             "",
             QString::fromStdString(fmt::format("Error while saving {}: {}", path, e.msg)),
             QMessageBox::Ok);
         })
         | kdl::is_success();
}

void MapWindow::revertDocument()
{
  cancelAsyncLoad(false);
  cancelAsyncPaste();
  auto& map = m_document->map();
  if (
    map.persistent() && confirmRevertDocument()
    && confirmStopRunningCompilesAndFlushDialogs())
  {
    m_document->reload() | kdl::transform_error([&](auto e) {
      logger().error() << "Failed to revert document: " << e.msg;
    });
  }
}

bool MapWindow::exportDocumentAsObj()
{
  if (!m_objExportDialog)
  {
    m_objExportDialog = new ObjExportDialog{this};
  }

  m_objExportDialog->updateExportPath();
  showModelessDialog(m_objExportDialog);
  return true;
}

bool MapWindow::exportDocumentAsMap()
{
  const auto& map = m_document->map();
  const auto& originalPath = map.path();

  const auto newFileName = QFileDialog::getSaveFileName(
    this, tr("Export Map file"), pathAsQPath(originalPath), "Map files (*.map)");
  if (newFileName.isEmpty())
  {
    return false;
  }

  const auto options = mdl::MapExportOptions{
    pathFromQString(newFileName),
    !K(stripTbProperties),
    std::nullopt,
    std::nullopt,
  };
  return exportDocument(options);
}

bool MapWindow::exportDocument(const mdl::ExportOptions& options)
{
  const auto& map = m_document->map();
  const auto exportPath = std::visit([](const auto& o) { return o.exportPath; }, options);

  if (exportPath == map.path())
  {
    QMessageBox::critical(
      this,
      "",
      tr("You can't overwrite the current document.\nPlease choose a different file name "
         "to export "
         "to."));
    return false;
  }

  return map.exportAs(options) | kdl::transform([&]() {
           logger().info() << "Exported " << exportPath;
           return true;
         })
         | kdl::transform_error([&](auto e) {
             logger().error() << "Could not export '" << exportPath << "': " + e.msg;
             QMessageBox::critical(this, "", QString::fromStdString(e.msg));
             return false;
           })
         | kdl::value();
}

/**
 * Returns whether the window should close.
 */
bool MapWindow::confirmOrDiscardChanges()
{
  (void)m_document->map().waitForPendingSaves();
  const auto& map = m_document->map();
  if (!map.modified())
  {
    return true;
  }

  const auto result = QMessageBox::question(
    this,
    "TrenchBroom",
    tr("%1 has been modified. Do you want to save the changes?")
      .arg(pathAsQString(map.filename())),
    QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel);

  if (result == QMessageBox::Yes)
  {
    return saveDocument(true);
  }
  return result == QMessageBox::No;
}

bool MapWindow::confirmStopRunningCompilesAndFlushDialogs()
{
  const auto compileRunning = m_compilationDialog && m_compilationDialog->running();
  const auto quickCompileRunning =
    m_quickCompileDialog && m_quickCompileDialog->running();
  if (compileRunning || quickCompileRunning)
  {
    const auto result = QMessageBox::warning(
      this,
      tr("Warning"),
      tr("Replacing the current document will stop the running compile or bake. Are you "
         "sure?"),
      QMessageBox::Yes | QMessageBox::No,
      QMessageBox::Yes);
    if (result != QMessageBox::Yes)
    {
      return false;
    }
  }

  if (m_compilationDialog)
  {
    m_compilationDialog->stopCompilation();
    m_compilationDialog->saveProfile();
  }
  if (m_quickCompileDialog)
  {
    m_quickCompileDialog->stopCompilation();
    m_quickCompileDialog->flushPendingEdits();
  }
  return true;
}

/**
 * Returns whether the document should be reverted.
 */
bool MapWindow::confirmRevertDocument()
{
  (void)m_document->map().waitForPendingSaves();
  const auto& map = m_document->map();
  if (!map.modified())
  {
    return true;
  }

  auto messageBox = QMessageBox{this};
  messageBox.setWindowTitle("TrenchBroom");
  messageBox.setIcon(QMessageBox::Question);
  messageBox.setText(tr("Revert %1 to %2?")
                       .arg(pathAsQString(map.filename()))
                       .arg(pathAsQString(map.path())));
  messageBox.setInformativeText(
    tr("This will discard all unsaved changes and reload the document from disk."));

  auto* revertButton = messageBox.addButton(tr("Revert"), QMessageBox::DestructiveRole);
  auto* cancelButton = messageBox.addButton(QMessageBox::Cancel);
  messageBox.setDefaultButton(cancelButton);

  messageBox.exec();

  return messageBox.clickedButton() == revertButton;
}

void MapWindow::loadPointFile()
{
  const auto& map = m_document->map();
  const auto path = map.path();
  const auto defaultDir = !path.empty() ? pathAsQPath(path.parent_path()) : QString{};

  const auto fileName = QFileDialog::getOpenFileName(
    this,
    tr("Load Point File"),
    defaultDir,
    "Point files (*.pts *.lin);;Any files (*.*)");

  if (!fileName.isEmpty())
  {
    m_document->loadPointFile(pathFromQString(fileName));
  }
}

void MapWindow::reloadPointFile()
{
  if (canReloadPointFile())
  {
    m_document->reloadPointFile();
  }
}

void MapWindow::unloadPointFile()
{
  if (canUnloadPointFile())
  {
    m_document->unloadPointFile();
  }
}

bool MapWindow::canUnloadPointFile() const
{
  return m_document->isPointFileLoaded();
}

bool MapWindow::canReloadPointFile() const
{
  return m_document->canReloadPointFile();
}

void MapWindow::loadPortalFile()
{
  const auto& map = m_document->map();
  const auto path = map.path();
  const auto defaultDir = !path.empty() ? pathAsQPath(path.parent_path()) : QString{};

  const auto fileName = QFileDialog::getOpenFileName(
    this, tr("Load Portal File"), defaultDir, "Portal files (*.prt);;Any files (*.*)");

  if (!fileName.isEmpty())
  {
    m_document->loadPortalFile(pathFromQString(fileName));
  }
}

void MapWindow::reloadPortalFile()
{
  if (canReloadPortalFile())
  {
    m_document->reloadPortalFile();
  }
}

void MapWindow::unloadPortalFile()
{
  if (canUnloadPortalFile())
  {
    m_document->unloadPortalFile();
  }
}

bool MapWindow::canUnloadPortalFile() const
{
  return m_document->isPortalFileLoaded();
}

bool MapWindow::canReloadPortalFile() const
{
  return m_document->canReloadPortalFile();
}

void MapWindow::reloadMaterialCollections()
{
  mdl::reloadMaterialCollections(m_document->map());
}

void MapWindow::reloadEntityDefinitions()
{
  mdl::reloadEntityDefinitions(m_document->map());
}

bool MapWindow::canReloadMaterialCollections() const
{
  return !m_appController.glManager().resourceManager().needsProcessing();
}

bool MapWindow::canReloadEntityDefinitions() const
{
  return !m_appController.glManager().resourceManager().needsProcessing();
}

void MapWindow::closeDocument()
{
  close();
}

void MapWindow::undo()
{
  if (m_mapView->cancelMouseDrag() || faceInspector()->cancelMouseDrag())
  {
    return;
  }
  if (m_mapView && m_mapView->toolBox().undoTool())
  {
    return;
  }
  if (m_document->map().canUndoCommand())
  {
    if (m_mapView)
    {
      m_mapView->toolBox().clearToolRedoHistory();
    }
    const auto isLarge = m_document->map().worldNode().nodeTree().size() > 16384u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    m_document->map().undoCommand();
  }
}

void MapWindow::redo()
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return;
  }
  if (m_mapView && m_mapView->toolBox().redoTool())
  {
    return;
  }
  if (m_document->map().canRedoCommand())
  {
    const auto isLarge = m_document->map().worldNode().nodeTree().size() > 16384u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    m_document->map().redoCommand();
  }
}

bool MapWindow::canUndo() const
{
  return (m_mapView && m_mapView->toolBox().canUndoTool())
         || m_document->map().canUndoCommand();
}

bool MapWindow::canRedo() const
{
  return (!m_mapView || !m_mapView->toolBox().dragging())
         && ((m_mapView && m_mapView->toolBox().canRedoTool())
             || m_document->map().canRedoCommand());
}

void MapWindow::repeatLastCommands()
{
  m_document->map().repeatCommands();
}

void MapWindow::clearRepeatableCommands()
{
  if (hasRepeatableCommands())
  {
    m_document->map().clearRepeatableCommands();
  }
}

bool MapWindow::hasRepeatableCommands() const
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return false;
  }

  return m_document->map().canRepeatCommands();
}

void MapWindow::flushPendingClipSelectionSwap()
{
  if (
    m_mapView && !m_mapView->toolBox().dragging() && m_mapView->toolBox().clipToolActive()
    && m_mapView->toolBox().clipTool().hasPendingSelectionSwap())
  {
    m_mapView->toolBox().clipTool().flushPendingSelectionSwap();
  }
}

void MapWindow::cutSelection()
{
  if (
    m_mapView && widgetOrChildHasFocus(m_mapView)
    && !(m_mapView->toolBox().clipToolActive()
         && m_mapView->toolBox().clipTool().hasActiveSubOperation()))
  {
    flushPendingClipSelectionSwap();
  }
  if (canCutSelection())
  {
    auto& map = m_document->map();

    copyToClipboard();
    auto transaction = mdl::Transaction{map, "Cut"};
    removeSelectedNodes(map);
    transaction.commit();
  }
}

void MapWindow::copySelection()
{
  if (canCopySelection())
  {
    copyToClipboard();
  }
}

void MapWindow::copyToClipboard()
{
  auto& map = m_document->map();
  const auto& selection = map.selection();
  const auto str = selection.hasNodes()        ? serializeSelectedNodes(map)
                   : selection.hasBrushFaces() ? serializeSelectedBrushFaces(map)
                                               : std::string{};

  auto* clipboard = QApplication::clipboard();
  clipboard->setText(mapStringToUnicode(map.encoding(), str));
}

bool MapWindow::canCutSelection() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging()
        || (m_mapView->toolBox().clipToolActive()
            && m_mapView->toolBox().clipTool().hasActiveSubOperation())))
  {
    return false;
  }

  const auto& map = m_document->map();
  const auto& selection = map.selection();
  return widgetOrChildHasFocus(m_mapView) && selection.hasNodes()
         && !m_mapView->toolBox().anyNodeHandleToolActive();
}

bool MapWindow::canCopySelection() const
{
  const auto& map = m_document->map();
  const auto& selection = map.selection();
  return widgetOrChildHasFocus(m_mapView)
         && (selection.hasNodes() || selection.hasBrushFaces());
}

void MapWindow::pasteAtCursorPosition()
{
  if (canPaste() && !isPastingDocument())
  {
    const auto qtext = QApplication::clipboard()->text();
    if (qtext.size() >= 262144)
    {
      startAsyncPaste(true);
      return;
    }

    auto& map = m_document->map();
    const auto referenceBounds = map.referenceBounds();

    auto transaction = mdl::Transaction{map, "Paste"};
    switch (paste())
    {
    case mdl::PasteType::Node:
      if (const auto bounds = map.selectionBounds())
      {
        // The pasted objects must be hidden to prevent the picking done in
        // pasteObjectsDelta from hitting them
        // (https://github.com/TrenchBroom/TrenchBroom/issues/2755)
        const auto nodes = map.selection().nodes;

        hideNodes(map, nodes);
        const auto delta = m_mapView->pasteObjectsDelta(*bounds, referenceBounds);
        showNodes(map, nodes);
        selectNodes(map, nodes); // Hiding deselected the nodes, so reselect them
        if (!translateSelection(map, delta))
        {
          transaction.cancel();
          break;
        }
      }
      transaction.commit();
      break;
    case mdl::PasteType::BrushFace:
      transaction.commit();
      break;
    case mdl::PasteType::Failed:
      transaction.cancel();
      break;
    }
  }
}

void MapWindow::pasteAtOriginalPosition()
{
  if (canPaste() && !isPastingDocument())
  {
    const auto qtext = QApplication::clipboard()->text();
    if (qtext.size() >= 262144)
    {
      startAsyncPaste(false);
      return;
    }

    paste();
  }
}

mdl::PasteType MapWindow::paste()
{
  auto* clipboard = QApplication::clipboard();
  const auto qtext = clipboard->text();

  if (qtext.isEmpty())
  {
    logger().error() << "Clipboard is empty";
    return mdl::PasteType::Failed;
  }

  auto& map = m_document->map();
  return mdl::paste(map, mapStringFromUnicode(map.encoding(), qtext));
}

bool MapWindow::finishPastedNodes(
  const std::vector<mdl::Node*>& nodes,
  const bool atCursorPosition,
  const vm::bbox3d& referenceBounds)
{
  auto& map = m_document->map();
  auto transaction = mdl::Transaction{map, "Paste"};
  if (!mdl::pasteNodes(map, nodes))
  {
    transaction.cancel();
    return false;
  }

  if (atCursorPosition)
  {
    if (const auto bounds = map.selectionBounds())
    {
      const auto pasted = map.selection().nodes;
      hideNodes(map, pasted);
      const auto delta = m_mapView->pasteObjectsDelta(*bounds, referenceBounds);
      showNodes(map, pasted);
      selectNodes(map, pasted);
      if (!translateSelection(map, delta))
      {
        transaction.cancel();
        return false;
      }
    }
  }
  transaction.commit();
  return true;
}

void MapWindow::startAsyncPaste(const bool atCursorPosition)
{
  if (isLoadingDocument() || isPastingDocument())
  {
    return;
  }

  const auto qtext = QApplication::clipboard()->text();
  if (qtext.isEmpty())
  {
    logger().error() << "Clipboard is empty";
    return;
  }

  cancelAsyncPaste();

  auto& map = m_document->map();
  auto str = mapStringFromUnicode(map.encoding(), qtext);
  const auto mapFormat = map.worldNode().mapFormat();
  const auto worldBounds = map.worldBounds();
  const auto entityPropertyConfig = map.worldNode().entityPropertyConfig();
  const auto referenceBounds = map.referenceBounds();
  auto& taskManager = m_appController.taskManager();

  const auto gen = ++m_asyncPasteGeneration;
  auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
  m_asyncPasteCancel = cancelFlag;

  const auto progressToken =
    beginProgress(tr("Pasting..."), true, [self = QPointer<MapWindow>{this}]() {
      if (self)
      {
        self->cancelAsyncPaste();
      }
    });
  m_asyncPasteProgressToken = progressToken;

  auto self = QPointer<MapWindow>{this};
  m_asyncPasteThread = std::thread([self,
                                    gen,
                                    progressToken,
                                    atCursorPosition,
                                    str = std::move(str),
                                    mapFormat,
                                    worldBounds,
                                    entityPropertyConfig,
                                    referenceBounds,
                                    &taskManager,
                                    cancelFlag]() {
    auto workerLogger = PasteBufferedLogger{};
    auto parserStatus = SimpleParserStatus{workerLogger};
    auto lastPct = std::atomic<int>{-1};
    const auto progress = mdl::MapReadProgress{
      cancelFlag.get(),
      [self, gen, progressToken, &lastPct](const int pct) {
        int prev = lastPct.load(std::memory_order_relaxed);
        while (pct > prev && !lastPct.compare_exchange_weak(prev, pct, std::memory_order_relaxed))
        {
        }
        if (pct > prev && self)
        {
          QMetaObject::invokeMethod(
            self,
            [self, gen, progressToken, pct]() {
              if (self && gen == self->m_asyncPasteGeneration)
              {
                self->updateProgress(progressToken, pct);
              }
            },
            Qt::QueuedConnection);
        }
      }};

    using OwnedNodesResult = Result<std::vector<std::unique_ptr<mdl::Node>>>;
    OwnedNodesResult ownedResult = Error{"Failed to parse clipboard contents"};
    try
    {
      auto readResult = mdl::NodeReader::read(
        str, mapFormat, worldBounds, entityPropertyConfig, parserStatus, taskManager, progress);
      if (readResult.is_success())
      {
        auto rawNodes = std::move(readResult).value();
        std::vector<std::unique_ptr<mdl::Node>> owned;
        owned.reserve(rawNodes.size());
        for (auto* n : rawNodes)
        {
          owned.emplace_back(n);
        }
        ownedResult = std::move(owned);
      }
      else
      {
        ownedResult = std::get<Error>(readResult.error());
      }
    }
    catch (const std::exception& e)
    {
      ownedResult = Error{e.what()};
    }
    catch (...)
    {
      ownedResult = Error{"Unknown exception while parsing clipboard contents"};
    }

    if (self)
    {
      auto sharedNodes = std::make_shared<OwnedNodesResult>(std::move(ownedResult));
      auto sharedLogs =
        std::make_shared<std::vector<std::pair<LogLevel, std::string>>>(
          std::move(workerLogger.messages));

      QMetaObject::invokeMethod(
        self,
        [self,
         gen,
         progressToken,
         atCursorPosition,
         referenceBounds,
         cancelFlag,
         sharedNodes,
         sharedLogs]() {
          if (!self || gen != self->m_asyncPasteGeneration)
          {
            return;
          }
          if (self->m_asyncPasteThread.joinable())
          {
            self->m_asyncPasteThread.join();
          }
          if (cancelFlag->load(std::memory_order_relaxed))
          {
            return;
          }

          self->m_asyncPasteCancel.reset();
          self->endProgress(progressToken);

          for (const auto& [level, msg] : *sharedLogs)
          {
            self->logger().log(level, msg);
          }

          if (self->isLoadingDocument())
          {
            return;
          }

          if (sharedNodes->is_success())
          {
            auto owned = std::move(*sharedNodes).value();
            std::vector<mdl::Node*> rawNodes;
            rawNodes.reserve(owned.size());
            for (auto& ptr : owned)
            {
              rawNodes.push_back(ptr.release());
            }
            const auto busy = MapDocument::ScopedBusy{
              *self->m_document, rawNodes.size() > 4096u};
            self->finishPastedNodes(rawNodes, atCursorPosition, referenceBounds);
          }
          else
          {
            self->logger().error()
              << "Could not parse clipboard contents as nodes: "
              << std::get<Error>(sharedNodes->error()).msg;
          }
        },
        Qt::QueuedConnection);
    }
  });
}

/**
 * This is relatively expensive so only call it when the clipboard changes or e.g. the
 * user tries to paste.
 */
bool MapWindow::canPaste() const
{
  if (
    !widgetOrChildHasFocus(m_mapView) || !m_mapView->isCurrent()
    || m_mapView->toolBox().dragging())
  {
    return false;
  }

  const auto* clipboard = QApplication::clipboard();
  const auto* mimeData = clipboard->mimeData();
  return mimeData && mimeData->hasText();
}

void MapWindow::duplicateSelection()
{
  flushPendingClipSelectionSwap();
  if (canDuplicateSelection())
  {
    const auto isLarge = m_document->map().selection().allBrushes().size() > 4096u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    duplicateSelectedNodes(m_document->map());
  }
}

bool MapWindow::canDuplicateSelection() const
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return false;
  }

  const auto& map = m_document->map();
  return map.selection().hasNodes();
}

void MapWindow::deleteSelection()
{
  if (canDeleteSelection())
  {
    auto& toolBox = m_mapView->toolBox();

    if (toolBox.clipToolActive())
    {
      if (toolBox.clipTool().canRemoveLastPoint())
      {
        toolBox.clipTool().removeLastPoint();
        if (!toolBox.clipTool().canRemoveLastPoint())
        {
          m_dropAutoRepeatKeys = true;
        }
        return;
      }
      if (toolBox.clipTool().hasActiveSubOperation())
      {
        toolBox.clipTool().reset();
        m_dropAutoRepeatKeys = true;
        return;
      }
      if (toolBox.clipTool().hasPendingSelectionSwap())
      {
        toolBox.clipTool().flushPendingSelectionSwap();
      }
    }

    if (toolBox.vertexToolActive())
    {
      toolBox.vertexTool().removeSelection();
    }
    else if (toolBox.edgeToolActive())
    {
      toolBox.edgeTool().removeSelection();
    }
    else if (toolBox.faceToolActive())
    {
      toolBox.faceTool().removeSelection();
    }
    else if (!toolBox.dragging() && !toolBox.anyNodeHandleToolActive())
    {
      auto& map = m_document->map();
      const auto isLarge = map.selection().allBrushes().size() > 4096u;
      const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
      removeSelectedNodes(map);
    }
  }
}

bool MapWindow::canDeleteSelection() const
{
  auto& toolBox = m_mapView->toolBox();
  if (toolBox.dragging())
  {
    return false;
  }

  if (toolBox.clipToolActive())
  {
    return toolBox.clipTool().hasActiveSubOperation()
           || toolBox.clipTool().hasPendingSelectionSwap() || canCutSelection();
  }
  if (toolBox.vertexToolActive())
  {
    return toolBox.vertexTool().canRemoveSelection();
  }
  if (toolBox.edgeToolActive())
  {
    return toolBox.edgeTool().canRemoveSelection();
  }
  if (toolBox.faceToolActive())
  {
    return toolBox.faceTool().canRemoveSelection();
  }
  return canCutSelection();
}

void MapWindow::saveSelectionAsPrefab()
{
  if (canSaveSelectionAsPrefab())
  {
    // the prefab panel reads the saved file into the library
    if (
      auto* prefabPanel =
        dynamic_cast<PrefabPanel*>(m_sidebarManager->panel(PrefabPanel::PanelId)))
    {
      prefabPanel->saveSelectionAsPrefab();
    }
  }
}

bool MapWindow::canSaveSelectionAsPrefab() const
{
  // as the prefab panel's button: a selection and somewhere to save it
  const auto& map = m_document->map();
  const auto& library = map.prefabLibrary();
  return map.selection().hasNodes()
         && (!library.writeRootFor(mdl::PrefabRoot::User).empty()
             || !library.writeRootFor(mdl::PrefabRoot::Mod).empty());
}

void MapWindow::editPrefab(const std::filesystem::path& path)
{
  // PF3: a window of its own on every platform, so this document stays
  m_appController.mapWindowManager().openPrefabEditor(*this, path)
    | kdl::transform_error([&](const auto& e) {
        logger().error() << "Could not open prefab " << path << ": " << e.msg;
        QMessageBox::critical(
          this,
          "TrenchBroom",
          QString::fromStdString(
            fmt::format("Could not open prefab {}: {}", path, e.msg)),
          QMessageBox::Ok);
      });
}

void MapWindow::prefabWasSaved(const std::filesystem::path& path)
{
  if (
    auto* prefabPanel =
      dynamic_cast<PrefabPanel*>(m_sidebarManager->panel(PrefabPanel::PanelId)))
  {
    prefabPanel->prefabWasSaved(path);
  }
}

void MapWindow::setThumbnailGrabberForTesting(ThumbnailGrabber thumbnailGrabber)
{
  m_thumbnailGrabber = std::move(thumbnailGrabber);
}

void MapWindow::selectAll()
{
  if (canSelect())
  {
    selectAllNodes(m_document->map());
  }
}

void MapWindow::selectSiblings()
{
  if (canSelectSiblings())
  {
    selectSiblingNodes(m_document->map());
  }
}

void MapWindow::selectTouching()
{
  if (canSelectByBrush())
  {
    const auto& map = m_document->map();
    const auto isLarge = map.selection().allBrushes().size() > 4096u
                         || map.worldNode().nodeTree().size() > 16384u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    selectTouchingNodes(m_document->map(), true);
  }
}

void MapWindow::selectInside()
{
  if (canSelectByBrush())
  {
    const auto& map = m_document->map();
    const auto isLarge = map.selection().allBrushes().size() > 4096u
                         || map.worldNode().nodeTree().size() > 16384u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    selectContainedNodes(m_document->map(), true);
  }
}

void MapWindow::selectTall()
{
  if (canSelectTall())
  {
    const auto& map = m_document->map();
    const auto isLarge = map.selection().allBrushes().size() > 4096u
                         || map.worldNode().nodeTree().size() > 16384u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    m_mapView->selectTall();
  }
}

void MapWindow::selectByLineNumber()
{
  if (canSelect())
  {
    const auto string = QInputDialog::getText(
      this,
      "Select by Line Numbers",
      "Enter a comma- or space separated list of line numbers.");
    if (!string.isEmpty())
    {
      auto positions = std::vector<size_t>{};
      for (const auto& token : string.split(QRegularExpression{"[, ]"}))
      {
        auto ok = false;
        const auto position = token.toLong(&ok);
        if (ok && position > 0)
        {
          positions.push_back(static_cast<size_t>(position));
        }
      }

      selectNodesWithFilePosition(m_document->map(), positions);
    }
  }
}

void MapWindow::selectInverse()
{
  if (canSelectInverse())
  {
    invertNodeSelection(m_document->map());
  }
}

void MapWindow::selectNone()
{
  if (canDeselect())
  {
    auto& map = m_document->map();
    deselectAll(map);
  }
}

bool MapWindow::canSelect() const
{
  return canChangeSelection();
}

bool MapWindow::canSelectSiblings() const
{
  auto& map = m_document->map();
  return canChangeSelection() && map.selection().hasNodes();
}

bool MapWindow::canSelectByBrush() const
{
  auto& map = m_document->map();
  return canChangeSelection() && map.selection().hasOnlyBrushes();
}

bool MapWindow::canSelectTall() const
{
  auto& map = m_document->map();
  return canChangeSelection() && map.selection().hasOnlyBrushes()
         && m_mapView->canSelectTall();
}

bool MapWindow::canDeselect() const
{
  auto& map = m_document->map();
  return canChangeSelection() && map.selection().hasNodes();
}

bool MapWindow::canChangeSelection() const
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return false;
  }

  auto& map = m_document->map();
  return map.editorContext().canChangeSelection();
}

bool MapWindow::canSelectInverse() const
{
  return canChangeSelection();
}

void MapWindow::groupSelectedObjects()
{
  flushPendingClipSelectionSwap();
  if (canGroupSelectedObjects())
  {
    const auto name = queryGroupName(this, "Unnamed");
    if (!name.empty())
    {
      groupSelectedNodes(m_document->map(), name);
    }
  }
}

bool MapWindow::canGroupSelectedObjects() const
{
  auto& map = m_document->map();
  return map.selection().hasNodes() && !m_mapView->toolBox().dragging()
         && !m_mapView->toolBox().anyNodeHandleToolActive();
}

void MapWindow::ungroupSelectedObjects()
{
  flushPendingClipSelectionSwap();
  if (canUngroupSelectedObjects())
  {
    ungroupSelectedNodes(m_document->map());
  }
}

bool MapWindow::canUngroupSelectedObjects() const
{
  auto& map = m_document->map();
  return map.selection().hasGroups() && !m_mapView->toolBox().dragging()
         && !m_mapView->toolBox().anyNodeHandleToolActive();
}

void MapWindow::renameSelectedGroups()
{
  if (canRenameSelectedGroups())
  {
    auto& map = m_document->map();
    contract_assert(map.selection().hasOnlyGroups());

    const auto suggestion = map.selection().groups.front()->name();
    const auto name = queryGroupName(this, suggestion);
    if (!name.empty())
    {
      mdl::renameSelectedGroups(map, name);
    }
  }
}

bool MapWindow::canRenameSelectedGroups() const
{
  auto& map = m_document->map();
  return map.selection().hasOnlyGroups();
}

void MapWindow::replaceMaterial()
{
  auto dialog = ReplaceMaterialDialog{m_appController, document(), this};
  dialog.exec();
}

void MapWindow::moveSelectedObjects()
{
  flushPendingClipSelectionSwap();
  auto ok = false;
  const auto str = QInputDialog::getText(
    this,
    "Move Objects",
    "Enter coordinates: X Y Z",
    QLineEdit::Normal,
    toString(vm::vec3d{}),
    &ok);
  if (ok)
  {
    if (const auto offset = parse<double, 3>(str))
    {
      auto& map = m_document->map();
      const auto allowCompact =
        map.selection().allBrushes().size()
        > static_cast<size_t>(pref(Preferences::PictureDragThreshold));
      const auto busy = MapDocument::ScopedBusy{*m_document, allowCompact};
      translateSelection(map, *offset, allowCompact);
    }
    else
    {
      QMessageBox::warning(this, "Error", tr("Invalid coordinates: '%1'").arg(str));
    }
  }
}

bool MapWindow::canMoveSelectedObjects() const
{
  auto& map = m_document->map();
  return map.selection().hasNodes() && !m_mapView->toolBox().dragging()
         && !m_mapView->toolBox().anyNodeHandleToolActive();
}

void MapWindow::csgConvexMerge()
{
  if (canDoCsgConvexMerge())
  {
    auto& toolBox = m_mapView->toolBox();

    if (
      toolBox.vertexToolActive() && !toolBox.dragging()
      && toolBox.vertexTool().canMergeSelection())
    {
      toolBox.vertexTool().mergeSelection();
    }
    else if (toolBox.vertexToolActive() && toolBox.vertexTool().canDoCsgConvexMerge())
    {
      toolBox.vertexTool().csgConvexMerge();
    }
    else if (toolBox.edgeToolActive() && toolBox.edgeTool().canDoCsgConvexMerge())
    {
      toolBox.edgeTool().csgConvexMerge();
    }
    else if (toolBox.faceToolActive() && toolBox.faceTool().canDoCsgConvexMerge())
    {
      toolBox.faceTool().csgConvexMerge();
    }
    else
    {
      const auto isLarge = (m_document->map().selection().allBrushes().size()
                            + m_document->map().selection().allPatches().size())
                           > 4096u;
      const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
      mdl::csgConvexMerge(m_document->map());
    }
  }
}

bool MapWindow::canDoCsgConvexMerge() const
{
  if (!m_mapView || m_mapView->toolBox().dragging())
  {
    return false;
  }

  const auto& toolBox = m_mapView->toolBox();
  if (toolBox.dragging())
  {
    return false;
  }
  const auto& map = m_document->map();
  const auto& selection = map.selection();

  return (selection.hasBrushFaces() && selection.brushFaces.size() > 1)
         || (selection.hasOnlyBrushes() && selection.brushes.size() > 1)
         || (selection.hasOnlyPatches() && selection.patches.size() > 1)
         || (!selection.hasNodes() && selection.brushFaces.empty()
             && selection.patchFaces.size() > 1)
         || (toolBox.vertexToolActive() && toolBox.vertexTool().canMergeSelection())
         || (toolBox.vertexToolActive() && toolBox.vertexTool().canDoCsgConvexMerge())
         || (toolBox.edgeToolActive() && toolBox.edgeTool().canDoCsgConvexMerge())
         || (toolBox.faceToolActive() && toolBox.faceTool().canDoCsgConvexMerge());
}

void MapWindow::csgSubtract()
{
  if (canDoCsgSubtract())
  {
    const auto isLarge = m_document->map().selection().allBrushes().size() > 4096u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    mdl::csgSubtract(m_document->map());
  }
}

bool MapWindow::canDoCsgSubtract() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  const auto& selection = map.selection();
  return selection.hasOnlyBrushes() && !selection.brushes.empty();
}

void MapWindow::csgHollow()
{
  if (canDoCsgHollow())
  {
    const auto isLarge = m_document->map().selection().allBrushes().size() > 4096u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    mdl::csgHollow(m_document->map());
  }
}

bool MapWindow::canDoCsgHollow() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  const auto& selection = map.selection();
  return selection.hasOnlyBrushes() && !selection.brushes.empty();
}

void MapWindow::csgIntersect()
{
  if (canDoCsgIntersect())
  {
    const auto isLarge = m_document->map().selection().allBrushes().size() > 4096u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    mdl::csgIntersect(m_document->map());
  }
}

bool MapWindow::canDoCsgIntersect() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  const auto& selection = map.selection();
  return selection.hasOnlyBrushes() && selection.brushes.size() > 1;
}

void MapWindow::snapVerticesToInteger()
{
  if (canSnapVertices())
  {
    auto& map = m_document->map();
    snapVertices(map, 1u);
  }
}

void MapWindow::snapVerticesToGrid()
{
  if (canSnapVertices())
  {
    auto& map = m_document->map();
    snapVertices(map, map.grid().actualSize());
  }
}

bool MapWindow::canSnapVertices() const
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return false;
  }

  const auto& map = m_document->map();
  const auto& selection = map.selection();
  return !selection.allBrushes().empty() || !selection.allPatches().empty();
}

void MapWindow::safeSnapVerticesToInteger()
{
  safeSnapVertices(1.0);
}

void MapWindow::safeSnapVerticesToGrid()
{
  safeSnapVertices(m_document->map().grid().actualSize());
}

void MapWindow::safeSnapVertices(const double snapTo)
{
  if (!canSnapVertices())
  {
    return;
  }

  auto& map = m_document->map();
  if (map.selection().allBrushes().empty())
  {
    snapVertices(map, snapTo);
    return;
  }
  const auto report = mdl::safeSnapVertices(map, snapTo);
  if (!report.error.empty())
  {
    QMessageBox::warning(
      this, "Safe Snap Vertices", QString::fromStdString(report.error), QMessageBox::Ok);
    return;
  }
  if (!report.refused())
  {
    return;
  }

  // Select the brushes that kept the snap from happening, so they can be fixed or left out.
  auto offenders = std::vector<mdl::Node*>{};
  auto seen = std::unordered_set<const mdl::BrushNode*>{};
  auto unselectable = size_t(0);
  for (const auto* brushes : {&report.refusedBrushes, &report.openedContactBrushes})
  {
    for (auto* brushNode : *brushes)
    {
      if (!seen.insert(brushNode).second)
      {
        continue;
      }
      if (map.editorContext().selectable(*brushNode))
      {
        offenders.push_back(brushNode);
      }
      else
      {
        ++unselectable;
      }
    }
  }
  if (!offenders.empty())
  {
    mdl::deselectAll(map);
    mdl::selectNodes(map, offenders);
  }

  auto text = fmt::format("Nothing was snapped to a grid of {}.\n\n", snapTo);
  if (!report.refusedBrushes.empty())
  {
    text += fmt::format(
      "{} of {} {} would change shape or cannot be checked (merging vertices: {}, "
      "changing faces: {}, becoming flat: {}, out of range: {}, inside linked groups: {}, "
      "unlike the stock snap: {}).\n",
      report.refusedBrushes.size(),
      report.brushCount,
      kdl::str_plural(report.brushCount, "brush", "brushes"),
      report.mergeCount,
      report.faceSetCount,
      report.flatCount,
      report.rangeCount,
      report.linkedCount,
      report.stockMismatchCount);
  }
  if (report.openedContactCount > 0)
  {
    text += fmt::format(
      "{} {} with other brushes (touching faces or sealing overlaps) would open.\n",
      report.openedContactCount,
      kdl::str_plural(report.openedContactCount, "contact", "contacts"));
  }
  if (!offenders.empty())
  {
    text += fmt::format(
      "\nThe {} {} now selected.",
      offenders.size(),
      kdl::str_plural(offenders.size(), "brush is", "brushes are"));
  }
  if (unselectable > 0)
  {
    text += fmt::format(
      "\n{} {} cannot be selected (inside a closed group or entity, hidden or locked).",
      unselectable,
      kdl::str_plural(unselectable, "brush", "brushes"));
  }
  if (offenders.empty())
  {
    text += "\nThe selection is unchanged.";
  }
  text +=
    "\n\nIf the selection ends inside connected brushes, such as part of a terrain, extend "
    "it or snap the whole terrain at once. Some checks (seals with other brushes, the stock "
    "snap's faces) run only once the others pass, so snapping again after a fix may list "
    "more.";
  QMessageBox::warning(
    this, "Safe Snap Vertices", QString::fromStdString(text), QMessageBox::Ok);
}

void MapWindow::chunkSelectionToGrid()
{
  if (!canChunkSelectionToGrid())
  {
    return;
  }

  auto& map = m_document->map();
  const auto report = mdl::chunkToGrid(map);
  const auto skipped =
    report.skippedNearCount + report.skippedVolumeCount + report.skippedFailedCount;
  if (report.committed && skipped == 0 && report.notOpaqueCount == 0)
  {
    return;
  }

  // Tell what was left out: a quiet log line is easy to miss on a large selection.
  auto text = report.committed
                ? fmt::format(
                    "Cut {} of {} {} into {} pieces.",
                    report.chunkedCount,
                    report.brushCount,
                    kdl::str_plural(report.brushCount, "brush", "brushes"),
                    report.pieceCount)
                : std::string{"No selected brush was cut."};
  if (report.notOpaqueCount > 0)
  {
    text += fmt::format(
      "\n{} {} left whole: a face's material is translucent, perforated or missing, so the "
      "faces between the pieces would be drawn.",
      report.notOpaqueCount,
      kdl::str_plural(report.notOpaqueCount, "brush was", "brushes were"));
  }
  if (skipped > 0)
  {
    text += fmt::format(
      "\nCuts left out: {} with a vertex within half a unit of the grid plane, {} that "
      "would leave a piece under one cubic unit, {} that failed.",
      report.skippedNearCount,
      report.skippedVolumeCount,
      report.skippedFailedCount);
  }
  QMessageBox::information(
    this, "Chunk Brushes to 512 Grid", QString::fromStdString(text), QMessageBox::Ok);
}

bool MapWindow::canChunkSelectionToGrid() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  return !map.selection().brushes.empty();
}

void MapWindow::convertSelectionToPatches()
{
  if (canConvertSelectionToPatches())
  {
    auto& map = m_document->map();
    mdl::convertSelectionToPatches(map, 3, 3);
  }
}

bool MapWindow::canConvertSelectionToPatches() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  const auto& selection = map.selection();
  return mdl::hasPatchSupport(map.worldNode().mapFormat())
         && selection.hasAnyBrushFaces();
}

void MapWindow::convertAndMergeBrushesToPatches()
{
  if (canConvertAndMergeBrushesToPatches())
  {
    auto& map = m_document->map();
    mdl::convertAndMergeBrushesToPatches(map);
  }
}

bool MapWindow::canConvertAndMergeBrushesToPatches() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  return mdl::hasPatchSupport(map.worldNode().mapFormat())
         && !map.selection().allBrushes().empty();
}

void MapWindow::invertPatches()
{
  if (canInvertPatches())
  {
    auto& map = m_document->map();
    mdl::invertPatches(map);
  }
}

bool MapWindow::canInvertPatches() const
{
  const auto& map = m_document->map();
  return !map.selection().allPatches().empty();
}

void MapWindow::increasePatchSubdivisions()
{
  if (canAdjustPatchSubdivisions())
  {
    auto& map = m_document->map();
    mdl::adjustPatchSubdivisions(map, +1, ui::automaticPatchSubdivisions);
  }
}

void MapWindow::decreasePatchSubdivisions()
{
  if (canAdjustPatchSubdivisions())
  {
    auto& map = m_document->map();
    mdl::adjustPatchSubdivisions(map, -1, ui::automaticPatchSubdivisions);
  }
}

bool MapWindow::canAdjustPatchSubdivisions() const
{
  const auto& map = m_document->map();
  return !map.selection().allPatches().empty()
         && mdl::hasPatchSubdivisionSupport(map.worldNode().mapFormat());
}

void MapWindow::wrapUv(const mdl::UvWrapMode mode, const bool seamlessFit)
{
  if (canWrapUv())
  {
    auto& map = m_document->map();
    const bool wrapFaces =
      mdl::isParallelUvCoordSystem(map.worldNode().mapFormat())
      && map.selection().hasAnyBrushFaces();
    const bool wrapPatches = !map.selection().allPatches().empty();
    if (wrapFaces && wrapPatches)
    {
      auto transaction = mdl::Transaction{map, "Wrap UV"};
      mdl::wrapUv(map, mode, seamlessFit);
      mdl::wrapPatchUv(map, mode, seamlessFit);
      transaction.commit();
    }
    else if (wrapFaces)
    {
      mdl::wrapUv(map, mode, seamlessFit);
    }
    else if (wrapPatches)
    {
      mdl::wrapPatchUv(map, mode, seamlessFit);
    }
  }
}

bool MapWindow::canWrapUv() const
{
  const auto& map = m_document->map();
  return (mdl::isParallelUvCoordSystem(map.worldNode().mapFormat())
          && map.selection().hasAnyBrushFaces())
         || !map.selection().allPatches().empty();
}

void MapWindow::nextHotspotIsland()
{
  if (canCycleHotspotIsland())
  {
    mdl::cycleSelectedHotspotIsland(m_document->map(), 1);
  }
}

void MapWindow::previousHotspotIsland()
{
  if (canCycleHotspotIsland())
  {
    mdl::cycleSelectedHotspotIsland(m_document->map(), -1);
  }
}

void MapWindow::rerollHotspotIsland()
{
  if (canCycleHotspotIsland())
  {
    ++m_hotspotRerollSalt;
    mdl::rerollSelectedHotspotFaces(m_document->map(), m_hotspotRerollSalt);
  }
}

bool MapWindow::canCycleHotspotIsland() const
{
  return m_document != nullptr
         && (m_document->map().selection().hasAnyBrushFaces()
             || !m_document->map().selection().allPatches().empty());
}

void MapWindow::toggleAlignmentLock()
{
  togglePref(Preferences::AlignmentLock);
}

void MapWindow::toggleUvLock()
{
  togglePref(Preferences::UvLock);
}

void MapWindow::toggleShowGrid()
{
  auto& map = m_document->map();
  map.grid().toggleVisible();
}

void MapWindow::toggleSnapToGrid()
{
  auto& map = m_document->map();
  map.grid().toggleSnap();
}

void MapWindow::incGridSize()
{
  if (canIncGridSize())
  {
    auto& map = m_document->map();
    map.grid().incSize();
  }
}

bool MapWindow::canIncGridSize() const
{
  const auto& map = m_document->map();
  return map.grid().size() < mdl::Grid::MaxSize;
}

void MapWindow::decGridSize()
{
  if (canDecGridSize())
  {
    auto& map = m_document->map();
    map.grid().decSize();
  }
}

bool MapWindow::canDecGridSize() const
{
  const auto& map = m_document->map();
  return map.grid().size() > mdl::Grid::MinSize;
}

void MapWindow::setGridSize(const int size)
{
  auto& map = m_document->map();
  map.grid().setSize(size);
}

void MapWindow::moveCameraToNextPoint()
{
  if (canMoveCameraToNextPoint())
  {
    m_mapView->moveCameraToNextTracePoint();
  }
}

bool MapWindow::canMoveCameraToNextPoint() const
{
  return m_mapView->canMoveCameraToNextTracePoint();
}

void MapWindow::moveCameraToPreviousPoint()
{
  if (canMoveCameraToPreviousPoint())
  {
    m_mapView->moveCameraToPreviousTracePoint();
  }
}

bool MapWindow::canMoveCameraToPreviousPoint() const
{
  return m_mapView->canMoveCameraToPreviousTracePoint();
}

void MapWindow::moveCameraToNextAasProblem()
{
  if (auto* aasPanel = qobject_cast<AasPanel*>(m_sidebarManager->panel(AasPanel::PanelId)))
  {
    aasPanel->showNextProblem(1);
  }
}

void MapWindow::moveCameraToPreviousAasProblem()
{
  if (auto* aasPanel = qobject_cast<AasPanel*>(m_sidebarManager->panel(AasPanel::PanelId)))
  {
    aasPanel->showNextProblem(-1);
  }
}

bool MapWindow::canMoveCameraToAasProblem() const
{
  const auto* aasPanel =
    qobject_cast<const AasPanel*>(m_sidebarManager->panel(AasPanel::PanelId));
  return aasPanel && aasPanel->hasProblems();
}

void MapWindow::startAasAreaCommand(const AasAreaCommand command)
{
  if (auto* aasPanel = qobject_cast<AasPanel*>(m_sidebarManager->panel(AasPanel::PanelId)))
  {
    // the panel asks before it writes: show it
    showSidebarPanel(QString::fromLatin1(AasPanel::PanelId));
    aasPanel->startAreaCommand(command);
  }
}

bool MapWindow::canStartAasAreaCommand() const
{
  const auto* aasPanel =
    qobject_cast<const AasPanel*>(m_sidebarManager->panel(AasPanel::PanelId));
  return aasPanel && aasPanel->hasAreaSelection();
}

void MapWindow::reset2dCameras()
{
  if (auto* mapView2d = dynamic_cast<ui::MapView2D*>(currentMapViewBase()))
  {
    m_mapView->reset2dCameras(mapView2d->camera(), true);
  }
}

void MapWindow::terrainCreated()
{
  // from inside the new ground there is nothing to see
  const auto position = vm::vec3d{m_mapView->perspectiveCamera().position()};
  const auto candidates = m_document->map().worldNode().nodeTree().find_containers(position);
  if (std::ranges::any_of(candidates, [&](const auto* node) {
        const auto* brushNode = dynamic_cast<const mdl::BrushNode*>(node);
        return brushNode && brushNode->selected()
               && brushNode->brush().containsPoint(position);
      }))
  {
    focusCameraOnSelection();
  }
  // the next drag moves the new brushes
  m_mapView->activateAndFocus();
}

void MapWindow::focusCameraOnSelection()
{
  if (canFocusCamera())
  {
    m_mapView->focusCameraOnSelection(true);
  }
}

bool MapWindow::canFocusCamera() const
{
  auto& map = m_document->map();
  return map.selection().hasNodes();
}

void MapWindow::moveCameraToPosition()
{
  auto ok = false;
  const auto str = QInputDialog::getText(
    this,
    "Move Camera",
    "Enter a position (x y z) for the camera.",
    QLineEdit::Normal,
    toString(vm::vec3d{}),
    &ok);
  if (ok)
  {
    if (const auto position = parse<float, 3>(str))
    {
      m_mapView->moveCameraToPosition(*position, true);
    }
  }
}

void MapWindow::isolateSelection()
{
  if (canIsolateSelection())
  {
    isolateSelectedNodes(m_document->map());
  }
}

bool MapWindow::canIsolateSelection() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  return map.selection().hasNodes();
}

void MapWindow::hideSelection()
{
  if (canHideSelection())
  {
    hideSelectedNodes(m_document->map());
  }
}

bool MapWindow::canHideSelection() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging() || m_mapView->toolBox().anyNodeHandleToolActive()))
  {
    return false;
  }

  const auto& map = m_document->map();
  return map.selection().hasNodes();
}

void MapWindow::showAll()
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return;
  }

  showAllNodes(m_document->map());
}

void MapWindow::showSidebarPanel(const QString& panelId)
{
  m_sidebarManager->showPanel(panelId);
}

void MapWindow::toggleToolbar()
{
  m_toolBar->setVisible(!m_toolBar->isVisible());
}

bool MapWindow::toolbarVisible() const
{
  return m_toolBar->isVisible();
}

void MapWindow::toggleToolSidebar()
{
  // by the hidden flag like the inspector, so that it also toggles while the window is
  // not shown yet
  m_toolSidebar->setHidden(!m_toolSidebar->isHidden());
}

bool MapWindow::toolSidebarVisible() const
{
  return m_toolSidebar->isVisible();
}

void MapWindow::openEntityProperties()
{
  if (!m_entityPropertiesDialog)
  {
    m_entityPropertiesDialog = new EntityPropertiesDialog{*m_document, this};
  }
  const QWidget* refViewport =
    m_mapView ? static_cast<const QWidget*>(m_mapView) : centralWidget();
  m_entityPropertiesDialog->openForViewport(refViewport);
}

EntityPropertiesDialog* MapWindow::entityPropertiesDialog() const
{
  return m_entityPropertiesDialog.data();
}

void MapWindow::openTextureDoc()
{
  auto dlg = TextureDocStartDialog{m_appController, *m_document, this};
  if (dlg.exec() != QDialog::Accepted)
  {
    return;
  }

  const auto choice = dlg.choice();
  if (choice.action == TextureDocStartAction::EditExisting)
  {
    openHotspotSheetInTextureDoc(choice.existingSheetPath);
    return;
  }

  auto* win =
    new TextureDocWindow{m_appController, *m_document, m_hotspotLibraryController, nullptr};
  if (choice.action == TextureDocStartAction::OpenMaterialAssembler)
  {
    win->openMaterialAssembler(true);
  }
  else if (choice.action == TextureDocStartAction::CreateSingleSource)
  {
    win->openNewSingleSource(choice.baseMaterialName);
  }
  else
  {
    win->openNewMultiSource(choice.layoutPreset);
  }
  win->show();
  win->raise();
  win->activateWindow();
}

void MapWindow::importDroppedMaterialImages(
  const std::vector<std::filesystem::path>& paths)
{
  if (paths.empty())
  {
    return;
  }

  // D-MA-7: window open state decides — if Material Assembler is already open for this
  // document, add to it; otherwise open a new Material Assembler material.
  if (auto* openWin =
        HotspotEditorRegistry::instance().activeMaterialAssemblerWindow(m_document.get()))
  {
    openWin->show();
    openWin->raise();
    openWin->activateWindow();
    openWin->importImagesToMaterialAssembler(paths, false);
    return;
  }

  auto* win =
    new TextureDocWindow{m_appController, *m_document, m_hotspotLibraryController, nullptr};
  win->show();
  win->raise();
  win->activateWindow();
  win->importImagesToMaterialAssembler(paths, true);
}

void MapWindow::openHotspotSheetInTextureDoc(const std::filesystem::path& path)
{
  if (path.empty())
  {
    return;
  }
  if (HotspotEditorRegistry::instance().raiseWindowForSheet(path))
  {
    return;
  }
  auto* win =
    new TextureDocWindow{m_appController, *m_document, m_hotspotLibraryController, nullptr};
  if (win->openExistingSheet(path))
  {
    win->show();
    win->raise();
    win->activateWindow();
  }
  else
  {
    delete win;
  }
}

HotspotLibraryController* MapWindow::hotspotLibraryController() const
{
  return m_hotspotLibraryController;
}

void MapWindow::toggleGeometryToolsPalette()
{
  if (!m_geometryToolsDock)
  {
    return;
  }

  if (m_geometryToolsDock->isVisible())
  {
    m_geometryToolsDock->hideFromTool();
    if (m_mapView && m_mapView->toolBox().anyGeometryToolActive())
    {
      m_mapView->toolBox().deactivateGeometryTools();
    }
  }
  else
  {
    if (m_geometryToolsDock->isFloating() && !m_geometryDockPositioned)
    {
      m_geometryDockPositioned = true;
      const auto topLeft = mapToGlobal(QPoint{
        std::max(16, width() - m_geometryToolsDock->sizeHint().width() - 32), 72});
      m_geometryToolsDock->move(topLeft);
    }
    m_geometryToolsDock->showManually();
    if (m_mapView && !m_mapView->toolBox().anyGeometryToolActive())
    {
      if (m_mapView->toolBox().canToggleShearTool())
      {
        m_mapView->toolBox().toggleShearTool();
      }
      else if (m_mapView->toolBox().canToggleClipTool())
      {
        m_mapView->toolBox().toggleClipTool();
      }
    }
  }
  if (m_mapView && isVisible())
  {
    activateWindow();
    m_mapView->activateAndFocus();
  }
  updateActionStateDelayed();
}

bool MapWindow::geometryToolsPaletteVisible() const
{
  return m_geometryToolsDock && m_geometryToolsDock->isVisible();
}

void MapWindow::toggleBrushToolPalette()
{
  if (!m_brushToolDock)
  {
    return;
  }

  const bool brushOrCurveActive =
    m_mapView
    && (m_mapView->toolBox().assembleBrushToolActive()
        || m_mapView->toolBox().curveShapeToolActive());

  if (m_brushToolDock->isVisible() && brushOrCurveActive)
  {
    if (m_mapView->toolBox().dragging())
    {
      if (auto* view = currentMapViewBase())
      {
        view->cancel();
      }
      else if (auto* firstView = m_mapView->firstMapViewBase())
      {
        firstView->cancel();
      }
    }
    m_brushToolDock->hideFromTool();
    if (m_mapView->toolBox().assembleBrushToolActive())
    {
      m_mapView->toolBox().toggleAssembleBrushTool();
    }
    else if (m_mapView->toolBox().curveShapeToolActive())
    {
      m_mapView->toolBox().toggleCurveShapeTool();
    }
  }
  else
  {
    if (m_brushToolDock->isFloating() && !m_brushDockPositioned)
    {
      m_brushDockPositioned = true;
      const auto topLeft = mapToGlobal(QPoint{
        std::max(16, width() - m_brushToolDock->sizeHint().width() - 32), 72});
      m_brushToolDock->move(topLeft);
    }
    m_brushToolDock->showManually();
    if (m_mapView && !brushOrCurveActive)
    {
      m_mapView->toolBox().activateAssembleBrushTool();
    }
  }
  if (m_mapView && isVisible())
  {
    activateWindow();
    m_mapView->activateAndFocus();
  }
  updateActionStateDelayed();
}

void MapWindow::toggleInfoPanels()
{
  toggleDockGroup(infoPanelIds(), m_infoPanelsToRestore);
}

bool MapWindow::infoPanelsVisible() const
{
  return dockGroupVisible(infoPanelIds());
}

void MapWindow::toggleInspectorPanels()
{
  toggleDockGroup(inspectorPanelIds(), m_inspectorPanelsToRestore);
}

bool MapWindow::inspectorPanelsVisible() const
{
  return dockGroupVisible(inspectorPanelIds());
}

void MapWindow::toggleDockGroup(
  const std::vector<QString>& panelIds, DockGroupRestoreSet& restoreSet)
{
  if (dockGroupVisible(panelIds))
  {
    // remember the open docks to bring back, and which of them could be seen
    restoreSet = {};
    for (const auto& panelId : panelIds)
    {
      const auto* dock = sidebarDock(*m_sidebarManager, panelId);
      if (!dock->isHidden())
      {
        auto& panelIdsOfKind =
          dock->toggleViewAction()->isChecked() ? restoreSet.front : restoreSet.behind;
        panelIdsOfKind.push_back(panelId);
      }
    }

    for (const auto& panelId : panelIds)
    {
      sidebarDock(*m_sidebarManager, panelId)->hide();
    }
  }
  else
  {
    auto panelIdsToShow = restoreSet.front;
    panelIdsToShow.insert(
      panelIdsToShow.end(), restoreSet.behind.begin(), restoreSet.behind.end());
    if (panelIdsToShow.empty())
    {
      panelIdsToShow = panelIds;
    }

    for (const auto& panelId : panelIdsToShow)
    {
      sidebarDock(*m_sidebarManager, panelId)->show();
    }

    // a dock shown into its tab group does not come to the front, and raising each in
    // turn would leave the last one in front, so only the docks that were in front are
    // raised, after all are shown; they are in different groups. Without them, each
    // group keeps its current tab.
    for (const auto& panelId : restoreSet.front)
    {
      sidebarDock(*m_sidebarManager, panelId)->raise();
    }

    restoreSet = {};
  }
}

bool MapWindow::dockGroupVisible(const std::vector<QString>& panelIds) const
{
  // by the hidden flag, so that it also holds while the window is not shown yet
  return std::ranges::any_of(panelIds, [&](const auto& panelId) {
    return !sidebarDock(*m_sidebarManager, panelId)->isHidden();
  });
}

void MapWindow::toggleMaximizeCurrentView()
{
  m_mapView->toggleMaximizeCurrentView();
}

bool MapWindow::currentViewMaximized() const
{
  return m_mapView->currentViewMaximized();
}

void MapWindow::showCompileDialog()
{
  if (!m_compilationDialog)
  {
    m_compilationDialog = new CompilationDialog{
      m_appController,
      *m_document,
      [this]() -> const gl::PerspectiveCamera& { return m_mapView->perspectiveCamera(); },
      this};
    connect(
      m_compilationDialog,
      &CompilationDialog::compilationProfileStarted,
      this,
      [this](const std::string& profileName) {
        setLastCompilationProfileName(profileName);
      });
  }

  if (const auto* profile = lastCompilationProfile())
  {
    m_compilationDialog->selectProfile(*profile);
  }
  else
  {
    m_compilationDialog->selectFirstProfile();
  }

  showModelessDialog(m_compilationDialog);
}

void MapWindow::rerunLastCompilation()
{
  if (m_lastCompilationProfileName)
  {
    showCompileDialog();

    if (const auto* profile = lastCompilationProfile())
    {
      m_compilationDialog->selectProfile(*profile);
      m_compilationDialog->runSelectedProfile();
    }
  }
}

bool MapWindow::hasLastCompilationProfile() const
{
  return lastCompilationProfile() != nullptr;
}

const mdl::CompilationProfile* MapWindow::lastCompilationProfile() const
{
  if (m_lastCompilationProfileName)
  {
    const auto& compilationProfiles =
      m_document->map().gameInfo().compilationConfig.profiles;

    if (const auto iLastCompilationProfile = std::ranges::find_if(
          compilationProfiles,
          [&](const auto& profile) {
            return profile.name == *m_lastCompilationProfileName;
          });
        iLastCompilationProfile != compilationProfiles.end())
    {
      return &*iLastCompilationProfile;
    }
  }

  return nullptr;
}

void MapWindow::setLastCompilationProfileName(std::string name)
{
  m_lastCompilationProfileName = std::move(name);

  const auto key =
    lastCompilationProfileSettingsKey(m_document->map().gameInfo().gameConfig.name);

  auto settings = QSettings{};
  settings.setValue(key, QString::fromStdString(*m_lastCompilationProfileName));

  updateRerunAction();
}

void MapWindow::loadLastCompilationProfileName()
{
  const auto key =
    lastCompilationProfileSettingsKey(m_document->map().gameInfo().gameConfig.name);

  const auto settings = QSettings{};
  const auto value = settings.value(key);

  m_lastCompilationProfileName =
    value.isValid() ? std::optional{value.toString().toStdString()} : std::nullopt;

  updateRerunAction();
}

void MapWindow::updateRerunAction()
{
  if (m_rerunAction)
  {
    m_rerunAction->setText(
      m_lastCompilationProfileName
        ? tr("Re-run \"%1\"...")
            .arg(QString::fromStdString(*m_lastCompilationProfileName))
        : tr("Re-run compilation..."));
  }

  updateActionState();
}

bool MapWindow::closeCompileDialog()
{
  if (!m_compilationDialog)
  {
    return true;
  }

  if (m_compilationDialog->close())
  {
    m_compilationDialog->deleteLater();
    m_compilationDialog = nullptr;
    return true;
  }

  return false;
}

QuickCompileDialog& MapWindow::ensureQuickCompileDialog()
{
  if (!m_quickCompileDialog)
  {
    m_quickCompileDialog = new QuickCompileDialog{
      m_appController,
      *m_document,
      [this]() -> const gl::PerspectiveCamera& { return m_mapView->perspectiveCamera(); },
      [this]() { return prepareForQuickCompile(); },
      this};
  }
  return *m_quickCompileDialog;
}

bool MapWindow::prepareForQuickCompile()
{
  if (isLoadingDocument() || isPastingDocument())
  {
    return false;
  }

  if (m_compilationDialog && m_compilationDialog->running())
  {
    QMessageBox::information(
      this,
      tr("Compile already running"),
      tr("A compilation is already running in the Compile dialog. Stop it before "
         "starting Compile and Launch."));
    showModelessDialog(m_compilationDialog);
    return false;
  }

  if (m_quickCompileDialog && m_quickCompileDialog->running())
  {
    showModelessDialog(m_quickCompileDialog);
    return false;
  }

  auto& map = m_document->map();
  if (const auto saveRes = map.waitForPendingSaves(); !saveRes)
  {
    QMessageBox::critical(
      this,
      "TrenchBroom",
      tr("Cannot compile: pending save failed (%1)")
        .arg(QString::fromStdString(std::get<Error>(saveRes.error()).msg)),
      QMessageBox::Ok);
    return false;
  }

  if (!map.persistent())
  {
    if (!saveDocumentAs(true))
    {
      return false;
    }
  }
  else if (map.modified())
  {
    if (!saveDocument(true))
    {
      return false;
    }
  }

  return true;
}

void MapWindow::compileAndLaunch()
{
  if (!prepareForQuickCompile())
  {
    return;
  }

  auto& dialog = ensureQuickCompileDialog();
  showModelessDialog(&dialog);
  dialog.startCompileAndLaunch(false);
}

void MapWindow::showQuickCompileDialog()
{
  auto& dialog = ensureQuickCompileDialog();
  showModelessDialog(&dialog);
}

bool MapWindow::closeQuickCompileDialog()
{
  if (!m_quickCompileDialog)
  {
    return true;
  }

  return m_quickCompileDialog->close();
}

bool MapWindow::isQuickCompileRunning() const
{
  return m_quickCompileDialog && m_quickCompileDialog->running();
}

void MapWindow::showLaunchEngineDialog()
{
  auto dialog = LaunchGameEngineDialog{m_appController, document(), this};
  dialog.exec();
}

namespace
{

const gl::Material* materialToReveal(const mdl::Map& map)
{
  const auto& selection = map.selection();

  const auto allBrushFaces = selection.allBrushFaces();
  const auto allPatches = selection.allPatches();
  if (allBrushFaces.empty() && allPatches.empty())
  {
    return nullptr;
  }

  const auto* firstMaterial =
    !allBrushFaces.empty() ? allBrushFaces.front().face().material()
                           : allPatches.front()->patch().material();
  if (!firstMaterial)
  {
    return nullptr;
  }

  const auto allFacesMatch = std::ranges::all_of(
    allBrushFaces,
    [&](const auto& face) { return face.face().material() == firstMaterial; });
  const auto allPatchesMatch = std::ranges::all_of(
    allPatches,
    [&](const auto* patchNode) { return patchNode->patch().material() == firstMaterial; });

  return (allFacesMatch && allPatchesMatch) ? firstMaterial : nullptr;
}

} // namespace

bool MapWindow::canRevealMaterial() const
{
  return materialToReveal(m_document->map()) != nullptr;
}

void MapWindow::revealMaterial()
{
  if (const auto* material = materialToReveal(m_document->map()))
  {
    revealMaterial(material);
  }
}

void MapWindow::revealMaterial(const gl::Material* material)
{
  showSidebarPanel(FaceInspector::PanelId);
  faceInspector()->revealMaterial(material);
}

void MapWindow::debugPrintVertices()
{
  const auto& selection = m_document->map().selection();
  if (selection.hasBrushFaces())
  {
    for (const auto& handle : selection.brushFaces)
    {
      auto str = std::stringstream{};
      str.precision(17);
      for (const auto* vertex : handle.face().vertices())
      {
        str << "(" << vertex->position() << ") ";
      }
      logger().info() << str.str();
    }
  }
  else if (selection.hasBrushes())
  {
    for (const auto* brushNode : selection.brushes)
    {
      const auto& brush = brushNode->brush();

      auto str = std::stringstream{};
      str.precision(17);
      for (const auto* vertex : brush.vertices())
      {
        str << vertex->position() << " ";
      }
      logger().info() << str.str();
    }
  }
}

void MapWindow::debugCreateBrush()
{
  auto ok = false;
  const auto str = QInputDialog::getText(
    this,
    "Create Brush",
    "Enter a list of at least 4 points (x y z) (x y z) ...",
    QLineEdit::Normal,
    "",
    &ok);
  if (ok)
  {
    auto positions = std::vector<vm::vec3d>{};
    vm::parse_all<double, 3>(str.toStdString(), std::back_inserter(positions));

    createBrush(m_document->map(), positions);
  }
}

void MapWindow::debugCreateCube()
{
  auto ok = false;
  const auto str = QInputDialog::getText(
    this, "Create Cube", "Enter bounding box size", QLineEdit::Normal, "", &ok);
  if (ok)
  {
    const auto size = str.toDouble();
    const auto bounds = vm::bbox3d{size / 2.0};
    const auto positions = bounds.vertices() | kdl::ranges::to<std::vector>();

    createBrush(m_document->map(), positions);
  }
}

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wold-style-cast"
#pragma clang diagnostic ignored "-Wcast-qual"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#endif
static void debugSegfault()
{
  volatile void* test = nullptr;
  printf("%p\n", *((void**)test));
}
#ifdef __clang__
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

[[noreturn]] static void debugException()
{
  const auto e = std::runtime_error{"Let's crash!"};
  throw e;
}

void MapWindow::debugCrash()
{
  auto items = QStringList{};
  items << "Null pointer dereference"
        << "Unhandled exception"
        << "Contract failed";

  bool ok;
  const auto item =
    QInputDialog::getItem(this, "Crash", "Choose a crash type", items, 0, false, &ok);
  if (ok)
  {
    const auto idx = items.indexOf(item);
    if (idx == 0)
    {
      debugSegfault();
    }
    else if (idx == 1)
    {
      debugException();
    }
    else if (idx == 2)
    {
      contract_assert(false);
    }
  }
}

void MapWindow::debugThrowExceptionDuringCommand()
{
  auto& map = m_document->map();
  map.throwExceptionDuringCommand();
}

void MapWindow::debugSetWindowSize()
{
  auto ok = false;
  const auto str = QInputDialog::getText(
    this, "Window Size", "Enter Size (W H)", QLineEdit::Normal, "1920 1080", &ok);
  if (ok)
  {
    if (const auto size = parse<int, 2>(str))
    {
      resize(size->x(), size->y());
    }
  }
}

void MapWindow::debugShowPalette()
{
  auto* window = new DebugPaletteWindow{this};
  showModelessDialog(window);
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

bool MapWindow::canCompile() const
{
  const auto& map = m_document->map();
  return map.persistent() && !m_prefabEditor;
}

bool MapWindow::canLaunch() const
{
  const auto& map = m_document->map();
  return map.persistent() && !m_prefabEditor;
}

void MapWindow::updatePrefabMetadata()
{
  // DD-30: _tb_prefab_saved keeps the time of the snapshot, so a save of an unmodified
  // prefab writes the file as it was and adds no undo step
  auto& map = m_document->map();
  if (!map.modified())
  {
    return;
  }

  auto& worldNode = map.worldNode();
  const auto& worldEntity = worldNode.entity();
  const auto* kind = worldEntity.property(mdl::PrefabPropertyKeys::Kind);
  const auto* bodyNode = singleBodyNode(worldNode);

  if (kind && *kind == mdl::PrefabPropertyValues::KindAssembly)
  {
    // R8-app-2: a placement is a copy of the one group, so a node outside it would be
    // lost, and a body of another shape cannot be placed or refreshed at all
    if (!dynamic_cast<const mdl::GroupNode*>(bodyNode))
    {
      warnMalformedPrefabBody(
        tr("Prefab %1 is an assembly, but it no longer holds exactly one group")
          .arg(QString::fromStdString(map.filename())));
    }
    return;
  }

  if (!kind || *kind != mdl::PrefabPropertyValues::KindEntity)
  {
    // only an entity snapshot has a key that an edit can make stale
    return;
  }

  const auto* entityNode = dynamic_cast<const mdl::EntityNode*>(bodyNode);
  if (!entityNode)
  {
    warnMalformedPrefabBody(
      tr("Prefab %1 is an entity snapshot, but it no longer holds exactly one entity")
        .arg(QString::fromStdString(map.filename())));
    return;
  }

  // R1-pf3-11: the class that savePrefab wrote, which a plain save would keep as it was
  const auto& className = entityNode->entity().classname();
  if (const auto* oldClassName = worldEntity.property(mdl::PrefabPropertyKeys::Class);
      oldClassName && *oldClassName == className)
  {
    return;
  }

  auto newWorldEntity = worldEntity;
  newWorldEntity.addOrUpdateProperty(mdl::PrefabPropertyKeys::Class, className);

  auto transaction = mdl::Transaction{map, "Update Prefab Metadata"};
  if (!mdl::updateNodeContents(
        map,
        "Update Prefab Metadata",
        {{&worldNode, mdl::NodeContents{std::move(newWorldEntity)}}}))
  {
    transaction.cancel();
    return;
  }
  transaction.commit();
}

void MapWindow::warnMalformedPrefabBody(const QString& message)
{
  logger().warn() << message.toStdString();
  statusBar()->showMessage(message, 5000);
}

void MapWindow::finishPrefabSave()
{
  if (const auto mapPath = std::exchange(m_pendingPrefabSavePath, std::nullopt))
  {
    // the thumbnail first, so that the library reads it with the file
    if (std::exchange(m_prefabSaveWritesThumbnail, false))
    {
      writePrefabThumbnail(*mapPath);
    }
    m_appController.mapWindowManager().prefabWasSaved(*mapPath);
  }
}

void MapWindow::writePrefabThumbnail(const std::filesystem::path& mapPath)
{
  const auto thumbnailPath = kdl::path_replace_extension(mapPath, ".png");

  // DD-38: a thumbnail that the editor did not write is the user's (C1)
  auto ec = std::error_code{};
  if (std::filesystem::is_regular_file(thumbnailPath, ec))
  {
    auto reader = QImageReader{pathAsQString(thumbnailPath)};
    if (reader.text(ThumbnailMarkerKey) != ThumbnailMarkerValue)
    {
      const auto message =
        tr(
          "Kept thumbnail %1, which the prefab editor did not write; delete it to have "
          "the next save write one")
          .arg(pathAsQString(thumbnailPath.filename()));
      logger().info() << message.toStdString();
      statusBar()->showMessage(message, 5000);
      return;
    }
  }

  auto image = m_thumbnailGrabber ? m_thumbnailGrabber() : grabThumbnail();
  if (image.isNull())
  {
    const auto message = tr("No thumbnail saved: no 3D view is shown");
    logger().info() << message.toStdString();
    statusBar()->showMessage(message, 5000);
    return;
  }

  if (image.width() > ThumbnailSize || image.height() > ThumbnailSize)
  {
    image = image.scaled(
      ThumbnailSize, ThumbnailSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
  }
  image.setText(ThumbnailMarkerKey, ThumbnailMarkerValue);

  // written beside the file and renamed, so that the library never reads half of it;
  // not with WritableFileSystem::createFileAtomic, which writes text (H-PF3-5)
  auto file = QSaveFile{pathAsQString(thumbnailPath)};
  auto error = std::optional<QString>{};
  if (!file.open(QIODevice::WriteOnly))
  {
    error = file.errorString();
  }
  else if (!image.save(&file, "PNG"))
  {
    // R1-pf3-7: the file's error, if writing failed, or else the encoder's, which says
    // nothing
    error =
      file.error() != QFileDevice::NoError ? file.errorString() : tr("PNG encode failed");
    file.cancelWriting();
  }
  else if (!file.commit())
  {
    error = file.errorString();
  }

  if (error)
  {
    const auto message = tr("Could not write thumbnail %1: %2")
                           .arg(pathAsQString(thumbnailPath.filename()), *error);
    logger().error() << message.toStdString();
    statusBar()->showMessage(message, 5000);
    return;
  }
  logger().info() << "Saved thumbnail " << thumbnailPath;
}

QImage MapWindow::grabThumbnail()
{
  // one pane cycles through its views, so the 3D view may be there but not shown
  const auto views = m_mapView->findChildren<MapView3D*>();
  const auto it =
    std::ranges::find_if(views, [](const auto* view) { return view->isVisible(); });
  return it != views.end() ? (*it)->grabFramebuffer() : QImage{};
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
