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

#include <QAction>
#include <QApplication>
#include <QImage>
#include <QLayout>
#include <QLocale>
#include <QMainWindow>
#include <QPainter>
#include <QPoint>
#include <QSettings>
#include <QSize>
#include <QSvgRenderer>
#include <QToolButton>
#include <QWidget>
#include <QWidgetAction>

#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"
#include "ui/CatchConfig.h"
#include "ui/ImageUtils.h"
#include "ui/QPathUtils.h"
#include "ui/SystemPaths.h"
#include "ui/ToolSidebar.h"
#include "ui/ToolSidebarConfig.h"

#include "kd/invoke.h"

#include <filesystem>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

const auto ExpandedKey = QString{"Windows/MapWindow_ToolSidebar/Expanded"};

void resetToolSidebarState()
{
  QSettings{}.remove(ExpandedKey);
  auto& prefs = PreferenceManager::instance();
  prefs.setAndSave(Preferences::ToolSidebarLayout, std::string{});
  prefs.setAndSave(Preferences::ToolSidebarLocked, false);
}

QAction* spacerAction(const ToolSidebar& sidebar)
{
  const auto actions = sidebar.actions();
  REQUIRE(actions.size() >= 3);
  return actions[actions.size() - 3];
}

QAction* lockWidgetAction(const ToolSidebar& sidebar)
{
  const auto actions = sidebar.actions();
  REQUIRE(actions.size() >= 3);
  return actions[actions.size() - 2];
}

qint64 iconKey(const std::filesystem::path& imagePath)
{
  return loadSVGIcon(imagePath).cacheKey();
}

} // namespace

TEST_CASE("ToolSidebar")
{
  // start with clean QSettings and PreferenceManager state, and leave none behind
  resetToolSidebarState();
  const auto resetStateLater = kdl::invoke_later{[] { resetToolSidebarState(); }};

  SECTION("ToolSidebar")
  {
    auto sidebar = ToolSidebar{};
    CHECK(sidebar.objectName() == "MapWindow_ToolSidebar");
    CHECK(sidebar.windowTitle() == "Tool Sidebar");
    CHECK(sidebar.allowedAreas() == Qt::ToolBarAreas{Qt::LeftToolBarArea});
    CHECK(!sidebar.isMovable());
    CHECK(!sidebar.isFloatable());
    CHECK(sidebar.iconSize() == QSize{24, 24});
    CHECK(sidebar.toolButtonStyle() == Qt::ToolButtonIconOnly);
    CHECK(sidebar.acceptDrops());

    const auto actions = sidebar.actions();
    REQUIRE(actions.size() == 3);
    CHECK(qobject_cast<QWidgetAction*>(actions[0]) != nullptr);
    CHECK(qobject_cast<QWidgetAction*>(actions[1]) != nullptr);
    CHECK(actions[2] == sidebar.expandAction());
    CHECK(sidebar.entries().empty());

    SECTION("expanded when the key is absent")
    {
      CHECK(sidebar.expanded());
      CHECK(spacerAction(sidebar)->isVisible());
      CHECK(lockWidgetAction(sidebar)->isVisible());
      CHECK(sidebar.expandAction()->text() == "Collapse Tool Sidebar");
      CHECK(
        sidebar.expandAction()->icon().cacheKey() == iconKey("ToolSidebarCollapse.svg"));

      // constructing writes nothing
      CHECK(!QSettings{}.contains(ExpandedKey));
    }

    SECTION("collapsed when the key is false")
    {
      QSettings{}.setValue(ExpandedKey, false);

      auto collapsed = ToolSidebar{};
      auto* spacer = spacerAction(collapsed);
      auto* lockWidgetAct = lockWidgetAction(collapsed);
      CHECK(!collapsed.expanded());
      CHECK(
        collapsed.actions()
        == QList<QAction*>{spacer, lockWidgetAct, collapsed.expandAction()});
      CHECK(!spacer->isVisible());
      CHECK(!lockWidgetAct->isVisible());
      CHECK(collapsed.expandAction()->text() == "Expand Tool Sidebar");
      CHECK(
        collapsed.expandAction()->icon().cacheKey() == iconKey("ToolSidebarExpand.svg"));
    }
  }

  SECTION("expandAction")
  {
    auto sidebar = ToolSidebar{};
    auto* expander = sidebar.expandAction();
    CHECK(expander == sidebar.actions().last());
    CHECK(!expander->isCheckable());

    expander->trigger();
    CHECK(!sidebar.expanded());
    CHECK(!expander->isChecked());

    expander->trigger();
    CHECK(sidebar.expanded());
    CHECK(!expander->isChecked());
  }

  SECTION("lockAction")
  {
    auto sidebar = ToolSidebar{};
    auto* spacer = spacerAction(sidebar);
    auto* lockWidgetAct = lockWidgetAction(sidebar);
    auto* expander = sidebar.expandAction();
    auto* lockAct = sidebar.lockAction();
    REQUIRE(lockAct != nullptr);

    // placed directly after spacer and directly above expandAction
    const auto actions = sidebar.actions();
    REQUIRE(actions.size() == 3);
    CHECK(actions[0] == spacer);
    CHECK(actions[1] == lockWidgetAct);
    CHECK(actions[2] == expander);

    // small, unobtrusive lock button bound to lockAction
    auto* lockButton = sidebar.findChild<QToolButton*>("MapWindow_ToolSidebar_LockButton");
    REQUIRE(lockButton != nullptr);
    CHECK(lockButton->defaultAction() == lockAct);
    CHECK(lockButton->minimumSize() == QSize{20, 20});
    CHECK(lockButton->maximumSize() == QSize{20, 20});
    CHECK(lockButton->sizeHint() == QSize{20, 20});
    CHECK(lockButton->iconSize() == QSize{12, 12});
    CHECK(lockButton->autoRaise());

    // starts unlocked
    CHECK(lockAct->isCheckable());
    CHECK(!sidebar.locked());
    CHECK(!lockAct->isChecked());
    CHECK(lockAct->icon().cacheKey() == iconKey("Lock_off.svg"));
    CHECK(lockAct->toolTip() == "Lock Tool Sidebar (prevent rearranging icons)");

    // visible ONLY when expanded
    CHECK(lockWidgetAct->isVisible());
    sidebar.setExpanded(false);
    CHECK(!lockWidgetAct->isVisible());
    sidebar.setExpanded(true);
    CHECK(lockWidgetAct->isVisible());

    // toggling persists to Preferences::ToolSidebarLocked and emits lockedChanged
    auto changes = std::vector<bool>{};
    QObject::connect(&sidebar, &ToolSidebar::lockedChanged, [&](const bool locked) {
      changes.push_back(locked);
    });

    lockAct->trigger();
    CHECK(sidebar.locked());
    CHECK(lockAct->isChecked());
    CHECK(lockAct->icon().cacheKey() == iconKey("Lock_on.svg"));
    CHECK(lockAct->toolTip() == "Unlock Tool Sidebar (allow rearranging icons)");
    CHECK(pref(Preferences::ToolSidebarLocked));
    CHECK(changes == std::vector<bool>{true});

    // new sidebar instance picks up persisted locked state
    auto secondSidebar = ToolSidebar{};
    CHECK(secondSidebar.locked());
    CHECK(secondSidebar.lockAction()->isChecked());

    sidebar.setLocked(false);
    CHECK(!sidebar.locked());
    CHECK(!lockAct->isChecked());
    CHECK(!pref(Preferences::ToolSidebarLocked));
    CHECK(changes == std::vector<bool>{true, false});
  }

  SECTION("default 3 islands")
  {
    auto terrain = QAction{"Terrain"};
    auto prefabs = QAction{"Prefabs"};
    auto entity = QAction{"Entity Palette"};
    auto entityEditor = QAction{"Entity Editor..."};
    auto face = QAction{"Material Palette"};
    auto hotspot = QAction{"Auto-UV Palette"};
    auto textureDoc = QAction{"TextureDoc..."};
    auto lightEditor = QAction{"Light Editor"};
    auto aas = QAction{"AAS"};

    auto sidebar = ToolSidebar{};
    // register in scrambled order to verify default island layout governs order
    sidebar.addEntry(QStringLiteral("AAS"), &aas);
    sidebar.addEntry(QStringLiteral("FaceInspector"), &face);
    sidebar.addEntry(QStringLiteral("LightEditor"), &lightEditor);
    sidebar.addEntry(&textureDoc); // convenience overload maps "TextureDoc..." -> "TextureDoc"
    sidebar.addEntry(&entityEditor); // maps "Entity Editor..." -> "EntityEditor"
    sidebar.addEntry(QStringLiteral("EntityInspector"), &entity);
    sidebar.addEntry(QStringLiteral("HotspotInspector"), &hotspot);
    sidebar.addEntry(QStringLiteral("Prefabs"), &prefabs);
    sidebar.addEntry(QStringLiteral("Terrain"), &terrain);

    const auto expectedLayout = ToolSidebarLayoutConfig{{
      {QStringLiteral("Terrain"),
       QStringLiteral("Prefabs"),
       QStringLiteral("EntityInspector"),
       QString::fromLatin1(EntityEditorSidebarEntryId)},
      {QStringLiteral("FaceInspector"),
       QStringLiteral("HotspotInspector"),
       QString::fromLatin1(TextureDocSidebarEntryId)},
      {QStringLiteral("LightEditor"), QStringLiteral("AAS")},
    }};
    CHECK(sidebar.layoutConfig() == expectedLayout);
    CHECK(
      sidebar.entries()
      == std::vector<QAction*>{
        &terrain,
        &prefabs,
        &entity,
        &entityEditor,
        &face,
        &hotspot,
        &textureDoc,
        &lightEditor,
        &aas});

    // 9 entries + 2 inter-island gap widgets + spacer + lockWidgetAction + expandAction
    const auto actions = sidebar.actions();
    REQUIRE(actions.size() == 14);
    CHECK(actions[0] == &terrain);
    CHECK(actions[1] == &prefabs);
    CHECK(actions[2] == &entity);
    CHECK(actions[3] == &entityEditor);
    CHECK(qobject_cast<QWidgetAction*>(actions[4]) != nullptr);
    CHECK(actions[5] == &face);
    CHECK(actions[6] == &hotspot);
    CHECK(actions[7] == &textureDoc);
    CHECK(qobject_cast<QWidgetAction*>(actions[8]) != nullptr);
    CHECK(actions[9] == &lightEditor);
    CHECK(actions[10] == &aas);
    CHECK(actions[11] == spacerAction(sidebar));
    CHECK(actions[12] == lockWidgetAction(sidebar));
    CHECK(actions[13] == sidebar.expandAction());

    // collapsing removes all entries and gap widgets and hides spacer + lock widget
    auto* spacer = spacerAction(sidebar);
    auto* lockWidgetAct = lockWidgetAction(sidebar);
    sidebar.setExpanded(false);
    CHECK(
      sidebar.actions() == QList<QAction*>{spacer, lockWidgetAct, sidebar.expandAction()});
    CHECK(!spacer->isVisible());
    CHECK(!lockWidgetAct->isVisible());
    CHECK(sidebar.entries().size() == 9u);
    CHECK(terrain.isVisible());
    CHECK(aas.isVisible());
  }

  SECTION("addEntry")
  {
    auto apple = QAction{"Apple"};
    auto banana = QAction{"Banana"};
    auto cherry = QAction{"Cherry"};

    auto sidebar = ToolSidebar{};
    auto* spacer = spacerAction(sidebar);
    auto* lockWidgetAct = lockWidgetAction(sidebar);
    auto* expander = sidebar.expandAction();

    SECTION("sorts the entries and inserts them before the spacer while expanded")
    {
      sidebar.addEntry(&cherry);
      sidebar.addEntry(&apple);
      sidebar.addEntry(&banana);

      CHECK(sidebar.entries() == std::vector<QAction*>{&apple, &banana, &cherry});
      CHECK(
        sidebar.actions()
        == QList<QAction*>{&apple, &banana, &cherry, spacer, lockWidgetAct, expander});
    }

    SECTION("puts an equal text after the existing entries")
    {
      auto secondApple = QAction{"&Apple"};
      sidebar.addEntry(&banana);
      sidebar.addEntry(&apple);
      sidebar.addEntry(&secondApple);

      CHECK(sidebar.entries() == std::vector<QAction*>{&apple, &secondApple, &banana});
      CHECK(
        sidebar.actions()
        == QList<QAction*>{
          &apple, &secondApple, &banana, spacer, lockWidgetAct, expander});
    }

    SECTION("lists the entry but leaves it out of the strip while collapsed")
    {
      sidebar.setExpanded(false);
      sidebar.addEntry(&banana);
      sidebar.addEntry(&apple);

      CHECK(sidebar.entries() == std::vector<QAction*>{&apple, &banana});
      CHECK(sidebar.actions() == QList<QAction*>{spacer, lockWidgetAct, expander});

      sidebar.setExpanded(true);
      CHECK(
        sidebar.actions()
        == QList<QAction*>{&apple, &banana, spacer, lockWidgetAct, expander});
    }
  }

  SECTION("setExpanded")
  {
    auto apple = QAction{"Apple"};
    auto banana = QAction{"Banana"};

    auto sidebar = ToolSidebar{};
    sidebar.addEntry(&banana);
    sidebar.addEntry(&apple);
    auto* spacer = spacerAction(sidebar);
    auto* lockWidgetAct = lockWidgetAction(sidebar);
    auto* expander = sidebar.expandAction();

    auto changes = std::vector<bool>{};
    QObject::connect(&sidebar, &ToolSidebar::expandedChanged, [&](const bool expanded) {
      changes.push_back(expanded);
    });

    SECTION("removes and inserts the entries")
    {
      sidebar.setExpanded(false);
      CHECK(!sidebar.expanded());
      CHECK(sidebar.actions() == QList<QAction*>{spacer, lockWidgetAct, expander});
      CHECK(sidebar.entries() == std::vector<QAction*>{&apple, &banana});
      CHECK(!spacer->isVisible());
      CHECK(!lockWidgetAct->isVisible());
      CHECK(expander->text() == "Expand Tool Sidebar");
      CHECK(expander->icon().cacheKey() == iconKey("ToolSidebarExpand.svg"));
      CHECK(QSettings{}.contains(ExpandedKey));
      CHECK(!QSettings{}.value(ExpandedKey).toBool());
      CHECK(changes == std::vector<bool>{false});

      // the entries are shared with menus: the strip never hides them
      CHECK(apple.isVisible());
      CHECK(banana.isVisible());

      sidebar.setExpanded(true);
      CHECK(sidebar.expanded());
      CHECK(
        sidebar.actions()
        == QList<QAction*>{&apple, &banana, spacer, lockWidgetAct, expander});
      CHECK(spacer->isVisible());
      CHECK(lockWidgetAct->isVisible());
      CHECK(expander->text() == "Collapse Tool Sidebar");
      CHECK(expander->icon().cacheKey() == iconKey("ToolSidebarCollapse.svg"));
      CHECK(QSettings{}.value(ExpandedKey).toBool());
      CHECK(changes == std::vector<bool>{false, true});
    }

    SECTION("does nothing for the current state")
    {
      sidebar.setExpanded(true);
      CHECK(
        sidebar.actions()
        == QList<QAction*>{&apple, &banana, spacer, lockWidgetAct, expander});
      CHECK(!QSettings{}.contains(ExpandedKey));
      CHECK(changes.empty());
    }
  }

  SECTION("entries")
  {
    auto apple = QAction{"Apple"};
    auto* banana = new QAction{"Banana"};

    auto sidebar = ToolSidebar{};
    sidebar.addEntry(banana);
    sidebar.addEntry(&apple);
    auto* spacer = spacerAction(sidebar);
    auto* lockWidgetAct = lockWidgetAction(sidebar);
    auto* expander = sidebar.expandAction();

    // a destroyed entry leaves the strip and the list
    delete banana;
    CHECK(sidebar.entries() == std::vector<QAction*>{&apple});
    CHECK(sidebar.actions() == QList<QAction*>{&apple, spacer, lockWidgetAct, expander});

    sidebar.setExpanded(false);
    sidebar.setExpanded(true);
    CHECK(sidebar.actions() == QList<QAction*>{&apple, spacer, lockWidgetAct, expander});
  }

  SECTION("performDropForTesting")
  {
    auto terrain = QAction{"Terrain"};
    auto prefabs = QAction{"Prefabs"};
    auto entity = QAction{"Entity Palette"};
    auto face = QAction{"Material Palette"};
    auto hotspot = QAction{"Auto-UV Palette"};
    auto textureDoc = QAction{"TextureDoc..."};
    auto lightEditor = QAction{"Light Editor"};
    auto aas = QAction{"AAS"};

    auto sidebar = ToolSidebar{};
    sidebar.setOrientation(Qt::Vertical);
    sidebar.addEntry(QStringLiteral("Terrain"), &terrain);
    sidebar.addEntry(QStringLiteral("Prefabs"), &prefabs);
    sidebar.addEntry(QStringLiteral("EntityInspector"), &entity);
    sidebar.addEntry(QStringLiteral("FaceInspector"), &face);
    sidebar.addEntry(QStringLiteral("HotspotInspector"), &hotspot);
    sidebar.addEntry(QString::fromLatin1(TextureDocSidebarEntryId), &textureDoc);
    sidebar.addEntry(QStringLiteral("LightEditor"), &lightEditor);
    sidebar.addEntry(QStringLiteral("AAS"), &aas);

    sidebar.resize(40, 480);
    sidebar.show();
    QApplication::processEvents();
    if (auto* l = sidebar.layout())
    {
      l->activate();
    }

    int layoutChangeCount = 0;
    QObject::connect(
      &sidebar, &ToolSidebar::layoutChanged, [&]() { ++layoutChangeCount; });

    const auto buttonRect = [&](QAction* action) {
      auto* widget = sidebar.widgetForAction(action);
      REQUIRE(widget != nullptr);
      REQUIRE(!widget->geometry().isEmpty());
      return widget->geometry();
    };

    // 1. Move within Island 0: drop EntityInspector onto top half of Terrain
    {
      const auto terrainRect = buttonRect(&terrain);
      const auto dropPos = QPoint{terrainRect.center().x(), terrainRect.top() + 2};
      REQUIRE(sidebar.performDropForTesting(QStringLiteral("EntityInspector"), dropPos));
      CHECK(
        sidebar.layoutConfig().islands[0]
        == std::vector<QString>{
          QStringLiteral("EntityInspector"),
          QStringLiteral("Terrain"),
          QStringLiteral("Prefabs")});
      CHECK(layoutChangeCount == 1);
      CHECK(
        parseToolSidebarLayout(pref(Preferences::ToolSidebarLayout))
        == sidebar.layoutConfig());
    }

    QApplication::processEvents();

    // 2. Move across islands: drop Terrain onto bottom half of TextureDoc (Island 1)
    {
      const auto texRect = buttonRect(&textureDoc);
      const auto dropPos = QPoint{texRect.center().x(), texRect.bottom() - 2};
      REQUIRE(sidebar.performDropForTesting(QStringLiteral("Terrain"), dropPos));
      REQUIRE(sidebar.layoutConfig().islands.size() == 3u);
      CHECK(
        sidebar.layoutConfig().islands[0]
        == std::vector<QString>{
          QStringLiteral("EntityInspector"), QStringLiteral("Prefabs")});
      CHECK(
        sidebar.layoutConfig().islands[1]
        == std::vector<QString>{
          QStringLiteral("FaceInspector"),
          QStringLiteral("HotspotInspector"),
          QString::fromLatin1(TextureDocSidebarEntryId),
          QStringLiteral("Terrain")});
    }

    QApplication::processEvents();

    // 3. Drop into the inter-island gap between Island 0 and Island 1 -> new island divider
    {
      const auto prefabsRect = buttonRect(&prefabs);
      const auto faceRect = buttonRect(&face);
      REQUIRE(faceRect.top() > prefabsRect.bottom() + 2);
      const int gapMidY = (prefabsRect.bottom() + faceRect.top()) / 2;
      REQUIRE(sidebar.performDropForTesting(
        QStringLiteral("Prefabs"), QPoint{prefabsRect.center().x(), gapMidY}));
      REQUIRE(sidebar.layoutConfig().islands.size() == 4u);
      CHECK(
        sidebar.layoutConfig().islands[0]
        == std::vector<QString>{QStringLiteral("EntityInspector")});
      CHECK(
        sidebar.layoutConfig().islands[1]
        == std::vector<QString>{QStringLiteral("Prefabs")});
      CHECK(
        sidebar.layoutConfig().islands[2]
        == std::vector<QString>{
          QStringLiteral("FaceInspector"),
          QStringLiteral("HotspotInspector"),
          QString::fromLatin1(TextureDocSidebarEntryId),
          QStringLiteral("Terrain")});
      CHECK(
        sidebar.layoutConfig().islands[3]
        == std::vector<QString>{QStringLiteral("LightEditor"), QStringLiteral("AAS")});
    }

    QApplication::processEvents();

    // 4. Drop below the last island (in bottom spacer above lock button) -> new last island
    {
      const auto aasRect = buttonRect(&aas);
      const auto dropPos = QPoint{aasRect.center().x(), aasRect.bottom() + 6};
      REQUIRE(sidebar.performDropForTesting(QStringLiteral("AAS"), dropPos));
      REQUIRE(sidebar.layoutConfig().islands.size() == 5u);
      CHECK(
        sidebar.layoutConfig().islands[3]
        == std::vector<QString>{QStringLiteral("LightEditor")});
      CHECK(
        sidebar.layoutConfig().islands[4] == std::vector<QString>{QStringLiteral("AAS")});
    }

    QApplication::processEvents();

    // 5. Forward drop within same island, drop above Island 0, self-drop no-op, and bottom control reject
    {
      // Move Terrain above Island 0 (top edge -> new island 0)
      const auto firstRect = buttonRect(&prefabs);
      REQUIRE(sidebar.performDropForTesting(
        QStringLiteral("Terrain"), QPoint{firstRect.center().x(), 0}));
      CHECK(
        sidebar.layoutConfig().islands.front()
        == std::vector<QString>{QStringLiteral("Terrain")});
      QApplication::processEvents();

      // Self-drop onto own center does not emit layoutChanged
      int selfChanges = 0;
      const auto conn = QObject::connect(
        &sidebar, &ToolSidebar::layoutChanged, [&]() { ++selfChanges; });
      const auto terrainRect = buttonRect(&terrain);
      REQUIRE(sidebar.performDropForTesting(
        QStringLiteral("Terrain"), terrainRect.center()));
      CHECK(selfChanges == 0);
      QObject::disconnect(conn);

      // Dropping onto bottom lock / expand button area returns false
      auto* expandWidget = sidebar.widgetForAction(sidebar.expandAction());
      REQUIRE(expandWidget != nullptr);
      CHECK_FALSE(sidebar.performDropForTesting(
        QStringLiteral("Terrain"), expandWidget->geometry().center()));
    }

    // 6. Locked state (including programmatic lockAction()->setChecked) blocks all drops
    {
      const auto layoutBeforeLock = sidebar.layoutConfig();
      sidebar.lockAction()->setChecked(true);
      CHECK(sidebar.locked());
      const auto entityRect = buttonRect(&entity);
      CHECK_FALSE(sidebar.performDropForTesting(
        QStringLiteral("AAS"), QPoint{entityRect.center().x(), entityRect.top() + 2}));
      CHECK(sidebar.layoutConfig() == layoutBeforeLock);
    }

    // 7. Collapsed state blocks drops
    {
      sidebar.setLocked(false);
      sidebar.setExpanded(false);
      CHECK_FALSE(
        sidebar.performDropForTesting(QStringLiteral("AAS"), QPoint{16, 16}));
    }
  }

  SECTION("live preference updates")
  {
    auto terrain = QAction{"Terrain"};
    auto prefabs = QAction{"Prefabs"};
    auto face = QAction{"Material Palette"};

    auto sidebar = ToolSidebar{};
    sidebar.addEntry(QStringLiteral("Terrain"), &terrain);
    sidebar.addEntry(QStringLiteral("Prefabs"), &prefabs);
    sidebar.addEntry(QStringLiteral("FaceInspector"), &face);

    int layoutChanges = 0;
    auto lockedChanges = std::vector<bool>{};
    QObject::connect(
      &sidebar, &ToolSidebar::layoutChanged, [&]() { ++layoutChanges; });
    QObject::connect(&sidebar, &ToolSidebar::lockedChanged, [&](const bool locked) {
      lockedChanges.push_back(locked);
    });

    const auto customLayout = ToolSidebarLayoutConfig{{
      {QStringLiteral("FaceInspector")},
      {QStringLiteral("Prefabs"), QStringLiteral("Terrain")},
    }};
    PreferenceManager::instance().setAndSave(
      Preferences::ToolSidebarLayout, serializeToolSidebarLayout(customLayout));

    CHECK(sidebar.layoutConfig() == customLayout);
    CHECK(sidebar.entries() == std::vector<QAction*>{&face, &prefabs, &terrain});
    CHECK(layoutChanges == 1);

    PreferenceManager::instance().setAndSave(Preferences::ToolSidebarLocked, true);
    CHECK(sidebar.locked());
    CHECK(sidebar.lockAction()->isChecked());
    CHECK(lockedChanges == std::vector<bool>{true});
  }

  SECTION("self-drop does not clobber default empty preference and two sidebars sync cleanly")
  {
    auto t1 = QAction{"Terrain"};
    auto p1 = QAction{"Prefabs"};
    auto f1 = QAction{"Material Palette"};

    auto sidebarA = ToolSidebar{};
    sidebarA.setOrientation(Qt::Vertical);
    sidebarA.beginBatchUpdate();
    sidebarA.addEntry(QStringLiteral("Terrain"), &t1);
    sidebarA.addEntry(QStringLiteral("Prefabs"), &p1);
    sidebarA.addEntry(QStringLiteral("FaceInspector"), &f1);
    sidebarA.endBatchUpdate();
    sidebarA.resize(40, 300);
    sidebarA.show();
    QApplication::processEvents();
    if (auto* l = sidebarA.layout())
    {
      l->activate();
    }

    // Self-drop while preference is still empty "" must NOT overwrite it with JSON
    REQUIRE(pref(Preferences::ToolSidebarLayout).empty());
    auto* t1Widget = sidebarA.widgetForAction(&t1);
    REQUIRE(t1Widget != nullptr);
    REQUIRE(sidebarA.performDropForTesting(
      QStringLiteral("Terrain"), QPoint{t1Widget->geometry().center().x(), t1Widget->geometry().top() + 2}));
    CHECK(pref(Preferences::ToolSidebarLayout).empty());

    // Second sidebar syncs automatically when sidebarA changes layout, with zero write-back loop
    auto t2 = QAction{"Terrain"};
    auto p2 = QAction{"Prefabs"};
    auto f2 = QAction{"Material Palette"};
    auto sidebarB = ToolSidebar{};
    sidebarB.beginBatchUpdate();
    sidebarB.addEntry(QStringLiteral("Terrain"), &t2);
    sidebarB.addEntry(QStringLiteral("Prefabs"), &p2);
    sidebarB.addEntry(QStringLiteral("FaceInspector"), &f2);
    sidebarB.endBatchUpdate();

    int changesA = 0;
    int changesB = 0;
    QObject::connect(&sidebarA, &ToolSidebar::layoutChanged, [&]() { ++changesA; });
    QObject::connect(&sidebarB, &ToolSidebar::layoutChanged, [&]() { ++changesB; });

    auto* f1Widget = sidebarA.widgetForAction(&f1);
    REQUIRE(f1Widget != nullptr);
    REQUIRE(sidebarA.performDropForTesting(
      QStringLiteral("Terrain"),
      QPoint{f1Widget->geometry().center().x(), f1Widget->geometry().bottom() - 2}));
    CHECK(changesA == 1);
    CHECK(changesB == 1);
    CHECK(sidebarB.layoutConfig() == sidebarA.layoutConfig());
  }

  SECTION("stays at the left edge when a window state from before it is restored")
  {
    // a window layout saved before the strip existed knows the top toolbar only (F7)
    auto window = QMainWindow{};
    window.setCentralWidget(new QWidget{});
    window.addToolBar("Toolbar")->setObjectName("MapWindowToolBar");
    const auto oldState = window.saveState();

    auto* sidebar = new ToolSidebar{};
    window.addToolBar(Qt::LeftToolBarArea, sidebar);
    REQUIRE(window.restoreState(oldState));

    CHECK(window.toolBarArea(sidebar) == Qt::LeftToolBarArea);
    CHECK(!sidebar->isHidden());
  }

  SECTION("the icons are greyscale images")
  {
    for (const auto* name :
         {"ToolSidebarExpand.svg",
          "ToolSidebarCollapse.svg",
          "LightEditor.svg",
          "EntityEditor.svg"})
    {
      CAPTURE(name);

      auto renderer = QSvgRenderer{pathAsQPath(
        SystemPaths::findResourceFile(std::filesystem::path{"images"} / name))};
      REQUIRE(renderer.isValid());
      CHECK(renderer.defaultSize() == QSize{24, 24});

      // the dark theme inverts an icon only if it is greyscale
      auto image = QImage{renderer.defaultSize(), QImage::Format_ARGB32_Premultiplied};
      image.fill(Qt::transparent);
      auto painter = QPainter{&image};
      renderer.render(&painter);
      painter.end();
      CHECK(image.isGrayscale());
    }

    for (const auto* lockName : {"Lock_on.svg", "Lock_off.svg"})
    {
      CAPTURE(lockName);
      auto renderer = QSvgRenderer{pathAsQPath(
        SystemPaths::findResourceFile(std::filesystem::path{"images"} / lockName))};
      REQUIRE(renderer.isValid());
      auto image = QImage{renderer.defaultSize(), QImage::Format_ARGB32_Premultiplied};
      image.fill(Qt::transparent);
      auto painter = QPainter{&image};
      renderer.render(&painter);
      painter.end();
      CHECK(image.isGrayscale());
    }
  }

  SECTION("hiddenIds hides individual entries and omits empty island gaps")
  {
    auto terrain = QAction{"Terrain"};
    auto prefabs = QAction{"Prefabs"};
    auto entity = QAction{"Entity Palette"};
    auto face = QAction{"Material Palette"};
    auto hotspot = QAction{"Auto-UV Palette"};
    auto textureDoc = QAction{"TextureDoc..."};
    auto lightEditor = QAction{"Light Editor"};
    auto aas = QAction{"AAS"};

    auto sidebar = ToolSidebar{};
    sidebar.addEntry(QStringLiteral("Terrain"), &terrain);
    sidebar.addEntry(QStringLiteral("Prefabs"), &prefabs);
    sidebar.addEntry(QStringLiteral("EntityInspector"), &entity);
    sidebar.addEntry(QStringLiteral("FaceInspector"), &face);
    sidebar.addEntry(QStringLiteral("HotspotInspector"), &hotspot);
    sidebar.addEntry(QStringLiteral("TextureDoc"), &textureDoc);
    sidebar.addEntry(QStringLiteral("LightEditor"), &lightEditor);
    sidebar.addEntry(QStringLiteral("AAS"), &aas);

    // Hide the entire middle island -> only 1 inter-island gap should remain between islands 0 and 2
    auto layout = defaultToolSidebarLayout();
    layout.hiddenIds = {
      QStringLiteral("FaceInspector"),
      QStringLiteral("HotspotInspector"),
      QStringLiteral("TextureDoc"),
    };
    sidebar.setLayoutConfig(layout);

    const auto actions = sidebar.actions();
    // 5 visible entries + 1 inter-island gap + spacer + lock widget + expand button = 9
    REQUIRE(actions.size() == 9);
    CHECK(actions[0] == &terrain);
    CHECK(actions[1] == &prefabs);
    CHECK(actions[2] == &entity);
    CHECK(qobject_cast<QWidgetAction*>(actions[3]) != nullptr);
    CHECK(actions[4] == &lightEditor);
    CHECK(actions[5] == &aas);
    CHECK(!actions.contains(&face));
    CHECK(!actions.contains(&hotspot));
    CHECK(!actions.contains(&textureDoc));
  }
}

TEST_CASE("toolSidebarEntryLess")
{
  const auto less = [](const QString& lhs, const QString& rhs) {
    return toolSidebarEntryLess(QAction{lhs}, QAction{rhs});
  };

  SECTION("ignores mnemonic ampersands")
  {
    CHECK(less("Apple", "&Banana"));
    CHECK(!less("&Banana", "Apple"));
    CHECK(less("&Banana", "Cherry"));
    CHECK(!less("&Apple", "Apple"));
    CHECK(!less("Apple", "&Apple"));
  }

  SECTION("is locale aware")
  {
    // An ICU collator follows the default locale, which is pinned here because a C or
    // POSIX locale would compare code points. A Windows build without ICU, like the one
    // this is developed with, compares in the user's locale whatever the default is.
    const auto previousLocale = QLocale{};
    QLocale::setDefault(QLocale{QLocale::English, QLocale::UnitedStates});
    const auto restoreLocale =
      kdl::invoke_later{[&] { QLocale::setDefault(previousLocale); }};

    // comparing code points puts every capital letter before every small one
    REQUIRE(QString{"Banana"} < QString{"apple"});

    CHECK(less("apple", "Banana"));
    CHECK(!less("Banana", "apple"));
  }
}

} // namespace tb::ui
