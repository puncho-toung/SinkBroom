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
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/GameConfigFixture.h"
#include "mdl/Group.h"
#include "mdl/GroupNode.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Brushes.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Patches.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchNode.h"
#include "mdl/PatchUv.h"
#include "mdl/TestFactory.h"
#include "mdl/UpdateBrushFaceAttributes.h"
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

#include <string>
#include <utility>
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

MaterialBrowser& mutableMaterialBrowser(FaceInspector& panel, const QString& name)
{
  auto* browser = panel.findChild<MaterialBrowser*>("FaceInspector_" + name);
  REQUIRE(browser != nullptr);
  return *browser;
}

void installMaterials(mdl::Map& map, const std::vector<std::string>& names)
{
  auto mats = std::vector<gl::Material>{};
  for (const auto& name : names)
  {
    mats.emplace_back(name, gl::createTextureResource(gl::Texture{64u, 64u}));
  }
  auto collections = std::vector<gl::MaterialCollection>{};
  collections.emplace_back("face_inspector_test", std::move(mats));
  map.materialManager().setMaterialCollections(std::move(collections));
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
    CHECK(panel.title() == "Material Palette");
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

  SECTION("material browser double-click and arming state")
  {
    createDocument(context, doom3GameWithoutMaterials(), mdl::MapFormat::Doom3_Valve);
    auto& map = context.document.map();
    installMaterials(map, {"base_wall/brick", "base_wall/stone", "common/caulk"});

    const auto* brick = map.materialManager().material("base_wall/brick");
    const auto* caulk = map.materialManager().material("common/caulk");
    REQUIRE(brick != nullptr);
    REQUIRE(caulk != nullptr);

    auto& regularBrowser = mutableMaterialBrowser(panel, "MaterialBrowser");
    auto& utilityBrowser = mutableMaterialBrowser(panel, "UtilityMaterialBrowser");

    // A real Qt double-click in MaterialBrowserView emits materialSelected on the first
    // click release, then materialActivated on the double-click press (suppressing the
    // second release).
    const auto doubleClick = [](MaterialBrowser& browser, const gl::Material* material) {
      emit browser.materialSelected(material);
      emit browser.materialActivated(material);
    };

    SECTION("selection without the material + double-click paints everything in one undo step")
    {
      const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
      auto* brushNode = new mdl::BrushNode{
        builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "base_wall/stone")
        | kdl::value()};
      auto* patchNode = mdl::createPatchNode("base_wall/stone");
      mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushNode, patchNode}}});
      mdl::selectNodes(map, {brushNode, patchNode});

      map.setSelectedHotspotSheetKey("user/trim.hotspot");
      REQUIRE(map.armedPaintSource() == mdl::ArmedPaintSource::HotspotSheet);

      const auto modCountBefore = map.modificationCount();

      doubleClick(regularBrowser, brick);

      for (const auto& face : brushNode->brush().faces())
      {
        CHECK(face.materialName() == "base_wall/brick");
      }
      CHECK(patchNode->patch().materialName() == "base_wall/brick");
      CHECK(map.currentMaterialName() == "base_wall/brick");
      CHECK(map.armedPaintSource() == mdl::ArmedPaintSource::Material);
      CHECK(map.modificationCount() > modCountBefore);
      REQUIRE(map.undoCommandName() != nullptr);
      CHECK(*map.undoCommandName() == "Set Material");

      map.undoCommand();
      for (const auto& face : brushNode->brush().faces())
      {
        CHECK(face.materialName() == "base_wall/stone");
      }
      CHECK(patchNode->patch().materialName() == "base_wall/stone");
      CHECK(map.modificationCount() == modCountBefore);
    }

    SECTION("selection that already has the material + double-click stays painted with no canceling undo steps")
    {
      const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
      auto* brushNode = new mdl::BrushNode{
        builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "base_wall/brick")
        | kdl::value()};
      auto* patchNode = mdl::createPatchNode("base_wall/brick");
      mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushNode, patchNode}}});
      mdl::selectNodes(map, {brushNode, patchNode});

      REQUIRE(brushNode->brush().faces().front().material() == brick);
      REQUIRE(patchNode->patch().material() == brick);

      // Preceding edit on the same brush must not be touched or collated into by toggle-off.
      REQUIRE(mdl::setBrushFaceAttributes(
        map, mdl::UpdateBrushFaceAttributes{.xOffset = mdl::SetValue{12.0f}}));
      map.pushRepeatableCommand([] {});
      REQUIRE(map.canRepeatCommands());
      REQUIRE_FALSE(map.canRedoCommand());
      const auto modCountBefore = map.modificationCount();
      REQUIRE(map.undoCommandName() != nullptr);
      const auto undoNameBefore = *map.undoCommandName();

      doubleClick(regularBrowser, brick);

      for (const auto& face : brushNode->brush().faces())
      {
        CHECK(face.materialName() == "base_wall/brick");
        CHECK(face.uvAttributes().offset.x() == 12.0f);
      }
      CHECK(patchNode->patch().materialName() == "base_wall/brick");
      CHECK(map.currentMaterialName() == "base_wall/brick");
      CHECK(map.armedPaintSource() == mdl::ArmedPaintSource::Material);
      CHECK(map.modificationCount() == modCountBefore);
      REQUIRE(map.undoCommandName() != nullptr);
      CHECK(*map.undoCommandName() == undoNameBefore);
      CHECK_FALSE(map.canRedoCommand());
      CHECK(map.canRepeatCommands());

      // Utility browser double-click paints the same selection cleanly as well.
      doubleClick(utilityBrowser, caulk);
      for (const auto& face : brushNode->brush().faces())
      {
        CHECK(face.materialName() == "common/caulk");
      }
      CHECK(patchNode->patch().materialName() == "common/caulk");
      CHECK(map.currentMaterialName() == "common/caulk");
      const auto modCountAfterCaulk = map.modificationCount();
      CHECK(modCountAfterCaulk > modCountBefore);

      // Double-clicking the same utility material again stays painted with no extra undo step.
      doubleClick(utilityBrowser, caulk);
      for (const auto& face : brushNode->brush().faces())
      {
        CHECK(face.materialName() == "common/caulk");
      }
      CHECK(patchNode->patch().materialName() == "common/caulk");
      CHECK(map.currentMaterialName() == "common/caulk");
      CHECK(map.modificationCount() == modCountAfterCaulk);
      CHECK_FALSE(map.canRedoCommand());

      // One undo restores both brush and patch back to the state before the caulk double-click.
      map.undoCommand();
      for (const auto& face : brushNode->brush().faces())
      {
        CHECK(face.materialName() == "base_wall/brick");
      }
      CHECK(patchNode->patch().materialName() == "base_wall/brick");
      CHECK(map.modificationCount() == modCountBefore);

      // Brush-only selection with an immediate preceding SwapNodeContentsCommand on the
      // same brush: toggle-off must not collate into the preceding UV edit.
      mdl::deselectAll(map);
      mdl::selectNodes(map, {brushNode});
      REQUIRE(mdl::setBrushFaceAttributes(
        map, mdl::UpdateBrushFaceAttributes{.yOffset = mdl::SetValue{24.0f}}));
      const auto modCountBrushOnly = map.modificationCount();
      doubleClick(regularBrowser, brick);
      for (const auto& face : brushNode->brush().faces())
      {
        CHECK(face.materialName() == "base_wall/brick");
        CHECK(face.uvAttributes().offset.y() == 24.0f);
      }
      CHECK(map.modificationCount() == modCountBrushOnly);
      CHECK_FALSE(map.canRedoCommand());
    }

    SECTION("nothing selected + double-click sets current material without toggling off")
    {
      mdl::deselectAll(map);
      map.setCurrentMaterialName("");
      map.setSelectedHotspotSheetKey("user/trim.hotspot");
      REQUIRE(map.armedPaintSource() == mdl::ArmedPaintSource::HotspotSheet);

      doubleClick(regularBrowser, brick);
      CHECK(map.currentMaterialName() == "base_wall/brick");
      CHECK(map.armedPaintSource() == mdl::ArmedPaintSource::Material);

      // Double-clicking the already-picked material must not leave the pick toggled off.
      doubleClick(regularBrowser, brick);
      CHECK(map.currentMaterialName() == "base_wall/brick");
      CHECK(map.armedPaintSource() == mdl::ArmedPaintSource::Material);

      doubleClick(utilityBrowser, caulk);
      CHECK(map.currentMaterialName() == "common/caulk");
      CHECK(map.armedPaintSource() == mdl::ArmedPaintSource::Material);
    }

    SECTION("arming state tracks last picked between material and hotspot sheet")
    {
      mdl::deselectAll(map);
      map.setCurrentMaterialName("");

      emit regularBrowser.materialSelected(brick);
      CHECK(map.currentMaterialName() == "base_wall/brick");
      CHECK(map.armedPaintSource() == mdl::ArmedPaintSource::Material);

      map.setSelectedHotspotSheetKey("user/trim.hotspot");
      CHECK(map.armedPaintSource() == mdl::ArmedPaintSource::HotspotSheet);

      // Clicking the already-highlighted material while a sheet is armed re-arms material
      // instead of toggling the material pick off.
      emit regularBrowser.materialSelected(brick);
      CHECK(map.armedPaintSource() == mdl::ArmedPaintSource::Material);
      CHECK(map.currentMaterialName() == "base_wall/brick");

      // Clicking it again while material is already armed preserves the toggle-off behavior.
      emit regularBrowser.materialSelected(brick);
      CHECK(map.currentMaterialName() == mdl::BrushFace::NoMaterialName);
      CHECK(map.armedPaintSource() == mdl::ArmedPaintSource::Material);

      map.setSelectedHotspotSheetKey("user/trim.hotspot");
      CHECK(map.armedPaintSource() == mdl::ArmedPaintSource::HotspotSheet);

      map.setSelectedHotspotSheetKey({});
      CHECK(map.armedPaintSource() == mdl::ArmedPaintSource::Material);
    }
  }
}

} // namespace tb::ui
