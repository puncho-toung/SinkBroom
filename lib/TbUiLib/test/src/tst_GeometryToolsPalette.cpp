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

#include <QCheckBox>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedLayout>
#include <QToolButton>
#include <QWidget>

#include "mdl/BezierPatch.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchNode.h"
#include "mdl/Polyhedron3.h"
#include "mdl/WorldNode.h"
#include "ui/Action.h"
#include "ui/ActionContext.h"
#include "ui/ActionManager.h"
#include "ui/ActionMenu.h"
#include "ui/AssembleBrushTool.h"
#include "ui/AssemblePatchTool.h"
#include "ui/BevelTool.h"
#include "ui/BrushToolPalette.h"
#include "ui/CatchConfig.h"
#include "ui/ExtrudeTool.h"
#include "ui/GeometryToolsPalette.h"
#include "ui/InsetTool.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/MapViewToolBox.h"
#include "ui/PatchToolPalette.h"
#include "ui/SweepTool.h"
#include "ui/SweepToolPage.h"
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

    palette.toolButton(GeometryToolsPalette::ToolSlot::Sweep)->click();
    CHECK(toolBox.sweepToolActive());
    CHECK(palette.currentPageIndex() == 2);

    palette.toolButton(GeometryToolsPalette::ToolSlot::Bevel)->click();
    CHECK(toolBox.bevelToolActive());
    CHECK(palette.currentPageIndex() == 3);

    palette.toolButton(GeometryToolsPalette::ToolSlot::Twist)->click();
    CHECK(toolBox.twistToolActive());
    CHECK(palette.currentPageIndex() == 4);

    palette.toolButton(GeometryToolsPalette::ToolSlot::Bend)->click();
    CHECK(toolBox.bendToolActive());
    CHECK(palette.currentPageIndex() == 5);

    palette.toolButton(GeometryToolsPalette::ToolSlot::Inset)->click();
    CHECK(toolBox.insetToolActive());
    CHECK(palette.currentPageIndex() == 6);

    // Toggling off restores page 0
    palette.toolButton(GeometryToolsPalette::ToolSlot::Inset)->click();
    CHECK_FALSE(toolBox.anyGeometryToolActive());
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

    // ActionManager includes NoSelection | InsetTool arrow nudge actions
    const auto itNudge = actionManager.actionsMap().find(
      "Controls/Map view/Move inset volume up; Move inset volume forward");
    REQUIRE(itNudge != actionManager.actionsMap().end());
    CHECK((itNudge->second.actionContext() & ActionContext::InsetTool) != 0);
    CHECK((itNudge->second.actionContext() & ActionContext::NoSelection) != 0);
  }

  SECTION("Bevel buttons sync with edge selection, Sweep syncs with SweepToolPage, and deactivateGeometryTools spares VertexTool")
  {
    palette.toolButton(GeometryToolsPalette::ToolSlot::Bevel)->click();
    QPushButton* applyBtn = nullptr;
    QPushButton* clearBtn = nullptr;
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
    }
    REQUIRE(applyBtn != nullptr);
    REQUIRE(clearBtn != nullptr);
    CHECK_FALSE(applyBtn->isEnabled());
    CHECK_FALSE(clearBtn->isEnabled());

    toolBox.bevelTool().setRadius(8.0);
    toolBox.bevelTool().selectEdge(brushNode, vm::segment3d{{32, -32, 64}, {32, 32, 64}}, false);
    CHECK(applyBtn->isEnabled());
    CHECK(clearBtn->isEnabled());
    clearBtn->click();
    CHECK_FALSE(applyBtn->isEnabled());
    CHECK_FALSE(clearBtn->isEnabled());

    SweepToolPage sweepPage{toolBox.sweepTool()};
    toolBox.sweepTool().setParameters(
      SweepParameters{12, 1, SweepPathMode::Arc, SweepAlignment::Free});
    auto pageSpins = sweepPage.findChildren<QSpinBox*>();
    REQUIRE(!pageSpins.isEmpty());
    CHECK(pageSpins.first()->value() == 12);

    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushNode});
    toolBox.toggleVertexTool();
    REQUIRE(toolBox.vertexToolActive());
    toolBox.deactivateGeometryTools();
    CHECK(toolBox.vertexToolActive());
  }

  SECTION("InsetTool locks selection context, clears volume on exit, and routes tool undo")
  {
    CHECK_FALSE(map.editorContext().blockSelection());

    palette.toolButton(GeometryToolsPalette::ToolSlot::Inset)->click();
    REQUIRE(toolBox.insetToolActive());
    CHECK(map.editorContext().blockSelection());

    toolBox.insetTool().commitPolyhedronChange(
      mdl::Polyhedron3{}, mdl::Polyhedron3{std::vector<vm::vec3d>{{0, 0, 64}}}, "Add Inset Vertex");
    CHECK(toolBox.insetTool().hasDrawingShape());
    CHECK(toolBox.canUndoTool());
    REQUIRE(toolBox.undoTool());
    CHECK_FALSE(toolBox.insetTool().hasDrawingShape());
    CHECK(toolBox.canRedoTool());
    REQUIRE(toolBox.redoTool());
    CHECK(toolBox.insetTool().hasDrawingShape());

    REQUIRE(toolBox.insetTool().setVolumeFromBounds(vm::bbox3d{{-16, -16, 0}, {16, 16, 64}}));
    CHECK(toolBox.insetTool().hasVolume());

    // Backing out of InsetTool clears both pseudo-volume and blockSelection
    palette.toolButton(GeometryToolsPalette::ToolSlot::Inset)->click();
    CHECK_FALSE(toolBox.insetToolActive());
    CHECK_FALSE(toolBox.insetTool().hasVolume());
    CHECK_FALSE(toolBox.insetTool().hasDrawingShape());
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
    REQUIRE(brushPalette.applyButton()->isEnabled());

    brushPalette.shapeButton(DrawShapeToolExtensionKind::QuadSphere)->click();
    CHECK(toolBox.assembleBrushTool().shapeKind() == DrawShapeToolExtensionKind::QuadSphere);
    CHECK(brushPalette.currentPageIndex() == 8);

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
}

} // namespace tb::ui
