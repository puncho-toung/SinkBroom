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

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QToolButton>
#include <QWidget>

#include "base/NotifierConnection.h"
#include "ui/AssembleBrushTool.h"
#include "ui/BrushToolPalette.h"
#include "ui/CatchConfig.h"
#include "ui/DrawShapeToolExtensionKind.h"
#include "ui/DrawShapeToolExtensionPages.h"
#include "ui/DrawShapeToolParameters.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string>
#include <utility>
#include <vector>

namespace tb::ui
{

TEST_CASE("DrawShapeToolStairsExtensionPage.controlsPerStyle")
{
  using StairStyle = DrawShapeToolParameters::StairStyle;

  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto parameters = DrawShapeToolParameters{};
  auto page = DrawShapeToolStairsExtensionPage{document, parameters};
  parameters.parametersDidChangeNotifier();

  const auto controlNames = std::array<const char*, 7>{
    "stairThickness",
    "spiralTurn",
    "spiralTurnDirection",
    "spiralStepShape",
    "spiralInnerRadius",
    "alienDepth",
    "alienSegments",
  };

  const auto visibleControls = [&]() {
    auto result = std::vector<std::string>{};
    for (const auto* name : controlNames)
    {
      const auto* widget = page.findChild<QWidget*>(name);
      REQUIRE(widget != nullptr);
      if (!widget->isHidden())
      {
        result.emplace_back(name);
      }
    }
    return result;
  };

  SECTION("each control has a tooltip")
  {
    for (const auto* name : controlNames)
    {
      const auto* widget = page.findChild<QWidget*>(name);
      REQUIRE(widget != nullptr);
      const auto children =
        widget->findChildren<QWidget*>(QString{}, Qt::FindDirectChildrenOnly);
      // a label and its control
      CHECK(children.size() == 2);
      for (const auto* child : children)
      {
        CHECK(!child->toolTip().isEmpty());
      }
    }
  }

  SECTION("only the controls of the chosen style are shown")
  {
    const auto expected = std::array{
      std::pair{StairStyle::HorizontalLayers, std::vector<std::string>{}},
      std::pair{StairStyle::VerticalColumns, std::vector<std::string>{}},
      std::pair{StairStyle::Floating, std::vector<std::string>{"stairThickness"}},
      std::pair{
        StairStyle::Spiral,
        std::vector<std::string>{
          "spiralTurn", "spiralTurnDirection", "spiralStepShape", "spiralInnerRadius"}},
      std::pair{StairStyle::Alien, std::vector<std::string>{"alienDepth", "alienSegments"}},
    };

    for (const auto& [style, names] : expected)
    {
      parameters.setStairStyle(style);
      CHECK(visibleControls() == names);
    }
  }

  SECTION("the style dropdown lists the presets in order and sets the style")
  {
    auto* styleComboBox = page.findChild<QComboBox*>("stairStyleComboBox");
    REQUIRE(styleComboBox != nullptr);
    REQUIRE(styleComboBox->count() == 5);
    CHECK(styleComboBox->itemText(0) == "Horizontal Layers");
    CHECK(styleComboBox->itemText(1) == "Vertical Columns");
    CHECK(styleComboBox->itemText(2) == "Floating");
    CHECK(styleComboBox->itemText(3) == "Spiral");
    CHECK(styleComboBox->itemText(4) == "Alien");

    styleComboBox->setCurrentIndex(3);
    CHECK(parameters.stairStyle() == StairStyle::Spiral);
    CHECK(
      visibleControls()
      == std::vector<std::string>{
        "spiralTurn", "spiralTurnDirection", "spiralStepShape", "spiralInnerRadius"});

    styleComboBox->setCurrentIndex(4);
    CHECK(parameters.stairStyle() == StairStyle::Alien);

    styleComboBox->setCurrentIndex(2);
    CHECK(parameters.stairStyle() == StairStyle::Floating);

    styleComboBox->setCurrentIndex(1);
    CHECK(parameters.stairStyle() == StairStyle::VerticalColumns);
    CHECK(visibleControls().empty());

    styleComboBox->setCurrentIndex(0);
    CHECK(parameters.stairStyle() == StairStyle::HorizontalLayers);
  }

  SECTION("the controls show and set the parameters")
  {
    auto* turnBox = page.findChild<QWidget*>("spiralTurn")->findChild<QDoubleSpinBox*>();
    auto* stepShapeBox =
      page.findChild<QWidget*>("spiralStepShape")->findChild<QComboBox*>();
    auto* turnDirectionBox =
      page.findChild<QWidget*>("spiralTurnDirection")->findChild<QComboBox*>();
    auto* segmentsBox = page.findChild<QWidget*>("alienSegments")->findChild<QSpinBox*>();
    auto* thicknessBox =
      page.findChild<QWidget*>("stairThickness")->findChild<QDoubleSpinBox*>();
    REQUIRE(turnBox != nullptr);
    REQUIRE(stepShapeBox != nullptr);
    REQUIRE(turnDirectionBox != nullptr);
    REQUIRE(segmentsBox != nullptr);
    REQUIRE(thicknessBox != nullptr);

    CHECK(turnBox->value() == 360.0);
    CHECK(thicknessBox->value() == 8.0);
    CHECK(segmentsBox->value() == 4);
    CHECK(stepShapeBox->count() == 3);

    parameters.setSpiralTurn(720.0);
    CHECK(turnBox->value() == 720.0);

    turnBox->setValue(450.0);
    CHECK(parameters.spiralTurn() == 450.0);

    stepShapeBox->setCurrentIndex(2);
    CHECK(
      parameters.spiralStepShape()
      == DrawShapeToolParameters::SpiralStepShape::RotatedBlocks);

    turnDirectionBox->setCurrentIndex(1);
    CHECK(parameters.spiralClockwise());

    segmentsBox->setValue(7);
    CHECK(parameters.alienSegments() == 7u);

    thicknessBox->setValue(24.0);
    CHECK(parameters.stairThickness() == 24.0);
  }

  SECTION("programmatic fractional values do not trigger re-entrant parameter mutation")
  {
    auto notifyCount = size_t{0};
    auto conn = NotifierConnection{};
    conn += parameters.parametersDidChangeNotifier.connect([&]() { ++notifyCount; });

    parameters.setStepHeight(16.5);
    CHECK(parameters.stepHeight() == 16.5);
    CHECK(notifyCount == 1u);
  }
}

TEST_CASE("BrushToolPalette.stairPresetsAndControls")
{
  using StairStyle = DrawShapeToolParameters::StairStyle;

  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto tool = AssembleBrushTool{document};
  auto palette = BrushToolPalette{document, tool};
  auto& parameters = tool.extensionManager().parameters();

  palette.shapeButton(DrawShapeToolExtensionKind::Stairs)->click();

  auto* styleCombo = palette.findChild<QComboBox*>("stairStyleComboBox");
  auto* thicknessSpin = palette.findChild<QDoubleSpinBox*>("stairThickness");
  auto* turnSpin = palette.findChild<QDoubleSpinBox*>("spiralTurn");
  auto* turnDirCombo = palette.findChild<QComboBox*>("spiralTurnDirection");
  auto* stepShapeCombo = palette.findChild<QComboBox*>("spiralStepShape");
  auto* innerRadiusSpin = palette.findChild<QDoubleSpinBox*>("spiralInnerRadius");
  auto* alienDepthSpin = palette.findChild<QDoubleSpinBox*>("alienDepth");
  auto* alienSegmentsSpin = palette.findChild<QSpinBox*>("alienSegments");
  REQUIRE(styleCombo != nullptr);
  REQUIRE(thicknessSpin != nullptr);
  REQUIRE(turnSpin != nullptr);
  REQUIRE(turnDirCombo != nullptr);
  REQUIRE(stepShapeCombo != nullptr);
  REQUIRE(innerRadiusSpin != nullptr);
  REQUIRE(alienDepthSpin != nullptr);
  REQUIRE(alienSegmentsSpin != nullptr);

  REQUIRE(styleCombo->count() == 5);
  CHECK(styleCombo->itemText(2) == "Floating");
  CHECK(styleCombo->itemText(3) == "Spiral");
  CHECK(styleCombo->itemText(4) == "Alien");

  styleCombo->setCurrentIndex(2);
  CHECK(parameters.stairStyle() == StairStyle::Floating);
  CHECK(styleCombo->currentIndex() == 2);
  CHECK_FALSE(thicknessSpin->isHidden());
  CHECK(turnSpin->isHidden());
  CHECK(alienDepthSpin->isHidden());
  thicknessSpin->setValue(12.0);
  CHECK(parameters.stairThickness() == 12.0);

  styleCombo->setCurrentIndex(3);
  CHECK(parameters.stairStyle() == StairStyle::Spiral);
  CHECK(styleCombo->currentIndex() == 3);
  CHECK(thicknessSpin->isHidden());
  CHECK_FALSE(turnSpin->isHidden());
  CHECK_FALSE(turnDirCombo->isHidden());
  CHECK_FALSE(stepShapeCombo->isHidden());
  CHECK_FALSE(innerRadiusSpin->isHidden());
  CHECK(alienDepthSpin->isHidden());
  turnSpin->setValue(540.0);
  turnDirCombo->setCurrentIndex(1);
  stepShapeCombo->setCurrentIndex(2);
  innerRadiusSpin->setValue(16.0);
  CHECK(parameters.spiralTurn() == 540.0);
  CHECK(parameters.spiralClockwise());
  CHECK(
    parameters.spiralStepShape()
    == DrawShapeToolParameters::SpiralStepShape::RotatedBlocks);
  CHECK(parameters.spiralInnerRadius() == 16.0);

  styleCombo->setCurrentIndex(4);
  CHECK(parameters.stairStyle() == StairStyle::Alien);
  CHECK(styleCombo->currentIndex() == 4);
  CHECK(turnSpin->isHidden());
  CHECK_FALSE(alienDepthSpin->isHidden());
  CHECK_FALSE(alienSegmentsSpin->isHidden());
  alienDepthSpin->setValue(40.0);
  alienSegmentsSpin->setValue(7);
  CHECK(parameters.alienDepth() == 40.0);
  CHECK(parameters.alienSegments() == 7u);
}

} // namespace tb::ui
