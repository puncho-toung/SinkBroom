/*
 Copyright (C) 2026 Kristian Duske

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

#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QComboBox>
#include <QDataStream>
#include <QDockWidget>
#include <QGuiApplication>
#include <QIODevice>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QResizeEvent>
#include <QScreen>
#include <QSettings>
#include <QStatusBar>
#include <QTabWidget>
#include <QTest>
#include <QTextEdit>
#include <QToolBar>
#include <QToolButton>
#include <QWidgetAction>

#include "TestEnvironment.h"
#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "base/Result.h"
#include "fs/TestEnvironment.h"
#include "gl/Camera.h"
#include "gl/GlManager.h"
#include "gl/Material.h"
#include "gl/Resource.h"
#include "gl/ResourceManager.h"
#include "gl/TestGl.h"
#include "gl/TestUtils.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "gl/Vbo.h"
#include "gl/VboManager.h"
#include "mdl/BezierPatch.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/GameConfigFixture.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/NodeHandleManager.h"
#include "mdl/NodeHandles.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/Selection.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "ui/ActionContext.h"
#include "ui/AppController.h"
#include "ui/AppControllerFixture.h"
#include "ui/AssembleBrushTool.h"
#include "ui/BrushToolPalette.h"
#include "ui/CatchConfig.h"
#include "ui/ClipTool.h"
#include "ui/Console.h"
#include "ui/DrawShapeTool.h"
#include "ui/DrawShapeToolExtensionKind.h"
#include "ui/DrawShapeToolExtensionManager.h"
#include "ui/DrawShapeToolParameters.h"
#include "ui/EntityInspector.h"
#include "ui/EntityPropertiesDialog.h"
#include "ui/FaceInspector.h"
#include "ui/GeometryToolsPalette.h"
#include "ui/GestureTracker.h"
#include "ui/GlFunctions.h"
#include "ui/GlQt.h"
#include "ui/InputState.h"
#include "ui/IssueBrowser.h"
#include "ui/LightEditorPanel.h"
#include "ui/LightVolumeTool.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/MapInspector.h"
#include "ui/MapView2D.h"
#include "ui/MapViewBar.h"
#include "ui/MapViewBase.h"
#include "ui/MapViewLayout.h"
#include "ui/MapViewToolBox.h"
#include "ui/MapWindow.h"
#include "ui/MoveObjectsTool.h"
#include "ui/ObjExportDialog.h"
#include "ui/PrefabPanel.h"
#include "ui/RadialMenuConfig.h"
#include "ui/RadialMenuWidget.h"
#include "ui/RecentDocuments.h"
#include "ui/RenderView.h"
#include "ui/SidebarManager.h"
#include "ui/SwitchableMapViewContainer.h"
#include "ui/ToolChain.h"
#include "ui/ToolSidebarConfig.h"
#include "ui/ToolController.h"
#include "ui/ToolSidebar.h"
#include "ui/ToolSidebarConfig.h"
#include "ui/VertexTool.h"

#ifdef TB_ENABLE_LIT_PREVIEW
#include "ui/LitPreviewPanel.h"
#endif

#include "kd/invoke.h"
#include "kd/ranges/contains.h"
#include "kd/result.h"

#include "vm/bbox.h"
#include "vm/ray.h"
#include "vm/vec.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{

// Simple resource type for testing resource processing
struct TestResource
{
  void upload(gl::Gl&) const {}
  void drop(gl::Gl&) const {}
};

namespace
{

const auto ToolSidebarExpandedKey = QString{"Windows/MapWindow_ToolSidebar/Expanded"};

// the docks of the built-in panels; the lit preview's exists with its build switch only
#ifdef TB_ENABLE_LIT_PREVIEW
constexpr auto SidebarDockCount = qsizetype{11};
#else
constexpr auto SidebarDockCount = qsizetype{10};
#endif

const auto DockLayoutVersionKey = QString{"Windows/MapWindow/DockLayoutVersion"};
const auto OldInspectorKey = QString{"Windows/Inspector/State"};
const auto OldInspectorPageKey = QString{"Windows/Inspector_TabBook/State"};
const auto OldInfoPanelKey = QString{"Windows/MapWindow_InfoPanel/State"};
const auto OldInfoPanelPageKey = QString{"Windows/InfoPanel_TabBook/State"};

/**
 * The keys that the window restores when it is built and that saveWindowState writes,
 * the Face inspector's material tab, which the panel restores when it is built and saves
 * when it goes, and the keys of the inspector and of the info panel from before their
 * pages were docks, which the window reads once and which the test settings may hold
 * from a build of that time. Windows/MapWindow_VerticalSplitterSplitter/State is the key
 * of the splitter that held the info panel before it was a dock; the window no longer
 * reads or writes it, and it stays here because the settings may still hold it.
 */
const auto WindowStateKeys = std::vector<QString>{
  "Windows/MapWindow/Geometry",
  "Windows/MapWindow/State",
  DockLayoutVersionKey,
  "Windows/MapWindow_VerticalSplitterSplitter/State",
  "Windows/FaceInspector_TabBook/State",
  OldInspectorKey,
  OldInspectorPageKey,
  OldInfoPanelKey,
  OldInfoPanelPageKey,
};

void removeWindowStateKeys()
{
  auto settings = QSettings{};
  for (const auto& key : WindowStateKeys)
  {
    settings.remove(key);
  }
}

/**
 * Writes the state of the inspector or of the info panel from before their pages were
 * docks, as Inspector::saveState, InfoPanel::saveState and TabBook::saveState wrote it.
 */
template <typename T>
void writeOldState(const QString& key, const T& value)
{
  auto state = QByteArray{};
  {
    auto stream = QDataStream{&state, QIODevice::WriteOnly};
    stream << value;
  }
  QSettings{}.setValue(key, state);
}

QMenu* findViewMenu(const MapWindow& window)
{
  for (auto* action : window.menuBar()->actions())
  {
    if (action->text() == "View")
    {
      return QMenu::menuInAction(action);
    }
  }
  return nullptr;
}

QAction* findViewMenuAction(const MapWindow& window, const QString& text)
{
  auto* viewMenu = findViewMenu(window);
  REQUIRE(viewMenu != nullptr);
  const auto actions = viewMenu->actions();
  const auto iAction = std::ranges::find_if(
    actions, [&](const auto* action) { return action->text() == text; });
  REQUIRE(iAction != actions.end());
  return *iAction;
}

QMenu* findSidebarMenu(const MapWindow& window)
{
  auto* sidebarMenu = QMenu::menuInAction(findViewMenuAction(window, "Sidebar"));
  REQUIRE(sidebarMenu != nullptr);
  return sidebarMenu;
}

struct SidebarDocks
{
  QDockWidget* map;
  QDockWidget* entity;
  QDockWidget* face;
  QDockWidget* console;
  QDockWidget* issues;
  QDockWidget* lightEditor;
  QDockWidget* prefabs;
  QDockWidget* aas;
  QDockWidget* terrain;
#ifdef TB_ENABLE_LIT_PREVIEW
  QDockWidget* litPreview;
#endif
  QDockWidget* hotspot;

  std::vector<QDockWidget*> inspectors() const { return {map, entity, face}; }
  std::vector<QDockWidget*> infoPanels() const { return {console, issues}; }

  /**
   * The toggle actions in the order of the tool sidebar's buttons: sorted by title.
   */
  std::vector<QAction*> sortedToggleActions() const
  {
    return {
      aas->toggleViewAction(),
      hotspot->toggleViewAction(),
      console->toggleViewAction(),
      entity->toggleViewAction(),
      issues->toggleViewAction(),
      lightEditor->toggleViewAction(),
#ifdef TB_ENABLE_LIT_PREVIEW
      litPreview->toggleViewAction(),
#endif
      map->toggleViewAction(),
      face->toggleViewAction(),
      prefabs->toggleViewAction(),
      terrain->toggleViewAction(),
    };
  }
};

SidebarDocks findSidebarDocks(const MapWindow& window)
{
  const auto docks = SidebarDocks{
    window.findChild<QDockWidget*>("MapWindow_Sidebar_MapInspector"),
    window.findChild<QDockWidget*>("MapWindow_Sidebar_EntityInspector"),
    window.findChild<QDockWidget*>("MapWindow_Sidebar_FaceInspector"),
    window.findChild<QDockWidget*>("MapWindow_Sidebar_Console"),
    window.findChild<QDockWidget*>("MapWindow_Sidebar_Issues"),
    window.findChild<QDockWidget*>("MapWindow_Sidebar_LightEditor"),
    window.findChild<QDockWidget*>("MapWindow_Sidebar_Prefabs"),
    window.findChild<QDockWidget*>("MapWindow_Sidebar_AAS"),
    window.findChild<QDockWidget*>("MapWindow_Sidebar_Terrain"),
#ifdef TB_ENABLE_LIT_PREVIEW
    window.findChild<QDockWidget*>("MapWindow_Sidebar_LitPreview"),
#endif
    window.findChild<QDockWidget*>("MapWindow_Sidebar_HotspotInspector"),
  };
  REQUIRE(docks.map != nullptr);
  REQUIRE(docks.entity != nullptr);
  REQUIRE(docks.face != nullptr);
  REQUIRE(docks.console != nullptr);
  REQUIRE(docks.issues != nullptr);
  REQUIRE(docks.lightEditor != nullptr);
  REQUIRE(docks.prefabs != nullptr);
  REQUIRE(docks.aas != nullptr);
  REQUIRE(docks.terrain != nullptr);
#ifdef TB_ENABLE_LIT_PREVIEW
  REQUIRE(docks.litPreview != nullptr);
#endif
  REQUIRE(docks.hotspot != nullptr);
  return docks;
}

/**
 * Builds a second window on a new document, as the app does for the next map: it
 * restores the layout that the settings hold.
 */
std::unique_ptr<MapWindow> createNextWindow(AppController& appController)
{
  auto document = MapDocument::createDocument(
                    appController.environmentConfig(),
                    mdl::QuakeGameInfo,
                    mdl::MapFormat::Valve,
                    vm::bbox3d{8192.0},
                    appController.taskManager(),
                    appController.glManager().resourceManager())
                  | kdl::value();
  return std::make_unique<MapWindow>(appController, std::move(document));
}

/**
 * Whether the dock is in a floating tab group: Qt moves the docks of such a group into a
 * window of its own, a child of the main window, and they do not count as floating.
 */
bool isInFloatingTabGroup(const MapWindow& window, const QDockWidget& dock)
{
  const auto* group = dock.parentWidget();
  return !dock.isFloating() && group != &window && group->isWindow()
         && group->parentWidget() == &window && group->inherits("QDockWidgetGroupWindow");
}

/**
 * Shows the window with its GL views hidden: they would create GL contexts and load the
 * renderer's resources, which the tests do not provide, and the docks do not need them to
 * be seen.
 */
void showWithoutGlViews(MapWindow& window)
{
  for (auto* view : window.findChildren<RenderView*>())
  {
    view->hide();
  }
  window.show();
  QApplication::processEvents();
}

} // namespace

TEST_CASE("MapWindow")
{
  auto appControllerFixture = AppControllerFixture{};
  auto& appController = appControllerFixture.appController();

  // the window's tool sidebar reads its Expanded key and layout/lock preferences: start
  // clean and leave none behind for the other cases and the next run
  QSettings{}.remove(ToolSidebarExpandedKey);
  PreferenceManager::instance().setAndSave(Preferences::ToolSidebarLayout, std::string{});
  PreferenceManager::instance().setAndSave(Preferences::ToolSidebarLocked, false);
  PreferenceManager::instance().setAndSave(Preferences::RadialMenuConfig, std::string{});
  const auto removeToolSidebarState = kdl::invoke_later{[] {
    QSettings{}.remove(ToolSidebarExpandedKey);
    PreferenceManager::instance().setAndSave(
      Preferences::ToolSidebarLayout, std::string{});
    PreferenceManager::instance().setAndSave(Preferences::ToolSidebarLocked, false);
    PreferenceManager::instance().setAndSave(Preferences::RadialMenuConfig, std::string{});
  }};

  // the window restores its layout when it is built, and saveWindowState writes it: start
  // without a saved layout, and leave none behind; tests never close the window, which
  // would also write it, and call saveWindowState instead
  removeWindowStateKeys();
  const auto removeWindowStateKeysLater =
    kdl::invoke_later{[] { removeWindowStateKeys(); }};

  auto document = MapDocument::createDocument(
                    appController.environmentConfig(),
                    mdl::QuakeGameInfo,
                    mdl::MapFormat::Valve,
                    vm::bbox3d{8192.0},
                    appController.taskManager(),
                    appController.glManager().resourceManager())
                  | kdl::value();

  auto window = MapWindow{appController, std::move(document)};

  SECTION("load resets grid size dropdown")
  {
    auto* gridChoice = window.findChild<QComboBox*>("MapWindow_GridChoice");
    REQUIRE(gridChoice != nullptr);

    const auto changedGridSize = 5;
    const auto changedGridIndex = changedGridSize - mdl::Grid::MinSize;
    const auto path = getFixtureRoot() / "test/ui/MapDocument/emptyValveMap.map";

    window.setGridSize(changedGridSize);
    QApplication::processEvents();

    REQUIRE(window.document().map().grid().size() == changedGridSize);
    REQUIRE(gridChoice->currentIndex() == changedGridIndex);

    REQUIRE(window.document().load(
      appController.environmentConfig(),
      mdl::QuakeGameInfo,
      mdl::MapFormat::Unknown,
      vm::bbox3d{8192.0},
      path));

    QApplication::processEvents();

    const auto loadedGridSize = window.document().map().grid().size();
    const auto loadedGridIndex = loadedGridSize - mdl::Grid::MinSize;

    CHECK(loadedGridSize != changedGridSize);
    CHECK(gridChoice->currentIndex() == loadedGridIndex);
    CHECK(gridChoice->currentData().toInt() == loadedGridSize);
  }

  SECTION("load moves the 2D cameras to the new world bounds")
  {
    const auto path = getFixtureRoot() / "test/ui/MapDocument/emptyValveMap.map";

    const auto views = window.findChildren<MapView2D*>();
    REQUIRE(!views.empty());

    const auto loadMap = [&](const vm::bbox3d& worldBounds) {
      REQUIRE(window.document().load(
        appController.environmentConfig(),
        mdl::QuakeGameInfo,
        mdl::MapFormat::Unknown,
        worldBounds,
        path));

      QApplication::processEvents();
    };

    // a 2D camera sits at the near side of the world bounds, and its far plane reaches
    // the far side of them
    const auto checkCameras = [&](const vm::bbox3d& worldBounds) {
      for (auto* view : views)
      {
        const auto& camera = view->camera();
        const auto axis = vm::find_abs_max_component(camera.direction());
        const auto& nearSide =
          camera.direction()[axis] < 0.0f ? worldBounds.max : worldBounds.min;
        CHECK(camera.position()[axis] == float(nearSide[axis]));
        CHECK(camera.farPlane() == float(worldBounds.size()[axis]) + 16.0f);
      }
    };

    checkCameras(vm::bbox3d{8192.0});

    SECTION("larger bounds")
    {
      loadMap(vm::bbox3d{131072.0});
      checkCameras(vm::bbox3d{131072.0});
    }

    SECTION("smaller bounds")
    {
      loadMap(vm::bbox3d{4096.0});
      checkCameras(vm::bbox3d{4096.0});
    }

    SECTION("bounds that are not a cube")
    {
      const auto worldBounds =
        vm::bbox3d{{-8192.0, -4096.0, -2048.0}, {8192.0, 4096.0, 2048.0}};

      loadMap(worldBounds);
      checkCameras(worldBounds);

      // each camera sits on the near side of the axis it looks along, and its far plane
      // is the extent of the bounds along that axis, not along x
      auto checkedViews = size_t{0};
      for (auto* view : views)
      {
        const auto& camera = view->camera();
        if (view->objectName() == "XY View")
        {
          CHECK(camera.position().z() == 2048.0f);
          CHECK(camera.farPlane() == 4096.0f + 16.0f);
          ++checkedViews;
        }
        else if (view->objectName() == "XZ View")
        {
          CHECK(camera.position().y() == -4096.0f);
          CHECK(camera.farPlane() == 8192.0f + 16.0f);
          ++checkedViews;
        }
        else if (view->objectName() == "YZ View")
        {
          CHECK(camera.position().x() == 8192.0f);
          CHECK(camera.farPlane() == 16384.0f + 16.0f);
          ++checkedViews;
        }
      }
      CHECK(checkedViews == size_t(views.size()));
    }

    SECTION("unchanged bounds keep the cameras where they are")
    {
      auto& camera = views.front()->camera();
      camera.moveBy(camera.right() * 100.0f);
      const auto position = camera.position();

      loadMap(vm::bbox3d{8192.0});

      CHECK(camera.position() == position);
      checkCameras(vm::bbox3d{8192.0});
    }
  }

  SECTION("sidebar docks are listed in View > Sidebar")
  {
    const auto docks = findSidebarDocks(window);
    CHECK(docks.map->windowTitle() == "Map Inspector");
    CHECK(qobject_cast<MapInspector*>(docks.map->widget()) != nullptr);
    CHECK(docks.entity->windowTitle() == "Entity Palette");
    CHECK(qobject_cast<EntityInspector*>(docks.entity->widget()) != nullptr);
    CHECK(docks.face->windowTitle() == "Material Palette");
    CHECK(qobject_cast<FaceInspector*>(docks.face->widget()) != nullptr);
    CHECK(docks.console->windowTitle() == "Console");
    CHECK(qobject_cast<Console*>(docks.console->widget()) != nullptr);
    CHECK(docks.issues->windowTitle() == "Issues");
    CHECK(qobject_cast<IssueBrowser*>(docks.issues->widget()) != nullptr);
    CHECK(docks.lightEditor->windowTitle() == "Light Editor");
    CHECK(qobject_cast<LightEditorPanel*>(docks.lightEditor->widget()) != nullptr);
    CHECK(docks.prefabs->windowTitle() == "Prefabs");
    CHECK(qobject_cast<PrefabPanel*>(docks.prefabs->widget()) != nullptr);
#ifdef TB_ENABLE_LIT_PREVIEW
    CHECK(docks.litPreview->windowTitle() == "Lit Preview");
    CHECK(qobject_cast<LitPreviewPanel*>(docks.litPreview->widget()) != nullptr);
#endif

    auto* viewMenu = findViewMenu(window);
    REQUIRE(viewMenu != nullptr);

    // the submenu follows Maximize Current View
    const auto viewActions = viewMenu->actions();
    const auto iMaximize = std::ranges::find_if(viewActions, [](const auto* action) {
      return action->text() == "Maximize Current View";
    });
    REQUIRE(iMaximize != viewActions.end());
    REQUIRE(std::next(iMaximize) != viewActions.end());

    auto* sidebarMenu = QMenu::menuInAction(*std::next(iMaximize));
    REQUIRE(sidebarMenu != nullptr);
    CHECK(sidebarMenu->title() == "Sidebar");

    // sorted by title, like the tool sidebar's buttons
    const auto toggleActions = docks.sortedToggleActions();
    CHECK(
      sidebarMenu->actions()
      == QList<QAction*>{toggleActions.begin(), toggleActions.end()});
  }

  SECTION("the toolbar context menu lists the sidebar docks sorted by title")
  {
    const auto docks = findSidebarDocks(window);
    auto* toolBar = window.findChild<QToolBar*>("MapWindowToolBar");
    auto* toolSidebar = window.findChild<ToolSidebar*>("MapWindow_ToolSidebar");
    REQUIRE(toolBar != nullptr);
    REQUIRE(toolSidebar != nullptr);

    auto* menu = window.createPopupMenu();
    REQUIRE(menu != nullptr);
    const auto deleteMenu = kdl::invoke_later{[&] { delete menu; }};

    // the docks as the tool sidebar and View > Sidebar list them, then the toolbars
    const auto toggleActions = docks.sortedToggleActions();
    const auto actions = menu->actions();
    REQUIRE(actions.size() == SidebarDockCount + 3);
    CHECK(
      actions.mid(0, SidebarDockCount)
      == QList<QAction*>{toggleActions.begin(), toggleActions.end()});
    CHECK(actions[SidebarDockCount]->isSeparator());
    CHECK(actions.mid(SidebarDockCount + 1).contains(toolBar->toggleViewAction()));
    CHECK(actions.mid(SidebarDockCount + 1).contains(toolSidebar->toggleViewAction()));
  }

  SECTION("the tool sidebar groups the left entries into 3 default islands")
  {
    auto* toolSidebar = window.findChild<ToolSidebar*>("MapWindow_ToolSidebar");
    REQUIRE(toolSidebar != nullptr);
    CHECK(window.toolBarArea(toolSidebar) == Qt::LeftToolBarArea);
    CHECK(!toolSidebar->isMovable());
    CHECK(toolSidebar->expanded());

    const auto docks = findSidebarDocks(window);
    auto* textureDocAction = window.findAction("Menu/View/TextureDoc...");
    auto* entityEditorAction = window.findAction("Menu/View/Entity Editor...");
    REQUIRE(textureDocAction != nullptr);
    REQUIRE(entityEditorAction != nullptr);

    // default 3 islands:
    //  - Island 0: Terrain, Prefabs, Entity Palette, Entity Editor...
    //  - Island 1: Material Palette, Auto-UV Palette, TextureDoc...
    //  - Island 2: Light Editor, AAS
    CHECK(toolSidebar->layoutConfig() == defaultToolSidebarLayout());
    const auto expectedLeftEntries = std::vector<QAction*>{
      docks.terrain->toggleViewAction(),
      docks.prefabs->toggleViewAction(),
      docks.entity->toggleViewAction(),
      entityEditorAction,
      docks.face->toggleViewAction(),
      docks.hotspot->toggleViewAction(),
      textureDocAction,
      docks.lightEditor->toggleViewAction(),
      docks.aas->toggleViewAction(),
    };
    CHECK(toolSidebar->entries() == expectedLeftEntries);

    // MapInspector, LitPreview, Issues, Console live on the top toolbar instead
    CHECK(!kdl::ranges::contains(toolSidebar->entries(), docks.map->toggleViewAction()));
#ifdef TB_ENABLE_LIT_PREVIEW
    CHECK(
      !kdl::ranges::contains(toolSidebar->entries(), docks.litPreview->toggleViewAction()));
#endif
    CHECK(
      !kdl::ranges::contains(toolSidebar->entries(), docks.issues->toggleViewAction()));
    CHECK(
      !kdl::ranges::contains(toolSidebar->entries(), docks.console->toggleViewAction()));

    for (const auto* action : expectedLeftEntries)
    {
      // All left sidebar panels (including AAS) now have icons
      CHECK_FALSE(action->icon().isNull());
    }

    // 9 entries + 2 inter-island gaps + spacer + lock widget + expand button
    const auto actions = toolSidebar->actions();
    REQUIRE(actions.size() == 14);
    CHECK(actions[0] == docks.terrain->toggleViewAction());
    CHECK(actions[1] == docks.prefabs->toggleViewAction());
    CHECK(actions[2] == docks.entity->toggleViewAction());
    CHECK(actions[3] == entityEditorAction);
    CHECK(qobject_cast<QWidgetAction*>(actions[4]) != nullptr);
    CHECK(actions[5] == docks.face->toggleViewAction());
    CHECK(actions[6] == docks.hotspot->toggleViewAction());
    CHECK(actions[7] == textureDocAction);
    CHECK(qobject_cast<QWidgetAction*>(actions[8]) != nullptr);
    CHECK(actions[9] == docks.lightEditor->toggleViewAction());
    CHECK(actions[10] == docks.aas->toggleViewAction());
    auto* spacerAct = actions[11];
    auto* lockWidgetAct = actions[12];
    CHECK(qobject_cast<QWidgetAction*>(spacerAct) != nullptr);
    CHECK(qobject_cast<QWidgetAction*>(lockWidgetAct) != nullptr);
    CHECK(lockWidgetAct->isVisible());
    CHECK(actions[13] == toolSidebar->expandAction());

    auto* lockButton =
      toolSidebar->findChild<QToolButton*>("MapWindow_ToolSidebar_LockButton");
    REQUIRE(lockButton != nullptr);
    CHECK(lockButton->defaultAction() == toolSidebar->lockAction());

    auto* dock = docks.lightEditor;
    auto* toggleAction = dock->toggleViewAction();
    CHECK(toggleAction->text() == "Light Editor");

    toggleAction->trigger();
    CHECK(!dock->isHidden());
    CHECK(toggleAction->isChecked());

    dock->close();
    CHECK(dock->isHidden());
    CHECK(!toggleAction->isChecked());

    // collapsing removes entries & gaps and hides spacer + lock button, leaving View > Sidebar intact
    toolSidebar->setExpanded(false);
    CHECK(
      toolSidebar->actions()
      == QList<QAction*>{spacerAct, lockWidgetAct, toolSidebar->expandAction()});
    CHECK(!spacerAct->isVisible());
    CHECK(!lockWidgetAct->isVisible());
    CHECK(toggleAction->isVisible());

    const auto toggleActions = docks.sortedToggleActions();
    CHECK(
      findSidebarMenu(window)->actions()
      == QList<QAction*>{toggleActions.begin(), toggleActions.end()});
  }

  SECTION("the top toolbar hosts the viewport-aligned inspector panels")
  {
    const auto docks = findSidebarDocks(window);
    auto* toolBar = window.findChild<QToolBar*>("MapWindowToolBar");
    REQUIRE(toolBar != nullptr);

    auto* spacerWidget = toolBar->findChild<QWidget*>("MapWindow_TopToolbarViewportSpacer");
    REQUIRE(spacerWidget != nullptr);
    CHECK(spacerWidget->minimumSizeHint() == QSize{0, 0});

    const auto expectedTopPanelActions = std::vector<QAction*>{
      docks.map->toggleViewAction(),
#ifdef TB_ENABLE_LIT_PREVIEW
      docks.litPreview->toggleViewAction(),
#endif
      docks.issues->toggleViewAction(),
      docks.console->toggleViewAction(),
    };

    const auto tbActions = toolBar->actions();
    const auto panelCount = static_cast<qsizetype>(expectedTopPanelActions.size());
    REQUIRE(tbActions.size() >= panelCount + 2);

    const auto spacerIdx = tbActions.size() - panelCount - 2;
    const auto separatorIdx = tbActions.size() - panelCount - 1;
    CHECK(toolBar->widgetForAction(tbActions[spacerIdx]) == spacerWidget);
    CHECK(tbActions[separatorIdx]->isSeparator());
    for (qsizetype i = 0; i < panelCount; ++i)
    {
      CHECK(tbActions[separatorIdx + 1 + i] == expectedTopPanelActions[static_cast<size_t>(i)]);
    }

    // View > Sidebar still lists all sidebar docks
    const auto allToggleActions = docks.sortedToggleActions();
    CHECK(
      findSidebarMenu(window)->actions()
      == QList<QAction*>{allToggleActions.begin(), allToggleActions.end()});

    // Dynamic alignment over the viewport's left edge when a wide left dock opens/closes
    const auto* screen =
      window.screen() ? window.screen() : QGuiApplication::primaryScreen();
    REQUIRE(screen != nullptr);
    const auto avail = screen->availableGeometry();
    REQUIRE(avail.isValid());

    const int targetWidth = std::min(1600, avail.width());
    const int targetHeight = std::min(768, std::max(400, avail.height() - 60));
    window.move(avail.topLeft());
    window.resize(targetWidth, targetHeight);
    showWithoutGlViews(window);

    // Measure where the left toolbar items end before the viewport spacer
    int leftContentRight = 0;
    for (qsizetype i = 0; i < spacerIdx; ++i)
    {
      if (auto* w = toolBar->widgetForAction(tbActions[i]); w && w->isVisible())
      {
        leftContentRight = std::max(leftContentRight, w->geometry().right() + 1);
      }
    }

    // With no left docks open, the spacer collapses to 0
    CHECK(spacerWidget->width() == 0);

    // Dock a wide panel on the left if the available screen is wide enough to leave room
    // for left content + top panel buttons
    if (window.width() >= leftContentRight + 220)
    {
      window.removeDockWidget(docks.map);
      window.addDockWidget(Qt::LeftDockWidgetArea, docks.map);
      docks.map->show();
      const int wideLeftDockWidth =
        std::min(leftContentRight + 80, window.width() - 200);
      window.resizeDocks({docks.map}, {wideLeftDockWidth}, Qt::Horizontal);
      QApplication::processEvents();
      QApplication::processEvents();

      const int widthWithLeftDock = window.width();
      const int heightWithLeftDock = window.height();
      CHECK(spacerWidget->width() > 0);

      // The Console/Issues strip stays visible (not cut off into >>) and divider aligns near viewport left
      if (auto* consoleWidget = toolBar->widgetForAction(docks.console->toggleViewAction()))
      {
        CHECK(consoleWidget->isVisible());
      }
      if (auto* mapViewContainer = window.findChild<SwitchableMapViewContainer*>())
      {
        const int viewportLeftX = mapViewContainer->mapTo(&window, QPoint{0, 0}).x();
        const int toolbarLeftX = toolBar->mapTo(&window, QPoint{0, 0}).x();
        if (auto* sepWidget = toolBar->widgetForAction(tbActions[separatorIdx]);
            sepWidget && sepWidget->isVisible())
        {
          CHECK(sepWidget->geometry().left() + toolbarLeftX <= viewportLeftX + 16);
          CHECK(sepWidget->geometry().left() + toolbarLeftX >= leftContentRight + toolbarLeftX - 4);
        }
      }

      // Resizing narrow so left toolbar overflows must collapse spacer back to 0
      window.resize(std::min(500, avail.width()), targetHeight);
      QApplication::processEvents();
      QApplication::processEvents();
      CHECK(spacerWidget->width() == 0);

      // Restore width, then close left dock and verify spacer stays 0 without widening
      window.resize(targetWidth, targetHeight);
      QApplication::processEvents();
      docks.map->close();
      QApplication::processEvents();
      QApplication::processEvents();

      CHECK(spacerWidget->width() == 0);
      CHECK(window.width() <= widthWithLeftDock);
      CHECK(window.height() <= heightWithLeftDock);
    }
  }

  SECTION("the inspector docks start tabbed on the right, the light editor hidden")
  {
    const auto docks = findSidebarDocks(window);
    for (auto* dock : docks.inspectors())
    {
      CAPTURE(dock->objectName());
      CHECK(!dock->isHidden());
      CHECK(!dock->isFloating());
      CHECK(window.dockWidgetArea(dock) == Qt::RightDockWidgetArea);
    }
    CHECK(docks.lightEditor->isHidden());
    // D4: hidden by default, on the right edge
    CHECK(docks.prefabs->isHidden());
    CHECK(window.dockWidgetArea(docks.prefabs) == Qt::RightDockWidgetArea);

    // in the order of the old inspector's pages, with the tab bar at the top
    CHECK(
      window.tabifiedDockWidgets(docks.map)
      == QList<QDockWidget*>{docks.entity, docks.face});
    CHECK(window.tabPosition(Qt::RightDockWidgetArea) == QTabWidget::North);
  }

  SECTION("the console and issues docks start tabbed at the bottom")
  {
    const auto docks = findSidebarDocks(window);
    for (auto* dock : docks.infoPanels())
    {
      CAPTURE(dock->objectName());
      CHECK(!dock->isHidden());
      CHECK(!dock->isFloating());
      CHECK(window.dockWidgetArea(dock) == Qt::BottomDockWidgetArea);
    }

    // in the order of the old info panel's pages, under the map views, which fill the
    // rest of the window
    CHECK(window.tabifiedDockWidgets(docks.console) == QList<QDockWidget*>{docks.issues});
    CHECK(window.centralWidget() == window.findChild<SwitchableMapViewContainer*>());
  }

  SECTION("the console panel is the window's logger")
  {
    const auto docks = findSidebarDocks(window);
    auto* console = qobject_cast<Console*>(docks.console->widget());
    REQUIRE(console != nullptr);
    CHECK(&window.logger() == static_cast<Logger*>(console));

    // the document logs to it
    auto* textView = console->findChild<QTextEdit*>();
    REQUIRE(textView != nullptr);
    window.document().logger().info() << "a line from the document";
    CHECK(QTest::qWaitFor(
      [&] { return textView->toPlainText().contains("a line from the document"); }));
  }

  SECTION("every sidebar dock can be tabbed with any other at every edge")
  {
    // grouped dragging moves a whole tab group by its title bar and a single dock by its
    // tab; it wants every dock allowed in the same areas
    CHECK(window.dockOptions().testFlag(QMainWindow::AnimatedDocks));
    CHECK(window.dockOptions().testFlag(QMainWindow::AllowTabbedDocks));
    CHECK(window.dockOptions().testFlag(QMainWindow::GroupedDragging));
    CHECK(!window.dockOptions().testFlag(QMainWindow::AllowNestedDocks));
    CHECK(!window.dockOptions().testFlag(QMainWindow::VerticalTabs));

    const auto docks = findSidebarDocks(window);
    for (auto* dock :
         {docks.map,
          docks.entity,
          docks.face,
          docks.console,
          docks.issues,
          docks.lightEditor,
          docks.prefabs})
    {
      CAPTURE(dock->objectName());
      CHECK(dock->allowedAreas() == Qt::AllDockWidgetAreas);
    }

    // the tab bar of every group at its top
    for (const auto area :
         {Qt::LeftDockWidgetArea,
          Qt::RightDockWidgetArea,
          Qt::TopDockWidgetArea,
          Qt::BottomDockWidgetArea})
    {
      CAPTURE(area);
      CHECK(window.tabPosition(area) == QTabWidget::North);
    }

    // the side edges own the corners: a group at the bottom sits under the map views
    CHECK(window.corner(Qt::TopLeftCorner) == Qt::LeftDockWidgetArea);
    CHECK(window.corner(Qt::BottomLeftCorner) == Qt::LeftDockWidgetArea);
    CHECK(window.corner(Qt::TopRightCorner) == Qt::RightDockWidgetArea);
    CHECK(window.corner(Qt::BottomRightCorner) == Qt::RightDockWidgetArea);
  }

  SECTION("Show ... Inspector shows a hidden inspector dock")
  {
    const auto docks = findSidebarDocks(window);
    const auto showActions = std::vector<std::pair<QString, QDockWidget*>>{
      {"Show Map Inspector", docks.map},
      {"Show Entity Palette", docks.entity},
      {"Show Material Palette", docks.face},
    };

    for (const auto& [text, dock] : showActions)
    {
      CAPTURE(text);
      auto* action = findViewMenuAction(window, text);
      CHECK(!action->isCheckable());

      dock->hide();
      action->trigger();
      CHECK(!dock->isHidden());
    }
  }

  SECTION("Toggle Inspector hides the inspector docks and shows them again")
  {
    const auto docks = findSidebarDocks(window);
    auto* action = findViewMenuAction(window, "Toggle Inspector");
    REQUIRE(action->isCheckable());

    // the light editor is not one of them
    docks.lightEditor->show();

    QApplication::processEvents();
    REQUIRE(action->isChecked());

    action->trigger();
    QApplication::processEvents();
    for (auto* dock : docks.inspectors())
    {
      CHECK(dock->isHidden());
    }
    CHECK(!action->isChecked());
    CHECK(!docks.lightEditor->isHidden());

    action->trigger();
    QApplication::processEvents();
    for (auto* dock : docks.inspectors())
    {
      CHECK(!dock->isHidden());
    }
    CHECK(action->isChecked());
    CHECK(!docks.lightEditor->isHidden());
  }

  SECTION("Toggle Inspector brings back only the inspector docks that were open")
  {
    const auto docks = findSidebarDocks(window);
    auto* action = findViewMenuAction(window, "Toggle Inspector");

    docks.face->hide();

    action->trigger();
    for (auto* dock : docks.inspectors())
    {
      CHECK(dock->isHidden());
    }

    action->trigger();
    CHECK(!docks.map->isHidden());
    CHECK(!docks.entity->isHidden());
    CHECK(docks.face->isHidden());
  }

  SECTION("Toggle Inspector shows all inspector docks when none was open")
  {
    const auto docks = findSidebarDocks(window);
    auto* action = findViewMenuAction(window, "Toggle Inspector");

    for (auto* dock : docks.inspectors())
    {
      dock->close();
    }
    REQUIRE(!window.inspectorPanelsVisible());

    action->trigger();
    for (auto* dock : docks.inspectors())
    {
      CHECK(!dock->isHidden());
    }
  }

  SECTION("Toggle Info Panel hides the console and issues docks and shows them again")
  {
    const auto docks = findSidebarDocks(window);
    auto* action = findViewMenuAction(window, "Toggle Info Panel");
    REQUIRE(action->isCheckable());

    QApplication::processEvents();
    REQUIRE(action->isChecked());

    action->trigger();
    QApplication::processEvents();
    for (auto* dock : docks.infoPanels())
    {
      CHECK(dock->isHidden());
    }
    CHECK(!action->isChecked());

    // the inspectors are not part of it
    for (auto* dock : docks.inspectors())
    {
      CHECK(!dock->isHidden());
    }

    action->trigger();
    QApplication::processEvents();
    for (auto* dock : docks.infoPanels())
    {
      CHECK(!dock->isHidden());
    }
    CHECK(action->isChecked());
  }

  SECTION("Toggle Info Panel brings back only the docks that were open")
  {
    const auto docks = findSidebarDocks(window);
    auto* action = findViewMenuAction(window, "Toggle Info Panel");

    docks.issues->hide();

    action->trigger();
    CHECK(docks.console->isHidden());
    CHECK(docks.issues->isHidden());

    action->trigger();
    CHECK(!docks.console->isHidden());
    CHECK(docks.issues->isHidden());
  }

  SECTION("revealMaterial shows the face inspector")
  {
    const auto docks = findSidebarDocks(window);
    docks.face->hide();

    // the browser does not hold this material, which it tolerates
    const auto material =
      gl::Material{"base/plain", gl::createTextureResource(gl::Texture{4, 4})};
    window.revealMaterial(&material);
    CHECK(!docks.face->isHidden());
  }

  SECTION("positionOnScreen arranges the inspector docks again")
  {
    // the app restores the window state a second time when it places the window; the
    // layout was not saved with the dock layout version, so the docks take the place of
    // the old inspector again, wherever they are
    const auto docks = findSidebarDocks(window);
    for (auto* dock : {docks.entity, docks.face})
    {
      window.removeDockWidget(dock);
      window.addDockWidget(Qt::RightDockWidgetArea, dock);
      dock->show();
    }
    REQUIRE(window.tabifiedDockWidgets(docks.map).isEmpty());

    window.positionOnScreen(nullptr);
    CHECK(
      window.tabifiedDockWidgets(docks.map)
      == QList<QDockWidget*>{docks.entity, docks.face});
    for (auto* dock : docks.inspectors())
    {
      CHECK(!dock->isHidden());
    }
  }

  SECTION("positionOnScreen arranges the console and issues docks again")
  {
    // like the inspector docks, in the old info panel's place
    const auto docks = findSidebarDocks(window);
    window.removeDockWidget(docks.issues);
    window.addDockWidget(Qt::BottomDockWidgetArea, docks.issues);
    docks.issues->show();
    REQUIRE(window.tabifiedDockWidgets(docks.console).isEmpty());

    window.positionOnScreen(nullptr);
    CHECK(window.tabifiedDockWidgets(docks.console) == QList<QDockWidget*>{docks.issues});
    for (auto* dock : docks.infoPanels())
    {
      CHECK(!dock->isHidden());
      CHECK(window.dockWidgetArea(dock) == Qt::BottomDockWidgetArea);
    }
  }

  SECTION("a hidden old inspector hides the inspector docks")
  {
    writeOldState(OldInspectorKey, false);

    const auto docks = findSidebarDocks(window);
    window.positionOnScreen(nullptr);
    for (auto* dock : docks.inspectors())
    {
      CHECK(dock->isHidden());
    }
    CHECK(docks.lightEditor->isHidden());
    for (auto* dock : docks.infoPanels())
    {
      CHECK(!dock->isHidden());
    }
  }

  SECTION("a hidden old info panel hides the console and issues docks")
  {
    writeOldState(OldInfoPanelKey, false);

    const auto docks = findSidebarDocks(window);
    window.positionOnScreen(nullptr);
    for (auto* dock : docks.infoPanels())
    {
      CHECK(dock->isHidden());
    }
    for (auto* dock : docks.inspectors())
    {
      CHECK(!dock->isHidden());
    }
  }

  SECTION("saveWindowState writes the dock layout version")
  {
    REQUIRE(!QSettings{}.contains(DockLayoutVersionKey));

    window.saveWindowState();
    CHECK(QSettings{}.value(DockLayoutVersionKey).toInt() == 2);
    CHECK(QSettings{}.contains("Windows/MapWindow/State"));

    // a layout saved with the version knows the docks: the states of the old inspector
    // and of the old info panel are not read any more
    writeOldState(OldInspectorKey, false);
    writeOldState(OldInfoPanelKey, false);
    const auto docks = findSidebarDocks(window);
    window.positionOnScreen(nullptr);
    for (auto* dock : docks.inspectors())
    {
      CHECK(!dock->isHidden());
    }
    for (auto* dock : docks.infoPanels())
    {
      CHECK(!dock->isHidden());
    }
  }

  SECTION("a layout saved when only the inspectors were docks gets the info docks once")
  {
    // version 1: the inspectors are known, so the face inspector stays on its own at the
    // left edge; the console and issues docks are not, so Qt leaves them side by side,
    // and they take the place of the old info panel, hidden on its Issues page
    const auto docks = findSidebarDocks(window);
    window.removeDockWidget(docks.face);
    window.addDockWidget(Qt::LeftDockWidgetArea, docks.face);
    docks.face->show();
    window.removeDockWidget(docks.issues);
    window.addDockWidget(Qt::BottomDockWidgetArea, docks.issues);
    docks.issues->show();
    REQUIRE(window.tabifiedDockWidgets(docks.console).isEmpty());

    QSettings{}.setValue(DockLayoutVersionKey, 1);
    writeOldState(OldInspectorKey, false);
    writeOldState(OldInfoPanelKey, false);
    writeOldState(OldInfoPanelPageKey, 1);

    window.positionOnScreen(nullptr);
    for (auto* dock : docks.infoPanels())
    {
      CHECK(dock->isHidden());
      CHECK(window.dockWidgetArea(dock) == Qt::BottomDockWidgetArea);
    }

    // the inspectors keep their layout
    CHECK(window.dockWidgetArea(docks.face) == Qt::LeftDockWidgetArea);
    CHECK(window.tabifiedDockWidgets(docks.map) == QList<QDockWidget*>{docks.entity});
    for (auto* dock : docks.inspectors())
    {
      CHECK(!dock->isHidden());
    }

    // Toggle Info Panel brings both back, tabbed, with the old page in front; a tab bar
    // lists only docks that are not hidden, so this is seen in a shown window
    showWithoutGlViews(window);
    findViewMenuAction(window, "Toggle Info Panel")->trigger();
    QApplication::processEvents();
    CHECK(window.tabifiedDockWidgets(docks.console) == QList<QDockWidget*>{docks.issues});
    CHECK(docks.issues->toggleViewAction()->isChecked());
    CHECK(!docks.console->toggleViewAction()->isChecked());

    // saved with the current version (the next restore then arranges nothing, see
    // "saveWindowState writes the dock layout version")
    window.saveWindowState();
    CHECK(QSettings{}.value(DockLayoutVersionKey).toInt() == 2);
  }

  SECTION("a saved layout comes back in the next window")
  {
    // the face inspector is moved to the left edge and the issue browser above the map
    // views, and the layout is saved
    const auto docks = findSidebarDocks(window);
    window.addDockWidget(Qt::LeftDockWidgetArea, docks.face);
    REQUIRE(window.dockWidgetArea(docks.face) == Qt::LeftDockWidgetArea);
    window.addDockWidget(Qt::TopDockWidgetArea, docks.issues);
    REQUIRE(window.dockWidgetArea(docks.issues) == Qt::TopDockWidgetArea);
    window.saveWindowState();

    auto nextWindow = createNextWindow(appController);
    nextWindow->positionOnScreen(nullptr);

    // the layout was saved with the dock layout version, so it is not arranged again
    const auto nextDocks = findSidebarDocks(*nextWindow);
    CHECK(nextWindow->dockWidgetArea(nextDocks.face) == Qt::LeftDockWidgetArea);
    CHECK(nextWindow->dockWidgetArea(nextDocks.map) == Qt::RightDockWidgetArea);
    CHECK(nextWindow->dockWidgetArea(nextDocks.entity) == Qt::RightDockWidgetArea);
    CHECK(nextWindow->dockWidgetArea(nextDocks.issues) == Qt::TopDockWidgetArea);
    CHECK(nextWindow->dockWidgetArea(nextDocks.console) == Qt::BottomDockWidgetArea);

    // shown, saved and hidden as the app does when it closes a window; a restored tab
    // group must not break the window's teardown
    showWithoutGlViews(*nextWindow);
    CHECK(
      nextWindow->tabifiedDockWidgets(nextDocks.map)
      == QList<QDockWidget*>{nextDocks.entity});
    nextWindow->saveWindowState();
    nextWindow->hide();
    QApplication::processEvents();
  }

  SECTION("a floating tab group comes back whole in the next window")
  {
    // The console and the issue browser hold no GL view, so their group can float in a
    // test. The app restores the window state twice when it opens a window (the
    // constructor, then positionOnScreen), and Qt splits a floating group that it
    // restores twice.
    const auto docks = findSidebarDocks(window);
    window.resize(1200, 800);
    showWithoutGlViews(window);

    // drag the title bar of the console, in front of its group, up over the map views:
    // with grouped dragging, the whole group floats
    auto* console = docks.console;
    const auto press = QPoint{console->width() / 2, 6};
    QTest::mousePress(console, Qt::LeftButton, {}, press);
    QApplication::processEvents();
    for (auto i = 1; i <= 20; ++i)
    {
      QTest::mouseMove(console, press + QPoint{0, -15 * i});
      QApplication::processEvents();
    }
    QTest::mouseRelease(console, Qt::LeftButton, {}, press + QPoint{0, -300});
    QApplication::processEvents();

    REQUIRE(isInFloatingTabGroup(window, *docks.console));
    REQUIRE(docks.issues->parentWidget() == docks.console->parentWidget());
    window.saveWindowState();

    auto nextWindow = createNextWindow(appController);
    nextWindow->positionOnScreen(nullptr);

    const auto nextDocks = findSidebarDocks(*nextWindow);
    CHECK(isInFloatingTabGroup(*nextWindow, *nextDocks.console));
    CHECK(isInFloatingTabGroup(*nextWindow, *nextDocks.issues));
    CHECK(nextDocks.issues->parentWidget() == nextDocks.console->parentWidget());

    nextWindow->hide();
    QApplication::processEvents();
  }

  SECTION("Toggle Inspector shows the hidden old inspector's page in front")
  {
    // a layout saved before the inspectors were docks, with the inspector hidden on its
    // Face page; the next window restores it before it is shown, as the app does
    writeOldState(OldInspectorKey, false);
    writeOldState(OldInspectorPageKey, 2);

    auto nextWindow = createNextWindow(appController);
    nextWindow->positionOnScreen(nullptr);

    const auto nextDocks = findSidebarDocks(*nextWindow);
    for (auto* dock : nextDocks.inspectors())
    {
      REQUIRE(dock->isHidden());
    }

    showWithoutGlViews(*nextWindow);
    findViewMenuAction(*nextWindow, "Toggle Inspector")->trigger();
    QApplication::processEvents();

    for (auto* dock : nextDocks.inspectors())
    {
      CHECK(!dock->isHidden());
    }
    CHECK(nextDocks.face->toggleViewAction()->isChecked());
    CHECK(!nextDocks.map->toggleViewAction()->isChecked());
    CHECK(!nextDocks.entity->toggleViewAction()->isChecked());
  }

  SECTION("Toggle Info Panel shows the hidden old info panel's page in front")
  {
    // a layout saved before the console and the issue browser were docks, with the info
    // panel hidden on its Issues page
    writeOldState(OldInfoPanelKey, false);
    writeOldState(OldInfoPanelPageKey, 1);

    auto nextWindow = createNextWindow(appController);
    nextWindow->positionOnScreen(nullptr);

    const auto nextDocks = findSidebarDocks(*nextWindow);
    for (auto* dock : nextDocks.infoPanels())
    {
      REQUIRE(dock->isHidden());
    }

    showWithoutGlViews(*nextWindow);
    findViewMenuAction(*nextWindow, "Toggle Info Panel")->trigger();
    QApplication::processEvents();

    for (auto* dock : nextDocks.infoPanels())
    {
      CHECK(!dock->isHidden());
    }
    CHECK(nextDocks.issues->toggleViewAction()->isChecked());
    CHECK(!nextDocks.console->toggleViewAction()->isChecked());
  }

  SECTION("in a shown window")
  {
    const auto docks = findSidebarDocks(window);
    auto* toggleInspector = findViewMenuAction(window, "Toggle Inspector");
    showWithoutGlViews(window);

    // a toggle action is checked while its dock can be seen
    REQUIRE(docks.map->toggleViewAction()->isChecked());
    REQUIRE(!docks.entity->toggleViewAction()->isChecked());
    REQUIRE(!docks.face->toggleViewAction()->isChecked());
    REQUIRE(docks.console->toggleViewAction()->isChecked());
    REQUIRE(!docks.issues->toggleViewAction()->isChecked());

    SECTION("Toggle Info Panel brings the dock that was in front back in front")
    {
      auto* toggleInfoPanel = findViewMenuAction(window, "Toggle Info Panel");
      docks.issues->raise();
      QApplication::processEvents();
      REQUIRE(docks.issues->toggleViewAction()->isChecked());
      REQUIRE(!docks.console->toggleViewAction()->isChecked());

      toggleInfoPanel->trigger();
      QApplication::processEvents();
      for (auto* dock : docks.infoPanels())
      {
        CHECK(dock->isHidden());
      }

      toggleInfoPanel->trigger();
      QApplication::processEvents();
      CHECK(docks.issues->toggleViewAction()->isChecked());
      CHECK(!docks.console->toggleViewAction()->isChecked());
      CHECK(
        window.tabifiedDockWidgets(docks.console) == QList<QDockWidget*>{docks.issues});
    }

    SECTION("the old info panel's page comes to the front")
    {
      writeOldState(OldInfoPanelPageKey, 1);

      window.positionOnScreen(nullptr);
      QApplication::processEvents();
      CHECK(docks.issues->toggleViewAction()->isChecked());
      CHECK(!docks.console->toggleViewAction()->isChecked());
    }

    SECTION("closing the console and issues docks unchecks Toggle Info Panel")
    {
      auto* toggleInfoPanel = findViewMenuAction(window, "Toggle Info Panel");
      QApplication::processEvents();
      REQUIRE(toggleInfoPanel->isChecked());

      // the console in front first, then the issue browser that comes to the front
      docks.console->toggleViewAction()->trigger();
      QApplication::processEvents();
      REQUIRE(docks.issues->toggleViewAction()->isChecked());
      docks.issues->toggleViewAction()->trigger();
      QApplication::processEvents();

      for (auto* dock : docks.infoPanels())
      {
        CHECK(dock->isHidden());
      }
      CHECK(!toggleInfoPanel->isChecked());
    }

    SECTION("Toggle Inspector brings the dock that was in front back in front")
    {
      docks.entity->raise();
      QApplication::processEvents();
      REQUIRE(docks.entity->toggleViewAction()->isChecked());
      REQUIRE(!docks.map->toggleViewAction()->isChecked());

      toggleInspector->trigger();
      QApplication::processEvents();
      for (auto* dock : docks.inspectors())
      {
        CHECK(dock->isHidden());
      }

      toggleInspector->trigger();
      QApplication::processEvents();
      CHECK(docks.entity->toggleViewAction()->isChecked());
      CHECK(!docks.map->toggleViewAction()->isChecked());
      CHECK(!docks.face->toggleViewAction()->isChecked());
      CHECK(
        window.tabifiedDockWidgets(docks.map)
        == QList<QDockWidget*>{docks.entity, docks.face});
    }

    SECTION("Toggle Inspector brings every dock that was in front back in front")
    {
      // the face inspector on its own at the left edge: Map in front of the group on the
      // right and Face can both be seen, Entity is behind Map
      window.removeDockWidget(docks.face);
      window.addDockWidget(Qt::LeftDockWidgetArea, docks.face);
      docks.face->show();
      QApplication::processEvents();
      REQUIRE(docks.map->toggleViewAction()->isChecked());
      REQUIRE(docks.face->toggleViewAction()->isChecked());
      REQUIRE(!docks.entity->toggleViewAction()->isChecked());

      toggleInspector->trigger();
      QApplication::processEvents();
      for (auto* dock : docks.inspectors())
      {
        CHECK(dock->isHidden());
      }

      toggleInspector->trigger();
      QApplication::processEvents();
      for (auto* dock : docks.inspectors())
      {
        CHECK(!dock->isHidden());
      }
      CHECK(docks.map->toggleViewAction()->isChecked());
      CHECK(docks.face->toggleViewAction()->isChecked());
      CHECK(!docks.entity->toggleViewAction()->isChecked());
      CHECK(window.dockWidgetArea(docks.face) == Qt::LeftDockWidgetArea);
    }

    SECTION("Show Material Palette brings a dock behind a tab to the front")
    {
      findViewMenuAction(window, "Show Material Palette")->trigger();
      QApplication::processEvents();
      CHECK(docks.face->toggleViewAction()->isChecked());
      CHECK(!docks.map->toggleViewAction()->isChecked());
    }

    SECTION("the old inspector's page comes to the front")
    {
      writeOldState(OldInspectorPageKey, 2);

      window.positionOnScreen(nullptr);
      QApplication::processEvents();
      CHECK(docks.face->toggleViewAction()->isChecked());
      CHECK(!docks.map->toggleViewAction()->isChecked());
      CHECK(!docks.entity->toggleViewAction()->isChecked());
    }

    SECTION("closing the inspector docks unchecks Toggle Inspector")
    {
      QApplication::processEvents();
      REQUIRE(toggleInspector->isChecked());

      // a click on the checked button of the dock in front closes it, and the next one
      // comes to the front
      for (auto i = 0; i < 3; ++i)
      {
        const auto inspectors = docks.inspectors();
        const auto iFront = std::ranges::find_if(inspectors, [](const auto* dock) {
          return dock->toggleViewAction()->isChecked();
        });
        REQUIRE(iFront != inspectors.end());
        (*iFront)->toggleViewAction()->trigger();
        QApplication::processEvents();
      }

      for (auto* dock : docks.inspectors())
      {
        CHECK(dock->isHidden());
      }
      CHECK(!toggleInspector->isChecked());
    }
  }

  SECTION("View > Toggle Tool Sidebar")
  {
    auto* toolSidebar = window.findChild<ToolSidebar*>("MapWindow_ToolSidebar");
    REQUIRE(toolSidebar != nullptr);

    auto* viewMenu = findViewMenu(window);
    REQUIRE(viewMenu != nullptr);

    // the entry follows Toggle Toolbar
    const auto viewActions = viewMenu->actions();
    const auto iToolbar = std::ranges::find_if(
      viewActions, [](const auto* action) { return action->text() == "Toggle Toolbar"; });
    REQUIRE(iToolbar != viewActions.end());
    REQUIRE(std::next(iToolbar) != viewActions.end());

    auto* action = *std::next(iToolbar);
    CHECK(action->text() == "Toggle Tool Sidebar");
    CHECK(action->isCheckable());
    CHECK(std::ranges::all_of(
      action->shortcuts(), [](const auto& shortcut) { return shortcut.isEmpty(); }));

    REQUIRE(!toolSidebar->isHidden());
    action->trigger();
    CHECK(toolSidebar->isHidden());
    action->trigger();
    CHECK(!toolSidebar->isHidden());
  }

  SECTION("View > Light Volumes")
  {
    auto& prefs = PreferenceManager::instance();
    prefs.resetToDefault(Preferences::ShowLightVolumes);

    // also when a REQUIRE fails, so that no later test case sees a changed preference
    const auto resetShowLightVolumes =
      kdl::invoke_later{[&] { prefs.resetToDefault(Preferences::ShowLightVolumes); }};

    const auto findLightVolumeActions = [&]() {
      QMenu* lightVolumesMenu = nullptr;
      for (auto* menuAction : window.menuBar()->actions())
      {
        if (menuAction->text() == "View")
        {
          for (auto* action : QMenu::menuInAction(menuAction)->actions())
          {
            if (action->text() == "Light Volumes")
            {
              lightVolumesMenu = QMenu::menuInAction(action);
            }
          }
        }
      }
      REQUIRE(lightVolumesMenu != nullptr);
      return lightVolumesMenu->actions();
    };

    SECTION("the check marks follow the preference")
    {
      const auto actions = findLightVolumeActions();
      REQUIRE(actions.size() == 3);

      setPref(Preferences::ShowLightVolumes, Preferences::ShowLightVolumesAll);
      QApplication::processEvents();
      CHECK(!actions[0]->isChecked());
      CHECK(!actions[1]->isChecked());
      CHECK(actions[2]->isChecked());

      // the Quake game has no light editor
      CHECK(!actions[0]->isEnabled());
      CHECK(!actions[1]->isEnabled());
      CHECK(!actions[2]->isEnabled());

      prefs.resetToDefault(Preferences::ShowLightVolumes);
      QApplication::processEvents();
      CHECK(actions[1]->isChecked());
      CHECK(!actions[2]->isChecked());
    }

    SECTION("the actions write ShowLightVolumes in a game with the light editor")
    {
      REQUIRE(window.document().create(
        appController.environmentConfig(),
        mdl::Doom3BFGGameInfo,
        mdl::MapFormat::Doom3_Valve,
        vm::bbox3d{8192.0}));
      QApplication::processEvents();

      const auto actions = findLightVolumeActions();
      REQUIRE(actions.size() == 3);
      CHECK(actions[0]->isEnabled());
      CHECK(actions[1]->isEnabled());
      CHECK(actions[2]->isEnabled());

      const auto faceRenderMode = pref(Preferences::FaceRenderMode);
      const auto values = std::vector<std::string>{
        Preferences::ShowLightVolumesOff,
        Preferences::ShowLightVolumesSelected,
        Preferences::ShowLightVolumesAll,
      };

      for (const auto i : {0, 2, 1})
      {
        actions[i]->trigger();
        QApplication::processEvents();

        CHECK(pref(Preferences::ShowLightVolumes) == values[size_t(i)]);
        CHECK(pref(Preferences::FaceRenderMode) == faceRenderMode);
        for (auto j = 0; j < 3; ++j)
        {
          CHECK(actions[j]->isChecked() == (j == i));
        }
      }
    }
  }

  SECTION("the light volume tool leaves the action context at no tool")
  {
    // the actions of Delete, Cut, Group, Flip, Edit > Move and the keyboard nudges
    // require NoTool, so they keep working while the tool is active (D31)
    const auto views = window.findChildren<MapViewBase*>();
    REQUIRE(!views.empty());

    auto& toolBox = window.toolBox();
    const auto contexts = [&]() {
      auto result = std::vector<ActionContext::Type>{};
      for (const auto* view : views)
      {
        result.push_back(view->actionContext());
      }
      return result;
    };

    const auto contextsWithoutTool = contexts();
    for (const auto context : contextsWithoutTool)
    {
      CHECK((context & ActionContext::NoTool) != 0);
    }

    toolBox.toggleTool(toolBox.lightVolumeTool());
    REQUIRE(toolBox.lightVolumeToolActive());

    CHECK(contexts() == contextsWithoutTool);
    CHECK_FALSE(toolBox.anyModalToolActive());

    toolBox.toggleTool(toolBox.lightVolumeTool());
    CHECK_FALSE(toolBox.lightVolumeToolActive());
  }

  SECTION("the light volume tool leaves the action context at no tool with a light")
  {
    REQUIRE(window.document().create(
      appController.environmentConfig(),
      mdl::Doom3BFGGameInfo,
      mdl::MapFormat::Doom3_Valve,
      vm::bbox3d{8192.0}));
    QApplication::processEvents();

    auto& map = window.document().map();
    auto* lightNode = new mdl::EntityNode{mdl::Entity{{
      {"classname", "light"},
      {"origin", "0 0 0"},
    }}};
    REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), {lightNode}}}).empty());
    mdl::selectNodes(map, {lightNode});
    QApplication::processEvents();

    const auto views = window.findChildren<MapViewBase*>();
    REQUIRE(!views.empty());

    auto& toolBox = window.toolBox();
    REQUIRE(toolBox.lightVolumeTool().selectedLight() == lightNode);

    const auto contexts = [&]() {
      auto result = std::vector<ActionContext::Type>{};
      for (const auto* view : views)
      {
        result.push_back(view->actionContext());
      }
      return result;
    };

    const auto contextsWithoutTool = contexts();
    for (const auto context : contextsWithoutTool)
    {
      CHECK((context & ActionContext::NoTool) != 0);
      CHECK((context & ActionContext::NodeSelection) != 0);
    }

    toolBox.toggleTool(toolBox.lightVolumeTool());
    REQUIRE(toolBox.lightVolumeToolActive());
    CHECK(contexts() == contextsWithoutTool);

    toolBox.toggleTool(toolBox.lightVolumeTool());
    CHECK(contexts() == contextsWithoutTool);
  }

  SECTION("the keys that move objects shear a spot light's clicked base (D68)")
  {
    REQUIRE(window.document().create(
      appController.environmentConfig(),
      mdl::Doom3BFGGameInfo,
      mdl::MapFormat::Doom3_Valve,
      vm::bbox3d{8192.0}));
    QApplication::processEvents();

    auto& map = window.document().map();
    map.grid().setSize(4); // 16 units
    auto* lightNode = new mdl::EntityNode{mdl::Entity{{
      {"classname", "light"},
      {"origin", "0 0 0"},
      {"light_target", "0 0 -256"},
      {"light_right", "-128 0 0"},
      {"light_up", "0 -128 0"},
    }}};
    REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), {lightNode}}}).empty());
    mdl::selectNodes(map, {lightNode});
    QApplication::processEvents();

    auto& tool = window.toolBox().lightVolumeTool();
    REQUIRE(tool.selectedLight() == lightNode);
    const auto clickBase = [&]() {
      auto pickResult = mdl::PickResult{};
      tool.pickSurfaces(vm::ray3d{{0, 0, -1000}, {0, 0, 1}}, pickResult);
      const auto& hit =
        pickResult.first(mdl::HitFilters::type(LightVolumeTool::SurfaceHitType));
      REQUIRE(hit.isMatch());
      REQUIRE(hit.target<LightSurfaceHit>().element == mdl::LightElement::Base);
      tool.setClickedSurface(hit);
    };
    const auto valueOf = [](const mdl::EntityNode& node, const std::string& key) {
      const auto* value = node.entity().property(key);
      REQUIRE(value != nullptr);
      return *value;
    };

    // a 2D view whose "right" is world +X, one grid step of 16
    const auto views = window.findChildren<MapView2D*>();
    const auto iView = std::ranges::find_if(views, [](const auto* view) {
      return view->moveDirection(vm::direction::right) == vm::vec3d{1, 0, 0};
    });
    REQUIRE(iView != views.end());
    auto* view = *iView;
    const auto delta =
      view->moveDirection(vm::direction::right) * double(map.grid().actualSize());
    REQUIRE(delta == vm::vec3d{16, 0, 0});

    // the clicked base takes the step: the light stays, its beam turns (AC-26)
    clickBase();
    view->moveObjects(vm::direction::right);
    CHECK(valueOf(*lightNode, "origin") == "0 0 0");
    CHECK(valueOf(*lightNode, "light_target") == "15.52 0 -256.01");

    // without it, the step moves the light
    tool.clearClickedSurface();
    view->moveObjects(vm::direction::right);
    CHECK(valueOf(*lightNode, "origin") == "16 0 0");
    CHECK(valueOf(*lightNode, "light_target") == "15.52 0 -256.01");

    // Duplicate and move: the duplicate is the new selection, which forgets the clicked
    // base, so it is moved
    map.undoCommand();
    map.undoCommand();
    REQUIRE(valueOf(*lightNode, "origin") == "0 0 0");
    REQUIRE(valueOf(*lightNode, "light_target") == "0 0 -256");
    clickBase();
    const auto lightCount = map.worldNode().defaultLayer()->childCount();
    view->duplicateAndMoveObjects(vm::direction::right);
    CHECK(map.worldNode().defaultLayer()->childCount() == lightCount + 1);
    REQUIRE(map.selection().entities.size() == 1);
    const auto* duplicateNode = map.selection().entities.front();
    CHECK(duplicateNode != lightNode);
    CHECK(valueOf(*duplicateNode, "origin") == "16 0 0");
    CHECK(valueOf(*duplicateNode, "light_target") == "0 0 -256");
    CHECK(valueOf(*lightNode, "origin") == "0 0 0");
    CHECK(valueOf(*lightNode, "light_target") == "0 0 -256");
  }

  SECTION("Deactivate Current Tool is unchecked while the light volume tool is active")
  {
    QAction* deactivateAction = nullptr;
    for (auto* menuAction : window.menuBar()->actions())
    {
      if (menuAction->text() == "Tools")
      {
        for (auto* action : QMenu::menuInAction(menuAction)->actions())
        {
          if (action->text() == "Deactivate Current Tool")
          {
            deactivateAction = action;
          }
        }
      }
    }
    REQUIRE(deactivateAction != nullptr);

    auto& toolBox = window.toolBox();
    QApplication::processEvents();
    REQUIRE(deactivateAction->isChecked());

    toolBox.toggleTool(toolBox.lightVolumeTool());
    QApplication::processEvents();
    CHECK_FALSE(deactivateAction->isChecked());

    toolBox.toggleTool(toolBox.lightVolumeTool());
    QApplication::processEvents();
    CHECK(deactivateAction->isChecked());
  }

  SECTION("canReloadMaterialCollections returns false when resources need processing")
  {
    using TestResourceT = gl::Resource<TestResource>;

    // Verify initial state: no resources pending processing
    REQUIRE(!appController.glManager().resourceManager().needsProcessing());
    CHECK(window.canReloadMaterialCollections());

    // Add a resource that needs processing
    auto testResource = std::make_shared<TestResourceT>(
      []() { return Result<TestResource>{TestResource{}}; });
    appController.glManager().resourceManager().addResource(testResource);

    REQUIRE(appController.glManager().resourceManager().needsProcessing());
    CHECK(!window.canReloadMaterialCollections());

    // Process all resources synchronously
    auto testGl = gl::TestGl{};
    const auto processContext = gl::ProcessContext{testGl, [](auto, auto) {}};
    gl::processResourcesSync(appController.glManager().resourceManager(), processContext);

    REQUIRE(!appController.glManager().resourceManager().needsProcessing());
    CHECK(window.canReloadMaterialCollections());
  }

  SECTION("canReloadEntityDefinitions returns false when resources need processing")
  {
    using TestResourceT = gl::Resource<TestResource>;

    // Verify initial state: no resources pending processing
    REQUIRE(!appController.glManager().resourceManager().needsProcessing());
    CHECK(window.canReloadEntityDefinitions());

    // Add a resource that needs processing
    auto testResource = std::make_shared<TestResourceT>(
      []() { return Result<TestResource>{TestResource{}}; });
    appController.glManager().resourceManager().addResource(testResource);

    REQUIRE(appController.glManager().resourceManager().needsProcessing());
    CHECK(!window.canReloadEntityDefinitions());

    // Process all resources synchronously
    auto testGl = gl::TestGl{};
    const auto processContext = gl::ProcessContext{testGl, [](auto, auto) {}};
    gl::processResourcesSync(appController.glManager().resourceManager(), processContext);

    REQUIRE(!appController.glManager().resourceManager().needsProcessing());
    CHECK(window.canReloadEntityDefinitions());
  }

  SECTION("a prefab editor")
  {
    // a prefab editor's map has a file, the prefab; it is not a recent document, so the
    // file does not reach the recent documents in the settings
    auto env = fs::TestEnvironment{};
    auto prefabDocument = MapDocument::createDocument(
                            appController.environmentConfig(),
                            mdl::QuakeGameInfo,
                            mdl::MapFormat::Valve,
                            vm::bbox3d{8192.0},
                            appController.taskManager(),
                            appController.glManager().resourceManager())
                          | kdl::value();
    REQUIRE(prefabDocument->map().saveAs(env.dir() / "crate.map") | kdl::is_success());

    auto prefabEditor = MapWindow{appController, std::move(prefabDocument), true};

    CHECK(!window.isPrefabEditor());
    CHECK(prefabEditor.isPrefabEditor());

    // R1-pf3-16: H-PF3-4, a prefab is not a recent document
    CHECK(!kdl::ranges::contains(
      appController.recentDocuments().recentDocuments(), env.dir() / "crate.map"));

    CHECK(window.windowTitle() == "unnamed.map[*] - TrenchBroom");
    CHECK(prefabEditor.windowTitle() == "crate.map[*] [Prefab] - TrenchBroom");

    // canCompile and canLaunch need a map with a file, and a prefab editor's has one
    CHECK(!window.canCompile());
    CHECK(!window.canLaunch());
    CHECK(!prefabEditor.canCompile());
    CHECK(!prefabEditor.canLaunch());

    // DD-26: Compile and Launch are offered for a map without a file too, as before
    // PF3, and Re-run once a compilation ran; never in a prefab editor
    for (const auto& path : {"Menu/Run/Compile...", "Menu/Run/Launch..."})
    {
      auto* action = window.findAction(path);
      REQUIRE(action != nullptr);
      CHECK(action->isEnabled());
    }
    for (const auto& path :
         {"Menu/Run/Compile...", "Menu/Run/Launch...", "Menu/Run/Rerun..."})
    {
      auto* action = prefabEditor.findAction(path);
      REQUIRE(action != nullptr);
      CHECK(!action->isEnabled());
    }

    // saving stays, and so does saving a part of the prefab as another
    auto* saveAction = prefabEditor.findAction("Menu/File/Save");
    REQUIRE(saveAction != nullptr);
    CHECK(saveAction->isEnabled());
    CHECK(prefabEditor.findAction("Menu/File/Save as...") != nullptr);
    CHECK(prefabEditor.findAction("Menu/Edit/Save Selection as Prefab...") != nullptr);

    // the same docks as a map window's; the map inspector has no compile page to hide
    // (H-PF3-2)
    findSidebarDocks(prefabEditor);
  }

  SECTION("canDoCsgConvexMerge is false while dragging")
  {
    auto& map = window.document().map();
    auto& toolBox = window.toolBox();
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    auto* brush1 = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {32, 32, 32}}, "m") | kdl::value()};
    auto* brush2 = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{64, 0, 0}, {96, 32, 32}}, "m") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {brush1, brush2}}});
    mdl::selectNodes(map, {brush1, brush2});

    REQUIRE(window.canDoCsgConvexMerge());

    struct NoOpTracker : public GestureTracker
    {
      bool update(const InputState&) override { return true; }
      void end(const InputState&) override {}
      void cancel() override {}
    };
    struct AlwaysDragController : public ToolController
    {
      Tool& m_tool;
      explicit AlwaysDragController(Tool& tool)
        : m_tool{tool}
      {
      }
      Tool& tool() override { return m_tool; }
      const Tool& tool() const override { return m_tool; }
      std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState&) override
      {
        return std::make_unique<NoOpTracker>();
      }
    };

    auto chain = ToolChain{};
    chain.append(std::make_unique<AlwaysDragController>(toolBox.moveObjectsTool()));
    auto inputState = InputState{0.0f, 0.0f};
    toolBox.startMouseDrag(chain, inputState);
    REQUIRE(toolBox.dragging());

    CHECK_FALSE(window.canDoCsgConvexMerge());
    window.csgConvexMerge();
    CHECK(map.selection().brushes.size() == 2u);

    toolBox.cancelMouseDrag();
    REQUIRE_FALSE(toolBox.dragging());
    CHECK(window.canDoCsgConvexMerge());

    // Also gated while VertexTool itself is mid-drag on a single brush's vertices
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brush1});
    toolBox.toggleVertexTool();
    REQUIRE(toolBox.vertexToolActive());

    const auto v1 = mdl::VertexHandle{vm::vec3d{32, 32, 32}};
    const auto v2 = mdl::VertexHandle{vm::vec3d{0, 32, 32}};
    map.nodeHandles().selectHandle<mdl::VertexHandle>(v1);
    map.nodeHandles().selectHandle<mdl::VertexHandle>(v2);
    CHECK(window.canDoCsgConvexMerge());

    const auto hit = mdl::Hit{mdl::VertexHandle::HandleHitType, 0.0, v1.position, v1};
    REQUIRE(toolBox.vertexTool().startMove({hit}));
    CHECK_FALSE(window.canDoCsgConvexMerge());
    toolBox.vertexTool().cancelMove();
    CHECK(window.canDoCsgConvexMerge());
  }

  SECTION("hiding all sidebar docks with wide DrawShapeTool pages does not widen window")
  {
    window.resize(1024, 768);
    showWithoutGlViews(window);
    const auto startingWidth = window.width();
    REQUIRE(startingWidth <= 1024);

    for (auto* dock : window.findChildren<QDockWidget*>())
    {
      dock->hide();
    }

    auto& toolBox = window.toolBox();
    toolBox.setDefaultToolMode(DefaultToolMode::DrawShape);
    auto& extManager = toolBox.drawShapeTool().extensionManager();
    auto& params = extManager.parameters();

    extManager.setCurrentExtensionIndex(
      static_cast<size_t>(DrawShapeToolExtensionKind::Stairs));
    params.setStairStyle(DrawShapeToolParameters::StairStyle::Spiral);
    params.setStairFloating(true);
    QApplication::processEvents();

    auto* mapViewBar = window.findChild<MapViewBar*>();
    REQUIRE(mapViewBar != nullptr);
    CHECK(mapViewBar->minimumSizeHint().width() <= 220);
    CHECK(window.minimumSizeHint().width() <= 700);
    CHECK(window.width() <= startingWidth);

    extManager.setCurrentExtensionIndex(
      static_cast<size_t>(DrawShapeToolExtensionKind::Arch));
    QApplication::processEvents();

    CHECK(mapViewBar->minimumSizeHint().width() <= 220);
    CHECK(window.minimumSizeHint().width() <= 700);
    CHECK(window.width() <= startingWidth);

    // Very long status bar text must not widen MapWindow past the viewport/monitor
    auto* statusBar = window.statusBar();
    REQUIRE(statusBar != nullptr);
    const auto statusLabels = statusBar->findChildren<QLabel*>();
    REQUIRE(!statusLabels.isEmpty());
    const QString longStatus = QString(300, QLatin1Char('W'));
    for (auto* label : statusLabels)
    {
      label->setText(longStatus);
    }
    QApplication::processEvents();
    CHECK(window.minimumSizeHint().width() <= 700);
    CHECK(window.width() <= startingWidth);
  }

  SECTION("radial menu callbacks do not crash with selected objects, func_detail, patches, groups, or removed nodes")
  {
    const auto findSector = [](
                              const std::vector<RadialMenuSector>& sectors,
                              const QString& label) -> const RadialMenuSector* {
      for (const auto& s : sectors)
      {
        if (s.label == label)
        {
          return &s;
        }
      }
      return nullptr;
    };

    const auto findAction = [](
                              const std::vector<RadialMenuAction>& actions,
                              const QString& label) -> const RadialMenuAction* {
      for (const auto& a : actions)
      {
        if (!a.isSeparator && a.label == label)
        {
          return &a;
        }
      }
      return nullptr;
    };

    auto* view = window.currentMapViewBase();
    REQUIRE(view != nullptr);

    // 1. Selected brush: Sector 2 Brush/Shape (previously instant UAF crash!),
    //    Sector 1 Geometry tools, Sector 4 Create, Sector 5 Groups/Layers, Sector 6 Surface
    {
      auto& map = window.document().map();
      auto& toolBox = window.toolBox();
      const auto builder =
        mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
      auto* brush = new mdl::BrushNode{
        builder.createCuboid(vm::bbox3d{{0, 0, 0}, {32, 32, 32}}, "m") | kdl::value()};
      mdl::addNodes(map, {{&mdl::parentForNodes(map), {brush}}});
      mdl::selectNodes(map, {brush});
      QApplication::processEvents();

      const auto sectors = view->buildRadialMenuSectorsForTesting();
      REQUIRE(sectors.size() == 6u);
      CHECK(findSector(sectors, QStringLiteral("Properties")) == nullptr);

      const auto quickAccess = view->buildRadialMenuQuickAccessForTesting();
      REQUIRE(quickAccess.size() == 6u);
      CHECK(quickAccess[0].label == QStringLiteral("Properties"));
      CHECK(quickAccess[1].label == QStringLiteral("Create Light"));
      CHECK(quickAccess[2].label == QStringLiteral("Create Sound"));
      CHECK(quickAccess[3].label == QStringLiteral("Group Objects"));
      CHECK(quickAccess[4].label == QStringLiteral("Ungroup Objects"));
      CHECK(quickAccess[5].label == QStringLiteral("Save Selection as Prefab..."));

      // Moved items must not be duplicated in Create or Groups sectors by default
      if (const auto* createSectorCheck = findSector(sectors, QStringLiteral("Create")))
      {
        CHECK(findAction(createSectorCheck->items, QStringLiteral("Create Light")) == nullptr);
        CHECK(findAction(createSectorCheck->items, QStringLiteral("Create Sound")) == nullptr);
      }
      if (const auto* groupsSectorCheck = findSector(sectors, QStringLiteral("Groups")))
      {
        CHECK(findAction(groupsSectorCheck->items, QStringLiteral("Group")) == nullptr);
        CHECK(findAction(groupsSectorCheck->items, QStringLiteral("Group Objects")) == nullptr);
        CHECK(findAction(groupsSectorCheck->items, QStringLiteral("Ungroup")) == nullptr);
        CHECK(findAction(groupsSectorCheck->items, QStringLiteral("Ungroup Objects")) == nullptr);
        CHECK(
          findAction(
            groupsSectorCheck->items, QStringLiteral("Save Selection as Prefab..."))
          == nullptr);
      }

      // When Quick Access is emptied, moved items reappear in their Create/Groups wedges
      {
        const auto restoreRadial = kdl::invoke_later{[] {
          PreferenceManager::instance().setAndSave(
            Preferences::RadialMenuConfig, std::string{});
        }};
        PreferenceManager::instance().setAndSave(
          Preferences::RadialMenuConfig,
          std::string{
            R"({"wedgeCount":6,"wedges":["geometry","brush_shape","sculpt","create","groups","surface"],"quickAccess":[]})"});
        const auto fallbackSectors = view->buildRadialMenuSectorsForTesting();
        const auto* createFallback = findSector(fallbackSectors, QStringLiteral("Create"));
        REQUIRE(createFallback != nullptr);
        CHECK(findAction(createFallback->items, QStringLiteral("Create Light")) != nullptr);
        CHECK(findAction(createFallback->items, QStringLiteral("Create Sound")) != nullptr);

        const auto* groupsFallback = findSector(fallbackSectors, QStringLiteral("Groups"));
        REQUIRE(groupsFallback != nullptr);
        CHECK(findAction(groupsFallback->items, QStringLiteral("Group Objects")) != nullptr);
        CHECK(findAction(groupsFallback->items, QStringLiteral("Ungroup Objects")) != nullptr);
        CHECK(
          findAction(
            groupsFallback->items, QStringLiteral("Save Selection as Prefab..."))
          != nullptr);
      }

      // Sector 2: Brush / Shape callbacks (Freeform, Cuboid, Stairs, Arch)
      const auto* brushSector = findSector(sectors, QStringLiteral("Brush / Shape"));
      REQUIRE(brushSector != nullptr);

      const auto* freeformAct =
        findAction(brushSector->items, QStringLiteral("Freeform Brush"));
      REQUIRE(freeformAct != nullptr);
      REQUIRE(freeformAct->callback);
      freeformAct->callback();
      CHECK(toolBox.assembleBrushToolActive());
      CHECK_FALSE(toolBox.assembleBrushTool().shapeKind().has_value());

      const auto* cuboidAct = findAction(brushSector->items, QStringLiteral("Cuboid"));
      REQUIRE(cuboidAct != nullptr);
      REQUIRE(cuboidAct->callback);
      cuboidAct->callback();
      CHECK(toolBox.assembleBrushToolActive());
      CHECK(toolBox.assembleBrushTool().shapeKind() == DrawShapeToolExtensionKind::Cuboid);

      const auto* stairsAct = findAction(brushSector->items, QStringLiteral("Stairs"));
      REQUIRE(stairsAct != nullptr);
      REQUIRE(stairsAct->callback);
      stairsAct->callback();
      CHECK(toolBox.assembleBrushTool().shapeKind() == DrawShapeToolExtensionKind::Stairs);

      const auto* archAct = findAction(brushSector->items, QStringLiteral("Arch"));
      REQUIRE(archAct != nullptr);
      REQUIRE(archAct->callback);
      archAct->callback();
      CHECK(toolBox.assembleBrushTool().shapeKind() == DrawShapeToolExtensionKind::Arch);

      toolBox.deactivateAllTools();

      // Sector 1: Geometry tools
      const auto* geomSector = findSector(sectors, QStringLiteral("Geometry"));
      REQUIRE(geomSector != nullptr);
      for (const auto& label : {
             QStringLiteral("Shear"),
             QStringLiteral("Sweep"),
             QStringLiteral("Rotate"),
             QStringLiteral("Vertex"),
           })
      {
        const auto* act = findAction(geomSector->items, label);
        REQUIRE(act != nullptr);
        REQUIRE(act->enabled);
        REQUIRE(act->callback);
        act->callback();
        toolBox.deactivateAllTools();
      }

      // Sector 4: Create / Entities (Make Structural present, Designate Brush Entity safe)
      const auto* createSector = findSector(sectors, QStringLiteral("Create"));
      REQUIRE(createSector != nullptr);
      const auto* structuralAct =
        findAction(createSector->items, QStringLiteral("Make Structural"));
      REQUIRE(structuralAct != nullptr);
      REQUIRE(structuralAct->callback);
      structuralAct->callback();

      // Sector 5: Groups & Layers (layer callbacks run safely)
      const auto* groupsSector = findSector(sectors, QStringLiteral("Groups"));
      REQUIRE(groupsSector != nullptr);
      const auto* selectLayersAct =
        findAction(groupsSector->items, QStringLiteral("Select All in Layers"));
      REQUIRE(selectLayersAct != nullptr);
      REQUIRE(selectLayersAct->callback);
      selectLayersAct->callback();

      // Sector 6: Surface (Wrap UV submenu items run safely)
      const auto* surfaceSector = findSector(sectors, QStringLiteral("Surface"));
      REQUIRE(surfaceSector != nullptr);
      if (const auto* wrapUvAct = findAction(surfaceSector->items, QStringLiteral("Wrap UV")))
      {
        for (const auto& sub : wrapUvAct->submenu)
        {
          if (sub.enabled && sub.callback)
          {
            sub.callback();
          }
        }
      }
    }

    // 2. Brush already inside func_detail: Move to Entity must NOT be spuriously shown
    {
      auto& map = window.document().map();
      mdl::deselectAll(map);
      const auto builder =
        mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
      auto* funcDetail =
        new mdl::EntityNode{mdl::Entity{{{"classname", "func_detail"}}}};
      mdl::addNodes(map, {{&mdl::parentForNodes(map), {funcDetail}}});
      auto* detailBrush = new mdl::BrushNode{
        builder.createCuboid(vm::bbox3d{{64, 0, 0}, {96, 32, 32}}, "m") | kdl::value()};
      mdl::addNodes(map, {{funcDetail, {detailBrush}}});
      mdl::selectNodes(map, {detailBrush});
      QApplication::processEvents();

      const auto sectors = view->buildRadialMenuSectorsForTesting();
      const auto* createSector = findSector(sectors, QStringLiteral("Create"));
      REQUIRE(createSector != nullptr);
      const bool hasMoveToEntity = std::ranges::any_of(
        createSector->items, [](const auto& item) {
          return !item.isSeparator && item.label.startsWith(QStringLiteral("Move to Entity "));
        });
      CHECK_FALSE(hasMoveToEntity);

      // Direct call must also be guarded and not crash
      view->moveSelectedNodesToEntity();
      CHECK(detailBrush->parent() == funcDetail);

      // Make Structural should work cleanly
      const auto* structuralAct =
        findAction(createSector->items, QStringLiteral("Make Structural"));
      REQUIRE(structuralAct != nullptr);
      CHECK(structuralAct->enabled);
      structuralAct->callback();
      CHECK(mdl::findContainingEntity(detailBrush) == &map.worldNode());
    }

    // 3. Two groups selected: Merge Groups and group reparenting guards do not crash
    {
      auto& map = window.document().map();
      mdl::deselectAll(map);
      const auto builder =
        mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
      auto* b1 = new mdl::BrushNode{
        builder.createCuboid(vm::bbox3d{{128, 0, 0}, {160, 32, 32}}, "m") | kdl::value()};
      auto* b2 = new mdl::BrushNode{
        builder.createCuboid(vm::bbox3d{{192, 0, 0}, {224, 32, 32}}, "m") | kdl::value()};
      mdl::addNodes(map, {{&mdl::parentForNodes(map), {b1, b2}}});

      mdl::selectNodes(map, {b1});
      auto* g1 = mdl::groupSelectedNodes(map, "Group1");
      REQUIRE(g1 != nullptr);
      mdl::deselectAll(map);
      mdl::selectNodes(map, {b2});
      auto* g2 = mdl::groupSelectedNodes(map, "Group2");
      REQUIRE(g2 != nullptr);

      mdl::deselectAll(map);
      mdl::selectNodes(map, {g1, g2});
      QApplication::processEvents();

      const auto sectors = view->buildRadialMenuSectorsForTesting();
      const auto* groupsSector = findSector(sectors, QStringLiteral("Groups"));
      REQUIRE(groupsSector != nullptr);
      const auto* mergeAct =
        findAction(groupsSector->items, QStringLiteral("Merge Groups"));
      REQUIRE(mergeAct != nullptr);
      if (mergeAct->callback)
      {
        mergeAct->callback();
      }
      // Calling reparent/group helpers when pickResult has no target must return cleanly
      view->mergeSelectedGroups();
      view->addSelectedObjectsToGroup();
      view->removeSelectedObjectsFromGroup();
    }

    // 4. Nodes removed while menu state is live: nodesValid invalidation prevents UAF
    {
      auto& map = window.document().map();
      mdl::deselectAll(map);
      const auto builder =
        mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
      auto* victimBrush = new mdl::BrushNode{
        builder.createCuboid(vm::bbox3d{{256, 0, 0}, {288, 32, 32}}, "m") | kdl::value()};
      mdl::addNodes(map, {{&mdl::parentForNodes(map), {victimBrush}}});

      auto pickResult = mdl::PickResult::byDistance();
      pickResult.addHit(mdl::Hit{
        mdl::BrushNode::BrushHitType,
        10.0,
        vm::vec3d{272, 16, 16},
        mdl::BrushFaceHandle{victimBrush, 0u}});

      const auto sectors = view->buildRadialMenuSectorsForTesting(&pickResult);

      // Remove the hit brush while menu state & callbacks are still live
      mdl::removeNodes(map, {victimBrush});
      QApplication::processEvents();

      // Invoking callbacks must see nodesValid == false and never dereference victimBrush
      const auto* geomSector = findSector(sectors, QStringLiteral("Geometry"));
      REQUIRE(geomSector != nullptr);
      const auto* shearAct = findAction(geomSector->items, QStringLiteral("Shear"));
      REQUIRE(shearAct != nullptr);
      REQUIRE(shearAct->callback);
      shearAct->callback();

      const auto* brushSector = findSector(sectors, QStringLiteral("Brush / Shape"));
      REQUIRE(brushSector != nullptr);
      const auto* cuboidAct = findAction(brushSector->items, QStringLiteral("Cuboid"));
      REQUIRE(cuboidAct != nullptr);
      REQUIRE(cuboidAct->callback);
      cuboidAct->callback();

      const auto* groupsSector = findSector(sectors, QStringLiteral("Groups"));
      REQUIRE(groupsSector != nullptr);
      const auto* hideLayersAct =
        findAction(groupsSector->items, QStringLiteral("Hide Layers"));
      REQUIRE(hideLayersAct != nullptr);
      REQUIRE(hideLayersAct->callback);
      hideLayersAct->callback();

      window.toolBox().deactivateAllTools();
    }

    // 5. Selected patch with PatchHitType: material extraction does not crash
    {
      REQUIRE(window.document().create(
        appController.environmentConfig(),
        mdl::Doom3BFGGameInfo,
        mdl::MapFormat::Doom3_Valve,
        vm::bbox3d{8192.0}));
      QApplication::processEvents();

      auto* curView = window.currentMapViewBase();
      REQUIRE(curView != nullptr);

      auto& map = window.document().map();
      auto cps = std::vector<mdl::BezierPatch::Point>{};
      for (size_t r = 0u; r < 3u; ++r)
      {
        for (size_t c = 0u; c < 3u; ++c)
        {
          cps.emplace_back(
            static_cast<double>(c) * 32.0,
            static_cast<double>(r) * 32.0,
            0.0,
            static_cast<double>(c) * 0.5,
            static_cast<double>(r) * 0.5);
        }
      }
      auto* patchNode = new mdl::PatchNode{
        mdl::BezierPatch{3u, 3u, std::move(cps), "textures/test/patch_mat"}};
      mdl::addNodes(map, {{&mdl::parentForNodes(map), {patchNode}}});
      mdl::selectNodes(map, {patchNode});
      QApplication::processEvents();

      auto pickResult = mdl::PickResult::byDistance();
      pickResult.addHit(
        mdl::Hit{mdl::PatchNode::PatchHitType, 10.0, vm::vec3d{16, 16, 0}, patchNode});

      const auto sectors = curView->buildRadialMenuSectorsForTesting(&pickResult);
      const auto* surfaceSector = findSector(sectors, QStringLiteral("Surface"));
      REQUIRE(surfaceSector != nullptr);

      const auto* revealAct = findAction(
        surfaceSector->items,
        QStringLiteral("Reveal textures/test/patch_mat in Material Browser"));
      CHECK(revealAct != nullptr);

      const auto* copyAct =
        findAction(surfaceSector->items, QStringLiteral("Copy Material Name"));
      REQUIRE(copyAct != nullptr);
      REQUIRE(copyAct->callback);
      copyAct->callback();

      const auto* invertAct =
        findAction(surfaceSector->items, QStringLiteral("Invert Patch Facing"));
      CHECK(invertAct != nullptr);
    }
  }

  SECTION("closing left-side docks never stretches window past screen bottom or clips viewport")
  {
    const auto docks = findSidebarDocks(window);
    auto* mapViewContainer = window.findChild<SwitchableMapViewContainer*>();
    REQUIRE(mapViewContainer != nullptr);

    const auto* screen =
      window.screen() ? window.screen() : QGuiApplication::primaryScreen();
    REQUIRE(screen != nullptr);
    const auto avail = screen->availableGeometry();
    REQUIRE(avail.isValid());

    const auto runScenario = [&](
                               const MapViewLayout layout,
                               const bool bottomDocksOpen,
                               const QSize targetSize) {
      mapViewContainer->switchToMapView(layout);

      // Dock MapInspector, EntityInspector, FaceInspector on Qt::LeftDockWidgetArea
      for (auto* dock : docks.inspectors())
      {
        window.removeDockWidget(dock);
        window.addDockWidget(Qt::LeftDockWidgetArea, dock);
        dock->show();
      }
      window.tabifyDockWidget(docks.map, docks.entity);
      window.tabifyDockWidget(docks.entity, docks.face);
      docks.map->raise();

      // Configure bottom docks (Console / Issues)
      for (auto* dock : docks.infoPanels())
      {
        window.removeDockWidget(dock);
        window.addDockWidget(Qt::BottomDockWidgetArea, dock);
        if (bottomDocksOpen)
        {
          dock->show();
        }
        else
        {
          dock->hide();
        }
      }
      if (bottomDocksOpen)
      {
        window.tabifyDockWidget(docks.console, docks.issues);
        docks.console->raise();
      }

      window.move(avail.topLeft());
      window.resize(targetSize);
      showWithoutGlViews(window);

      const int startingWidth = window.width();
      const int startingHeight = window.height();

      // Close all left-side docks
      for (auto* dock : docks.inspectors())
      {
        dock->close();
      }
      QApplication::processEvents();

      auto* mapViewBar = window.findChild<MapViewBar*>();
      REQUIRE(mapViewBar != nullptr);

      CHECK(window.height() <= startingHeight);
      CHECK(window.width() <= startingWidth);
      CHECK(window.frameGeometry().bottom() <= avail.bottom());
      CHECK(window.frameGeometry().right() <= avail.right());
      CHECK(mapViewContainer->geometry().bottom() <= window.rect().bottom());
      CHECK(window.minimumSizeHint().height() <= 600);
      CHECK(window.minimumSizeHint().width() <= 700);
      CHECK(mapViewBar->minimumSizeHint().height() <= 60);

      // Also close bottom docks if they were open and verify again
      if (bottomDocksOpen)
      {
        for (auto* dock : docks.infoPanels())
        {
          dock->close();
        }
        QApplication::processEvents();

        CHECK(window.height() <= startingHeight);
        CHECK(window.width() <= startingWidth);
        CHECK(window.frameGeometry().bottom() <= avail.bottom());
        CHECK(window.frameGeometry().right() <= avail.right());
        CHECK(mapViewContainer->geometry().bottom() <= window.rect().bottom());
        CHECK(window.minimumSizeHint().height() <= 600);
        CHECK(window.minimumSizeHint().width() <= 700);
        CHECK(mapViewBar->minimumSizeHint().height() <= 60);
      }
    };

    const auto fit1024x768 =
      QSize{std::min(1024, avail.width()), std::min(768, std::max(400, avail.height() - 60))};
    const auto fullAvailHeight =
      QSize{std::min(1024, avail.width()), std::max(400, avail.height())};

    for (const auto layout : {MapViewLayout::OnePane, MapViewLayout::FourPanes})
    {
      for (const bool bottomOpen : {true, false})
      {
        runScenario(layout, bottomOpen, fit1024x768);
        runScenario(layout, bottomOpen, fullAvailHeight);
      }
    }
  }

  SECTION("radial menu respects blockSelection and uses pickResultOverride for reparenting")
  {
    auto* view = window.currentMapViewBase();
    REQUIRE(view != nullptr);
    auto& map = window.document().map();
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    auto* b1 = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {32, 32, 32}}, "m") | kdl::value()};
    auto* b2 = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{64, 0, 0}, {96, 32, 32}}, "m") | kdl::value()};
    auto* b3 = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{128, 0, 0}, {160, 32, 32}}, "m") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {b1, b2, b3}}});

    // 1. blockSelection prevents radial auto-select from altering selection
    mdl::deselectAll(map);
    map.editorContext().setBlockSelection(true);
    {
      auto pickResult = mdl::PickResult::byDistance();
      pickResult.addHit(mdl::Hit{
        mdl::BrushNode::BrushHitType,
        10.0,
        vm::vec3d{16, 16, 16},
        mdl::BrushFaceHandle{b1, 0u}});
      const auto sectors = view->buildRadialMenuSectorsForTesting(&pickResult);
      const auto findSector = [&](const QString& label) -> const RadialMenuSector* {
        for (const auto& s : sectors)
        {
          if (s.label == label)
          {
            return &s;
          }
        }
        return nullptr;
      };
      const auto* brushSector = findSector(QStringLiteral("Brush / Shape"));
      REQUIRE(brushSector != nullptr);
      for (const auto& item : brushSector->items)
      {
        if (item.label == QStringLiteral("Cuboid") && item.callback)
        {
          item.callback();
        }
      }
      CHECK(map.selection().nodes.empty());
      // blockSelection must also disable Create Point Entity / Create Light / Create Sound
      if (const auto* createSector = findSector(QStringLiteral("Create")))
      {
        for (const auto& item : createSector->items)
        {
          if (item.label == QStringLiteral("Create Point Entity"))
          {
            CHECK_FALSE(item.enabled);
          }
        }
      }
      const auto blockedQa = view->buildRadialMenuQuickAccessForTesting(&pickResult);
      for (const auto& item : blockedQa)
      {
        if (
          item.label == QStringLiteral("Create Light")
          || item.label == QStringLiteral("Create Sound"))
        {
          CHECK_FALSE(item.enabled);
        }
      }
      window.toolBox().deactivateAllTools();
    }
    map.editorContext().setBlockSelection(false);

    // 2. pickResultOverride drives Merge Groups and Add Objects to Group
    mdl::selectNodes(map, {b1});
    auto* g1 = mdl::groupSelectedNodes(map, "Alpha");
    REQUIRE(g1 != nullptr);
    mdl::deselectAll(map);
    mdl::selectNodes(map, {b2});
    auto* g2 = mdl::groupSelectedNodes(map, "Beta");
    REQUIRE(g2 != nullptr);

    mdl::deselectAll(map);
    mdl::selectNodes(map, {g1, g2});
    {
      auto pickResult = mdl::PickResult::byDistance();
      pickResult.addHit(mdl::Hit{
        mdl::BrushNode::BrushHitType,
        10.0,
        vm::vec3d{16, 16, 16},
        mdl::BrushFaceHandle{b1, 0u}});
      const auto sectors = view->buildRadialMenuSectorsForTesting(&pickResult);
      bool foundMergeIntoAlpha = false;
      for (const auto& s : sectors)
      {
        if (s.label == QStringLiteral("Groups"))
        {
          for (const auto& item : s.items)
          {
            if (item.label == QStringLiteral("Merge Groups into Alpha") && item.enabled)
            {
              foundMergeIntoAlpha = true;
            }
          }
        }
      }
      CHECK(foundMergeIntoAlpha);
    }

    mdl::deselectAll(map);
    mdl::selectNodes(map, {b3});
    {
      auto pickResult = mdl::PickResult::byDistance();
      pickResult.addHit(mdl::Hit{
        mdl::BrushNode::BrushHitType,
        10.0,
        vm::vec3d{16, 16, 16},
        mdl::BrushFaceHandle{b1, 0u}});
      const auto sectors = view->buildRadialMenuSectorsForTesting(&pickResult);
      bool foundAddToAlpha = false;
      for (const auto& s : sectors)
      {
        if (s.label == QStringLiteral("Groups"))
        {
          for (const auto& item : s.items)
          {
            if (item.label == QStringLiteral("Add Objects to Group Alpha"))
            {
              foundAddToAlpha = true;
            }
          }
        }
      }
      CHECK(foundAddToAlpha);
    }
  }

  SECTION("MapViewBar height invariance, dock tab switches, floating hides, and hidden size policies")
  {
    const auto docks = findSidebarDocks(window);
    const auto* screen =
      window.screen() ? window.screen() : QGuiApplication::primaryScreen();
    REQUIRE(screen != nullptr);
    const auto avail = screen->availableGeometry();

    // 1. SidebarManager::syncHiddenSizePolicies clears retainSizeWhenHidden on hidden docks
    auto* sidebarManager = window.findChild<SidebarManager*>();
    REQUIRE(sidebarManager != nullptr);
    docks.map->hide();
    sidebarManager->syncHiddenSizePolicies();
    REQUIRE(docks.map->widget() != nullptr);
    CHECK_FALSE(docks.map->widget()->sizePolicy().retainSizeWhenHidden());
    docks.map->show();
    sidebarManager->syncHiddenSizePolicies();
    CHECK(docks.map->widget()->sizePolicy().retainSizeWhenHidden());

    // 2. MapViewBar height stays invariant across Select / DrawShape / Empty tool switches
    window.move(avail.topLeft());
    window.resize(
      std::min(1024, avail.width()), std::min(768, std::max(400, avail.height() - 60)));
    showWithoutGlViews(window);

    auto* mapViewBar = window.findChild<MapViewBar*>();
    REQUIRE(mapViewBar != nullptr);
    window.toolBox().deactivateAllTools();
    QApplication::processEvents();
    const int baseBarHeight = mapViewBar->height();

    if (window.toolBox().canToggleAssembleBrushTool())
    {
      window.toolBox().toggleAssembleBrushTool();
      QApplication::processEvents();
      CHECK(mapViewBar->height() == baseBarHeight);
      window.toolBox().deactivateAllTools();
      QApplication::processEvents();
      CHECK(mapViewBar->height() == baseBarHeight);
    }
    if (window.toolBox().canToggleClipTool())
    {
      window.toolBox().toggleClipTool();
      QApplication::processEvents();
      CHECK(mapViewBar->height() == baseBarHeight);
      window.toolBox().deactivateAllTools();
      QApplication::processEvents();
      CHECK(mapViewBar->height() == baseBarHeight);
    }

    // 3. Switching inspector tabs and hiding floating BrushToolDock does not yank or resize MapWindow
    const QRect geomBefore = window.geometry();
    docks.entity->raise();
    QApplication::processEvents();
    docks.face->raise();
    QApplication::processEvents();
    CHECK(window.geometry() == geomBefore);

    if (auto* brushDock = window.findChild<BrushToolDockWidget*>())
    {
      brushDock->setFloating(true);
      brushDock->show();
      QApplication::processEvents();
      brushDock->hideFromTool();
      QApplication::processEvents();
      CHECK(window.geometry() == geomBefore);
    }
  }

  SECTION("Esc ladder, modeless dialogs, floating palette persistence, radial Snap Vertices, and top toolbar layout")
  {
    auto& map = window.document().map();
    auto& toolBox = window.toolBox();
    auto* view = window.currentMapViewBase();
    REQUIRE(view != nullptr);

    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {brush}}});
    mdl::selectNodes(map, {brush});

    // 1. Esc ladder: de-arms tool -> plain Select -> deselects -> NEVER toggles Select into DrawShape
    toolBox.setDefaultToolMode(DefaultToolMode::Select);
    toolBox.toggleBevelTool();
    REQUIRE(toolBox.bevelToolActive());

    view->cancel();
    CHECK_FALSE(toolBox.bevelToolActive());
    CHECK(toolBox.defaultToolMode() == DefaultToolMode::Select);
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brush});

    view->cancel();
    CHECK(map.selection().brushes.empty());
    CHECK(toolBox.defaultToolMode() == DefaultToolMode::Select);

    // Extra Esc at rest does NOT toggle into DrawShape (A5)
    view->cancel();
    CHECK(toolBox.defaultToolMode() == DefaultToolMode::Select);
    CHECK_FALSE(toolBox.drawShapeTool().active());

    // 2. Modeless dialogs: Esc does NOT close them and does NOT leak to parent MapWindow,
    //    while explicit close() DOES close them cleanly
    mdl::selectNodes(map, {brush});
    EntityPropertiesDialog entityPropsDlg{window.document(), &window};
    entityPropsDlg.setAttribute(Qt::WA_DontShowOnScreen, true);
    entityPropsDlg.show();
    QApplication::processEvents();
    REQUIRE(entityPropsDlg.isVisible());
    QKeyEvent escKey{QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier};
    QCoreApplication::sendEvent(&entityPropsDlg, &escKey);
    QApplication::processEvents();
    CHECK(entityPropsDlg.isVisible());
    // MapWindow selection must not have been cleared by Esc inside the modeless dialog
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brush});
    CHECK(entityPropsDlg.close());
    QApplication::processEvents();
    CHECK_FALSE(entityPropsDlg.isVisible());

    ObjExportDialog objExportDlg{&window};
    objExportDlg.setAttribute(Qt::WA_DontShowOnScreen, true);
    objExportDlg.show();
    QApplication::processEvents();
    REQUIRE(objExportDlg.isVisible());
    QKeyEvent escObjKey{QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier};
    QCoreApplication::sendEvent(&objExportDlg, &escObjKey);
    QApplication::processEvents();
    CHECK(objExportDlg.isVisible());
    CHECK(objExportDlg.close());
    QApplication::processEvents();
    CHECK_FALSE(objExportDlg.isVisible());

    // 3. Manually opened floating GeometryToolsDockWidget stays open on Esc; tool-opened hides
    if (auto* geoDock = window.findChild<GeometryToolsDockWidget*>())
    {
      geoDock->setAttribute(Qt::WA_DontShowOnScreen, true);
      geoDock->showManually();
      toolBox.toggleSweepTool();
      QApplication::processEvents();
      REQUIRE(toolBox.sweepToolActive());
      REQUIRE(geoDock->isVisible());

      view->cancel();
      QApplication::processEvents();
      CHECK_FALSE(toolBox.sweepToolActive());
      CHECK(geoDock->isVisible());

      geoDock->hideFromTool();
    }

    // 4. Radial Menu contains "Snap Vertices to Grid" and arms tools idempotently
    mdl::selectNodes(map, {brush});
    const auto sectors = view->buildRadialMenuSectorsForTesting();
    const RadialMenuSector* geoSector = nullptr;
    for (const auto& s : sectors)
    {
      if (s.label == QStringLiteral("Geometry"))
      {
        geoSector = &s;
        break;
      }
    }
    REQUIRE(geoSector != nullptr);
    const bool hasSnapVertices = std::ranges::any_of(
      geoSector->items, [](const RadialMenuAction& a) {
        return !a.isSeparator && a.label == QStringLiteral("Snap Vertices to Grid");
      });
    CHECK(hasSnapVertices);

    CHECK(findRadialQuickAccessAction(QStringLiteral("snap_vertices_to_grid")).has_value());

    // Idempotent arming: clicking Bevel twice via radial menu keeps Bevel armed
    const auto findBevel = [&]() -> const RadialMenuAction* {
      for (const auto& a : geoSector->items)
      {
        if (!a.isSeparator && a.label == QStringLiteral("Bevel"))
        {
          return &a;
        }
      }
      return nullptr;
    };
    const auto* bevelAct = findBevel();
    REQUIRE(bevelAct != nullptr);
    REQUIRE(bevelAct->callback);
    bevelAct->callback();
    CHECK(toolBox.bevelToolActive());
    bevelAct->callback();
    CHECK(toolBox.bevelToolActive());
    toolBox.deactivateAllTools();

    // 5. Top toolbar layout preference updates live while keeping grid combo & spacer
    auto& prefs = PreferenceManager::instance();
    const auto restoreToolbarPref =
      kdl::invoke_later{[&]() { prefs.resetToDefault(Preferences::TopToolbarLayout); }};
    auto* topBar = window.findChild<QToolBar*>("MapWindowToolBar");
    REQUIRE(topBar != nullptr);
    const auto countRotateActions = [&]() {
      return std::ranges::count_if(topBar->actions(), [](const QAction* act) {
        return act && act->text().contains("Rotate");
      });
    };
    REQUIRE(countRotateActions() == 1);

    auto cfg = setTopToolbarEntryHidden(
      defaultTopToolbarLayout(), QStringLiteral("rotate_tool"), true);
    prefs.set(Preferences::TopToolbarLayout, serializeTopToolbarLayout(cfg));
    QApplication::processEvents();

    CHECK(countRotateActions() == 0);
    CHECK(topBar->findChild<QWidget*>("MapWindow_TopToolbarViewportSpacer") != nullptr);
    CHECK(topBar->findChild<QComboBox*>() != nullptr);
  }

  SECTION("ClipTool allows standard object actions with 0 points and removes point first when points exist")
  {
    auto& map = window.document().map();
    auto& toolBox = window.toolBox();
    auto* view = window.currentMapViewBase();
    REQUIRE(view != nullptr);

    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
    REQUIRE(mdl::addNodes(map, {{&mdl::parentForNodes(map), {brush}}}).size() == 1u);
    mdl::selectNodes(map, {brush});

    showWithoutGlViews(window);
    auto* central = window.centralWidget();
    REQUIRE(central != nullptr);
    central->setFocusPolicy(Qt::StrongFocus);
    window.activateWindow();
    central->setFocus();
    QApplication::processEvents();

    toolBox.toggleClipTool();
    REQUIRE(toolBox.clipToolActive());
    REQUIRE_FALSE(toolBox.clipTool().hasPoints());

    CHECK(window.canGroupSelectedObjects());
    CHECK(window.canMoveSelectedObjects());
    CHECK(view->canFlip());

    // Arrow-key Move translates selected brush when ClipTool has no 3D volume
    const auto centerBefore = brush->logicalBounds().center();
    view->move(vm::direction::right);
    CHECK(brush->logicalBounds().center() != centerBefore);

    // With a clip point placed, Delete removes the last clip point and preserves the brush
    toolBox.clipTool().addPoint(vm::vec3d{0, 0, 64}, {{0, 0, 1}});
    REQUIRE(toolBox.clipTool().canRemoveLastPoint());
    CHECK_FALSE(window.canCutSelection());
    CHECK(window.canDeleteSelection());
    window.deleteSelection();
    CHECK_FALSE(toolBox.clipTool().hasPoints());
    CHECK(brush->isDescendantOf(map.worldNode()));

    // With an active FaceClip, Auto-Trim, or 3D Volume sub-operation, Delete resets the sub-operation
    // without deleting the selected brush, and Cut stays disabled.
    auto* cutter = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{16, -16, -16}, {80, 80, 80}}, "stone") | kdl::value()};
    REQUIRE(mdl::addNodes(map, {{&mdl::parentForNodes(map), {cutter}}}).size() == 1u);

    toolBox.clipTool().setFace(mdl::BrushFaceHandle{cutter, 0u});
    REQUIRE(toolBox.clipTool().hasActiveSubOperation());
    CHECK_FALSE(window.canCutSelection());
    CHECK(window.canDeleteSelection());
    window.deleteSelection();
    CHECK_FALSE(toolBox.clipTool().hasActiveSubOperation());
    CHECK(brush->isDescendantOf(map.worldNode()));

    toolBox.clipTool().setTrimFace(mdl::BrushFaceHandle{brush, 0u});
    REQUIRE(toolBox.clipTool().hasTrimFace());
    CHECK_FALSE(window.canCutSelection());
    CHECK(window.canDeleteSelection());
    window.deleteSelection();
    CHECK_FALSE(toolBox.clipTool().hasTrimFace());
    CHECK(brush->isDescendantOf(map.worldNode()));

    REQUIRE(toolBox.clipTool().setVolumeFromBounds(vm::bbox3d{{8, 8, 8}, {40, 40, 40}}));
    REQUIRE(toolBox.clipTool().hasVolume());
    CHECK_FALSE(window.canCutSelection());
    CHECK(window.canDeleteSelection());
    window.deleteSelection();
    CHECK_FALSE(toolBox.clipTool().hasVolume());
    CHECK(brush->isDescendantOf(map.worldNode()));

    // Pending selection swap to Brush B followed immediately by Delete flushes the swap
    // and deletes Brush B while leaving Brush A intact.
    toolBox.clipTool().schedulePendingSelectionSwap(*cutter, 10.0f, 10.0f, 500, true);
    REQUIRE(toolBox.clipTool().hasPendingSelectionSwap());
    CHECK(window.canDeleteSelection());
    window.deleteSelection();
    CHECK_FALSE(toolBox.clipTool().hasPendingSelectionSwap());
    CHECK_FALSE(cutter->isDescendantOf(map.worldNode()));
    CHECK(brush->isDescendantOf(map.worldNode()));

    // Re-select Brush A: with ClipTool idle (and mapView focused), Cut & Delete remove Brush A
    mdl::selectNodes(map, {brush});
    if (QApplication::focusWidget() == central)
    {
      CHECK(window.canCutSelection());
      CHECK(window.canDeleteSelection());
      window.deleteSelection();
      CHECK(map.selection().brushes.empty());
    }

    toolBox.deactivateAllTools();
  }

  SECTION("BrushToolDockWidget stays open with all shape buttons unchecked on Esc and re-arms on click")
  {
    auto& toolBox = window.toolBox();
    auto* view = window.currentMapViewBase();
    REQUIRE(view != nullptr);

    auto* brushDock = window.findChild<BrushToolDockWidget*>();
    REQUIRE(brushDock != nullptr);
    auto* brushPalette = brushDock->findChild<BrushToolPalette*>();
    REQUIRE(brushPalette != nullptr);

    brushDock->setAttribute(Qt::WA_DontShowOnScreen, true);
    toolBox.toggleAssembleBrushTool();
    QApplication::processEvents();
    REQUIRE(toolBox.assembleBrushToolActive());
    CHECK(brushDock->isVisible());

    const auto checkedShapeButtons = [&]() {
      int count = 0;
      if (auto* freeBtn = brushPalette->shapeButton(std::nullopt); freeBtn && freeBtn->isChecked())
      {
        ++count;
      }
      for (const auto kind : DrawShapeToolExtensionKinds)
      {
        if (auto* btn = brushPalette->shapeButton(kind); btn && btn->isChecked())
        {
          ++count;
        }
      }
      if (auto* curveBtn = brushPalette->curveButton(); curveBtn && curveBtn->isChecked())
      {
        ++count;
      }
      return count;
    };

    CHECK(checkedShapeButtons() == 1);

    // Esc disarms AssembleBrushTool, keeps BrushToolDockWidget open, and unchecks all 10 buttons
    view->cancel();
    QApplication::processEvents();
    CHECK_FALSE(toolBox.assembleBrushToolActive());
    CHECK_FALSE(toolBox.curveShapeToolActive());
    CHECK(brushDock->isVisible());
    CHECK(checkedShapeButtons() == 0);

    // Clicking a shape button immediately re-arms AssembleBrushTool
    auto* cylBtn = brushPalette->shapeButton(DrawShapeToolExtensionKind::Cylinder);
    REQUIRE(cylBtn != nullptr);
    cylBtn->click();
    QApplication::processEvents();
    CHECK(toolBox.assembleBrushToolActive());
    CHECK(cylBtn->isChecked());
    CHECK(checkedShapeButtons() == 1);

    // Pressing B (toggleBrushToolPalette) while open & armed hides dock and disarms tool;
    // pressing B while open & unarmed (after Esc) re-arms AssembleBrushTool and keeps dock open.
    view->cancel();
    QApplication::processEvents();
    REQUIRE(brushDock->isVisible());
    REQUIRE_FALSE(toolBox.assembleBrushToolActive());

    window.toggleBrushToolPalette();
    QApplication::processEvents();
    CHECK(brushDock->isVisible());
    CHECK(toolBox.assembleBrushToolActive());

    window.toggleBrushToolPalette();
    QApplication::processEvents();
    CHECK_FALSE(brushDock->isVisible());
    CHECK_FALSE(toolBox.assembleBrushToolActive());

    // Pressing Esc from CurveShapeTool preserves Curve page (index 9) with all 10 buttons unchecked
    toolBox.toggleCurveShapeTool();
    QApplication::processEvents();
    REQUIRE(toolBox.curveShapeToolActive());
    REQUIRE(brushDock->isVisible());
    CHECK(brushPalette->currentPageIndex() == 9);
    CHECK(brushPalette->curveButton()->isChecked());

    view->cancel();
    QApplication::processEvents();
    CHECK_FALSE(toolBox.curveShapeToolActive());
    CHECK_FALSE(toolBox.assembleBrushToolActive());
    CHECK(brushDock->isVisible());
    CHECK(brushPalette->currentPageIndex() == 9);
    CHECK(checkedShapeButtons() == 0);

    toolBox.deactivateAllTools();
    brushDock->hideFromTool();
  }

  SECTION("Closing a docked sidebar widget resists spontaneous resize expansion when not user-sizing")
  {
    const auto* scr = window.screen() ? window.screen() : QGuiApplication::primaryScreen();
    REQUIRE(scr != nullptr);
    const auto avail = scr->availableGeometry();

    const auto docks = findSidebarDocks(window);
    REQUIRE(docks.entity != nullptr);
    docks.entity->setFloating(false);
    docks.entity->show();

    const QSize normalSize{
      std::min(1024, std::max(640, avail.width() - 120)),
      std::min(768, std::max(480, avail.height() - 120))};
    window.move(avail.topLeft());
    window.resize(normalSize);
    showWithoutGlViews(window);

    const QSize preCloseSize = window.size();

    // Hide docked sidebar widget -> arms m_pendingDockCloseClamp capped at preCloseSize
    docks.entity->hide();
    QApplication::processEvents();

    // Simulate Win32 internal WM_SIZE while !m_userSizingWindow: must NOT cancel clamp
    const QSize oversized{avail.width() + 240, avail.height() + 240};
    window.resize(oversized);
    QApplication::processEvents();
    QResizeEvent resizeEv{oversized, preCloseSize};
    QCoreApplication::sendEvent(&window, &resizeEv);
    QApplication::processEvents();

    // Subsequent layout expansion attempt must stay clamped within preCloseSize & available screen
    window.resize(preCloseSize.width() + 200, preCloseSize.height() + 160);
    QApplication::processEvents();

    CHECK(window.width() <= preCloseSize.width());
    CHECK(window.height() <= preCloseSize.height());
    CHECK(window.frameGeometry().width() <= avail.width());
    CHECK(window.frameGeometry().height() <= avail.height());
  }

  SECTION("Closing front tab of a tabified dock group keeps dock-close clamp active when sibling tab becomes visible")
  {
    const auto* scr = window.screen() ? window.screen() : QGuiApplication::primaryScreen();
    REQUIRE(scr != nullptr);
    const auto avail = scr->availableGeometry();

    const auto docks = findSidebarDocks(window);
    REQUIRE(docks.map != nullptr);
    REQUIRE(docks.entity != nullptr);
    docks.map->setFloating(false);
    docks.entity->setFloating(false);
    docks.map->show();
    docks.entity->show();
    window.tabifyDockWidget(docks.map, docks.entity);
    docks.entity->raise();

    const QSize normalSize{
      std::min(1024, std::max(640, avail.width() - 120)),
      std::min(768, std::max(480, avail.height() - 120))};
    window.move(avail.topLeft());
    window.resize(normalSize);
    showWithoutGlViews(window);

    const QSize preCloseSize = window.size();

    // Close front tab (entity); Qt makes sibling tab (map) visible -> must NOT cancel clamp
    docks.entity->hide();
    QApplication::processEvents();

    window.resize(preCloseSize.width() + 200, preCloseSize.height() + 160);
    QApplication::processEvents();

    CHECK(window.width() <= preCloseSize.width());
    CHECK(window.height() <= preCloseSize.height());
    CHECK(window.frameGeometry().width() <= avail.width());
    CHECK(window.frameGeometry().height() <= avail.height());
  }
}

TEST_CASE("AppController.ShutdownFlushesPendingVbosEvenWithMouseButtonHeld")
{
  const auto* shareContext = QOpenGLContext::globalShareContext();
  const auto format =
    shareContext != nullptr ? shareContext->format() : QSurfaceFormat::defaultFormat();

  QOffscreenSurface surface;
  surface.setFormat(format);
  surface.create();

  QOpenGLContext ctx;
  ctx.setFormat(format);
  ctx.setShareContext(QOpenGLContext::globalShareContext());
  if (!surface.isValid() || !ctx.create() || !ctx.makeCurrent(&surface))
  {
    SUCCEED("Headless environment without OpenGL context; skipping GL shutdown check");
    return;
  }

  QWidget dummyWidget;
  dummyWidget.setAttribute(Qt::WA_DontShowOnScreen, true);
  dummyWidget.resize(32, 32);
  dummyWidget.show();
  QApplication::processEvents();

  const auto releaseMouse = kdl::invoke_later{[&]() {
    if (QGuiApplication::mouseButtons() != Qt::NoButton)
    {
      QTest::mouseRelease(&dummyWidget, Qt::LeftButton);
      QApplication::processEvents();
    }
  }};

  {
    auto appFixture = AppControllerFixture{};
    auto& glManager = appFixture.appController().glManager();
    auto& glFunctions = getGlFunctions("AppControllerShutdownTest", &ctx);
    auto gl = GlQt{glFunctions};
    REQUIRE(glManager.initialize(gl));

    auto& vboManager = glManager.vboManager();
    auto vbo = vboManager.allocateVbo(gl, gl::VboType::ArrayBuffer, 64u);
    REQUIRE(vbo != nullptr);
    vboManager.destroyVbo(std::move(vbo));
    REQUIRE(vboManager.hasPendingDestroys());
    REQUIRE(vboManager.pendingDestroyCount() <= 256u);
    ctx.doneCurrent();

    // Simulate Win32 native [X] close leaving LeftButton set in QGuiApplication::mouseButtons()
    QTest::mousePress(&dummyWidget, Qt::LeftButton);
    QApplication::processEvents();
    REQUIRE(QGuiApplication::mouseButtons() != Qt::NoButton);

    // Exiting scope runs AppController::~AppController() -> processGlResources(true)
    // which must free pending VBOs despite mouseButtons() != Qt::NoButton (avoiding Vbo.cpp:45).
  }
}

} // namespace tb::ui