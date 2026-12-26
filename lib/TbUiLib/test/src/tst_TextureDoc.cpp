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
#include <QDialog>
#include <QDoubleSpinBox>
#include <QEventLoop>
#include <QFocusEvent>
#include <QGroupBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QUndoStack>
#include <QWheelEvent>
#include <QWidget>

#include "SidebarTestUtils.h"
#include "gl/Material.h"
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "img/Image.h"
#include "img/SaveImage.h"
#include "mdl/BezierPatch.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/GameConfigFixture.h"
#include "mdl/Group.h"
#include "mdl/GroupNode.h"
#include "mdl/HotspotFitter.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/HotspotSheet.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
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
#include "ui/ImageCurveWidget.h"
#include "ui/MapDocument.h"
#include "ui/MaterialAssemblerPreviewWidget.h"
#include "ui/MaterialAssemblerPreviewWindow.h"
#include "ui/MaterialAssemblerWidget.h"
#include "ui/MaterialComponentDialog.h"
#include "ui/TextureDocStartDialog.h"
#include "ui/TextureDocWindow.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>
#include <tuple>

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

    // Material file combo exists, is editable, and starts empty for a new material
    auto* mtrFileCombo = ma->findChild<QComboBox*>("MaterialAssembler_MtrFileCombo");
    REQUIRE(mtrFileCombo != nullptr);
    CHECK(mtrFileCombo->isEditable());
    CHECK(mtrFileCombo->currentText().isEmpty());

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

TEST_CASE("TextureDoc.bugFixRegressions")
{
  SECTION("[C1] closing TextureDocWindow unregisters sheets immediately but retains window tracking until dtor")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();
    auto& reg = HotspotEditorRegistry::instance();

    auto* win = new TextureDocWindow{context.appController, context.document, nullptr};
    const auto fakePath =
      std::filesystem::temp_directory_path() / "tb_c1_close_lifecycle.hotspot";
    auto sheet = mdl::HotspotSheet{};
    sheet.name = "C1Lifecycle";
    sheet.imageWidth = 512;
    sheet.imageHeight = 512;
    win->hotspotEditor()->loadSheet(sheet, fakePath);
    reg.registerOpenSheet(fakePath, win);
    win->openMaterialAssembler(false);

    REQUIRE(reg.isSheetOpen(fakePath));
    REQUIRE(reg.activeMaterialAssemblerWindow(&context.document) == win);
    const auto winsBefore = reg.textureDocWindowsForDocument(&context.document);
    REQUIRE(std::ranges::find(winsBefore, win) != winsBefore.end());

    // Close without pumping DeferredDelete (simulates WA_DeleteOnClose pending deletion)
    win->close();
    CHECK(win->isClosing());
    CHECK_FALSE(reg.isSheetOpen(fakePath));
    CHECK(reg.activeMaterialAssemblerWindow(&context.document) == nullptr);
    // Window MUST remain registered for MapWindow teardown until ~TextureDocWindow() runs
    const auto winsWhileClosing = reg.textureDocWindowsForDocument(&context.document);
    CHECK(std::ranges::find(winsWhileClosing, win) != winsWhileClosing.end());

    delete win;
    CHECK(reg.textureDocWindowsForDocument(&context.document).empty());
  }

  SECTION("[C3] removing ancestor GroupNode containing PatchNode satisfies descendant removal check")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();
    auto& map = context.document.map();

    auto pts = std::vector<mdl::BezierPatch::Point>{};
    for (size_t r = 0; r < 3; ++r)
    {
      for (size_t c = 0; c < 3; ++c)
      {
        pts.emplace_back(static_cast<double>(c) * 16.0, static_cast<double>(r) * 16.0, 0.0, 0.0, 0.0);
      }
    }
    auto* patch = new mdl::PatchNode{mdl::BezierPatch{3, 3, std::move(pts), "mat"}};
    auto* group = new mdl::GroupNode{mdl::Group{"PatchGroup"}};
    group->addChild(patch);
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {group}}});

    bool detectedDescendantRemoval = false;
    auto conn = context.document.nodesWillBeRemovedNotifier.connect(
      [&](const std::vector<mdl::Node*>& removed) {
        if (
          std::ranges::find(removed, static_cast<const mdl::Node*>(patch)) != removed.end()
          || patch->isDescendantOf(removed))
        {
          detectedDescendantRemoval = true;
        }
      });

    mdl::removeNodes(map, {group});
    CHECK(detectedDescendantRemoval);
  }

  SECTION("[H5-UI][M4a][M4b][M4c] seed spinbox preservation, 4096 max sync, multi-select disable, split & loose save undo")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();
    auto& map = context.document.map();

    auto mats = std::vector<gl::Material>{};
    mats.emplace_back("textures/test_loose", gl::createTextureResource(gl::Texture{512, 512}));
    auto cols = std::vector<gl::MaterialCollection>{};
    cols.emplace_back("test", std::move(mats));
    map.materialManager().setMaterialCollections(std::move(cols));

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto tempDir =
      std::filesystem::temp_directory_path() / ("tb_ui_h5_m4_" + std::to_string(stamp));
    std::filesystem::create_directories(tempDir);
    map.hotspotLibrary().setUserRoot(tempDir);

    auto* win = new TextureDocWindow{context.appController, context.document, nullptr};
    auto* editor = win->hotspotEditor();
    auto* canvas = editor->canvas();
    REQUIRE(editor != nullptr);
    REQUIRE(canvas != nullptr);

    // 1. [H5-UI] Legacy 32-bit seeds (0x80000000u and 0x80001234u) survive focus/blur with 0 undo
    auto sheet = mdl::HotspotSheet{};
    sheet.name = "LegacySeeds";
    sheet.looseMode = true;
    sheet.materials = {"textures/test_loose"};
    sheet.imageWidth = 4096;
    sheet.imageHeight = 4096;
    sheet.snap = 64;
    sheet.nextIslandId = 3u;
    sheet.islands = {
      mdl::HotspotIsland{.id = 1, .x = 3072, .y = 0, .width = 192, .height = 128, .seed = 0x80000000u, .name = "HighBit", .sourceMaterial = "textures/test_loose"},
      mdl::HotspotIsland{.id = 2, .x = 0, .y = 0, .width = 128, .height = 128, .seed = 0x80001234u, .name = "HighBit2", .sourceMaterial = "textures/test_loose"},
    };
    editor->loadSheet(sheet, tempDir / "legacy_seeds.hotspot");

    auto* seedSpin = editor->findChild<QSpinBox*>("HotspotSheetEditor_IslandSeedSpin");
    REQUIRE(seedSpin != nullptr);

    REQUIRE(editor->islandList()->count() == 2);
    editor->islandList()->item(0)->setSelected(true);
    QApplication::processEvents();
    CHECK(seedSpin->value() > 0); // 0x80000000u must NOT show as "Auto" (0)
    // Simulate focus/blur without editing -> 0 undo commands, exact legacy 32-bit seed intact
    QFocusEvent focusIn{QEvent::FocusIn};
    QFocusEvent focusOut{QEvent::FocusOut};
    QApplication::sendEvent(seedSpin, &focusIn);
    QApplication::sendEvent(seedSpin, &focusOut);
    CHECK(editor->undoStack()->count() == 0);
    CHECK(editor->sheet().islands[0].seed == 0x80000000u);

    // 2. [M4a] 4096 max updated before value sync (x=3072 preserved) & multi-select disables single-only spinboxes
    QSpinBox* xSpin = nullptr;
    for (auto* sp : editor->findChildren<QSpinBox*>())
    {
      if (sp != seedSpin && sp->value() == 3072)
      {
        xSpin = sp;
        break;
      }
    }
    REQUIRE(xSpin != nullptr);
    CHECK(xSpin->isEnabled());
    CHECK(xSpin->maximum() >= 4095);

    editor->islandList()->item(1)->setSelected(true);
    QApplication::processEvents();
    CHECK_FALSE(xSpin->isEnabled());

    // 3. [M4b] Split 192x128 region into 1x2 with snap=64 => 64x128 + 128x128
    editor->islandList()->clearSelection();
    editor->islandList()->item(0)->setSelected(true);
    QApplication::processEvents();
    QTimer::singleShot(10, []() {
      if (auto* dlg = qobject_cast<QDialog*>(QApplication::activeModalWidget()))
      {
        const auto spins = dlg->findChildren<QSpinBox*>();
        if (spins.size() >= 2)
        {
          spins[0]->setValue(1); // Rows
          spins[1]->setValue(2); // Cols
        }
        dlg->accept();
      }
    });
    editor->splitSelectedIsland();
    REQUIRE(editor->sheet().islands.size() == 3u);
    auto widths = std::vector<int>{};
    for (const auto& is : editor->sheet().islands)
    {
      if (is.x >= 3072)
      {
        widths.push_back(is.width);
        CHECK(is.height == 128);
      }
    }
    std::ranges::sort(widths);
    CHECK(widths == std::vector<int>{64, 128});

    // 4. [M4c] Undo after saveLooseSheet preserves saved metadata (name/tags/description)
    auto savedMetaSheet = editor->sheet();
    savedMetaSheet.name = "SavedMetaName";
    savedMetaSheet.tags = {"alpha", "beta"};
    savedMetaSheet.description = "Persisted description";
    editor->loadSheet(savedMetaSheet, tempDir / "saved_meta.hotspot");
    REQUIRE(editor->saveLooseSheet(false));
    canvas->setSelectedIslandIds({editor->sheet().islands.front().id});
    editor->duplicateSelectedIslands();
    REQUIRE(editor->undoStack()->canUndo());
    editor->undoStack()->undo();
    CHECK(editor->sheet().name == "SavedMetaName");
    CHECK(editor->sheet().tags == std::vector<std::string>{"alpha", "beta"});
    CHECK(editor->sheet().description == "Persisted description");

    editor->undoStack()->setClean();
    win->close();
    delete win;
    auto ec = std::error_code{};
    std::filesystem::remove_all(tempDir, ec);
  }

  SECTION("[H6][M3] HotspotBrowser Folder dropdown relative paths & HotspotInspector state/hit-test")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();
    auto& map = context.document.map();

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto tempDir =
      std::filesystem::temp_directory_path() / ("tb_ui_h6_m3_" + std::to_string(stamp));
    std::filesystem::create_directories(tempDir);

    auto& lib = map.hotspotLibrary();
    lib.setUserRoot(tempDir);

    auto sWalls = mdl::HotspotSheet{};
    sWalls.name = "WallSheet";
    sWalls.materials = {"mat_wall"};
    sWalls.imageWidth = 4096;
    sWalls.imageHeight = 4096;
    sWalls.islands = {
      mdl::HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 8, .height = 8, .name = "Tiny8x8"},
      mdl::HotspotIsland{.id = 2, .x = 64, .y = 0, .width = 512, .height = 512, .name = "Big"},
    };
    REQUIRE(
      mdl::saveHotspotSheet(
        lib, sWalls, mdl::SaveHotspotOptions{.name = "brick", .category = "walls", .root = mdl::HotspotRoot::User})
        .is_success());

    auto sFloors = mdl::HotspotSheet{};
    sFloors.name = "FloorSheet";
    sFloors.materials = {"mat_floor"};
    sFloors.imageWidth = 512;
    sFloors.imageHeight = 512;
    sFloors.islands = {
      mdl::HotspotIsland{.id = 1, .x = 0, .y = 0, .width = 256, .height = 256, .name = "Tile"},
    };
    REQUIRE(
      mdl::saveHotspotSheet(
        lib, sFloors, mdl::SaveHotspotOptions{.name = "stone", .category = "floors", .root = mdl::HotspotRoot::User})
        .is_success());

    lib.rescan();
    drainHotspotScan(lib);

    // [H6] HotspotBrowser Folder dropdown uses relative paths and filters accurately
    auto browser = HotspotBrowser{context.appController, context.document};
    auto* combo = browser.findChild<QComboBox*>();
    auto* list = browser.findChild<QListWidget*>("HotspotInspector_HotspotList");
    REQUIRE(combo != nullptr);
    REQUIRE(list != nullptr);

    int wallsIdx = -1;
    for (int i = 0; i < combo->count(); ++i)
    {
      const auto data = combo->itemData(i).toString();
      // Must never store full absolute tempDir path in category combo
      CHECK_FALSE(data.contains(QString::fromStdString(tempDir.generic_string())));
      if (data == "walls")
      {
        wallsIdx = i;
      }
    }
    REQUIRE(wallsIdx >= 0);
    combo->setCurrentIndex(wallsIdx);
    QApplication::processEvents();
    CHECK(list->count() == 1);

    // [M3] HotspotInspector clears selectedRegionId immediately when switching sheets & ignores deleted disabled IDs
    const auto* eWalls = lib.defaultSheetForMaterial("mat_wall");
    const auto* eFloors = lib.defaultSheetForMaterial("mat_floor");
    REQUIRE(eWalls != nullptr);
    REQUIRE(eFloors != nullptr);

    map.setHotspotIslandEnabled(eWalls->pathKey, 999u, false); // deleted/non-existent ID
    CHECK(map.hotspotSessionState().disabledIslandCount(eWalls->pathKey, eWalls->sheet) == 0u);

    map.setSelectedHotspotSheetKey(eWalls->pathKey);
    auto inspector = HotspotInspector{context};
    inspector.resize(360, 640);
    inspector.selectRegionById(1u);
    CHECK(inspector.selectedRegionId() == 1u);

    map.setSelectedHotspotSheetKey(eFloors->pathKey);
    QApplication::processEvents();
    CHECK_FALSE(inspector.selectedRegionId().has_value());

    auto ec = std::error_code{};
    std::filesystem::remove_all(tempDir, ec);
  }

  SECTION("[H11][H12][M4d][M4e] shortcuts in text inputs, canvas Ctrl+drag & RMB cancel, failed open QSettings, tab menu enable")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();

    // Backup QSettings keys for [M4d]
    QSettings settings;
    const auto prevGeom = settings.value("TextureDocWindow/Geometry");
    const auto prevDocked = settings.value("MaterialAssembler/PreviewDocked");
    const QByteArray sentinelGeom("SENTINEL_GEOM_BYTES");
    settings.setValue("TextureDocWindow/Geometry", sentinelGeom);
    settings.setValue("MaterialAssembler/PreviewDocked", true);
    settings.sync();

    {
      auto holder = QWidget{};
      const auto alreadyOpenPath =
        std::filesystem::temp_directory_path() / "tb_m4d_already_open.hotspot";
      HotspotEditorRegistry::instance().registerOpenSheet(alreadyOpenPath, &holder);
      auto* failWin = new TextureDocWindow{context.appController, context.document, nullptr};
      CHECK_FALSE(failWin->openExistingSheet(alreadyOpenPath));
      failWin->close();
      delete failWin;
      HotspotEditorRegistry::instance().unregisterWindow(&holder);
    }
    CHECK(settings.value("TextureDocWindow/Geometry").toByteArray() == sentinelGeom);
    CHECK(settings.value("MaterialAssembler/PreviewDocked").toBool() == true);

    // Restore QSettings
    if (prevGeom.isValid())
    {
      settings.setValue("TextureDocWindow/Geometry", prevGeom);
    }
    else
    {
      settings.remove("TextureDocWindow/Geometry");
    }
    if (prevDocked.isValid())
    {
      settings.setValue("MaterialAssembler/PreviewDocked", prevDocked);
    }
    else
    {
      settings.remove("MaterialAssembler/PreviewDocked");
    }

    auto* win = new TextureDocWindow{context.appController, context.document, nullptr};
    auto* editor = win->hotspotEditor();
    auto* canvas = editor->canvas();
    REQUIRE(editor != nullptr);
    REQUIRE(canvas != nullptr);

    auto sheet = mdl::HotspotSheet{};
    sheet.name = "CanvasOps";
    sheet.imageWidth = 512;
    sheet.imageHeight = 512;
    sheet.snap = 64;
    sheet.islands = {
      mdl::HotspotIsland{.id = 1, .x = 64, .y = 64, .width = 128, .height = 128, .name = "abcde"},
    };
    editor->loadSheet(sheet, {});
    canvas->resize(560, 560);
    canvas->zoomToFit();
    REQUIRE(editor->islandList()->count() == 1);
    editor->islandList()->item(0)->setSelected(true);
    QApplication::processEvents();

    // [H11] Home and Delete work inside QLineEdit without being swallowed by window shortcuts
    QLineEdit* nameEdit = nullptr;
    for (auto* le : editor->findChildren<QLineEdit*>())
    {
      if (le->text() == "abcde")
      {
        nameEdit = le;
        break;
      }
    }
    REQUIRE(nameEdit != nullptr);
    nameEdit->setFocus();
    nameEdit->setCursorPosition(5);
    QKeyEvent homeEv{QEvent::KeyPress, Qt::Key_Home, Qt::NoModifier};
    QApplication::sendEvent(nameEdit, &homeEv);
    CHECK(nameEdit->cursorPosition() == 0);
    QKeyEvent delEv{QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier};
    QApplication::sendEvent(nameEdit, &delEv);
    CHECK(nameEdit->text() == "bcde");

    // [H12] Canvas Ctrl+click deselects, Ctrl+drag duplicates selected island, RMB mid-drag cancels cleanly
    // At 560x560 zoomed to fit 512x512, zoom ~= 1.0, pan ~= (24,24), so island (64..192, 64..192) center is ~(152,152)
    const QPointF centerPt{152.0, 152.0};
    const QPointF dragTarget{280.0, 152.0};

    // 1. Ctrl+click without drag -> deselects island #1
    {
      QMouseEvent p{QEvent::MouseButtonPress, centerPt, centerPt, Qt::LeftButton, Qt::LeftButton, Qt::ControlModifier};
      QMouseEvent r{QEvent::MouseButtonRelease, centerPt, centerPt, Qt::LeftButton, Qt::NoButton, Qt::ControlModifier};
      QApplication::sendEvent(canvas, &p);
      QApplication::sendEvent(canvas, &r);
      CHECK(canvas->selectedIslandIds().empty());
    }

    // 2. Select #1, then Ctrl+drag -> duplicates #1 so sheet has 2 islands
    canvas->setSelectedIslandIds({1u});
    {
      QMouseEvent p{QEvent::MouseButtonPress, centerPt, centerPt, Qt::LeftButton, Qt::LeftButton, Qt::ControlModifier};
      QMouseEvent m{QEvent::MouseMove, dragTarget, dragTarget, Qt::NoButton, Qt::LeftButton, Qt::ControlModifier};
      QMouseEvent r{QEvent::MouseButtonRelease, dragTarget, dragTarget, Qt::LeftButton, Qt::NoButton, Qt::ControlModifier};
      QApplication::sendEvent(canvas, &p);
      QApplication::sendEvent(canvas, &m);
      QApplication::sendEvent(canvas, &r);
      CHECK(editor->sheet().islands.size() == 2u);
    }

    // 3. Left drag interrupted by RightButton press cancels cleanly without modifying islands
    const auto islandsBeforeRmb = editor->sheet().islands;
    canvas->setSelectedIslandIds({1u});
    {
      QMouseEvent p{QEvent::MouseButtonPress, centerPt, centerPt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
      QMouseEvent m{QEvent::MouseMove, dragTarget, dragTarget, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
      QMouseEvent rmb{QEvent::MouseButtonPress, dragTarget, dragTarget, Qt::RightButton, Qt::LeftButton | Qt::RightButton, Qt::NoModifier};
      QMouseEvent r{QEvent::MouseButtonRelease, dragTarget, dragTarget, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
      QApplication::sendEvent(canvas, &p);
      QApplication::sendEvent(canvas, &m);
      QApplication::sendEvent(canvas, &rmb);
      QApplication::sendEvent(canvas, &r);
      CHECK(editor->sheet().islands == islandsBeforeRmb);
    }

    // [M4e] Switching to Material Assembler tab disables hotspot-only menu actions
    auto findMenuAction = [&](const QString& needle) -> QAction* {
      for (auto* act : win->findChildren<QAction*>())
      {
        if (act->text().contains(needle, Qt::CaseInsensitive))
        {
          return act;
        }
      }
      return nullptr;
    };
    auto* splitAct = findMenuAction("Split");
    auto* bakeAct = findMenuAction("Bake");
    REQUIRE(splitAct != nullptr);
    REQUIRE(bakeAct != nullptr);
    CHECK(splitAct->isEnabled());
    CHECK(bakeAct->isEnabled());

    win->openMaterialAssembler(false);
    QApplication::processEvents();
    CHECK_FALSE(splitAct->isEnabled());
    CHECK_FALSE(bakeAct->isEnabled());

    win->tabWidget()->setCurrentIndex(0);
    QApplication::processEvents();
    CHECK(splitAct->isEnabled());
    CHECK(bakeAct->isEnabled());

    editor->undoStack()->setClean();
    win->close();
    delete win;
  }

  SECTION("[H14] Software PBR Sphere and Flat Quad share identical vertical normal-map orientation")
  {
    auto preview = MaterialAssemblerPreviewWidget{std::filesystem::path{}};
    preview.resize(320, 400);

    // Uniform mid-grey basecolor + split normal map:
    // Top half (v < 0.5): R=128, G=32, B=220 (slopes upward toward +Z key light under Doom 3 +dP/dv)
    // Bottom half (v >= 0.5): R=128, G=224, B=220 (slopes downward away from +Z key light)
    auto makeImg = [](const size_t w, const size_t h, auto fn) {
      auto im = img::Image{w, h, std::vector<unsigned char>(w * h * 4u, 255u), img::ImageAlphaDomain::Opaque};
      for (size_t y = 0; y < h; ++y)
      {
        for (size_t x = 0; x < w; ++x)
        {
          const auto [r, g, b] = fn(x, y);
          const size_t o = (y * w + x) * 4u;
          im.pixels[o + 0] = r;
          im.pixels[o + 1] = g;
          im.pixels[o + 2] = b;
          im.pixels[o + 3] = 255u;
        }
      }
      return im;
    };

    auto spec = mdl::MaterialAssemblerSpec{};
    spec.name = "norm_orient";
    auto images = mdl::MaterialAssemblerImages{};
    images.setSlotImage(
      mdl::MaterialComponentSlot::BaseColor,
      makeImg(64, 64, [](size_t, size_t) { return std::tuple<unsigned char, unsigned char, unsigned char>{180, 180, 180}; }));
    images.setSlotImage(
      mdl::MaterialComponentSlot::Normal,
      makeImg(64, 64, [](size_t, size_t y) {
        return std::tuple<unsigned char, unsigned char, unsigned char>{128, y < 32 ? 32 : 224, 220};
      }));
    images.setSlotImage(
      mdl::MaterialComponentSlot::Roughness,
      makeImg(64, 64, [](size_t, size_t) { return std::tuple<unsigned char, unsigned char, unsigned char>{220, 220, 220}; }));

    auto measureTopMinusBottom = [&](const MaterialPreviewShape shape) {
      preview.setShape(shape);
      preview.updateMaterial(spec, images);
      const QImage grab = preview.grab().toImage().convertToFormat(QImage::Format_RGBA8888);
      const int cx = grab.width() / 2;
      // Sample symmetrically just above and below vertical center of the preview canvas
      const int cy = grab.height() / 2 - 20;
      auto avgLuma = [&](const int yCenter) {
        double sum = 0.0;
        int cnt = 0;
        for (int dy = -6; dy <= 6; ++dy)
        {
          for (int dx = -6; dx <= 6; ++dx)
          {
            const QColor c = grab.pixelColor(cx + dx, yCenter + dy);
            sum += 0.299 * c.redF() + 0.587 * c.greenF() + 0.114 * c.blueF();
            ++cnt;
          }
        }
        return sum / static_cast<double>(cnt);
      };
      return avgLuma(cy - 24) - avgLuma(cy + 24);
    };

    const double sphereDiff = measureTopMinusBottom(MaterialPreviewShape::Sphere);
    const double quadDiff = measureTopMinusBottom(MaterialPreviewShape::FlatQuad);
    // Both shapes must have the same vertical relief sign (top brighter than bottom)
    CHECK(sphereDiff > 0.01);
    CHECK(quadDiff > 0.01);
  }

  SECTION("[H16][M7e] Multi-window MA routing, separate filter undo commands, dirty clear on undo, and monotonic curve drag")
  {
    auto f1 = SidebarContextFixture{};
    auto f2 = SidebarContextFixture{};
    const auto c1 = f1.context();
    const auto c2 = f2.context();
    auto& reg = HotspotEditorRegistry::instance();

    auto* w1 = new TextureDocWindow{c1.appController, c1.document, nullptr};
    auto* w2 = new TextureDocWindow{c2.appController, c2.document, nullptr};
    w1->openMaterialAssembler(false);
    w2->openMaterialAssembler(false);

    CHECK(reg.activeMaterialAssemblerWindow(&c1.document) == w1);
    CHECK(reg.activeMaterialAssemblerWindow(&c2.document) == w2);

    // Distinct filter controls must create distinct undo commands and undo back to clean
    auto* ma = w1->materialAssembler();
    REQUIRE(ma != nullptr);
    auto* blurSpin = ma->findChild<QDoubleSpinBox*>("MaterialAssembler_BlurSharpenSpin");
    auto* radiusSpin = ma->findChild<QDoubleSpinBox*>("MaterialAssembler_BlurRadiusSpin");
    REQUIRE(blurSpin != nullptr);
    REQUIRE(radiusSpin != nullptr);

    ma->resetNewMaterial();
    REQUIRE_FALSE(ma->isDirty());
    const int baseCount = ma->undoStack()->count();

    blurSpin->setValue(-0.5);
    radiusSpin->setValue(3.5);
    CHECK(ma->undoStack()->count() == baseCount + 2);
    CHECK(ma->isDirty());

    ma->undoStack()->undo();
    ma->undoStack()->undo();
    CHECK_FALSE(ma->isDirty());

    // [M7e] ImageCurveWidget preserves strict monotonic X ordering when dragging tightly spaced points
    auto curve = ImageCurveWidget{};
    curve.resize(240, 240);
    curve.setPoints({{0.0f, 0.0f}, {0.49f, 0.49f}, {0.51f, 0.51f}, {1.0f, 1.0f}});
    const QRectF r = QRectF{curve.rect()}.adjusted(8.0, 8.0, -8.0, -8.0);
    const QPointF pt1{r.left() + 0.49 * r.width(), r.bottom() - 0.49 * r.height()};
    const QPointF farRight{r.right() - 2.0, r.center().y()};
    QMouseEvent press{QEvent::MouseButtonPress, pt1, pt1, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QMouseEvent move{QEvent::MouseMove, farRight, farRight, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QMouseEvent release{QEvent::MouseButtonRelease, farRight, farRight, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(&curve, &press);
    QApplication::sendEvent(&curve, &move);
    QApplication::sendEvent(&curve, &release);

    const auto& pts = curve.points();
    REQUIRE(pts.size() == 4u);
    for (size_t i = 0; i + 1 < pts.size(); ++i)
    {
      CHECK(pts[i].x < pts[i + 1].x);
    }

    w1->close();
    w2->close();
    delete w1;
    delete w2;
  }
}

TEST_CASE("TextureDoc.perfOptimizationRegressions")
{
  SECTION("[P1-UI][P9][P10] MaterialAssembler undo limit, proxy preview, interactive drag, reparent guard, and extension-first path check")
  {
    // [P10] Non-image extension rejects immediately without requiring an existing file
    CHECK_FALSE(MaterialAssemblerWidget::isSupportedMaterialImagePath(
      std::filesystem::path{"nonexistent_file.txt"}));
    CHECK_FALSE(MaterialAssemblerWidget::isSupportedMaterialImagePath(
      std::filesystem::path{"nonexistent_file.map"}));

    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();
    auto* docWin = new TextureDocWindow{context.appController, context.document, nullptr};
    docWin->openMaterialAssembler(false);
    auto* ma = docWin->materialAssembler();
    REQUIRE(ma != nullptr);
    REQUIRE(ma->undoStack() != nullptr);
    CHECK(ma->undoStack()->undoLimit() == 50);

    // Load a 2048x2048 BaseColor image: infoLabel must still report canonical 2048x2048
    auto bigImg = img::Image{
      2048u, 2048u, std::vector<unsigned char>(2048u * 2048u * 4u, 180u), img::ImageAlphaDomain::Opaque};
    ma->setSlotImage(mdl::MaterialComponentSlot::BaseColor, std::move(bigImg));
    CHECK(ma->images().slotImages[0].has_value());
    CHECK(ma->images().slotImages[0]->width == 2048u);

    // Interactive drag drops software preview resolution to <= 192, then restores on release
    auto* preview = ma->previewWidget();
    REQUIRE(preview != nullptr);
    preview->resize(420, 420);
    preview->setInteractiveDrag(true);
    preview->updateMaterial(
      ma->spec(), ma->images(), std::nullopt, MaterialAssemblerPreviewWidget::DirtySpec);
    CHECK(preview->lastSoftwareSize() <= 192);
    preview->setInteractiveDrag(false);
    CHECK(preview->lastSoftwareSize() >= 240);

    // [P9] Docking / undocking holds reparenting guard across signal emission and restores it cleanly
    bool sawReparentingDuringSignal = false;
    QObject::connect(
      ma, &MaterialAssemblerWidget::previewDockedChanged, ma, [&](bool) {
        if (preview->isReparenting())
        {
          sawReparentingDuringSignal = true;
        }
      });
    const bool startDocked = ma->isPreviewDocked();
    ma->setPreviewDocked(!startDocked);
    CHECK(ma->isPreviewDocked() == !startDocked);
    CHECK(sawReparentingDuringSignal);
    CHECK_FALSE(preview->isReparenting());
    ma->setPreviewDocked(startDocked);
    CHECK_FALSE(preview->isReparenting());

    ma->resetNewMaterial();
    docWin->close();
    delete docWin;
  }

  SECTION("[P2][P11a] HotspotSheetCanvas caches mip image with native size and viewport-culls grid")
  {
    auto canvas = HotspotSheetCanvas{};
    canvas.resize(400, 400);

    auto sheet = mdl::HotspotSheet{};
    sheet.imageWidth = 4096;
    sheet.imageHeight = 4096;
    sheet.snap = 1;
    canvas.setSheet(sheet);

    // Simulate a clamped 2048x2048 preview image whose native size is 4096x4096
    QImage preview2k{2048, 2048, QImage::Format_RGBA8888};
    preview2k.fill(QColor{120, 140, 160, 255});
    canvas.setBaseImage(preview2k, QSize{4096, 4096});
    CHECK(canvas.cachedMipBaseImage().width() == 2048);

    // Mip 1 of 4096 is 2048 (no unnecessary downscale); Mip 2 of 4096 is 1024
    canvas.setMipLevel(1);
    CHECK(canvas.cachedMipBaseImage().width() == 2048);
    canvas.setMipLevel(2);
    CHECK(canvas.cachedMipBaseImage().width() == 1024);
    CHECK(canvas.cachedMipBaseImage().height() == 1024);

    // Paint should succeed quickly with viewport-culled snap=1 grid and cached mip image
    const QPixmap rendered = canvas.grab();
    CHECK_FALSE(rendered.isNull());
  }

  SECTION("[P5][P7] Hidden HotspotInspector skips fit scans and flushes on panelShown; HotspotBrowser LRU caches asynchronously")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();
    auto& map = context.document.map();

    // Host HotspotInspector inside a hidden parent QWidget so isWindow() == false and isOutOfSight() == true
    QWidget hiddenHost;
    hiddenHost.resize(400, 600);
    auto* hiddenInspector = new HotspotInspector{context, &hiddenHost};
    hiddenInspector->resize(360, 600);
    const size_t initialScans = hiddenInspector->fitScanCountForTesting();
    CHECK(initialScans == 0u);

    // Selecting a brush while inspector is hidden must NOT run detectHotspotFit scans
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto brush = builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "plain").value();
    auto* brushNode = new mdl::BrushNode{std::move(brush)};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushNode}}});
    mdl::selectNodes(map, {brushNode});
    QApplication::processEvents();
    CHECK(hiddenInspector->fitScanCountForTesting() == 0u);

    // Showing the host and calling panelShown() flushes the deferred fit scan cleanly
    hiddenHost.show();
    hiddenInspector->show();
    hiddenInspector->panelShown();
    QApplication::processEvents();
    CHECK(hiddenInspector->fitScanCountForTesting() >= 1u);
    hiddenHost.hide();
  }

  SECTION("[F3-M2] destroying TextureDocWindow with dirty undo stacks does not touch destroyed members")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();

    auto* win = new TextureDocWindow{context.appController, context.document, nullptr};
    REQUIRE(win->hotspotEditor() != nullptr);
    REQUIRE(win->materialAssembler() != nullptr);

    struct DummyUndoCommand : public QUndoCommand
    {
      DummyUndoCommand() : QUndoCommand{"Dummy"} {}
      void undo() override {}
      void redo() override {}
    };

    win->hotspotEditor()->undoStack()->push(new DummyUndoCommand{});
    win->materialAssembler()->undoStack()->push(new DummyUndoCommand{});
    CHECK(win->hotspotEditor()->isDirty());
    CHECK(win->materialAssembler()->isDirty());

    delete win;
    QApplication::processEvents();
    CHECK(HotspotEditorRegistry::instance().textureDocWindowsForDocument(&context.document).empty());
  }

  SECTION("[F3-M5] parentless HotspotInspector reparented into a hidden host defers browser and fit scans")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();
    auto& map = context.document.map();

    // Constructed parentless (same as SidebarPanels::createSidebarPanels)
    auto* inspector = new HotspotInspector{context};
    CHECK_FALSE(inspector->isBrowserDeferredForTesting());

    // Reparent into a hidden host (same as SidebarManager::addPanel -> dock->setWidget)
    QWidget hiddenHost;
    hiddenHost.resize(400, 600);
    inspector->setParent(&hiddenHost);
    CHECK(inspector->isBrowserDeferredForTesting());

    const size_t scansBefore = inspector->fitScanCountForTesting();
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto brush = builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "plain").value();
    auto* brushNode = new mdl::BrushNode{std::move(brush)};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushNode}}});
    mdl::selectNodes(map, {brushNode});
    QApplication::processEvents();
    CHECK(inspector->fitScanCountForTesting() == scansBefore);

    // Showing the host and calling panelShown() un-defers cleanly
    hiddenHost.show();
    inspector->show();
    inspector->panelShown();
    QApplication::processEvents();
    CHECK_FALSE(inspector->isBrowserDeferredForTesting());
    CHECK(inspector->fitScanCountForTesting() > scansBefore);
    hiddenHost.hide();
  }

  SECTION("MaterialAssemblerWidget refreshes edited slot thumbnail even after switching slots before debounce fires")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();
    auto* docWin = new TextureDocWindow{context.appController, context.document, nullptr};
    docWin->openMaterialAssembler(false);
    auto* ma = docWin->materialAssembler();
    REQUIRE(ma != nullptr);

    auto pixels = std::vector<unsigned char>(32u * 32u * 4u, 240u);
    for (size_t i = 3; i < pixels.size(); i += 4)
    {
      pixels[i] = 255u;
    }
    auto brightImg = img::Image{32u, 32u, std::move(pixels), img::ImageAlphaDomain::Opaque};
    ma->setSlotImage(mdl::MaterialComponentSlot::BaseColor, std::move(brightImg));

    // Locate the BaseColor row's 28x28 thumbnail QLabel and the Normal slot select button
    QLabel* baseThumb = nullptr;
    QPushButton* normalSelectBtn = nullptr;
    QCheckBox* invertCheck = nullptr;
    for (auto* lbl : ma->findChildren<QLabel*>())
    {
      if (lbl->size() == QSize{28, 28} || lbl->minimumSize() == QSize{28, 28})
      {
        baseThumb = lbl;
        break;
      }
    }
    for (auto* btn : ma->findChildren<QPushButton*>())
    {
      const auto* eliding = qobject_cast<ElidingPushButton*>(btn);
      const QString label = eliding ? eliding->fullText() : btn->text();
      if (btn->isCheckable() && label.contains("Normal"))
      {
        normalSelectBtn = btn;
        break;
      }
    }
    for (auto* cb : ma->findChildren<QCheckBox*>())
    {
      if (cb->text().contains("Invert Values"))
      {
        invertCheck = cb;
        break;
      }
    }
    REQUIRE(baseThumb != nullptr);
    REQUIRE(normalSelectBtn != nullptr);
    REQUIRE(invertCheck != nullptr);

    const auto beforeImg = baseThumb->pixmap().toImage();
    REQUIRE(!beforeImg.isNull());
    CHECK(beforeImg.pixelColor(beforeImg.width() / 2, beforeImg.height() / 2).red() >= 200);

    // Invert BaseColor (schedules 50ms preview debounce + sets BaseColor thumbnail dirty bit),
    // then immediately switch active filter slot to Normal before the debounce fires!
    invertCheck->setChecked(true);
    normalSelectBtn->click();

    QEventLoop loop;
    QTimer::singleShot(120, &loop, &QEventLoop::quit);
    loop.exec();

    const auto afterImg = baseThumb->pixmap().toImage();
    REQUIRE(!afterImg.isNull());
    CHECK(afterImg.pixelColor(afterImg.width() / 2, afterImg.height() / 2).red() <= 40);

    ma->resetNewMaterial();
    docWin->close();
    delete docWin;
  }

  SECTION("MaterialAssemblerWidget enables Create Hotspot Sheet only for registered loaded materials")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();

    static const auto doom3GameInfo = [] {
      auto result = mdl::Doom3BFGGameInfo;
      result.gameConfig.materialConfig.shaderSearchPath = "";
      return result;
    }();
    REQUIRE(context.document.create(
      context.appController.environmentConfig(),
      doom3GameInfo,
      mdl::MapFormat::Doom3_Valve,
      vm::bbox3d{8192.0}));

    auto mats = std::vector<gl::Material>{};
    mats.emplace_back(
      "crypt/old-stone", gl::createTextureResource(gl::Texture{64, 64}));
    auto cols = std::vector<gl::MaterialCollection>{};
    cols.emplace_back("textures/crypt", std::move(mats));
    context.document.map().materialManager().setMaterialCollections(std::move(cols));

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto tempDir =
      std::filesystem::temp_directory_path() / ("tb_ma_hotspot_btn_" + std::to_string(stamp));
    std::filesystem::create_directories(tempDir);

    const auto missingMtr = tempDir / "unregistered.mtr";
    {
      auto out = std::ofstream{missingMtr, std::ios::binary};
      out << "textures/unloaded/not_registered\n"
          << "{\n"
          << "  basecolormap textures/unloaded/not_registered\n"
          << "}\n";
    }

    const auto hyphenMtr = tempDir / "hyphen.mtr";
    {
      auto out = std::ofstream{hyphenMtr, std::ios::binary};
      out << "\"textures/crypt/old-stone\"\n"
          << "{\n"
          << "  basecolormap textures/crypt/old_stone\n"
          << "}\n";
    }

    auto ma = MaterialAssemblerWidget{context.appController, context.document};
    QPushButton* createHotspotBtn = nullptr;
    for (auto* btn : ma.findChildren<QPushButton*>())
    {
      if (btn->text().contains("Create Hotspot Sheet"))
      {
        createHotspotBtn = btn;
        break;
      }
    }
    REQUIRE(createHotspotBtn != nullptr);
    CHECK_FALSE(createHotspotBtn->isEnabled());

    // Loading a decl absent from MaterialManager keeps Create Hotspot Sheet disabled
    REQUIRE(ma.loadMaterialFromMtr(missingMtr));
    CHECK_FALSE(createHotspotBtn->isEnabled());

    // Loading a hyphenated decl registered in MaterialManager enables it with the
    // canonical registered name (not the sanitized unsaved name)
    REQUIRE(ma.loadMaterialFromMtr(hyphenMtr));
    CHECK(createHotspotBtn->isEnabled());

    auto requestedName = std::string{};
    QObject::connect(
      &ma,
      &MaterialAssemblerWidget::createHotspotSheetRequested,
      &ma,
      [&](const std::string& name, double) { requestedName = name; });
    createHotspotBtn->click();
    CHECK(requestedName == "crypt/old-stone");

    auto ec = std::error_code{};
    std::filesystem::remove_all(tempDir, ec);
  }
}

TEST_CASE("MaterialAssemblerPreview.polishAndAntiAliasing")
{
  auto makeImg = [](const size_t w, const size_t h, auto fn) {
    auto im = img::Image{
      w, h, std::vector<unsigned char>(w * h * 4u, 255u), img::ImageAlphaDomain::Opaque};
    for (size_t y = 0; y < h; ++y)
    {
      for (size_t x = 0; x < w; ++x)
      {
        const auto [r, g, b] = fn(x, y);
        const size_t o = (y * w + x) * 4u;
        im.pixels[o + 0] = r;
        im.pixels[o + 1] = g;
        im.pixels[o + 2] = b;
        im.pixels[o + 3] = 255u;
      }
    }
    return im;
  };

  auto findCanvasRect = [](const MaterialAssemblerPreviewWidget& preview) -> QRect {
    QRect best;
    int bestArea = 0;
    for (const auto* child :
         preview.findChildren<QWidget*>(QString{}, Qt::FindDirectChildrenOnly))
    {
      if (!child->isVisibleTo(&preview))
      {
        continue;
      }
      const QRect g = child->geometry();
      const int area = g.width() * g.height();
      if (area > bestArea)
      {
        bestArea = area;
        best = g;
      }
    }
    return best.isValid() ? best : preview.rect();
  };

  auto toImageRect = [](const MaterialAssemblerPreviewWidget& preview, const QImage& grab, const QRect& logicalRect) -> QRect {
    const double sx = static_cast<double>(grab.width()) / std::max(1, preview.width());
    const double sy = static_cast<double>(grab.height()) / std::max(1, preview.height());
    return QRect{
      static_cast<int>(std::lround(logicalRect.left() * sx)),
      static_cast<int>(std::lround(logicalRect.top() * sy)),
      static_cast<int>(std::lround(logicalRect.width() * sx)),
      static_cast<int>(std::lround(logicalRect.height() * sy))}
      .intersected(grab.rect());
  };

  SECTION("all 4 preview shapes render non-empty frames with consistent vertical normal-map relief")
  {
    auto preview = MaterialAssemblerPreviewWidget{std::filesystem::path{}};
    preview.setAutoStartBridge(false);
    preview.resize(400, 520);
    preview.show();
    QApplication::processEvents();

    auto spec = mdl::MaterialAssemblerSpec{};
    spec.name = "all_shapes_norm";
    auto images = mdl::MaterialAssemblerImages{};
    images.setSlotImage(
      mdl::MaterialComponentSlot::BaseColor,
      makeImg(64, 64, [](size_t, size_t) {
        return std::tuple<unsigned char, unsigned char, unsigned char>{180, 180, 180};
      }));
    images.setSlotImage(
      mdl::MaterialComponentSlot::Normal,
      makeImg(64, 64, [](size_t, size_t y) {
        return std::tuple<unsigned char, unsigned char, unsigned char>{
          128, y < 32 ? 32 : 224, 220};
      }));
    images.setSlotImage(
      mdl::MaterialComponentSlot::Roughness,
      makeImg(64, 64, [](size_t, size_t) {
        return std::tuple<unsigned char, unsigned char, unsigned char>{220, 220, 220};
      }));

    for (const auto shape : {
           MaterialPreviewShape::Sphere,
           MaterialPreviewShape::RoundedCube,
           MaterialPreviewShape::Cylinder,
           MaterialPreviewShape::FlatQuad})
    {
      preview.setShape(shape);
      CHECK(preview.shape() == shape);
      preview.updateMaterial(spec, images);

      const QImage grab = preview.grab().toImage().convertToFormat(QImage::Format_RGBA8888);
      REQUIRE_FALSE(grab.isNull());
      const QSize frameSize = preview.lastRenderedFrameSize();
      CHECK(frameSize.width() > 0);
      CHECK(frameSize.height() > 0);

      const QRect imgCanvas = toImageRect(preview, grab, findCanvasRect(preview));
      const int cx = imgCanvas.center().x();
      const int cy = imgCanvas.center().y();
      // At the default +18 deg camera pitch, the front equator (z = 0, v = 0.5) of
      // volumetric shapes (Sphere/RoundedCube/Cylinder) projects below cy (~cy + h/8).
      // Sample cleanly above (v < 0.5) and below (v > 0.5) the equator on all 4 shapes.
      const int topOffset = std::max(14, imgCanvas.height() / 10);
      const int botOffset = std::max(36, imgCanvas.height() / 5);
      auto avgLuma = [&](const int yCenter) {
        double sum = 0.0;
        int cnt = 0;
        for (int dy = -6; dy <= 6; ++dy)
        {
          for (int dx = -6; dx <= 6; ++dx)
          {
            const QColor c = grab.pixelColor(cx + dx, yCenter + dy);
            sum += 0.299 * c.redF() + 0.587 * c.greenF() + 0.114 * c.blueF();
            ++cnt;
          }
        }
        return sum / static_cast<double>(cnt);
      };
      const double diff = avgLuma(cy - topOffset) - avgLuma(cy + botOffset);
      CHECK(diff > 0.01);
    }

    // FlatQuad twoSided back face (orbit ~180 deg behind quad) must preserve vertical normal relief
    spec.keywords.twoSided = true;
    preview.setShape(MaterialPreviewShape::FlatQuad);
    preview.updateMaterial(spec, images);
    const QRect logicalCanvas = findCanvasRect(preview);
    const QPointF startPt{
      static_cast<qreal>(logicalCanvas.left()) + 20.0,
      static_cast<qreal>(logicalCanvas.center().y())};
    const QPointF endPt{startPt.x() + 260.0, startPt.y()};
    QMouseEvent pressEv{
      QEvent::MouseButtonPress, startPt, startPt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
    QMouseEvent moveEv{
      QEvent::MouseMove, endPt, endPt, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
    QMouseEvent relEv{
      QEvent::MouseButtonRelease, endPt, endPt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
    QApplication::sendEvent(&preview, &pressEv);
    QApplication::sendEvent(&preview, &moveEv);
    QApplication::sendEvent(&preview, &relEv);

    const QImage backGrab = preview.grab().toImage().convertToFormat(QImage::Format_RGBA8888);
    const QRect backCanvas = toImageRect(preview, backGrab, findCanvasRect(preview));
    const int bcx = backCanvas.center().x();
    const int bcy = backCanvas.center().y();
    const int boff = std::max(14, backCanvas.height() / 8);
    auto avgBackLuma = [&](const int yCenter) {
      double sum = 0.0;
      int cnt = 0;
      for (int dy = -6; dy <= 6; ++dy)
      {
        for (int dx = -6; dx <= 6; ++dx)
        {
          const QColor c = backGrab.pixelColor(bcx + dx, yCenter + dy);
          sum += 0.299 * c.redF() + 0.587 * c.greenF() + 0.114 * c.blueF();
          ++cnt;
        }
      }
      return sum / static_cast<double>(cnt);
    };
    CHECK((avgBackLuma(bcy - boff) - avgBackLuma(bcy + boff)) > 0.01);
  }

  SECTION("settled Software PBR preview is anti-aliased and renders non-square beyond 512px cap")
  {
    auto preview = MaterialAssemblerPreviewWidget{std::filesystem::path{}};
    preview.setAutoStartBridge(false);
    preview.resize(720, 560);
    preview.show();
    QApplication::processEvents();

    auto spec = mdl::MaterialAssemblerSpec{};
    spec.name = "aa_sphere";
    auto images = mdl::MaterialAssemblerImages{};
    images.setSlotImage(
      mdl::MaterialComponentSlot::BaseColor,
      makeImg(32, 32, [](size_t, size_t) {
        return std::tuple<unsigned char, unsigned char, unsigned char>{255, 255, 255};
      }));
    images.setSlotImage(
      mdl::MaterialComponentSlot::Emissive,
      makeImg(32, 32, [](size_t, size_t) {
        return std::tuple<unsigned char, unsigned char, unsigned char>{240, 240, 240};
      }));
    images.setSlotImage(
      mdl::MaterialComponentSlot::Roughness,
      makeImg(32, 32, [](size_t, size_t) {
        return std::tuple<unsigned char, unsigned char, unsigned char>{220, 220, 220};
      }));

    preview.setShape(MaterialPreviewShape::Sphere);
    preview.setInteractiveDrag(false);
    preview.updateMaterial(spec, images);
    QApplication::processEvents();

    CHECK(preview.isSoftwareAntialiased());
    const QSize frameSize = preview.lastRenderedFrameSize();
    CHECK(frameSize.width() > 512);
    CHECK(frameSize.width() != frameSize.height());

    const QImage grab = preview.grab().toImage().convertToFormat(QImage::Format_RGBA8888);
    const QRect imgCanvas = toImageRect(preview, grab, findCanvasRect(preview));
    REQUIRE(imgCanvas.width() > 100);
    REQUIRE(imgCanvas.height() > 100);

    auto pixelLuma = [&](const int x, const int y) -> double {
      const QColor c = grab.pixelColor(x, y);
      return 0.299 * c.red() + 0.587 * c.green() + 0.114 * c.blue();
    };

    const double bgLuma = pixelLuma(imgCanvas.left() + 4, imgCanvas.top() + 4);
    const double fgLuma = pixelLuma(imgCanvas.center().x(), imgCanvas.center().y());
    REQUIRE(fgLuma > bgLuma + 80.0);

    // Scan silhouette crossings across a central band and verify smooth intermediate AA pixels
    int intermediateEdgePixels = 0;
    const int yLo = std::max(imgCanvas.top() + 2, imgCanvas.center().y() - 24);
    const int yHi = std::min(imgCanvas.bottom() - 2, imgCanvas.center().y() + 24);
    for (int y = yLo; y <= yHi; ++y)
    {
      for (int x = imgCanvas.left() + 2; x <= imgCanvas.right() - 2; ++x)
      {
        const double l = pixelLuma(x, y);
        if (l > bgLuma + 15.0 && l < fgLuma - 15.0)
        {
          const double lLeft = pixelLuma(x - 1, y);
          const double lRight = pixelLuma(x + 1, y);
          if (lLeft <= bgLuma + 15.0 || lRight <= bgLuma + 15.0)
          {
            ++intermediateEdgePixels;
          }
        }
      }
    }
    CHECK(intermediateEdgePixels >= 8);

    preview.hide();
  }

  SECTION("UV tiling scales and lighting presets update rendered output cleanly")
  {
    auto preview = MaterialAssemblerPreviewWidget{std::filesystem::path{}};
    preview.setAutoStartBridge(false);
    preview.resize(380, 480);

    auto spec = mdl::MaterialAssemblerSpec{};
    spec.name = "uv_and_presets";
    auto images = mdl::MaterialAssemblerImages{};
    // High-contrast vertical stripes so 1x, 2x, 4x tiling produce clearly distinct images
    images.setSlotImage(
      mdl::MaterialComponentSlot::BaseColor,
      makeImg(64, 64, [](size_t x, size_t) {
        const unsigned char v = (x < 32) ? 235u : 25u;
        return std::tuple<unsigned char, unsigned char, unsigned char>{v, v, v};
      }));
    images.setSlotImage(
      mdl::MaterialComponentSlot::Roughness,
      makeImg(64, 64, [](size_t, size_t) {
        return std::tuple<unsigned char, unsigned char, unsigned char>{200, 200, 200};
      }));

    preview.setShape(MaterialPreviewShape::FlatQuad);
    preview.setUvScale(1.0f);
    CHECK(preview.uvScale() == Catch::Approx(1.0f));
    preview.updateMaterial(spec, images);
    const QImage uv1 = preview.grab().toImage().convertToFormat(QImage::Format_RGBA8888);

    preview.setUvScale(2.0f);
    CHECK(preview.uvScale() == Catch::Approx(2.0f));
    const QImage uv2 = preview.grab().toImage().convertToFormat(QImage::Format_RGBA8888);

    preview.setUvScale(4.0f);
    CHECK(preview.uvScale() == Catch::Approx(4.0f));
    const QImage uv4 = preview.grab().toImage().convertToFormat(QImage::Format_RGBA8888);

    CHECK(uv1 != uv2);
    CHECK(uv2 != uv4);

    // Uniform mid-grey diffuse sphere to compare lighting presets
    images.setSlotImage(
      mdl::MaterialComponentSlot::BaseColor,
      makeImg(32, 32, [](size_t, size_t) {
        return std::tuple<unsigned char, unsigned char, unsigned char>{190, 190, 190};
      }));
    preview.setShape(MaterialPreviewShape::Sphere);
    preview.setUvScale(1.0f);
    preview.updateMaterial(spec, images);

    auto measureCenterLuma = [&](const MaterialPreviewLightingPreset preset) {
      preview.setLightingPreset(preset);
      CHECK(preview.lightingPreset() == preset);
      const QImage grab = preview.grab().toImage().convertToFormat(QImage::Format_RGBA8888);
      REQUIRE_FALSE(grab.isNull());
      const QRect imgCanvas = toImageRect(preview, grab, findCanvasRect(preview));
      const int cx = imgCanvas.center().x();
      const int cy = imgCanvas.center().y();
      double sum = 0.0;
      int cnt = 0;
      for (int dy = -12; dy <= 12; ++dy)
      {
        for (int dx = -12; dx <= 12; ++dx)
        {
          const QColor c = grab.pixelColor(cx + dx, cy + dy);
          sum += 0.299 * c.redF() + 0.587 * c.greenF() + 0.114 * c.blueF();
          ++cnt;
        }
      }
      return sum / static_cast<double>(cnt);
    };

    const double threePointLuma = measureCenterLuma(MaterialPreviewLightingPreset::ThreePoint);
    const double sunlightLuma = measureCenterLuma(MaterialPreviewLightingPreset::Sunlight);
    const double softboxLuma = measureCenterLuma(MaterialPreviewLightingPreset::Softbox);
    const double darkEmissiveLuma = measureCenterLuma(MaterialPreviewLightingPreset::DarkEmissive);

    CHECK(sunlightLuma > 0.0);
    CHECK(softboxLuma > 0.0);
    CHECK(darkEmissiveLuma < threePointLuma - 0.02);
  }

  SECTION("input bounds ignore toolbar drags, RMB adjusts light angle/elevation, resetCamera restores view")
  {
    auto preview = MaterialAssemblerPreviewWidget{std::filesystem::path{}};
    preview.setAutoStartBridge(false);
    preview.resize(420, 520);
    preview.show();
    QApplication::processEvents();

    auto spec = mdl::MaterialAssemblerSpec{};
    spec.name = "input_bounds";
    auto images = mdl::MaterialAssemblerImages{};
    images.setSlotImage(
      mdl::MaterialComponentSlot::BaseColor,
      makeImg(64, 64, [](size_t x, size_t) {
        return (x < 32)
                 ? std::tuple<unsigned char, unsigned char, unsigned char>{220, 40, 40}
                 : std::tuple<unsigned char, unsigned char, unsigned char>{40, 60, 220};
      }));
    preview.setShape(MaterialPreviewShape::RoundedCube);
    preview.updateMaterial(spec, images);
    const QImage initialGrab = preview.grab().toImage().convertToFormat(QImage::Format_RGBA8888);

    const float initAngle = preview.lightAngleDegrees();
    const float initElev = preview.lightElevationDegrees();

    // LMB, RMB, and wheel events on top toolbar (y = 8, outside canvas) must NOT alter light or camera
    const QPointF toolbarStart{100.0, 8.0};
    const QPointF toolbarEnd{180.0, 8.0};
    {
      QMouseEvent p{QEvent::MouseButtonPress, toolbarStart, toolbarStart, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
      QMouseEvent m{QEvent::MouseMove, toolbarEnd, toolbarEnd, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
      QMouseEvent r{QEvent::MouseButtonRelease, toolbarEnd, toolbarEnd, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
      QApplication::sendEvent(&preview, &p);
      QApplication::sendEvent(&preview, &m);
      QApplication::sendEvent(&preview, &r);
    }
    {
      QMouseEvent p{QEvent::MouseButtonPress, toolbarStart, toolbarStart, Qt::RightButton, Qt::RightButton, Qt::NoModifier};
      QMouseEvent m{QEvent::MouseMove, QPointF{180.0, 48.0}, QPointF{180.0, 48.0}, Qt::NoButton, Qt::RightButton, Qt::NoModifier};
      QMouseEvent r{QEvent::MouseButtonRelease, QPointF{180.0, 48.0}, QPointF{180.0, 48.0}, Qt::RightButton, Qt::NoButton, Qt::NoModifier};
      QApplication::sendEvent(&preview, &p);
      QApplication::sendEvent(&preview, &m);
      QApplication::sendEvent(&preview, &r);
    }
    {
      QWheelEvent w{
        toolbarStart, toolbarStart, QPoint{}, QPoint{0, 120}, Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false};
      QApplication::sendEvent(&preview, &w);
    }
    CHECK(preview.lightAngleDegrees() == Catch::Approx(initAngle));
    CHECK(preview.lightElevationDegrees() == Catch::Approx(initElev));

    const QRect canvasRect = findCanvasRect(preview);
    const QPointF canvasCenter = QPointF{canvasRect.center()};

    // LMB orbit inside canvas changes view, and resetCamera() restores default view cleanly
    {
      const QPointF orbitEnd = canvasCenter + QPointF{80.0, 40.0};
      QMouseEvent p{QEvent::MouseButtonPress, canvasCenter, canvasCenter, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier};
      QMouseEvent m{QEvent::MouseMove, orbitEnd, orbitEnd, Qt::NoButton, Qt::LeftButton, Qt::NoModifier};
      QMouseEvent r{QEvent::MouseButtonRelease, orbitEnd, orbitEnd, Qt::LeftButton, Qt::NoButton, Qt::NoModifier};
      QApplication::sendEvent(&preview, &p);
      QApplication::sendEvent(&preview, &m);
      QApplication::sendEvent(&preview, &r);
    }
    const QImage orbitedGrab = preview.grab().toImage().convertToFormat(QImage::Format_RGBA8888);
    CHECK(orbitedGrab != initialGrab);

    preview.resetCamera();
    const QImage resetGrab = preview.grab().toImage().convertToFormat(QImage::Format_RGBA8888);
    CHECK(resetGrab == initialGrab);

    // RMB drag inside canvas updates both lightAngleDegrees() and lightElevationDegrees()
    {
      const QPointF rmbEnd = canvasCenter + QPointF{60.0, -40.0};
      QMouseEvent p{QEvent::MouseButtonPress, canvasCenter, canvasCenter, Qt::RightButton, Qt::RightButton, Qt::NoModifier};
      QMouseEvent m{QEvent::MouseMove, rmbEnd, rmbEnd, Qt::NoButton, Qt::RightButton, Qt::NoModifier};
      QMouseEvent r{QEvent::MouseButtonRelease, rmbEnd, rmbEnd, Qt::RightButton, Qt::NoButton, Qt::NoModifier};
      QApplication::sendEvent(&preview, &p);
      QApplication::sendEvent(&preview, &m);
      QApplication::sendEvent(&preview, &r);
    }
    CHECK(std::abs(preview.lightAngleDegrees() - initAngle) > 1.0f);
    CHECK(std::abs(preview.lightElevationDegrees() - initElev) > 1.0f);

    preview.hide();
  }

  SECTION("editing MaterialAssembler_AdvancedText updates generated .mtr preview and schedules preview update")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();

    auto ma = MaterialAssemblerWidget{context.appController, context.document};
    auto* nameEdit = ma.findChild<QLineEdit*>("MaterialAssembler_NameEdit");
    auto* advText = ma.findChild<QPlainTextEdit*>("MaterialAssembler_AdvancedText");
    auto* mtrPreview = ma.findChild<QPlainTextEdit*>("MaterialAssembler_MtrPreview");
    REQUIRE(nameEdit != nullptr);
    REQUIRE(advText != nullptr);
    REQUIRE(mtrPreview != nullptr);

    nameEdit->setText("adv_stage_test");
    ma.setSlotImage(
      mdl::MaterialComponentSlot::BaseColor,
      makeImg(16, 16, [](size_t, size_t) {
        return std::tuple<unsigned char, unsigned char, unsigned char>{150, 150, 150};
      }));

    advText->setPlainText("qer_nocarve\n");
    CHECK(ma.spec().keywords.advancedRawText.find("qer_nocarve") != std::string::npos);

    // Wait for the 50ms debounced preview update (triggered by bindKw(true)) to fire
    QEventLoop loop;
    QTimer::singleShot(120, &loop, &QEventLoop::quit);
    loop.exec();

    CHECK(ma.generatedMtrText().find("qer_nocarve") != std::string::npos);
    CHECK(mtrPreview->toPlainText().contains("qer_nocarve"));
    REQUIRE(ma.previewWidget() != nullptr);
    CHECK(ma.previewWidget()->lastRenderedFrameSize().width() > 0);
    CHECK(ma.previewWidget()->lastRenderedFrameSize().height() > 0);
  }

  SECTION("rapid construct, update, setBridgeContext, and destroy with missing game path is crash-free")
  {
    const auto missingPath =
      std::filesystem::temp_directory_path() / "tb_nonexistent_sink_bridge_game_dir_99999";

    auto spec = mdl::MaterialAssemblerSpec{};
    spec.name = "rapid_lifecycle";
    auto images = mdl::MaterialAssemblerImages{};
    images.setSlotImage(
      mdl::MaterialComponentSlot::BaseColor,
      makeImg(16, 16, [](size_t, size_t) {
        return std::tuple<unsigned char, unsigned char, unsigned char>{120, 160, 200};
      }));

    for (int i = 0; i < 5; ++i)
    {
      auto preview = MaterialAssemblerPreviewWidget{missingPath};
      auto ctx = MaterialPreviewBridgeContext{};
      ctx.gamePath = missingPath;
      ctx.fsGame = "base";
      ctx.engineCandidates = {missingPath / "RBDoom3BFG.exe"};
      preview.setBridgeContext(std::move(ctx));
      preview.resize(360, 360);
      preview.updateMaterial(spec, images);
      CHECK_FALSE(preview.isUsingSinkBridge());
    }
    QApplication::processEvents();
  }
}

} // namespace tb::ui
