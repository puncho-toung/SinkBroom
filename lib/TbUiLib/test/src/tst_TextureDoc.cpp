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
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QGroupBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QSlider>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QUndoStack>
#include <QWidget>

#include "SidebarTestUtils.h"
#include "gl/Material.h"
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "mdl/BezierPatch.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/HotspotFitter.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/HotspotSheet.h"
#include "mdl/Map.h"
#include "mdl/Map_Hotspots.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchNode.h"
#include "mdl/WorldNode.h"
#include "ui/Action.h"
#include "ui/ActionManager.h"
#include "ui/ActionMenu.h"
#include "ui/CatchConfig.h"
#include "ui/ElidedLabel.h"
#include "ui/ElidingPushButton.h"
#include "ui/FaceInspector.h"
#include "ui/FloatSliderSpinBox.h"
#include "ui/HotspotBrowser.h"
#include "ui/HotspotEditorRegistry.h"
#include "ui/HotspotInspector.h"
#include "ui/HotspotSheetCanvas.h"
#include "ui/HotspotSheetEditorWidget.h"
#include "ui/MapDocument.h"
#include "ui/MaterialAssemblerPreviewWidget.h"
#include "ui/MaterialAssemblerPreviewWindow.h"
#include "ui/MaterialAssemblerWidget.h"
#include "ui/MaterialComponentDialog.h"
#include "ui/TextureDocStartDialog.h"
#include "ui/TextureDocWindow.h"

#include <chrono>
#include <filesystem>
#include <thread>

#include <catch2/catch_approx.hpp>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

void drainHotspotScan(mdl::HotspotLibrary& lib)
{
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (lib.scanning() && std::chrono::steady_clock::now() < deadline)
  {
    lib.processPendingResults();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  lib.processPendingResults();
}

} // namespace

TEST_CASE("TextureDoc.registryAndSidebarAction")
{
  SECTION("HotspotEditorRegistry tracks open sheets and ignores self")
  {
    auto w1 = QWidget{};
    auto w2 = QWidget{};
    const auto p = std::filesystem::temp_directory_path() / "registry_test.hotspot";

    auto& reg = HotspotEditorRegistry::instance();
    reg.registerOpenSheet(p, &w1);
    CHECK(reg.isSheetOpen(p));
    CHECK_FALSE(reg.isSheetOpen(p, &w1));
    CHECK(reg.isSheetOpen(p, &w2));
    CHECK(reg.windowForSheet(p) == &w1);

    reg.unregisterWindow(&w1);
    CHECK_FALSE(reg.isSheetOpen(p));
    CHECK(reg.windowForSheet(p) == nullptr);
  }

  SECTION("ActionManager registers TextureDoc on sidebar and hotspot actions in Edit > Materials")
  {
    auto actionManager = ActionManager{};
    bool foundInSidebar = false;
    actionManager.visitToolSidebar(kdl::overload(
      [](const MenuSeparator&) {},
      [&](const MenuAction& item) {
        if (item.action.preference().path == std::filesystem::path{"Menu/View/TextureDoc..."})
        {
          foundInSidebar = true;
          CHECK(item.action.iconPath() == std::filesystem::path{"TextureDoc.svg"});
        }
      },
      [](const auto&, const Menu&) {}));
    CHECK(foundInSidebar);

    bool foundNext = false;
    bool foundPrev = false;
    bool foundReroll = false;
    actionManager.visitMainMenu(kdl::overload(
      [](const MenuSeparator&) {},
      [&](const MenuAction& item) {
        const auto& p = item.action.preference().path;
        if (p == std::filesystem::path{"Menu/Edit/Materials/Next Hotspot Island"})
        {
          foundNext = true;
        }
        else if (p == std::filesystem::path{"Menu/Edit/Materials/Previous Hotspot Island"})
        {
          foundPrev = true;
        }
        else if (p == std::filesystem::path{"Menu/Edit/Materials/Re-roll Hotspot Island"})
        {
          foundReroll = true;
        }
      },
      [](const auto& self, const Menu& menu) { menu.visitEntries(self); }));
    CHECK(foundNext);
    CHECK(foundPrev);
    CHECK(foundReroll);
  }

  SECTION("HotspotInspector decouples sheet selection, region toggling, and explicit Apply Hotspot")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();
    auto panel = HotspotInspector{context};

    auto* browser = panel.findChild<HotspotBrowser*>("HotspotInspector_HotspotBrowser");
    auto* applyButton = panel.findChild<QPushButton*>("HotspotInspector_ApplyButton");
    auto* keepFittedCheck = panel.findChild<QCheckBox*>("HotspotInspector_KeepFittedCheck");
    REQUIRE(browser != nullptr);
    REQUIRE(applyButton != nullptr);
    REQUIRE(keepFittedCheck != nullptr);
    CHECK_FALSE(keepFittedCheck->isChecked());

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto tempDir =
      std::filesystem::temp_directory_path() / ("tb_ui_hs_" + std::to_string(stamp));
    std::filesystem::create_directories(tempDir);

    auto& map = context.document.map();
    {
      auto mats = std::vector<gl::Material>{};
      mats.emplace_back(
        "textures/ui/session_sheet", gl::createTextureResource(gl::Texture{2048, 2048}));
      mats.emplace_back(
        "textures/ui/regular", gl::createTextureResource(gl::Texture{64, 64}));
      auto cols = std::vector<gl::MaterialCollection>{};
      cols.emplace_back("test", std::move(mats));
      map.materialManager().setMaterialCollections(std::move(cols));
    }

    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir);

    auto sheet = mdl::HotspotSheet{};
    sheet.name = "UI Session Sheet";
    sheet.materials = {"textures/ui/session_sheet"};
    sheet.looseMode = false;
    sheet.imageWidth = 2048;
    sheet.imageHeight = 2048;
    sheet.density = 16.0;
    sheet.islands = {
      mdl::HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 1024, .height = 1024},
      mdl::HotspotIsland{.id = 2, .x = 1024, .y = 0, .width = 1024, .height = 1024},
    };
    sheet.nextIslandId = 3;

    auto savedPath = mdl::saveHotspotSheet(
      lib, sheet, mdl::SaveHotspotOptions{.name = "ui_session", .root = mdl::HotspotRoot::User});
    REQUIRE(savedPath.is_success());
    lib.rescan();
    drainHotspotScan(lib);

    const auto* entry = lib.defaultSheetForMaterial("textures/ui/session_sheet");
    REQUIRE(entry != nullptr);

    // Create and select a brush with a regular material
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "textures/ui/regular")
      | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushNode}}});
    mdl::selectNodes(map, {brushNode});
    map.setCurrentMaterialName("textures/ui/regular");

    // Selecting a hotspot sheet previews it WITHOUT clearing regular material AND WITHOUT auto-applying
    browser->selectSheetByKey(entry->pathKey);
    CHECK(panel.activeHotspotSheetKey() == entry->pathKey);
    CHECK(map.selectedHotspotSheetKey() == entry->pathKey);
    CHECK(map.currentMaterialName() == "textures/ui/regular");
    CHECK(brushNode->brush().faces().front().materialName() == "textures/ui/regular");

    // Changing regular material does NOT clear the selected hotspot sheet preview
    map.setCurrentMaterialName("textures/ui/other_regular");
    CHECK(map.selectedHotspotSheetKey() == entry->pathKey);
    CHECK(panel.activeHotspotSheetKey() == entry->pathKey);

    // Toggling region #1 OFF via HotspotInspector excludes it for this session
    CHECK(map.isHotspotIslandEnabled(entry->pathKey, 1u));
    CHECK(panel.toggleRegionById(1u));
    CHECK_FALSE(map.isHotspotIslandEnabled(entry->pathKey, 1u));
    CHECK(map.hotspotSessionState().disabledIslandCount(entry->pathKey) == 1u);

    // Clicking "Apply Hotspot" applies the sheet explicitly (respecting disabled region #1 -> picks #2)
    REQUIRE(applyButton->isEnabled());
    applyButton->click();
    CHECK(brushNode->brush().faces().front().materialName() == "textures/ui/session_sheet");
    const auto fitted = mdl::detectHotspotFit(
      brushNode->brush().faces().front(), entry->sheet, &map.materialManager());
    REQUIRE(fitted.has_value());
    CHECK(fitted->islandId == 2u);

    map.resetHotspotSheetRegions(entry->pathKey);
    CHECK(map.isHotspotIslandEnabled(entry->pathKey, 1u));
    CHECK(map.hotspotSessionState().disabledIslandCount(entry->pathKey) == 0u);

    auto ec = std::error_code{};
    std::filesystem::remove_all(tempDir, ec);
  }

  SECTION("Free-floating TextureDocWindow is parentless and tracked per document")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();

    auto* win = new TextureDocWindow{context.appController, context.document, nullptr, nullptr};
    CHECK(win->parentWidget() == nullptr);
    CHECK(&win->document() == &context.document);
    const auto tracked =
      HotspotEditorRegistry::instance().textureDocWindowsForDocument(&context.document);
    CHECK(std::ranges::find(tracked, win) != tracked.end());

    delete win;
    const auto trackedAfter =
      HotspotEditorRegistry::instance().textureDocWindowsForDocument(&context.document);
    CHECK(trackedAfter.empty());
  }

  SECTION("TextureDocStartDialog offers 4096 presets and TextureDoc single-source/loose workflows")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();

    auto& map = context.document.map();
    {
      auto mats = std::vector<gl::Material>{};
      mats.emplace_back("marble_trim_crypt", gl::createTextureResource(gl::Texture{512, 512}));
      mats.emplace_back("stone_wall", gl::createTextureResource(gl::Texture{256, 256}));
      auto cols = std::vector<gl::MaterialCollection>{};
      cols.emplace_back("test", std::move(mats));
      map.materialManager().setMaterialCollections(std::move(cols));
    }

    // 1. Start dialog exposes all 6 layout presets including 4096 family
    auto startDlg = TextureDocStartDialog{context.appController, context.document};
    const auto combos = startDlg.findChildren<QComboBox*>();
    bool found4096 = false;
    for (const auto* combo : combos)
    {
      if (combo->findData(static_cast<int>(mdl::HotspotLayoutPreset::L4096x4096)) >= 0
          && combo->findData(static_cast<int>(mdl::HotspotLayoutPreset::L4096x2048)) >= 0
          && combo->findData(static_cast<int>(mdl::HotspotLayoutPreset::L2048x4096)) >= 0)
      {
        found4096 = true;
      }
    }
    CHECK(found4096);

    // 2. Single-source creation starts with looseMode == false and preserves custom 512x512 size
    auto* win = new TextureDocWindow{context.appController, context.document, nullptr};
    win->openNewSingleSource("marble_trim_crypt");
    auto* editor = win->hotspotEditor();
    REQUIRE(editor != nullptr);
    CHECK_FALSE(editor->sheet().looseMode);
    CHECK(editor->sheet().imageWidth == 512);
    CHECK(editor->sheet().imageHeight == 512);

    // Editing density must NOT overwrite custom 512x512 size to 2048x2048
    CHECK(editor->sheet().density == 12.0);
    CHECK(editor->sheet().tolerance == 1.10);
    for (auto* spin : editor->findChildren<QDoubleSpinBox*>())
    {
      if (spin->suffix().contains("px/in"))
      {
        spin->setValue(16.0);
        emit spin->editingFinished();
        break;
      }
    }
    CHECK(editor->sheet().imageWidth == 512);
    CHECK(editor->sheet().imageHeight == 512);
    CHECK(editor->sheet().density == 16.0);

    // 3. Multi-source loose sheet: add without duplicate/overwrite, delete prunes materials
    auto looseSheet = mdl::HotspotSheet{};
    looseSheet.name = "Multi4096";
    looseSheet.looseMode = true;
    looseSheet.imageWidth = 4096;
    looseSheet.imageHeight = 4096;
    editor->loadSheet(looseSheet, {});

    editor->addMaterialAsPackedRegion("marble_trim_crypt");
    REQUIRE(editor->sheet().islands.size() == 1u);
    CHECK(editor->sheet().materials.size() == 1u);
    const auto firstId = editor->sheet().islands.front().id;

    editor->addMaterialAsPackedRegion("stone_wall");
    REQUIRE(editor->sheet().islands.size() == 2u);
    // First island ID and position must remain untouched
    CHECK(editor->sheet().islands[0].id == firstId);
    CHECK(editor->sheet().islands[0].x == 0);
    CHECK(editor->sheet().islands[0].y == 0);

    // Delete marble_trim_crypt region -> marble_trim_crypt must be pruned from materials
    auto* canvas = editor->findChild<HotspotSheetCanvas*>();
    REQUIRE(canvas != nullptr);
    canvas->setSelectedIslandIds({firstId});
    editor->deleteSelectedIslands();
    REQUIRE(editor->sheet().islands.size() == 1u);
    REQUIRE(editor->sheet().materials.size() == 1u);
    CHECK(editor->sheet().materials.front() == "stone_wall");

    win->deleteLater();
  }

  SECTION("Material Assembler tab, RMAO alpha checkbox, no-guess component dialog, and registry")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();

    // 1. Start dialog exposes Material Assembler option
    auto startDlg = TextureDocStartDialog{context.appController, context.document};
    auto* maRadio =
      startDlg.findChild<QRadioButton*>("TextureDocStartDialog_MaterialAssemblerRadio");
    REQUIRE(maRadio != nullptr);
    maRadio->setChecked(true);
    CHECK(startDlg.choice().action == TextureDocStartAction::OpenMaterialAssembler);

    // 2. TextureDocWindow exposes Tab 0 = Hotspot Sheet, Tab 1 = Material Assembler
    auto* win = new TextureDocWindow{context.appController, context.document, nullptr};
    REQUIRE(win->tabWidget() != nullptr);
    REQUIRE(win->tabWidget()->count() == 2);
    CHECK(win->tabWidget()->tabText(0) == "Hotspot Sheet");
    CHECK(win->tabWidget()->tabText(1) == "Material Assembler");
    CHECK_FALSE(win->isMaterialAssemblerTabActive());
    CHECK(HotspotEditorRegistry::instance().activeMaterialAssemblerWindow() == nullptr);

    win->openMaterialAssembler(true);
    CHECK(win->isMaterialAssemblerTabActive());
    CHECK(HotspotEditorRegistry::instance().activeMaterialAssemblerWindow() == win);

    auto* ma = win->materialAssembler();
    REQUIRE(ma != nullptr);
    CHECK(ma->spec().defaultDensity == 12.0);
    CHECK(ma->spec().workflow == mdl::MaterialWorkflowMode::PbrRmao);
    CHECK_FALSE(ma->spec().includeDisplacementAlpha);

    // Surface type combo includes None, metal, stone
    auto* surfCombo = ma->findChild<QComboBox*>("MaterialAssembler_SurfaceTypeCombo");
    REQUIRE(surfCombo != nullptr);
    CHECK(surfCombo->findData(QString{""}) >= 0);
    CHECK(surfCombo->findData(QString{"metal"}) >= 0);
    CHECK(surfCombo->findData(QString{"stone"}) >= 0);

    // Feed a name + BaseColor + Roughness to check _rmao vs _rmaod + alphaTest emission
    auto* nameEdit = ma->findChild<QLineEdit*>("MaterialAssembler_NameEdit");
    REQUIRE(nameEdit != nullptr);
    nameEdit->setText("crypt_iron");

    auto solid = img::Image{};
    solid.width = 4;
    solid.height = 4;
    solid.pixels.assign(4 * 4 * 4, 200u);
    ma->setSlotImage(mdl::MaterialComponentSlot::BaseColor, solid);
    ma->setSlotImage(mdl::MaterialComponentSlot::Roughness, solid);

    CHECK(ma->generatedMtrText().find("rmaomap textures/crypt_iron_rmao\n") != std::string::npos);

    auto* dispCheck =
      ma->findChild<QCheckBox*>("MaterialAssembler_DisplacementAlphaCheckBox");
    REQUIRE(dispCheck != nullptr);
    dispCheck->setChecked(true);
    CHECK(ma->spec().includeDisplacementAlpha);
    CHECK(ma->generatedMtrText().find("rmaomap textures/crypt_iron_rmaod\n") != std::string::npos);

    auto* alphaCheck = ma->findChild<QCheckBox*>("MaterialAssembler_AlphaTestCheckBox");
    REQUIRE(alphaCheck != nullptr);
    alphaCheck->setChecked(true);
    CHECK(ma->generatedMtrText().find("    blend basecolormap\n") != std::string::npos);
    CHECK(ma->generatedMtrText().find("    alphaTest 0.5\n") != std::string::npos);

    // 3. MaterialComponentDialog MUST NOT guess component from filename suffix (D-MA-7)
    {
      auto dlgLocal = MaterialComponentDialog{"C:/assets/wall_local.png"};
      CHECK_FALSE(dlgLocal.selectedSlot().has_value());
      auto dlgRmao = MaterialComponentDialog{"C:/assets/metal_rmao.png"};
      CHECK_FALSE(dlgRmao.selectedSlot().has_value());
      dlgRmao.setSelectedSlotForTesting(mdl::MaterialComponentSlot::RmaoPacked);
      CHECK(dlgRmao.selectedSlot() == mdl::MaterialComponentSlot::RmaoPacked);
    }

    // 4. Preview widget supports Sphere & Flat Quad
    REQUIRE(ma->previewWidget() != nullptr);
    CHECK(ma->previewWidget()->shape() == MaterialPreviewShape::Sphere);
    ma->previewWidget()->setShape(MaterialPreviewShape::FlatQuad);
    CHECK(ma->previewWidget()->shape() == MaterialPreviewShape::FlatQuad);

    // 5. Filter group renamed to "Per-Component Filters" and direct PBR labels update per channel
    auto* filterGroup = ma->findChild<QGroupBox*>("MaterialAssembler_FilterGroup");
    REQUIRE(filterGroup != nullptr);
    CHECK(filterGroup->title() == "Per-Component Filters");

    auto* chTabs = ma->findChild<QTabBar*>("MaterialAssembler_RmaoChannelTabs");
    auto* chValLabel = ma->findChild<QLabel*>("MaterialAssembler_ChannelValueLabel");
    auto* chMinLabel = ma->findChild<QLabel*>("MaterialAssembler_ChannelMinLabel");
    REQUIRE(chTabs != nullptr);
    REQUIRE(chValLabel != nullptr);
    REQUIRE(chMinLabel != nullptr);

    chTabs->setCurrentIndex(static_cast<int>(mdl::RmaoChannel::Roughness));
    CHECK(chValLabel->text() == "Roughness:");
    CHECK(chMinLabel->text() == "Roughness Min:");

    chTabs->setCurrentIndex(static_cast<int>(mdl::RmaoChannel::Metallic));
    CHECK(chValLabel->text() == "Metallic:");
    CHECK(chMinLabel->text() == "Metallic Min:");

    chTabs->setCurrentIndex(static_cast<int>(mdl::RmaoChannel::AmbientOcclusion));
    CHECK(chValLabel->text() == "AO:");

    chTabs->setCurrentIndex(static_cast<int>(mdl::RmaoChannel::Height));
    CHECK(chValLabel->text() == "Height:");

    // 6. Two-window dock/undock & close-to-redock lifecycle
    auto* previewWin = win->materialAssemblerPreviewWindow();
    REQUIRE(previewWin != nullptr);
    CHECK(previewWin->parentWidget() == nullptr);
    CHECK(ma->isPreviewDocked());

    ma->setPreviewDocked(false);
    CHECK_FALSE(ma->isPreviewDocked());
    CHECK(previewWin->attachedPane() == ma->previewPane());
    CHECK(ma->previewPane()->parentWidget() == previewWin);

    // Closing Window 2 re-docks the pane instead of destroying it
    previewWin->close();
    CHECK(ma->isPreviewDocked());
    CHECK(previewWin->attachedPane() == nullptr);
    CHECK(ma->previewPane()->parentWidget() != previewWin);

    // 7. ElidingPushButton truncates long labels cleanly & ElidedLabel has bounded sizeHint
    auto btn = ElidingPushButton{"Very Long PBR Component Slot Name"};
    btn.resize(80, 28);
    btn.show();
    QApplication::processEvents();
    CHECK(btn.fullText() == "Very Long PBR Component Slot Name");
    CHECK(btn.text().length() < btn.fullText().length());
    btn.hide();

    auto elided = ElidedLabel{"VeryLongMaterialComponentFilename_4096x4096.png", Qt::ElideMiddle};
    CHECK(elided.sizeHint().width() > 0);
    CHECK(elided.sizeHint().width() <= 120);

    // 8. Workflow & Displacement-alpha toggles redirect active filter slot/tab cleanly
    auto* workflowCombo = ma->findChild<QComboBox*>("MaterialAssembler_WorkflowCombo");
    auto* dispAlphaCheck = ma->findChild<QCheckBox*>("MaterialAssembler_DisplacementAlphaCheckBox");
    REQUIRE(workflowCombo != nullptr);
    REQUIRE(dispAlphaCheck != nullptr);

    dispAlphaCheck->setChecked(true);
    // Select the RMAO Packed slot button so the RMAO channel filter page is active
    for (auto* b : ma->findChildren<ElidingPushButton*>())
    {
      if (b->fullText().contains("RMAO"))
      {
        b->click();
        break;
      }
    }
    chTabs->setCurrentIndex(static_cast<int>(mdl::RmaoChannel::Height));
    CHECK(chValLabel->text() == "Height:");
    dispAlphaCheck->setChecked(false);
    // Disabling Displacement alpha while on Height redirects away from disabled Height tab
    CHECK(chTabs->currentIndex() == static_cast<int>(mdl::RmaoChannel::Roughness));
    CHECK(chValLabel->text() == "Roughness:");

    const int legacyIdx =
      workflowCombo->findData(static_cast<int>(mdl::MaterialWorkflowMode::LegacySpecular));
    REQUIRE(legacyIdx >= 0);
    workflowCombo->setCurrentIndex(legacyIdx);
    // Switching to Legacy Specular leaves RMAO channel page cleanly
    auto* activeSlotLabel = ma->findChild<QLabel*>("MaterialAssembler_ActiveSlotLabel");
    if (activeSlotLabel)
    {
      CHECK(activeSlotLabel->text().contains("Base Color"));
    }

    // 9. FloatSliderSpinBox two-way sync, preview lighting controls, and blur/unsharp mask UI
    {
      auto ssb = FloatSliderSpinBox{-2.0, 2.0, 0.05, 0.0, 2};
      CHECK(ssb.value() == Catch::Approx(0.0));
      ssb.slider()->setValue(125); // +1.25
      CHECK(ssb.value() == Catch::Approx(1.25));
      ssb.spinBox()->setValue(-0.75);
      CHECK(ssb.slider()->value() == -75);
    }

    auto* preview = ma->previewWidget();
    REQUIRE(preview != nullptr);
    auto* lightAngleSlider =
      preview->findChild<QSlider*>("MaterialAssemblerPreview_LightAngleSlider");
    auto* lightAngleSpin =
      preview->findChild<QDoubleSpinBox*>("MaterialAssemblerPreview_LightAngleSpin");
    auto* lightIntensitySlider =
      preview->findChild<QSlider*>("MaterialAssemblerPreview_LightIntensitySlider");
    auto* lightIntensitySpin =
      preview->findChild<QDoubleSpinBox*>("MaterialAssemblerPreview_LightIntensitySpin");
    REQUIRE(lightAngleSlider != nullptr);
    REQUIRE(lightAngleSpin != nullptr);
    REQUIRE(lightIntensitySlider != nullptr);
    REQUIRE(lightIntensitySpin != nullptr);

    lightAngleSpin->setValue(90.0);
    CHECK(preview->lightAngleDegrees() == Catch::Approx(90.0f));
    CHECK(lightAngleSlider->value() == 90);
    lightIntensitySpin->setValue(2.25);
    CHECK(preview->lightIntensity() == Catch::Approx(2.25f));
    CHECK(lightIntensitySlider->value() == 225);

    // Blur / Unsharp Mask sliders, radius slider, and invert toggle on Color & RMAO pages
    auto* blurSlider = ma->findChild<QSlider*>("MaterialAssembler_BlurSharpenSlider");
    auto* blurSpin = ma->findChild<QDoubleSpinBox*>("MaterialAssembler_BlurSharpenSpin");
    auto* radiusSlider = ma->findChild<QSlider*>("MaterialAssembler_BlurRadiusSlider");
    auto* radiusSpin = ma->findChild<QDoubleSpinBox*>("MaterialAssembler_BlurRadiusSpin");
    auto* invUnsharp = ma->findChild<QCheckBox*>("MaterialAssembler_InvertUnsharpCheck");
    REQUIRE(blurSlider != nullptr);
    REQUIRE(blurSpin != nullptr);
    REQUIRE(radiusSlider != nullptr);
    REQUIRE(radiusSpin != nullptr);
    REQUIRE(invUnsharp != nullptr);

    // BaseColor is active after switching to LegacySpecular above
    blurSlider->setValue(-85); // -0.85 -> blur
    CHECK(blurSpin->value() == Catch::Approx(-0.85));
    CHECK(
      ma->spec().filters[static_cast<size_t>(mdl::MaterialComponentSlot::BaseColor)].blurSharpen
      == Catch::Approx(-0.85f));
    radiusSpin->setValue(4.5);
    CHECK(radiusSlider->value() == 450);
    CHECK(
      ma->spec().filters[static_cast<size_t>(mdl::MaterialComponentSlot::BaseColor)].blurRadius
      == Catch::Approx(4.5f));
    invUnsharp->setChecked(true);
    CHECK(
      ma->spec()
        .filters[static_cast<size_t>(mdl::MaterialComponentSlot::BaseColor)]
        .invertUnsharpMask);

    // Switch back to PBR and verify channel blur/unsharp controls wire to Roughness channel
    const int pbrIdx =
      workflowCombo->findData(static_cast<int>(mdl::MaterialWorkflowMode::PbrRmao));
    REQUIRE(pbrIdx >= 0);
    workflowCombo->setCurrentIndex(pbrIdx);
    for (auto* b : ma->findChildren<ElidingPushButton*>())
    {
      if (b->fullText().contains("RMAO"))
      {
        b->click();
        break;
      }
    }
    chTabs->setCurrentIndex(static_cast<int>(mdl::RmaoChannel::Roughness));
    auto* chBlurSlider = ma->findChild<QSlider*>("MaterialAssembler_ChannelBlurSharpenSlider");
    auto* chRadiusSpin =
      ma->findChild<QDoubleSpinBox*>("MaterialAssembler_ChannelBlurRadiusSpin");
    auto* chInvUnsharp = ma->findChild<QCheckBox*>("MaterialAssembler_ChannelInvertUnsharpCheck");
    REQUIRE(chBlurSlider != nullptr);
    REQUIRE(chRadiusSpin != nullptr);
    REQUIRE(chInvUnsharp != nullptr);
    chBlurSlider->setValue(110); // +1.10 -> sharpen
    chRadiusSpin->setValue(3.25);
    chInvUnsharp->setChecked(true);
    const auto& rCh = ma->spec().rmaoChannels[static_cast<size_t>(mdl::RmaoChannel::Roughness)];
    CHECK(rCh.blurSharpen == Catch::Approx(1.10f));
    CHECK(rCh.blurRadius == Catch::Approx(3.25f));
    CHECK(rCh.invertUnsharpMask);

    // 10. Closing and destroying TextureDocWindow while preview is undocked must not UAF/crash
    ma->resetNewMaterial(); // Clear dirty flag so close() does not open a modal prompt
    ma->setPreviewDocked(false);
    CHECK_FALSE(ma->isPreviewDocked());
    CHECK(previewWin->attachedPane() == ma->previewPane());
    win->close();
    delete win;
    CHECK(HotspotEditorRegistry::instance().activeMaterialAssemblerWindow() == nullptr);
    QSettings{}.remove("MaterialAssembler/PreviewDocked");
  }

  SECTION("Draw Polygon authoring on loose sheets and revamped HotspotInspector with Random Rotation & Patches")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();
    auto& map = context.document.map();

    auto mats = std::vector<gl::Material>{};
    mats.emplace_back("marble_trim_crypt", gl::createTextureResource(gl::Texture{512, 512}));
    auto cols = std::vector<gl::MaterialCollection>{};
    cols.emplace_back("test", std::move(mats));
    map.materialManager().setMaterialCollections(std::move(cols));

    // 1. Draw Polygon workflow in TextureDoc HotspotSheetEditorWidget (loose sheet)
    auto* win = new TextureDocWindow{context.appController, context.document, nullptr};
    auto* editor = win->hotspotEditor();
    REQUIRE(editor != nullptr);

    auto looseSheet = mdl::HotspotSheet{};
    looseSheet.name = "PolyLooseUI";
    looseSheet.looseMode = true;
    looseSheet.materials = {"marble_trim_crypt"};
    looseSheet.imageWidth = 512;
    looseSheet.imageHeight = 512;
    looseSheet.snap = 64;
    editor->loadSheet(looseSheet, {});

    auto* polyBtn = editor->findChild<QPushButton*>("HotspotSheetEditor_DrawPolygonButton");
    auto* canvas = editor->findChild<HotspotSheetCanvas*>();
    REQUIRE(polyBtn != nullptr);
    REQUIRE(canvas != nullptr);
    canvas->resize(560, 560);
    canvas->zoomToFit();

    polyBtn->setChecked(true);
    CHECK(canvas->drawTool() == HotspotSheetCanvas::DrawTool::DrawPolygon);

    // Click 3 grid-snapped points, Backspace pops last point without deleting sheet islands,
    // then add 3rd point and press Enter to commit polygon.
    const auto clickCanvas = [&](const QPointF& pos) {
      QMouseEvent press{
        QEvent::MouseButtonPress, pos, pos, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
      QApplication::sendEvent(canvas, &press);
      QMouseEvent release{
        QEvent::MouseButtonRelease, pos, pos, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
      QApplication::sendEvent(canvas, &release);
    };

    clickCanvas(QPointF{40.0, 40.0});
    clickCanvas(QPointF{300.0, 40.0});
    clickCanvas(QPointF{40.0, 300.0});
    REQUIRE(canvas->draftPolygonVertices().size() == 3u);

    QKeyEvent bs{QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier};
    QApplication::sendEvent(canvas, &bs);
    CHECK(canvas->draftPolygonVertices().size() == 2u);

    clickCanvas(QPointF{40.0, 300.0});
    REQUIRE(canvas->draftPolygonVertices().size() == 3u);

    QKeyEvent enter{QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier};
    QApplication::sendEvent(canvas, &enter);
    CHECK(canvas->draftPolygonVertices().empty());
    REQUIRE(editor->sheet().islands.size() == 1u);
    CHECK(editor->sheet().islands[0].isPolygon());
    CHECK(editor->sheet().islands[0].vertices.size() == 3u);
    CHECK(editor->sheet().islands[0].seed != 0u);

    // Seed spinbox exists and duplicating an island assigns a fresh non-zero seed
    auto* seedSpin = editor->findChild<QSpinBox*>("HotspotSheetEditor_IslandSeedSpin");
    REQUIRE(seedSpin != nullptr);
    canvas->setSelectedIslandIds({editor->sheet().islands[0].id});
    editor->duplicateSelectedIslands();
    REQUIRE(editor->sheet().islands.size() == 2u);
    CHECK(editor->sheet().islands[1].seed != 0u);

    // Esc disarms DrawPolygon tool back to Select
    QKeyEvent esc{QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier};
    QApplication::sendEvent(canvas, &esc);
    CHECK(canvas->drawTool() == HotspotSheetCanvas::DrawTool::Select);
    CHECK_FALSE(polyBtn->isChecked());

    editor->undoStack()->setClean();
    win->close();
    delete win;

    // 2. Revamped HotspotInspector: select region body -> toggle Random Rotation, and apply to PatchNode
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto tempDir =
      std::filesystem::temp_directory_path() / ("tb_hs_insp_ui_" + std::to_string(stamp));
    std::filesystem::create_directories(tempDir);

    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir);
    auto sheet = mdl::HotspotSheet{};
    sheet.name = "InspectorRevamp";
    sheet.looseMode = false;
    sheet.materials = {"marble_trim_crypt"};
    sheet.imageWidth = 512;
    sheet.imageHeight = 512;
    sheet.density = 8.0;
    sheet.islands = {
      mdl::HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 256, .height = 256, .name = "Left"},
      mdl::HotspotIsland{.id = 2, .x = 256, .y = 0, .width = 256, .height = 256, .name = "Right"},
    };
    REQUIRE(
      mdl::saveHotspotSheet(
        lib, sheet, mdl::SaveHotspotOptions{.name = "insp_revamp", .root = mdl::HotspotRoot::User})
        .is_success());
    lib.rescan();
    drainHotspotScan(lib);
    const auto* entry = lib.defaultSheetForMaterial("marble_trim_crypt");
    REQUIRE(entry != nullptr);
    map.setSelectedHotspotSheetKey(entry->pathKey);

    auto inspector = HotspotInspector{context};
    inspector.resize(360, 640);
    auto* rotCheck = inspector.findChild<QCheckBox*>("HotspotInspector_RegionRandomRotationCheck");
    auto* applyBtn = inspector.findChild<QPushButton*>("HotspotInspector_ApplyButton");
    auto* releaseBtn = inspector.findChild<QPushButton*>("HotspotInspector_ReleaseButton");
    REQUIRE(rotCheck != nullptr);
    REQUIRE(applyBtn != nullptr);
    REQUIRE(releaseBtn != nullptr);

    // Initially no region selected -> Random Rotation disabled
    CHECK_FALSE(rotCheck->isEnabled());

    // Selecting region #1 enables Random Rotation without disabling the region (ON/OFF unchanged)
    inspector.selectRegionById(1u);
    CHECK(inspector.selectedRegionId() == 1u);
    CHECK(map.isHotspotIslandEnabled(entry->pathKey, 1u));
    CHECK(rotCheck->isEnabled());
    CHECK_FALSE(rotCheck->isChecked());

    rotCheck->setChecked(true);
    CHECK(map.isHotspotIslandRandomRotation(entry->pathKey, 1u));
    CHECK_FALSE(map.isHotspotIslandRandomRotation(entry->pathKey, 2u));

    // Selecting a PatchNode enables Apply Hotspot, applies fit, and Release UVs resets it
    auto pts = std::vector<mdl::BezierPatch::Point>{};
    for (size_t r = 0; r < 3; ++r)
    {
      for (size_t c = 0; c < 3; ++c)
      {
        pts.emplace_back(
          static_cast<double>(c) * 16.0,
          static_cast<double>(r) * 16.0,
          0.0,
          static_cast<double>(c),
          static_cast<double>(r));
      }
    }
    auto* patchNode = new mdl::PatchNode{mdl::BezierPatch{3, 3, std::move(pts), "marble_trim_crypt"}};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {patchNode}}});
    mdl::deselectAll(map);
    mdl::selectNodes(map, {patchNode});
    QApplication::processEvents();

    CHECK(applyBtn->isEnabled());
    applyBtn->click();
    CHECK(mdl::isPatchHotspotFitted(map, patchNode->patch()));
    CHECK(releaseBtn->isEnabled());

    releaseBtn->click();
    CHECK_FALSE(mdl::isPatchHotspotFitted(map, patchNode->patch()));

    auto ec = std::error_code{};
    std::filesystem::remove_all(tempDir, ec);
  }
}

} // namespace tb::ui
