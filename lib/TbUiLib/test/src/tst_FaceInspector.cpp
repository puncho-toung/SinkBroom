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

#include <QApplication>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QSettings>
#include <QStackedWidget>

#include "SidebarTestUtils.h"
#include "gl/Material.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/GameConfigFixture.h"
#include "mdl/Group.h"
#include "mdl/GroupNode.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Patches.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchNode.h"
#include "mdl/PatchUv.h"
#include "mdl/TestFactory.h"
#include "mdl/WorldNode.h"
#include "ui/CatchConfig.h"
#include "ui/FaceAttribsEditor.h"
#include "ui/FaceInspector.h"
#include "ui/MapDocument.h"
#include "ui/MaterialBrowser.h"
#include "ui/TabBar.h"
#include "ui/TabBook.h"

#include "kd/invoke.h"

#include "vm/bbox.h"

#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

const auto TabBookKey = QString{"Windows/FaceInspector_TabBook/State"};

void removeTabBookKey()
{
  QSettings{}.remove(TabBookKey);
}

// the pages of the material tab book
constexpr auto MaterialsPage = 0;
constexpr auto UtilityPage = 1;

TabBook& tabBook(const FaceInspector& panel)
{
  auto* tabBook = panel.findChild<TabBook*>("FaceInspector_TabBook");
  REQUIRE(tabBook != nullptr);
  return *tabBook;
}

std::vector<QString> tabTitles(const FaceInspector& panel)
{
  auto titles = std::vector<QString>{};
  for (const auto* button : tabBook(panel).tabBar()->findChildren<TabBarButton*>())
  {
    const auto* label = button->findChild<QLabel*>();
    REQUIRE(label != nullptr);
    titles.push_back(label->text());
  }
  return titles;
}

/**
 * The page of the material tab book that the panel shows; the tab book's stacked layout
 * hides the other page.
 */
int currentPage(const FaceInspector& panel)
{
  const auto* materialsPage =
    panel.findChild<TabBookPage*>("FaceInspector_MaterialsPage");
  const auto* utilityPage = panel.findChild<TabBookPage*>("FaceInspector_UtilityPage");
  REQUIRE(materialsPage != nullptr);
  REQUIRE(utilityPage != nullptr);
  REQUIRE(materialsPage->isVisibleTo(&panel) != utilityPage->isVisibleTo(&panel));
  return utilityPage->isVisibleTo(&panel) ? UtilityPage : MaterialsPage;
}

/**
 * Whether the Utility tab shows its browser rather than the label of a game without
 * utility materials.
 */
bool showsUtilityBrowser(const FaceInspector& panel)
{
  const auto* stack = panel.findChild<QStackedWidget*>("FaceInspector_UtilityStack");
  REQUIRE(stack != nullptr);
  return stack->currentIndex() == 0;
}

const MaterialBrowser& materialBrowser(const FaceInspector& panel, const QString& name)
{
  const auto* browser = panel.findChild<MaterialBrowser*>("FaceInspector_" + name);
  REQUIRE(browser != nullptr);
  return *browser;
}

void createDocument(
  const SidebarContext& context, const mdl::GameInfo& gameInfo, mdl::MapFormat mapFormat)
{
  REQUIRE(context.document.create(
    context.appController.environmentConfig(), gameInfo, mapFormat, vm::bbox3d{8192.0}));
}

/**
 * The Doom 3 BFG fixture game without its materials on disk. Revealing a material lays
 * out the browser that lists it, which measures its titles with the renderer font, and
 * the tests have no font; with no materials, no browser has a title to measure.
 */
const mdl::GameInfo& doom3GameWithoutMaterials()
{
  // a map keeps a reference to its game, so the game must outlive every document
  static const auto gameInfo = [] {
    auto result = mdl::Doom3BFGGameInfo;
    result.gameConfig.materialConfig.root = "no_materials";
    return result;
  }();
  return gameInfo;
}

} // namespace

TEST_CASE("FaceInspector")
{
  // the panel restores its material tab when it is built and saves it when it goes:
  // start without the key, and leave none behind for the other cases and the user
  removeTabBookKey();
  const auto removeTabBookKeyLater = kdl::invoke_later{[] { removeTabBookKey(); }};

  auto fixture = SidebarContextFixture{};
  const auto context = fixture.context();
  auto panel = FaceInspector{context.appController, context.document};

  SECTION("panelId")
  {
    // keys the dock's place in the saved window state
    CHECK(panel.panelId() == "FaceInspector");
    CHECK(panel.panelId() == FaceInspector::PanelId);
  }

  SECTION("title")
  {
    CHECK(panel.title() == "Face Inspector");
  }

  SECTION("iconPath")
  {
    CHECK(panel.iconPath() == "FaceInspector.svg");
    checkGreyscaleIcon(panel.iconPath());
  }

  SECTION("shownByDefault")
  {
    CHECK(panel.shownByDefault());
  }

  SECTION("minimumWidth")
  {
    // as wide as the inspector that held the page
    CHECK(panel.minimumWidth() == 350);
  }

  SECTION("the material tabs")
  {
    CHECK(tabTitles(panel) == std::vector<QString>{"Materials", "Utility"});
    CHECK(panel.findChild<QWidget*>("FaceInspector_HotspotsPage") == nullptr);
    CHECK(panel.findChild<QWidget*>("FaceAttribsEditor_HotspotControls") == nullptr);

    // without a saved tab, the Materials tab is shown
    CHECK(currentPage(panel) == MaterialsPage);
  }

  SECTION("the Utility tab follows the game")
  {
    // a game whose config declares no utility materials
    createDocument(context, mdl::QuakeGameInfo, mdl::MapFormat::Valve);
    CHECK(!showsUtilityBrowser(panel));
    const auto* label = panel.findChild<QLabel*>("FaceInspector_NoUtilityMaterials");
    REQUIRE(label != nullptr);
    CHECK(label->text() == "This game declares no utility materials.");

    // loading a document of a game with utility materials shows the browser, and a
    // game without them the label again
    createDocument(context, mdl::Doom3BFGGameInfo, mdl::MapFormat::Doom3_Valve);
    CHECK(showsUtilityBrowser(panel));

    createDocument(context, mdl::QuakeGameInfo, mdl::MapFormat::Valve);
    CHECK(!showsUtilityBrowser(panel));
  }

  SECTION("the Utility tab of a panel built for a game with utility materials")
  {
    createDocument(context, mdl::Doom3BFGGameInfo, mdl::MapFormat::Doom3_Valve);

    auto doom3Panel = FaceInspector{context.appController, context.document};
    CHECK(showsUtilityBrowser(doom3Panel));
  }

  SECTION("revealMaterial")
  {
    const auto caulk =
      gl::Material{"common/caulk", gl::createTextureResource(gl::Texture{4, 4})};
    const auto wall =
      gl::Material{"base_wall/x", gl::createTextureResource(gl::Texture{4, 4})};

    const auto& regularBrowser = materialBrowser(panel, "MaterialBrowser");
    const auto& utilityBrowser = materialBrowser(panel, "UtilityMaterialBrowser");

    SECTION("in a game with utility materials")
    {
      createDocument(context, doom3GameWithoutMaterials(), mdl::MapFormat::Doom3_Valve);

      // the tab that lists the material, which is selected there
      panel.revealMaterial(&caulk);
      CHECK(currentPage(panel) == UtilityPage);
      CHECK(utilityBrowser.selectedMaterial() == &caulk);

      panel.revealMaterial(&wall);
      CHECK(currentPage(panel) == MaterialsPage);
      CHECK(regularBrowser.selectedMaterial() == &wall);

      // the map view passes a null material for a face whose material is missing
      panel.revealMaterial(&caulk);
      REQUIRE(currentPage(panel) == UtilityPage);
      panel.revealMaterial(nullptr);
      CHECK(currentPage(panel) == MaterialsPage);
      CHECK(regularBrowser.selectedMaterial() == nullptr);
    }

    SECTION("in a game without utility materials")
    {
      createDocument(context, mdl::QuakeGameInfo, mdl::MapFormat::Valve);

      tabBook(panel).switchToPage(UtilityPage);
      panel.revealMaterial(&caulk);
      CHECK(currentPage(panel) == MaterialsPage);
      CHECK(regularBrowser.selectedMaterial() == &caulk);
    }
  }

  SECTION("the material tab is saved and restored")
  {
    {
      auto otherPanel = FaceInspector{context.appController, context.document};
      tabBook(otherPanel).switchToPage(UtilityPage);
    }
    CHECK(QSettings{}.contains(TabBookKey));

    auto restoredPanel = FaceInspector{context.appController, context.document};
    CHECK(currentPage(restoredPanel) == UtilityPage);
  }

  SECTION("FaceAttribsEditor uses incremental FaceAttribsSummary above 1024 brushes")
  {
    createDocument(context, doom3GameWithoutMaterials(), mdl::MapFormat::Doom3_Valve);
    auto& map = context.document.map();
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    std::vector<mdl::Node*> brushes;
    brushes.reserve(1100u);
    for (size_t i = 0u; i < 1100u; ++i)
    {
      const double x = static_cast<double>((i % 40u) * 64u);
      const double y = static_cast<double>((i / 40u) * 64u);
      brushes.push_back(new mdl::BrushNode{
        builder.createCuboid(vm::bbox3d{{x, y, 0}, {x + 32, y + 32, 32}}, "common/caulk")
        | kdl::value()});
    }
    mdl::addNodes(map, {{&mdl::parentForNodes(map), brushes}});
    mdl::selectNodes(map, brushes);

    // Flush Qt delayed updateControls timer/signal
    QApplication::processEvents();
    const auto* editor = panel.findChild<FaceAttribsEditor*>();
    REQUIRE(editor != nullptr);
    CHECK(map.selection().hasValidFaceAttribsSummary());
    CHECK(map.selection().faceAttribsSummary().totalFaces == 1100u * 6u);
  }

  SECTION("FaceInspector displays patch info, hides brush-only flags, and highlights patch material")
  {
    createDocument(context, doom3GameWithoutMaterials(), mdl::MapFormat::Doom3_Valve);
    auto& map = context.document.map();

    auto* patchNode = mdl::createPatchNode("base_wall/patch_mat");
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {patchNode}}});
    mdl::selectNodes(map, {patchNode});

    // Patch selection updates current material name so browser highlights it
    CHECK(map.currentMaterialName() == "base_wall/patch_mat");

    QApplication::processEvents();
    const auto* patchInfo = panel.findChild<QWidget*>("FaceAttribsEditor_PatchInfo");
    const auto* gridLabel = panel.findChild<QLabel*>("FaceAttribsEditor_PatchGridLabel");
    const auto* subdivLabel = panel.findChild<QLabel*>("FaceAttribsEditor_PatchSubdivLabel");
    REQUIRE(patchInfo != nullptr);
    REQUIRE(gridLabel != nullptr);
    REQUIRE(subdivLabel != nullptr);
    CHECK(panel.findChild<QWidget*>("FaceAttribsEditor_HotspotControls") == nullptr);

    CHECK(!patchInfo->isHidden());
    CHECK(gridLabel->text().contains("3"));
    CHECK(subdivLabel->text().contains("auto"));

    // Also works when patch is face-selected (Shift+Click parity)
    mdl::deselectAll(map);
    mdl::selectPatchFaces(map, {patchNode});
    QApplication::processEvents();
    CHECK(!patchInfo->isHidden());
    CHECK_FALSE(map.selection().hasNodes());
    CHECK(map.selection().hasPatchFaces());
  }

  SECTION("FaceAttribsEditor edits both brushes and patches inside a selected group")
  {
    createDocument(context, doom3GameWithoutMaterials(), mdl::MapFormat::Doom3_Valve);
    auto& map = context.document.map();
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    auto* groupNode = new mdl::GroupNode{mdl::Group{"mixed_group"}};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "base_wall/x") | kdl::value()};
    auto* patchNode = mdl::createPatchNode("base_wall/x");
    groupNode->addChild(brushNode);
    groupNode->addChild(patchNode);
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {groupNode}}});
    mdl::selectNodes(map, {groupNode});

    QApplication::processEvents();
    auto* editor = panel.findChild<FaceAttribsEditor*>();
    REQUIRE(editor != nullptr);

    // Find X Offset spinbox (first QDoubleSpinBox in FaceAttribsEditor) and change it
    const auto spins = editor->findChildren<QDoubleSpinBox*>();
    REQUIRE(!spins.isEmpty());
    spins.front()->setValue(16.0);
    QApplication::processEvents();

    // Both the grouped brush's faces AND the grouped patch must have received the UV edit!
    CHECK(brushNode->brush().faces().front().uvAttributes().offset.x() == 16.0f);
    CHECK(mdl::computePatchUvSummary(patchNode->patch()).offset.x() == 16.0f);
  }
}

} // namespace tb::ui
