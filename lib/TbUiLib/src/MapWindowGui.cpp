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

#include <QApplication>
#include <QComboBox>
#include <QDataStream>
#include <QDockWidget>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayout>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QStatusBar>
#include <QString>
#include <QStringList>
#include <QTabWidget>
#include <QTimer>
#include <QToolBar>
#include <QVariant>

#include "ui/MapWindow.h"
#include "MapWindow_local.h"

#include "base/PreferenceManager.h"
#include "gl/PerspectiveCamera.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityNodeBase.h"
#include "mdl/GameInfo.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Node.h"
#include "mdl/PatchNode.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "ui/Action.h"
#include "ui/ActionBuilder.h"
#include "ui/ActionExecutionContext.h"
#include "ui/ActionManager.h"
#include "ui/AppController.h"
#include "ui/AssembleBrushTool.h"
#include "ui/AssemblePatchTool.h"
#include "ui/BrushToolPalette.h"
#include "ui/Console.h"
#include "ui/CreatePrefabTool.h"
#include "ui/CurveShapeTool.h"
#include "ui/EntityInspector.h"
#include "ui/EntityPropertiesDialog.h"
#include "ui/FaceInspector.h"
#include "ui/GeometryToolsPalette.h"
#include "ui/EntityEditorRegistry.h"
#include "ui/EntityEditorWindow.h"
#include "ui/HotspotEditorRegistry.h"
#include "ui/HotspotInspector.h"
#include "ui/HotspotLibraryController.h"
#include "ui/ImageUtils.h"
#include "ui/IssueBrowser.h"
#include "ui/MapDocument.h"
#include "ui/MapInspector.h"
#include "ui/MapViewBase.h"
#include "ui/MapViewToolBox.h"
#include "ui/PatchToolPalette.h"
#include "ui/PrefabPanel.h"
#include "ui/QPathUtils.h"
#include "ui/QStyleUtils.h"
#include "ui/SculptPaintPalette.h"
#include "ui/SculptPaintTool.h"
#include "ui/SidebarManager.h"
#include "ui/SidebarPanel.h"
#include "ui/SidebarPanels.h"
#include "ui/SignalDelayer.h"
#include "ui/SwitchableMapViewContainer.h"
#include "ui/TerrainPanel.h"
#include "ui/TextureDocStartDialog.h"
#include "ui/TextureDocWindow.h"
#include "ui/ToolSidebar.h"
#include "ui/ToolSidebarConfig.h"
#include "ui/WidgetState.h"
#include "update/Updater.h"

#ifdef TB_ENABLE_LIT_PREVIEW
#include "ui/LitPreviewPanel.h"
#endif

#include "kd/contracts.h"
#include "kd/invoke.h"
#include "kd/overload.h"
#include "kd/ranges/to.h"
#include "kd/set_temp.h"
#include "kd/string_format.h"
#include "kd/string_utils.h"
#include "kd/vector_utils.h"

#include <algorithm>
#include <optional>
#include <ranges>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tb::ui
{
using namespace map_window_detail;

namespace
{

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

} // namespace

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

void MapWindow::openEntityEditor()
{
  if (auto* existing =
        EntityEditorRegistry::instance().windowForDocument(m_document.get()))
  {
    existing->show();
    existing->raise();
    existing->activateWindow();
    return;
  }

  auto* win = new EntityEditorWindow{m_appController, *m_document, nullptr};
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

} // namespace tb::ui
