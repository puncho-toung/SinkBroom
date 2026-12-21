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

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFocusEvent>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedLayout>
#include <QStackedWidget>
#include <QToolButton>
#include <QWidget>

#include "base/NotifierConnection.h"
#include "mdl/BezierPatch.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchNode.h"
#include "mdl/Polyhedron3.h"
#include "mdl/SetLockStateCommand.h"
#include "mdl/WorldNode.h"
#include "ui/Action.h"
#include "ui/ActionContext.h"
#include "ui/ActionManager.h"
#include "ui/ActionMenu.h"
#include "ui/AssembleBrushTool.h"
#include "ui/AssemblePatchTool.h"
#include "ui/BevelTool.h"
#include "ui/BooleanTool.h"
#include "ui/BrushToolPalette.h"
#include "ui/CatchConfig.h"
#include "ui/ClipTool.h"
#include "ui/ExtrudeTool.h"
#include "ui/GeometryToolsPalette.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/MapViewToolBox.h"
#include "ui/PatchToolPalette.h"
#include "ui/ShearTool.h"
#include "ui/SweepTool.h"
#include "ui/Tool.h"
#include "ui/ToolChain.h"
#include "ui/ToolController.h"
#include "ui/ToolDescriptor.h"
#include "ui/TwistTool.h"

#include "kd/result.h"

#include "vm/bbox.h"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <vector>

namespace tb::ui
{

TEST_CASE("GeometryToolsPalette.ButtonsPagesAndActionManager")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* brushNode = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{-32, -32, 0}, {32, 32, 64}}, "stone")
    | kdl::value()};
  std::vector<mdl::BezierPatch::Point> cps;
  for (size_t r = 0u; r < 3u; ++r)
  {
    for (size_t c = 0u; c < 3u; ++c)
    {
      cps.emplace_back(
        64.0 + static_cast<double>(c) * 32.0,
        static_cast<double>(r) * 32.0,
        0.0,
        static_cast<double>(c) * 0.5,
        static_cast<double>(r) * 0.5);
    }
  }
  auto* patchNode = new mdl::PatchNode{mdl::BezierPatch{3u, 3u, std::move(cps), "patch"}};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushNode, patchNode}}});
  mdl::selectNodes(map, {brushNode, patchNode});

  QWidget host;
  auto* bookLayout = new QStackedLayout{&host};
  MapViewToolBox toolBox{document, bookLayout};
  GeometryToolsPalette palette{document, toolBox};

  SECTION("All 6 geometry tool buttons toggle tools and switch parameter pages")
  {
    CHECK(palette.currentPageIndex() == 0);

    palette.toolButton(GeometryToolsPalette::ToolSlot::Shear)->click();
    CHECK(toolBox.shearToolActive());
    CHECK(palette.currentPageIndex() == 1);

    // Sweep can arm with any/no selection (standardized A1 arming)
    CHECK(palette.toolButton(GeometryToolsPalette::ToolSlot::Sweep)->isEnabled());
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushNode});
    CHECK(palette.toolButton(GeometryToolsPalette::ToolSlot::Sweep)->isEnabled());
    palette.toolButton(GeometryToolsPalette::ToolSlot::Sweep)->click();
    CHECK(toolBox.sweepToolActive());
    CHECK(palette.currentPageIndex() == 2);

    mdl::selectNodes(map, {patchNode});
    palette.toolButton(GeometryToolsPalette::ToolSlot::Bevel)->click();
    CHECK(toolBox.bevelToolActive());
    CHECK(palette.currentPageIndex() == 3);

    palette.toolButton(GeometryToolsPalette::ToolSlot::Twist)->click();
    CHECK(toolBox.twistToolActive());
    CHECK(palette.currentPageIndex() == 4);

    palette.toolButton(GeometryToolsPalette::ToolSlot::Bend)->click();
    CHECK(toolBox.bendToolActive());
    CHECK(palette.currentPageIndex() == 5);

    palette.toolButton(GeometryToolsPalette::ToolSlot::Clip)->click();
    CHECK(toolBox.clipToolActive());
    CHECK(palette.currentPageIndex() == 6);

    // Toggling off restores page 0
    palette.toolButton(GeometryToolsPalette::ToolSlot::Clip)->click();
    CHECK_FALSE(toolBox.anyGeometryToolActive());
    CHECK(palette.currentPageIndex() == 0);

    // Programmatic toggleClipTool() also opens page 6
    toolBox.toggleClipTool();
    CHECK(toolBox.clipToolActive());
    CHECK(palette.currentPageIndex() == 6);
    toolBox.toggleClipTool();
    CHECK_FALSE(toolBox.clipToolActive());
    CHECK(palette.currentPageIndex() == 0);
  }

  SECTION("ModalExtrudeTool toggles ExtrudeTool modal disconnected mode")
  {
    CHECK_FALSE(toolBox.modalExtrudeToolActive());
    CHECK_FALSE(toolBox.extrudeTool().modalDisconnectedMode());

    toolBox.toggleModalExtrudeTool();
    CHECK(toolBox.modalExtrudeToolActive());
    CHECK(toolBox.extrudeTool().modalDisconnectedMode());
    CHECK(toolBox.extrudeTool().active());

    toolBox.toggleModalExtrudeTool();
    CHECK_FALSE(toolBox.modalExtrudeToolActive());
    CHECK_FALSE(toolBox.extrudeTool().modalDisconnectedMode());
  }

  SECTION("ActionManager registers Shift+Space and moves Shear/Sweep into Geometry Tools")
  {
    ActionManager actionManager;
    std::vector<std::filesystem::path> toolbarPaths;
    actionManager.visitToolBar(kdl::overload(
      [](const MenuSeparator&) {},
      [&](const MenuAction& item) { toolbarPaths.push_back(item.action.preference().path); },
      [](const auto&, const Menu&) {}));

    const auto hasPath = [&](const std::filesystem::path& p) {
      return std::ranges::find(toolbarPaths, p) != toolbarPaths.end();
    };
    CHECK(hasPath("Menu/Edit/Tools/Geometry Tools"));
    CHECK_FALSE(hasPath("Menu/Edit/Tools/Shear Tool"));
    CHECK_FALSE(hasPath("Menu/Edit/Tools/Sweep Tool"));

    const auto itBrush =
      std::ranges::find(toolbarPaths, std::filesystem::path{"Menu/Edit/Tools/Brush Tool"});
    const auto itPatch = std::ranges::find(
      toolbarPaths, std::filesystem::path{"Menu/Edit/Tools/Bezier Patch Tool"});
    REQUIRE(itBrush != toolbarPaths.end());
    REQUIRE(itPatch != toolbarPaths.end());
    CHECK(std::next(itBrush) == itPatch);

    const Action* modalExtrudeAction = nullptr;
    actionManager.visitMainMenu(kdl::overload(
      [](const MenuSeparator&) {},
      [&](const MenuAction& item) {
        if (item.action.preference().path == "Menu/Edit/Tools/Modal Face Extrude")
        {
          modalExtrudeAction = &item.action;
        }
      },
      [](const auto& self, const Menu& menu) { menu.visitEntries(self); }));

    REQUIRE(modalExtrudeAction != nullptr);
    CHECK(modalExtrudeAction->preference().defaultValue
          == std::vector<KeySequence>{KeySequence{"Shift+Space"}});

    // ActionManager includes AnyOrNoSelection | ClipTool arrow nudge actions
    const auto itNudge = actionManager.actionsMap().find(
      "Controls/Map view/Move clip volume up; Move clip volume forward");
    REQUIRE(itNudge != actionManager.actionsMap().end());
    CHECK((itNudge->second.actionContext() & ActionContext::ClipTool) != 0);
    CHECK((itNudge->second.actionContext() & ActionContext::NoSelection) != 0);

    // G shortcut lives on Geometry Tools (matching B parity), not Shear Tool
    const auto itGeom = actionManager.actionsMap().find("Menu/Edit/Tools/Geometry Tools");
    const auto itShear = actionManager.actionsMap().find("Menu/Edit/Tools/Shear Tool");
    const auto itClip = actionManager.actionsMap().find("Menu/Edit/Tools/Clip Tool");
    const auto itPerformClip =
      actionManager.actionsMap().find("Controls/Map view/Perform clip");
    REQUIRE(itGeom != actionManager.actionsMap().end());
    REQUIRE(itShear != actionManager.actionsMap().end());
    REQUIRE(itClip != actionManager.actionsMap().end());
    REQUIRE(itPerformClip != actionManager.actionsMap().end());
    CHECK(
      itGeom->second.preference().defaultValue
      == std::vector<KeySequence>{KeySequence{"G"}});
    CHECK(
      itShear->second.preference().defaultValue
      == std::vector<KeySequence>{KeySequence{}});
    CHECK(
      itClip->second.preference().defaultValue
      == std::vector<KeySequence>{KeySequence{"C"}});
    CHECK(itPerformClip->second.label() == "Perform Clip / Inset");
    CHECK(hasPath("Menu/Edit/Tools/Clip Tool"));
    CHECK_FALSE(
      palette.toolButton(GeometryToolsPalette::ToolSlot::Shear)->toolTip().contains("(G)"));
    CHECK(
      palette.toolButton(GeometryToolsPalette::ToolSlot::Clip)->text()
      == "Clip / Inset");
    CHECK(toolBox.clipTool().hasDeferredCallbackScheduler());
  }

  SECTION("ToolBox::activatingTool tracks incoming tool during geometry tool switches and resets on deactivation")
  {
    const Tool* seenActivatingDuringDeactivation = nullptr;
    auto conn = NotifierConnection{};
    conn += toolBox.toolDeactivatedNotifier.connect([&](Tool&) {
      seenActivatingDuringDeactivation = toolBox.activatingTool();
    });

    CHECK(toolBox.activatingTool() == nullptr);
    toolBox.toggleShearTool();
    REQUIRE(toolBox.shearToolActive());
    CHECK(toolBox.activatingTool() == nullptr);

    // Switching from Shear to Bevel exposes &bevelTool during Shear deactivation
    toolBox.toggleBevelTool();
    REQUIRE(toolBox.bevelToolActive());
    CHECK(seenActivatingDuringDeactivation == &toolBox.bevelTool());
    CHECK(toolBox.activatingTool() == nullptr);

    // Switching from Bevel to non-geometry tool exposes &assembleBrushTool
    toolBox.toggleAssembleBrushTool();
    REQUIRE(toolBox.assembleBrushToolActive());
    CHECK(seenActivatingDuringDeactivation == &toolBox.assembleBrushTool());
    CHECK(toolBox.activatingTool() == nullptr);

    // Deactivating via deactivateCurrentTool leaves activatingTool() == nullptr
    toolBox.toggleShearTool();
    REQUIRE(toolBox.shearToolActive());
    seenActivatingDuringDeactivation = &toolBox.shearTool();
    CHECK(toolBox.deactivateCurrentTool());
    CHECK(seenActivatingDuringDeactivation == nullptr);
    CHECK(toolBox.activatingTool() == nullptr);
  }

  SECTION("Clip / Inset side selector, apply/clear buttons, and Auto-Trim controls sync with ClipTool")
  {
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushNode});
    palette.toolButton(GeometryToolsPalette::ToolSlot::Clip)->click();
    REQUIRE(toolBox.clipToolActive());
    CHECK(palette.currentPageIndex() == 6);

    auto* frontBtn = palette.findChild<QToolButton*>("clipSideFrontBtn");
    auto* bothBtn = palette.findChild<QToolButton*>("clipSideBothBtn");
    auto* backBtn = palette.findChild<QToolButton*>("clipSideBackBtn");
    auto* applyBtn = palette.findChild<QPushButton*>("clipApplyButton");
    auto* clearBtn = palette.findChild<QPushButton*>("clipClearButton");
    auto* autoTrimBtn = palette.findChild<QPushButton*>("autoTrimButton");
    auto* presetCombo = palette.findChild<QComboBox*>("trimWidthPresetCombo");
    auto* widthSpin = palette.findChild<QDoubleSpinBox*>("trimWidthSpin");
    auto* fullDepthCheck = palette.findChild<QCheckBox*>("trimFullDepthCheck");
    auto* depthSpin = palette.findChild<QDoubleSpinBox*>("trimDepthSpin");
    REQUIRE(frontBtn != nullptr);
    REQUIRE(bothBtn != nullptr);
    REQUIRE(backBtn != nullptr);
    REQUIRE(applyBtn != nullptr);
    REQUIRE(clearBtn != nullptr);
    REQUIRE(autoTrimBtn != nullptr);
    REQUIRE(presetCombo != nullptr);
    REQUIRE(widthSpin != nullptr);
    REQUIRE(fullDepthCheck != nullptr);
    REQUIRE(depthSpin != nullptr);

    // Clip side selector syncs bidirectionally
    CHECK(frontBtn->isChecked());
    CHECK_FALSE(bothBtn->isChecked());
    CHECK_FALSE(backBtn->isChecked());
    bothBtn->click();
    CHECK(toolBox.clipTool().clipSide() == ClipTool::ClipSide::Both);
    CHECK(bothBtn->isChecked());
    toolBox.clipTool().setClipSide(ClipTool::ClipSide::Back);
    CHECK(backBtn->isChecked());
    frontBtn->click();
    CHECK(toolBox.clipTool().clipSide() == ClipTool::ClipSide::Front);

    CHECK_FALSE(applyBtn->isEnabled());
    CHECK_FALSE(clearBtn->isEnabled());
    CHECK_FALSE(autoTrimBtn->isEnabled());
    CHECK(presetCombo->currentText() == "16");
    CHECK(widthSpin->value() == 16.0);
    CHECK(fullDepthCheck->isChecked());
    CHECK_FALSE(depthSpin->isEnabled());

    // Preset dropdown syncs to ClipTool & spinbox
    presetCombo->setCurrentText("8");
    CHECK(toolBox.clipTool().trimWidth() == 8.0);
    CHECK(widthSpin->value() == 8.0);

    // Custom value via ClipTool switches dropdown to Custom
    toolBox.clipTool().setTrimWidth(10.0);
    CHECK(widthSpin->value() == 10.0);
    CHECK(presetCombo->currentText() == "Custom");

    // Full depth toggle enables/disables depth spinbox
    fullDepthCheck->setChecked(false);
    CHECK_FALSE(toolBox.clipTool().trimFullDepth());
    CHECK(depthSpin->isEnabled());
    depthSpin->setValue(24.0);
    CHECK(toolBox.clipTool().trimDepth() == 24.0);

    // Setting a valid trim face enables Auto-Trim & Clip/Subtract Apply; collapsing width disables Auto-Trim
    const auto topIdx = brushNode->brush().findFace(vm::vec3d{0, 0, 1});
    REQUIRE(topIdx.has_value());
    toolBox.clipTool().setTrimFace(mdl::BrushFaceHandle{brushNode, *topIdx});
    CHECK(autoTrimBtn->isEnabled());
    CHECK(applyBtn->isEnabled());
    CHECK(clearBtn->isEnabled());

    // Brush is 64x64: trim width 32 collapses inner polygon
    toolBox.clipTool().setTrimWidth(32.0);
    CHECK_FALSE(autoTrimBtn->isEnabled());

    // Restore valid width 8 and click Auto-Trim button
    presetCombo->setCurrentText("8");
    REQUIRE(autoTrimBtn->isEnabled());
    autoTrimBtn->click();

    CHECK_FALSE(toolBox.clipTool().hasTrimFace());
    CHECK_FALSE(autoTrimBtn->isEnabled());
    CHECK(map.selection().brushes.size() == 4u);
  }

  SECTION("Bevel buttons sync with edge selection, Sweep controls sync with SweepTool, and deactivateGeometryTools spares VertexTool")
  {
    palette.toolButton(GeometryToolsPalette::ToolSlot::Bevel)->click();
    QPushButton* applyBtn = nullptr;
    QPushButton* clearBtn = nullptr;
    QPushButton* bevelAllBtn = nullptr;
    for (auto* btn : palette.findChildren<QPushButton*>())
    {
      if (btn->text() == "Apply")
      {
        applyBtn = btn;
      }
      else if (btn->text() == "Clear Edges")
      {
        clearBtn = btn;
      }
      else if (btn->text() == "Bevel All Edges")
      {
        bevelAllBtn = btn;
      }
    }
    REQUIRE(applyBtn != nullptr);
    REQUIRE(clearBtn != nullptr);
    REQUIRE(bevelAllBtn != nullptr);
    CHECK_FALSE(applyBtn->isEnabled());
    CHECK_FALSE(clearBtn->isEnabled());
    CHECK(bevelAllBtn->isEnabled());

    toolBox.bevelTool().setRadius(0.0);
    CHECK_FALSE(bevelAllBtn->isEnabled());

    toolBox.bevelTool().setRadius(8.0);
    CHECK(bevelAllBtn->isEnabled());
    toolBox.bevelTool().selectEdge(brushNode, vm::segment3d{{32, -32, 64}, {32, 32, 64}}, false);
    CHECK(applyBtn->isEnabled());
    CHECK(clearBtn->isEnabled());
    clearBtn->click();
    CHECK_FALSE(applyBtn->isEnabled());
    CHECK_FALSE(clearBtn->isEnabled());

    const size_t facesBeforeAll = brushNode->brush().faceCount();
    bevelAllBtn->click();
    CHECK(brushNode->brush().faceCount() > facesBeforeAll);
    CHECK(toolBox.bevelTool().lastBevelAllSummary().beveledCount == 1u);
    CHECK(toolBox.bevelTool().lastBevelAllSummary().clampedCount == 0u);
    CHECK(toolBox.bevelTool().lastBevelAllSummary().skippedCount == 0u);
    bool foundStatusLabel = false;
    for (auto* lbl : palette.findChildren<QLabel*>())
    {
      if (lbl->text().contains("Beveled 1 brush"))
      {
        foundStatusLabel = true;
        break;
      }
    }
    CHECK(foundStatusLabel);
    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(brushNode->brush().faceCount() == facesBeforeAll);

    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushNode});
    palette.toolButton(GeometryToolsPalette::ToolSlot::Sweep)->click();
    REQUIRE(toolBox.sweepToolActive());
    CHECK(
      palette.toolButton(GeometryToolsPalette::ToolSlot::Sweep)->toolTip()
      == "Select edges of one face, then drag across the face: on a 3- or 4-edged face 1 "
         "edge bends and 2 fold; 3+ edges, or any edges of a face with 5 or more edges, "
         "raise panels of a dome");

    auto* stack = palette.findChild<QStackedWidget*>();
    REQUIRE(stack != nullptr);
    auto* sweepPage = stack->widget(2);
    REQUIRE(sweepPage != nullptr);
    const auto sweepSpins = sweepPage->findChildren<QSpinBox*>();
    const auto sweepChecks = sweepPage->findChildren<QCheckBox*>();
    const auto sweepButtons = sweepPage->findChildren<QPushButton*>();
    // Steps + Elbow (Ctrl+Scroll inner-radius elbow segments)
    REQUIRE(sweepSpins.size() == 2);
    REQUIRE(sweepChecks.size() == 1);
    CHECK(sweepButtons.isEmpty());

    auto* sweepElbowSpin = sweepPage->findChild<QSpinBox*>("sweepElbowSpin");
    REQUIRE(sweepElbowSpin != nullptr);
    CHECK(sweepElbowSpin->minimum() == SweepTool::MinElbowSegments);
    CHECK(sweepElbowSpin->maximum() == SweepTool::MaxElbowSegments);
    CHECK(sweepElbowSpin->value() == SweepTool::DefaultElbowSegments);

    auto* sweepArcTurnSpin =
      sweepPage->findChild<QDoubleSpinBox*>("sweepArcTurnAngleSpin");
    auto* sweepPitchSpin = sweepPage->findChild<QDoubleSpinBox*>("sweepPitchAngleSpin");
    REQUIRE(sweepArcTurnSpin != nullptr);
    REQUIRE(sweepPitchSpin != nullptr);

    CHECK(sweepSpins.first()->minimum() == SweepTool::MinSteps);
    CHECK(sweepSpins.first()->maximum() == SweepTool::MaxSteps);
    CHECK(sweepSpins.first()->value() == SweepTool::DefaultSteps);
    CHECK(sweepArcTurnSpin->minimum() == SweepTool::MinArcTurnAngle);
    CHECK(sweepArcTurnSpin->maximum() == SweepTool::MaxArcTurnAngle);
    CHECK(sweepArcTurnSpin->singleStep() == 1.0);
    CHECK(sweepArcTurnSpin->decimals() == 0);
    CHECK(sweepArcTurnSpin->value() == SweepTool::DefaultArcTurnAngle);
    CHECK(sweepPitchSpin->minimum() == SweepTool::MinPitchAngle);
    CHECK(sweepPitchSpin->maximum() == SweepTool::MaxPitchAngle);
    CHECK(sweepPitchSpin->singleStep() == 1.0);
    CHECK(sweepPitchSpin->decimals() == 0);
    CHECK(sweepPitchSpin->value() == SweepTool::DefaultPitchAngle);
    CHECK(sweepChecks.first()->isChecked());

    toolBox.sweepTool().setSteps(12);
    CHECK(sweepSpins.first()->value() == 12);
    sweepSpins.first()->setValue(6);
    CHECK(toolBox.sweepTool().steps() == 6);

    toolBox.sweepTool().setArcTurnAngle(135.0);
    CHECK(sweepArcTurnSpin->value() == 135.0);
    sweepArcTurnSpin->setValue(136.0);
    CHECK(toolBox.sweepTool().arcTurnAngle() == 136.0);

    toolBox.sweepTool().setPitchAngle(-30.0);
    CHECK(sweepPitchSpin->value() == -30.0);
    sweepPitchSpin->setValue(-29.0);
    CHECK(toolBox.sweepTool().pitchAngle() == -29.0);

    sweepChecks.first()->setChecked(false);
    CHECK_FALSE(toolBox.sweepTool().snapToGrid());

    toolBox.toggleVertexTool();
    REQUIRE(toolBox.vertexToolActive());
    CHECK_FALSE(toolBox.sweepToolActive());
    toolBox.deactivateGeometryTools();
    CHECK(toolBox.vertexToolActive());
  }

  SECTION("ClipTool allows selection changes, clears volume on exit, and routes tool undo")
  {
    CHECK_FALSE(map.editorContext().blockSelection());

    palette.toolButton(GeometryToolsPalette::ToolSlot::Clip)->click();
    REQUIRE(toolBox.clipToolActive());
    CHECK_FALSE(map.editorContext().blockSelection());

    // Selection can be deselected and reselected while ClipTool is active
    mdl::deselectAll(map);
    CHECK_FALSE(map.selection().hasNodes());
    mdl::selectNodes(map, {brushNode});
    CHECK(map.selection().brushes == std::vector<mdl::BrushNode*>{brushNode});
    CHECK(toolBox.clipToolActive());

    toolBox.clipTool().addPoint(vm::vec3d{0, 0, 64}, {{0, 0, 1}});
    CHECK(toolBox.clipTool().hasPoints());
    CHECK(toolBox.canUndoTool());
    REQUIRE(toolBox.undoTool());
    CHECK_FALSE(toolBox.clipTool().hasPoints());
    CHECK(toolBox.canRedoTool());
    REQUIRE(toolBox.redoTool());
    CHECK(toolBox.clipTool().hasPoints());

    REQUIRE(toolBox.clipTool().setVolumeFromBounds(vm::bbox3d{{-16, -16, 0}, {16, 16, 64}}));
    CHECK(toolBox.clipTool().hasVolume());

    // Backing out of ClipTool clears pseudo-volume and leaves selection unblocked
    palette.toolButton(GeometryToolsPalette::ToolSlot::Clip)->click();
    CHECK_FALSE(toolBox.clipToolActive());
    CHECK_FALSE(toolBox.clipTool().hasVolume());
    CHECK_FALSE(toolBox.clipTool().hasPoints());
    CHECK_FALSE(map.editorContext().blockSelection());

    // AssembleBrushTool tool undo routes through MapViewToolBox as well
    toolBox.toggleAssembleBrushTool();
    REQUIRE(toolBox.assembleBrushToolActive());
    toolBox.assembleBrushTool().commitPolyhedronChange(
      mdl::Polyhedron3{}, mdl::Polyhedron3{std::vector<vm::vec3d>{{0, 0, 0}}}, "Add Brush Vertex");
    CHECK(toolBox.canUndoTool());
    REQUIRE(toolBox.undoTool());
    CHECK(toolBox.assembleBrushTool().polyhedron().empty());
    REQUIRE(toolBox.redoTool());
    CHECK(toolBox.assembleBrushTool().polyhedron().vertexCount() == 1u);
  }

  SECTION("BrushToolPalette and PatchToolPalette switch shapes including QuadSphere and apply separable patch faces")
  {
    // Select only brushNode
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushNode});

    toolBox.toggleAssembleBrushTool();
    REQUIRE(toolBox.assembleBrushToolActive());
    BrushToolPalette brushPalette{document, toolBox.assembleBrushTool()};
    // Freeform mode hides and disables Apply
    CHECK_FALSE(brushPalette.applyButton()->isEnabled());
    CHECK(brushPalette.applyButton()->isHidden());

    brushPalette.shapeButton(DrawShapeToolExtensionKind::QuadSphere)->click();
    CHECK(toolBox.assembleBrushTool().shapeKind() == DrawShapeToolExtensionKind::QuadSphere);
    CHECK(brushPalette.currentPageIndex() == 8);
    REQUIRE(brushPalette.applyButton()->isEnabled());
    CHECK_FALSE(brushPalette.applyButton()->isHidden());

    brushPalette.applyButton()->click();
    REQUIRE(map.selection().brushes.size() == 1u);
    CHECK(map.selection().brushes.front()->brush().faceCount() == 24u);

    // Switch to Bezier Patch Tool + PatchToolPalette and convert selected brush into separable patches
    toolBox.toggleAssemblePatchTool();
    REQUIRE(toolBox.assemblePatchToolActive());
    PatchToolPalette patchPalette{document, toolBox.assemblePatchTool()};
    REQUIRE_FALSE(patchPalette.groupCheckBox()->isChecked());
    REQUIRE(patchPalette.applyButton()->isEnabled());

    patchPalette.shapeButton(PatchShapeKind::QuadSphere)->click();
    CHECK(toolBox.assemblePatchTool().shapeKind() == PatchShapeKind::QuadSphere);
    CHECK(patchPalette.currentPageIndex() == 8);

    patchPalette.applyButton()->click();
    CHECK(map.selection().groups.empty());
    REQUIRE(map.selection().patches.size() == 6u);
  }

  SECTION("Bevel spinbox FocusOut does not steal focus back to map view")
  {
    palette.toolButton(GeometryToolsPalette::ToolSlot::Bevel)->click();
    auto* stack = palette.findChild<QStackedWidget*>();
    REQUIRE(stack != nullptr);
    auto* bevelPage = stack->widget(3);
    REQUIRE(bevelPage != nullptr);
    auto* segmentsSpin = bevelPage->findChild<QSpinBox*>();
    auto* radiusSpin = bevelPage->findChild<QDoubleSpinBox*>();
    REQUIRE(segmentsSpin != nullptr);
    REQUIRE(radiusSpin != nullptr);

    size_t focusRequests = 0u;
    QObject::connect(
      &palette, &GeometryToolsPalette::requestMapViewFocus, [&]() { ++focusRequests; });

    // Simulate FocusOut -> editingFinished when moving focus from Segments to Radius:
    // segmentsSpin no longer has focus, so requestMapViewFocus must not fire.
    QFocusEvent focusOut{QEvent::FocusOut, Qt::MouseFocusReason};
    QApplication::sendEvent(segmentsSpin, &focusOut);
    CHECK(focusRequests == 0u);
  }

  SECTION("GeometryToolsPalette observes nodeLockingDidChange and defers sync while hidden in dock")
  {
    toolBox.bevelTool().setRadius(8.0);
    palette.toolButton(GeometryToolsPalette::ToolSlot::Bevel)->click();
    QPushButton* bevelAllBtn = nullptr;
    for (auto* btn : palette.findChildren<QPushButton*>())
    {
      if (btn->text() == "Bevel All Edges")
      {
        bevelAllBtn = btn;
        break;
      }
    }
    REQUIRE(bevelAllBtn != nullptr);
    CHECK(bevelAllBtn->isEnabled());

    REQUIRE(map.executeAndStore(mdl::SetLockStateCommand::lock({brushNode})));
    CHECK_FALSE(bevelAllBtn->isEnabled());

    REQUIRE(map.executeAndStore(mdl::SetLockStateCommand::unlock({brushNode})));
    CHECK(bevelAllBtn->isEnabled());

    GeometryToolsDockWidget dock;
    auto* dockedPalette = new GeometryToolsPalette{document, toolBox, &dock};
    dock.setWidget(dockedPalette);
    dock.hideFromTool();

    toolBox.toggleTwistTool();
    REQUIRE(toolBox.twistToolActive());
    CHECK(dockedPalette->currentPageIndex() == 3);

    dock.show();
    QApplication::processEvents();
    CHECK(dockedPalette->currentPageIndex() == 4);
    dock.hideFromTool();
  }

  SECTION("Boolean Subtract, Union, and Intersect slots, mutual exclusivity, controls, and actions")
  {
    auto* overlapBrush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, -32, 0}, {64, 32, 64}}, "brick") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {overlapBrush}}});
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushNode});

    // Switch through Clip -> Subtract -> Union -> Intersect -> Clip with strict mutual exclusivity
    palette.toolButton(GeometryToolsPalette::ToolSlot::Clip)->click();
    CHECK(toolBox.clipToolActive());
    CHECK_FALSE(toolBox.anyBooleanToolActive());
    CHECK(palette.currentPageIndex() == 6);

    palette.toolButton(GeometryToolsPalette::ToolSlot::Subtract)->click();
    CHECK(toolBox.booleanSubtractToolActive());
    CHECK_FALSE(toolBox.clipToolActive());
    CHECK_FALSE(toolBox.booleanUnionToolActive());
    CHECK_FALSE(toolBox.booleanIntersectToolActive());
    CHECK(toolBox.activeBooleanTool() == &toolBox.booleanSubtractTool());
    CHECK(toolBox.anyGeometryToolActive());
    CHECK(toolBox.anyModalToolActive());
    CHECK(palette.currentPageIndex() == 7);

    palette.toolButton(GeometryToolsPalette::ToolSlot::Union)->click();
    CHECK(toolBox.booleanUnionToolActive());
    CHECK_FALSE(toolBox.booleanSubtractToolActive());
    CHECK_FALSE(toolBox.booleanIntersectToolActive());
    CHECK(toolBox.activeBooleanTool() == &toolBox.booleanUnionTool());
    CHECK(palette.currentPageIndex() == 8);

    palette.toolButton(GeometryToolsPalette::ToolSlot::Intersect)->click();
    CHECK(toolBox.booleanIntersectToolActive());
    CHECK_FALSE(toolBox.booleanUnionToolActive());
    CHECK_FALSE(toolBox.booleanSubtractToolActive());
    CHECK(toolBox.activeBooleanTool() == &toolBox.booleanIntersectTool());
    CHECK(palette.currentPageIndex() == 9);

    // Switching back to Clip or toggling off leaves zero hung armings
    palette.toolButton(GeometryToolsPalette::ToolSlot::Clip)->click();
    CHECK(toolBox.clipToolActive());
    CHECK_FALSE(toolBox.anyBooleanToolActive());
    CHECK(toolBox.activeBooleanTool() == nullptr);

    toolBox.deactivateGeometryTools();
    CHECK_FALSE(toolBox.anyGeometryToolActive());
    CHECK(palette.currentPageIndex() == 0);

    // Check checkboxes and Apply buttons sync bidirectionally with BooleanTool
    auto* subKeepCheck = palette.findChild<QCheckBox*>("booleanSubtractKeepSourceCheck");
    auto* subApplyBtn = palette.findChild<QPushButton*>("booleanSubtractApplyBtn");
    auto* unionHullCheck = palette.findChild<QCheckBox*>("booleanUnionConvexHullCheck");
    auto* unionApplyBtn = palette.findChild<QPushButton*>("booleanUnionApplyBtn");
    auto* interKeepCheck = palette.findChild<QCheckBox*>("booleanIntersectKeepSourceCheck");
    auto* interApplyBtn = palette.findChild<QPushButton*>("booleanIntersectApplyBtn");
    REQUIRE(subKeepCheck != nullptr);
    REQUIRE(subApplyBtn != nullptr);
    REQUIRE(unionHullCheck != nullptr);
    REQUIRE(unionApplyBtn != nullptr);
    REQUIRE(interKeepCheck != nullptr);
    REQUIRE(interApplyBtn != nullptr);

    // With 1 brush selected: Subtract Apply is enabled; Union & Intersect Apply need 2+
    CHECK(subApplyBtn->isEnabled());
    CHECK_FALSE(unionApplyBtn->isEnabled());
    CHECK_FALSE(interApplyBtn->isEnabled());

    CHECK_FALSE(subKeepCheck->isChecked());
    subKeepCheck->setChecked(true);
    CHECK(toolBox.booleanSubtractTool().keepSource());
    toolBox.booleanSubtractTool().setKeepSource(false);
    CHECK_FALSE(subKeepCheck->isChecked());

    CHECK_FALSE(unionHullCheck->isChecked());
    unionHullCheck->setChecked(true);
    CHECK(toolBox.booleanUnionTool().convexHullUnion());
    toolBox.booleanUnionTool().setConvexHullUnion(false);
    CHECK_FALSE(unionHullCheck->isChecked());

    CHECK_FALSE(interKeepCheck->isChecked());
    interKeepCheck->setChecked(true);
    CHECK(toolBox.booleanIntersectTool().keepSource());
    toolBox.booleanIntersectTool().setKeepSource(false);
    CHECK_FALSE(interKeepCheck->isChecked());

    // Selecting 2nd overlapping brush enables Union & Intersect Apply buttons
    mdl::selectNodes(map, {overlapBrush});
    CHECK(unionApplyBtn->isEnabled());
    CHECK(interApplyBtn->isEnabled());

    // Clicking Union Apply button executes true boolean union on the 2 overlapping brushes
    palette.toolButton(GeometryToolsPalette::ToolSlot::Union)->click();
    REQUIRE(toolBox.booleanUnionToolActive());
    unionApplyBtn->click();
    CHECK(map.selection().brushes.size() == 1u);

    // Verify ActionManager & ToolDescriptor registrations
    ActionManager actionManager;
    const auto itSub = actionManager.actionsMap().find("Menu/Edit/Tools/Boolean Subtract Tool");
    const auto itUnion = actionManager.actionsMap().find("Menu/Edit/Tools/Boolean Union Tool");
    const auto itInter = actionManager.actionsMap().find("Menu/Edit/Tools/Boolean Intersect Tool");
    const auto itPerform = actionManager.actionsMap().find("Controls/Map view/Perform boolean");
    REQUIRE(itSub != actionManager.actionsMap().end());
    REQUIRE(itUnion != actionManager.actionsMap().end());
    REQUIRE(itInter != actionManager.actionsMap().end());
    REQUIRE(itPerform != actionManager.actionsMap().end());
    CHECK((itPerform->second.actionContext() & ActionContext::BooleanTool) != 0);
    CHECK(
      itPerform->second.preference().defaultValue
      == std::vector<KeySequence>{KeySequence{"Return"}});

    const auto* subDesc = findToolDescriptor("boolean_subtract");
    const auto* unionDesc = findToolDescriptor("boolean_union");
    const auto* interDesc = findToolDescriptor("boolean_intersect");
    REQUIRE(subDesc != nullptr);
    REQUIRE(unionDesc != nullptr);
    REQUIRE(interDesc != nullptr);
    CHECK(subDesc->showInRadialQuickAccess);
    CHECK(subDesc->topToolbarEligible);
    CHECK(unionDesc->showInRadialQuickAccess);
    CHECK(unionDesc->topToolbarEligible);
    CHECK(interDesc->showInRadialQuickAccess);
    CHECK(interDesc->topToolbarEligible);
  }

  SECTION("BrushToolPalette preserves Curve page on Esc and disables Apply on Freeform or VertexTool")
  {
    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushNode});

    BrushToolPalette brushPalette{document, toolBox};

    // Freeform mode disables Apply
    toolBox.toggleAssembleBrushTool();
    REQUIRE(toolBox.assembleBrushToolActive());
    REQUIRE_FALSE(toolBox.assembleBrushTool().shapeKind().has_value());
    CHECK_FALSE(brushPalette.applyButton()->isEnabled());
    CHECK(brushPalette.applyButton()->isHidden());

    // Selecting Cylinder enables Apply, then VertexTool disables it
    brushPalette.shapeButton(DrawShapeToolExtensionKind::Cylinder)->click();
    REQUIRE(brushPalette.applyButton()->isEnabled());
    toolBox.toggleVertexTool();
    REQUIRE(toolBox.vertexToolActive());
    CHECK_FALSE(brushPalette.applyButton()->isEnabled());
    toolBox.toggleVertexTool();
    REQUIRE_FALSE(toolBox.vertexToolActive());

    // Switching to Curve shows the Curve page (slot 9), and disarming preserves the Curve page with all buttons unchecked
    brushPalette.curveButton()->click();
    REQUIRE(toolBox.curveShapeToolActive());
    CHECK(brushPalette.currentPageIndex() == 9);
    CHECK(brushPalette.curveButton()->isChecked());
    CHECK_FALSE(brushPalette.applyButton()->isEnabled());

    toolBox.toggleCurveShapeTool();
    REQUIRE_FALSE(toolBox.curveShapeToolActive());
    REQUIRE_FALSE(toolBox.assembleBrushToolActive());
    CHECK(brushPalette.currentPageIndex() == 9);
    CHECK_FALSE(brushPalette.curveButton()->isChecked());
    CHECK_FALSE(brushPalette.shapeButton(std::nullopt)->isChecked());
    for (const auto kind : DrawShapeToolExtensionKinds)
    {
      CHECK_FALSE(brushPalette.shapeButton(kind)->isChecked());
    }
  }

  SECTION("Drag-based multi-selection keeps GeometryToolsPalette and BrushToolPalette buttons enabled")
  {
    auto* brush2 = new mdl::BrushNode{
      builder.createCube(64.0, "texture") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {brush2}}});
    mdl::deselectAll(map);

    BrushToolPalette brushPalette{document, toolBox};
    brushPalette.shapeButton(DrawShapeToolExtensionKind::Cylinder)->click();

    struct DummyTool : public Tool
    {
      DummyTool()
        : Tool{true}
      {
      }
    };

    struct LambdaDragTracker : public GestureTracker
    {
      std::function<void()> onUpdate;
      std::function<void()> onEnd;
      std::function<void()> onCancel;

      bool update(const InputState&) override
      {
        if (onUpdate)
        {
          onUpdate();
        }
        return true;
      }

      void end(const InputState&) override
      {
        if (onEnd)
        {
          onEnd();
        }
      }

      void cancel() override
      {
        if (onCancel)
        {
          onCancel();
        }
      }
    };

    struct LambdaDragController : public ToolController
    {
      DummyTool& dummyTool;
      std::function<std::unique_ptr<GestureTracker>()> makeTracker;

      LambdaDragController(
        DummyTool& t, std::function<std::unique_ptr<GestureTracker>()> factory)
        : dummyTool{t}
        , makeTracker{std::move(factory)}
      {
      }

      Tool& tool() override { return dummyTool; }
      const Tool& tool() const override { return dummyTool; }
      std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState&) override
      {
        return makeTracker();
      }
    };

    auto checkAllGeometryButtonsEnabled = [&]() {
      for (int i = 0; i < 9; ++i)
      {
        CHECK(palette.toolButton(static_cast<GeometryToolsPalette::ToolSlot>(i))->isEnabled());
      }
    };

    DummyTool dummyTool;
    const auto inputState = InputState{0.0f, 0.0f};

    // 1. Marquee-style selection: selectNodes fires inside GestureTracker::end()
    {
      ToolChain chain;
      chain.append(std::make_unique<LambdaDragController>(dummyTool, [&]() {
        auto tracker = std::make_unique<LambdaDragTracker>();
        tracker->onEnd = [&]() {
          mdl::selectNodes(map, {brushNode, brush2});
        };
        return tracker;
      }));

      toolBox.startMouseDrag(chain, inputState);
      REQUIRE(toolBox.dragging());
      toolBox.endMouseDrag(inputState);
      REQUIRE_FALSE(toolBox.dragging());
      REQUIRE(map.selection().brushes.size() == 2u);

      checkAllGeometryButtonsEnabled();
      CHECK(brushPalette.applyButton()->isEnabled());

      // Clicking a widget icon actually activates the tool
      palette.toolButton(GeometryToolsPalette::ToolSlot::Bevel)->click();
      CHECK(toolBox.bevelToolActive());
      toolBox.toggleBevelTool();
      REQUIRE_FALSE(toolBox.bevelToolActive());
    }

    // 2. Paint-select-style drag: selectNodes fires during update(), end() only commits
    {
      mdl::deselectAll(map);
      ToolChain chain;
      chain.append(std::make_unique<LambdaDragController>(dummyTool, [&]() {
        auto tracker = std::make_unique<LambdaDragTracker>();
        tracker->onUpdate = [&]() {
          mdl::selectNodes(map, {brushNode, brush2});
        };
        return tracker;
      }));

      toolBox.startMouseDrag(chain, inputState);
      REQUIRE(toolBox.dragging());
      toolBox.mouseDrag(inputState);
      // Mid-drag buttons are disabled because dragging() == true
      CHECK_FALSE(palette.toolButton(GeometryToolsPalette::ToolSlot::Shear)->isEnabled());

      toolBox.endMouseDrag(inputState);
      REQUIRE_FALSE(toolBox.dragging());
      REQUIRE(map.selection().brushes.size() == 2u);

      checkAllGeometryButtonsEnabled();
      CHECK(brushPalette.applyButton()->isEnabled());

      palette.toolButton(GeometryToolsPalette::ToolSlot::Clip)->click();
      CHECK(toolBox.clipToolActive());
      toolBox.toggleClipTool();
      REQUIRE_FALSE(toolBox.clipToolActive());
    }

    // 3. Cancelled drag after mid-drag selection re-enables all buttons immediately
    {
      mdl::deselectAll(map);
      ToolChain chain;
      chain.append(std::make_unique<LambdaDragController>(dummyTool, [&]() {
        auto tracker = std::make_unique<LambdaDragTracker>();
        tracker->onUpdate = [&]() {
          mdl::selectNodes(map, {brushNode, brush2});
        };
        return tracker;
      }));

      toolBox.startMouseDrag(chain, inputState);
      toolBox.mouseDrag(inputState);
      CHECK_FALSE(palette.toolButton(GeometryToolsPalette::ToolSlot::Sweep)->isEnabled());

      toolBox.cancelMouseDrag();
      REQUIRE_FALSE(toolBox.dragging());
      checkAllGeometryButtonsEnabled();
    }
  }
}

} // namespace tb::ui
