/*
 Copyright (C) 2026 NecroGame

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

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QTest>
#include <QToolButton>

#include "SidebarTestUtils.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/Map_Selection.h"
#include "mdl/Selection.h"
#include "ui/CatchConfig.h"
#include "ui/MapDocument.h"
#include "ui/MapViewToolBox.h"
#include "ui/TerrainPanel.h"

#include "vm/bbox.h"

#include <algorithm>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{

TEST_CASE("TerrainPanel")
{
  auto fixture = SidebarContextFixture{mdl::Doom3BFGFixtureConfig};
  auto& map = fixture.document().map();
  map.setCurrentMaterialName("textures/rock/sand");

  auto panel = TerrainPanel{fixture.context()};
  const auto spin = [&](const QString& name) {
    return panel.findChild<QSpinBox*>("TerrainPanel_" + name);
  };
  const auto combo = [&](const QString& name) {
    return panel.findChild<QComboBox*>("TerrainPanel_" + name);
  };
  const auto button = [&](const QString& name) {
    return panel.findChild<QToolButton*>("TerrainPanel_" + name);
  };
  auto* create = panel.findChild<QPushButton*>("TerrainPanel_Create");
  const auto choose = [&](const QString& name, const QString& text) {
    auto* box = combo(name);
    box->setCurrentIndex(box->findText(text));
    emit box->activated(box->currentIndex());
  };
  auto* summary = panel.findChild<QLabel*>("TerrainPanel_Summary");

  panel.resize(340, 900);
  panel.show();
  panel.panelShown();
  REQUIRE(QTest::qWaitFor([&]() { return summary->text().contains("brushes"); }));

  SECTION("the icon")
  {
    checkGreyscaleIcon(panel.iconPath());
  }

  SECTION("nothing is in the map until Create, then plain selected brushes")
  {
    CHECK(!map.modified());

    fixture.context().toolBox.toggleRotateTool();
    create->click();
    CHECK(map.selection().hasOnlyBrushes());
    CHECK(!map.selection().brushes.empty());
    CHECK(!fixture.context().toolBox.anyModalToolActive());
    CHECK(std::ranges::all_of(map.selection().brushes, [](const auto* brushNode) {
      return std::ranges::all_of(brushNode->brush().faces(), [](const auto& face) {
        return face.materialName() == "textures/rock/sand";
      });
    }));

    map.undoCommand();
    CHECK(!map.modified());
  }

  SECTION("a cliff material stays when the current material changes")
  {
    button("CliffUseCurrent")->click();
    map.setCurrentMaterialName("textures/rock/grass");
    CHECK(
      panel.findChild<QWidget*>("TerrainPanel_GroundMaterial")->toolTip()
      == "textures/rock/grass");

    // Create does not wait for the preview
    choose("Landform", "Flat");
    create->click();
    for (const auto& face : map.selection().brushes.front()->brush().faces())
    {
      CHECK(
        face.materialName()
        == (face.normal().z() > 0.5 ? "textures/rock/grass" : "textures/rock/sand"));
    }
  }

  SECTION("only the settings that the landform uses are shown")
  {
    CHECK(spin("Size")->isVisibleTo(&panel));
    CHECK(!spin("Wind")->isVisibleTo(&panel));
    CHECK(!spin("Levels")->isVisibleTo(&panel));
    choose("Landform", "Dunes");
    CHECK(spin("Wind")->isVisibleTo(&panel));
    choose("Landform", "Terraces");
    CHECK(spin("Levels")->isVisibleTo(&panel));
    CHECK(!spin("Height")->isVisibleTo(&panel));
    choose("Landform", "Caldera");
    auto* ringDecay = panel.findChild<QDoubleSpinBox*>("TerrainPanel_RingDecay");
    REQUIRE(ringDecay != nullptr);
    CHECK(spin("Rings")->isVisibleTo(&panel));
    CHECK(!ringDecay->isVisibleTo(&panel));
    spin("Rings")->setValue(3);
    CHECK(ringDecay->isVisibleTo(&panel));

    choose("Landform", "Cavern");
    auto* speleothems = panel.findChild<QDoubleSpinBox*>("TerrainPanel_Speleothems");
    REQUIRE(speleothems != nullptr);
    CHECK(combo("CavernSurface")->isVisibleTo(&panel));
    CHECK(speleothems->isVisibleTo(&panel));
    CHECK(!spin("CavernClearance")->isVisibleTo(&panel));
    choose("CavernSurface", "Floor & ceiling");
    CHECK(spin("CavernClearance")->isVisibleTo(&panel));
    choose("CavernSurface", "Ceiling (stalactites)");
    CHECK(!spin("CavernClearance")->isVisibleTo(&panel));
    create->click();
    CHECK(map.selection().hasOnlyBrushes());
    CHECK(!map.selection().brushes.empty());
    map.undoCommand();

    choose("Landform", "Fjords");
    auto* channelWidth = panel.findChild<QDoubleSpinBox*>("TerrainPanel_ChannelWidth");
    REQUIRE(channelWidth != nullptr);
    CHECK(channelWidth->isVisibleTo(&panel));
    CHECK(spin("Wind")->isVisibleTo(&panel));

    choose("Landform", "River delta");
    CHECK(channelWidth->isVisibleTo(&panel));
    CHECK(spin("Wind")->isVisibleTo(&panel));

    choose("Landform", "Flat");
    CHECK(!spin("Size")->isVisibleTo(&panel));
    CHECK(!spin("Rings")->isVisibleTo(&panel));
    CHECK(!combo("CavernSurface")->isVisibleTo(&panel));
    CHECK(!channelWidth->isVisibleTo(&panel));
    CHECK(spin("Ground")->isVisibleTo(&panel));
  }

  SECTION("the terrain fills the selection's bounds")
  {
    CHECK(!button("SelectionBounds")->isEnabled());
    choose("Landform", "Flat");
    spin("X")->setValue(1024);
    spin("Y")->setValue(-512);
    spin("Width")->setValue(512);
    spin("Depth")->setValue(256);
    spin("Bottom")->setValue(64);
    create->click();
    const auto bounds = *map.selectionBounds();
    CHECK(bounds == vm::bbox3d{{1024, -512, 64}, {1536, -256, 256}});

    spin("X")->setValue(0);
    spin("Width")->setValue(4096);
    spin("Bottom")->setValue(0);
    button("SelectionBounds")->click();
    CHECK(spin("X")->value() == 1024);
    CHECK(spin("Width")->value() == 512);
    CHECK(spin("Depth")->value() == 256);
    CHECK(spin("Bottom")->value() == 64);
  }

  SECTION("terrain past the edge of the world cannot be created")
  {
    // it would touch the edge
    const auto edge = int(map.worldBounds().max.x());
    spin("X")->setValue(edge - 4096);
    create->click();
    CHECK(summary->text().contains("edge of the world"));
    CHECK(!create->isEnabled());
    CHECK(!map.modified());

    spin("X")->setValue(edge - 4096 - 128);
    create->click();
    CHECK(map.selection().hasOnlyBrushes());
  }

  SECTION("a landform keeps its shape, and the ground stays above the bottom")
  {
    spin("Height")->setValue(800);
    choose("Landform", "Hills");
    CHECK(spin("Height")->value() == 800);

    spin("Bottom")->setValue(1024);
    choose("Landform", "Dunes");
    CHECK(spin("Ground")->value() == 1280);
    CHECK(spin("Height")->value() == 224);
    choose("Landform", "Hills");
    CHECK(spin("Height")->value() == 800);
    button("Defaults")->click();
    CHECK(spin("Height")->value() == 320);
    CHECK(spin("Ground")->value() == 1280);

    choose("Landform", "Ridges");
    CHECK(combo("BrushWidth")->currentText() == "256");
    choose("Landform", "Hills");
    CHECK(combo("BrushWidth")->currentText() == "128");
    choose("BrushWidth", "256");
    choose("Landform", "Dunes");
    CHECK(combo("BrushWidth")->currentText() == "256");

    spin("Ground")->setValue(512);
    create->click();
    CHECK(summary->text().contains("above Bottom"));
    CHECK(!map.modified());
  }
}

// run by name: writes a picture of the panel for each landform into the working directory
TEST_CASE("TerrainPanel pictures", "[.][terrain-pictures]")
{
  auto fixture = SidebarContextFixture{mdl::Doom3BFGFixtureConfig};
  fixture.document().map().setCurrentMaterialName(
    "polyhaven/terrain/rock/coast_sand_05");
  auto panel = TerrainPanel{fixture.context()};
  panel.resize(340, 980);
  panel.show();
  panel.panelShown();
  auto* landform = panel.findChild<QComboBox*>("TerrainPanel_Landform");
  for (int i = 0; i < landform->count(); ++i)
  {
    landform->setCurrentIndex(i);
    emit landform->activated(i);
    QTest::qWait(400);
    panel.grab().save(QString{"terrain-panel-%1.png"}.arg(landform->currentText()));
  }
}

} // namespace tb::ui
