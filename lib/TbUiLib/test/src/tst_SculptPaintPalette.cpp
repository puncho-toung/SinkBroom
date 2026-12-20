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
#include <QCloseEvent>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QKeyEvent>
#include <QLabel>
#include <QSlider>
#include <QStackedLayout>
#include <QToolButton>
#include <QWidget>

#include "mdl/BezierPatch.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/Grid.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchNode.h"
#include "mdl/WorldNode.h"
#include "ui/ActionContext.h"
#include "ui/CatchConfig.h"
#include "ui/ExtrudeTool.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/MapViewToolBox.h"
#include "ui/MarqueeSelectTool.h"
#include "ui/MoveObjectsTool.h"
#include "ui/SculptPaintPalette.h"
#include "ui/SculptPaintTool.h"

#include "kd/result.h"

#include "vm/bbox.h"

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{

TEST_CASE("SculptPaintPalette.ToolBoxContextAndWidgetSync")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* brushNode = new mdl::BrushNode{
    builder.createCuboid(vm::bbox3d{{-64, -64, 0}, {64, 64, 64}}, "stone")
    | kdl::value()};
  auto* entityNode = new mdl::EntityNode{mdl::Entity{{{"classname", "light"}}}};
  mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushNode, entityNode}}});

  QWidget host;
  auto* bookLayout = new QStackedLayout{&host};
  MapViewToolBox toolBox{document, bookLayout};

  SECTION("SculptPaintTool can arm with any selection and suppresses move/extrude")
  {
    CHECK(toolBox.canToggleSculptPaintTool());

    mdl::selectNodes(map, {entityNode});
    CHECK(toolBox.canToggleSculptPaintTool());

    mdl::deselectAll(map);
    mdl::selectNodes(map, {brushNode});
    CHECK(toolBox.canToggleSculptPaintTool());

    toolBox.toggleSculptPaintTool();
    CHECK(toolBox.sculptPaintToolActive());
    CHECK(toolBox.hasActiveModalTool());
    CHECK_FALSE(toolBox.anyModalToolActive());
    CHECK_FALSE(toolBox.moveObjectsTool().active());
    CHECK_FALSE(toolBox.extrudeTool().active());
    CHECK(toolBox.marqueeSelectTool().active());

    // ActionContext::SculptPaintTool keeps move/grid/undo/flip unlocked (D20),
    // while scoping [, ], O exclusively to SculptPaintTool and excluding other modal tools.
    const auto activeCtx =
      ActionContext::View3D | ActionContext::SculptPaintTool | ActionContext::NodeSelection;
    const auto arrowMoveCtx =
      ActionContext::AnyView | ActionContext::NodeSelection | ActionContext::SweepTool
      | ActionContext::SculptPaintTool | ActionContext::NoTool;
    const auto anyToolCtx =
      ActionContext::AnyView | ActionContext::AnyOrNoSelection | ActionContext::AnyTool;
    const auto sculptSizeCtx =
      ActionContext::AnyView | ActionContext::AnyOrNoSelection
      | ActionContext::SculptPaintTool;
    const auto sweepOnlyCtx =
      ActionContext::AnyView | ActionContext::AnyOrNoSelection | ActionContext::SweepTool;

    CHECK(actionContextMatches(arrowMoveCtx, activeCtx));
    CHECK(actionContextMatches(anyToolCtx, activeCtx));
    CHECK(actionContextMatches(sculptSizeCtx, activeCtx));
    CHECK_FALSE(actionContextMatches(sweepOnlyCtx, activeCtx));

    toolBox.toggleSculptPaintTool();
    CHECK_FALSE(toolBox.sculptPaintToolActive());
    CHECK(toolBox.moveObjectsTool().active());
    CHECK(toolBox.marqueeSelectTool().active());

    // Patch-only and mixed brush+patch selections also allow SculptPaintTool
    std::vector<mdl::BezierPatch::Point> cps;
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
    auto* patchNode =
      new mdl::PatchNode{mdl::BezierPatch{3u, 3u, std::move(cps), "stone"}};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {patchNode}}});
    mdl::deselectAll(map);
    mdl::selectNodes(map, {patchNode});
    CHECK(toolBox.canToggleSculptPaintTool());
    mdl::selectNodes(map, {brushNode});
    CHECK(toolBox.canToggleSculptPaintTool());
  }

  SECTION("SculptPaintPalette syncs bidirectionally with SculptPaintTool and material")
  {
    auto& tool = toolBox.sculptPaintTool();
    SculptPaintPalette palette{document, tool};

    CHECK(palette.selectedOperation() == mdl::SculptOperation::Raise);
    CHECK(palette.selectedShape() == mdl::SculptShape::Circle);
    CHECK(palette.snapToGridChecked());

    // Mutate via tool -> updates palette
    tool.setOperation(mdl::SculptOperation::Smooth);
    tool.setShape(mdl::SculptShape::Hexagon);
    tool.setSize(512.0);
    tool.setIntensity(32.0);
    tool.setSnapToGrid(false);
    tool.setAlsoPaint(true);

    CHECK(palette.selectedOperation() == mdl::SculptOperation::Smooth);
    CHECK(palette.selectedShape() == mdl::SculptShape::Hexagon);
    CHECK(palette.selectedSize() == 512.0);
    CHECK(palette.selectedIntensity() == 32.0);
    CHECK_FALSE(palette.snapToGridChecked());
    CHECK(palette.alsoPaintChecked());

    // Mutate via palette controls -> updates tool & displays grid size readout
    auto* snapBtn = palette.findChild<QToolButton*>("SculptPaintPalette_SnapToGrid");
    auto* snapNowBtn = palette.findChild<QToolButton*>("SculptPaintPalette_SnapNow");
    REQUIRE(snapBtn != nullptr);
    REQUIRE(snapNowBtn != nullptr);
    CHECK(snapBtn->text() == "Snap: Off");
    snapBtn->click();
    CHECK(tool.snapToGrid());
    CHECK(palette.snapToGridChecked());
    CHECK(snapBtn->text() == "Snap: On (16 u)");

    map.grid().setSize(5); // 32 units
    CHECK(snapBtn->text() == "Snap: On (32 u)");
    map.grid().setSize(4); // restore 16 units

    // Off-grid vertex snapped by clicking Snap Now button
    mdl::selectNodes(map, {brushNode});
    tool.setOperation(mdl::SculptOperation::Raise);
    tool.setSnapToGrid(false);
    tool.setSize(512.0);
    tool.setIntensity(5.0);
    REQUIRE(tool.activate());
    REQUIRE(tool.beginStroke(mdl::makeSculptFrame({0, 0, 64}, {0, 0, 1})));
    tool.applyStrokeStep({0, 0, 64});
    REQUIRE(tool.endStroke());
    CHECK(brushNode->brush().bounds().max.z() > 64.0);
    CHECK(brushNode->brush().bounds().max.z() < 70.0);

    snapNowBtn->click();
    CHECK(brushNode->brush().bounds().max.z() == 64.0);
    tool.deactivate();

    // Mutate via palette controls -> updates tool
    auto* alsoCheck = palette.findChild<QCheckBox*>();
    REQUIRE(alsoCheck != nullptr);
    alsoCheck->setChecked(false);
    CHECK_FALSE(tool.alsoPaint());

    auto* combo = palette.findChild<QComboBox*>();
    REQUIRE(combo != nullptr);
    CHECK(combo->focusPolicy() == Qt::NoFocus);
    combo->setCurrentIndex(static_cast<int>(mdl::SculptShape::Trapezoid));
    CHECK(tool.shape() == mdl::SculptShape::Trapezoid);

    // Ramp & Flatten operation buttons and Triangle size shortcuts ([ / ] / O)
    auto* rampBtn = static_cast<QToolButton*>(nullptr);
    auto* flattenBtn = static_cast<QToolButton*>(nullptr);
    for (auto* btn : palette.findChildren<QToolButton*>())
    {
      if (btn->text() == "Ramp")
      {
        rampBtn = btn;
      }
      else if (btn->text() == "Flatten")
      {
        flattenBtn = btn;
      }
    }
    REQUIRE(rampBtn != nullptr);
    REQUIRE(flattenBtn != nullptr);
    rampBtn->click();
    CHECK(tool.operation() == mdl::SculptOperation::Ramp);
    flattenBtn->click();
    CHECK(tool.operation() == mdl::SculptOperation::Level);

    combo->setCurrentIndex(static_cast<int>(mdl::SculptShape::Triangle));
    REQUIRE(tool.shape() == mdl::SculptShape::Triangle);

    SculptPaintDockWidget dock;
    auto* dockedPalette = new SculptPaintPalette{document, tool, &dock};
    dock.setWidget(dockedPalette);

    const double sizeBeforeGrow = tool.size();
    CHECK(dockedPalette->handleShortcutKey(Qt::Key_BracketRight));
    const double sizeGrown = tool.size();
    CHECK(sizeGrown > sizeBeforeGrow);

    // Dock no longer hardcodes [ / ] / O in keyPressEvent (shortcuts route through ActionManager)
    QKeyEvent decKey{QEvent::KeyPress, Qt::Key_BracketLeft, Qt::NoModifier};
    QCoreApplication::sendEvent(&dock, &decKey);
    CHECK_FALSE(decKey.isAccepted());
    CHECK(dockedPalette->handleShortcutKey(Qt::Key_BracketLeft));
    CHECK(tool.size() < sizeGrown);

    CHECK(dockedPalette->handleShortcutKey(Qt::Key_O));
    CHECK(tool.shape() == mdl::SculptShape::Hexagon);

    const auto spinBoxes = palette.findChildren<QDoubleSpinBox*>();
    REQUIRE(spinBoxes.size() == 2);
    spinBoxes[0]->setValue(256.0);
    spinBoxes[1]->setValue(48.0);
    CHECK(tool.size() == 256.0);
    CHECK(tool.intensity() == 48.0);

    // Material change updates palette label without crashing
    map.setCurrentMaterialName("textures/terrain/moss");
  }

  SECTION("SculptPaintDockWidget emits closedByUser only on non-tool close")
  {
    SculptPaintDockWidget dock;
    int closedCount = 0;
    QObject::connect(&dock, &SculptPaintDockWidget::closedByUser, [&]() { ++closedCount; });

    dock.show();
    dock.hideFromTool();
    CHECK(closedCount == 0);

    dock.show();
    QCloseEvent ev;
    QCoreApplication::sendEvent(&dock, &ev);
    CHECK(closedCount == 1);
  }
}

} // namespace tb::ui
