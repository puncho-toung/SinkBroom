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

TEST_CASE("DrawShapeToolStairsExtensionPage.orthogonalControls")
{
  using StairStyle = DrawShapeToolParameters::StairStyle;
  using StairStepLayout = DrawShapeToolParameters::StairStepLayout;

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

  SECTION("each labeled optional control has a tooltip")
  {
    for (const auto* name : controlNames)
    {
      const auto* widget = page.findChild<QWidget*>(name);
      REQUIRE(widget != nullptr);
      const auto children =
        widget->findChildren<QWidget*>(QString{}, Qt::FindDirectChildrenOnly);
      CHECK(children.size() == 2);
      for (const auto* child : children)
      {
        CHECK(!child->toolTip().isEmpty());
      }
    }
  }

  SECTION("style dropdown lists Square, Spiral, Alien and shows style-specific controls")
  {
    auto* styleComboBox = page.findChild<QComboBox*>("stairStyleComboBox");
    auto* layoutComboBox = page.findChild<QComboBox*>("stairStepLayoutComboBox");
    auto* floatingCheckBox = page.findChild<QCheckBox*>("stairFloatingCheckBox");
    REQUIRE(styleComboBox != nullptr);
    REQUIRE(layoutComboBox != nullptr);
    REQUIRE(floatingCheckBox != nullptr);

    REQUIRE(styleComboBox->count() == 3);
    CHECK(styleComboBox->itemText(0) == "Square");
    CHECK(styleComboBox->itemText(1) == "Spiral");
    CHECK(styleComboBox->itemText(2) == "Alien");

    REQUIRE(layoutComboBox->count() == 2);
    CHECK(layoutComboBox->itemText(0) == "Horizontal Layers");
    CHECK(layoutComboBox->itemText(1) == "Vertical Columns");
    CHECK(layoutComboBox->isEnabled());
    CHECK_FALSE(floatingCheckBox->isChecked());
    CHECK(visibleControls().empty());

    styleComboBox->setCurrentIndex(1);
    CHECK(parameters.stairStyle() == StairStyle::Spiral);
    CHECK(
      visibleControls()
      == std::vector<std::string>{
        "spiralTurn", "spiralTurnDirection", "spiralStepShape", "spiralInnerRadius"});

    // Free-Floating works orthogonally on Spiral stairs and disables Layers
    floatingCheckBox->setChecked(true);
    CHECK(parameters.stairFloating());
    CHECK_FALSE(layoutComboBox->isEnabled());
    CHECK(
      visibleControls()
      == std::vector<std::string>{
        "stairThickness",
        "spiralTurn",
        "spiralTurnDirection",
        "spiralStepShape",
        "spiralInnerRadius"});

    // Switch to Alien while Free-Floating stays checked
    styleComboBox->setCurrentIndex(2);
    CHECK(parameters.stairStyle() == StairStyle::Alien);
    CHECK(parameters.stairFloating());
    CHECK_FALSE(layoutComboBox->isEnabled());
    CHECK(
      visibleControls()
      == std::vector<std::string>{"stairThickness", "alienDepth", "alienSegments"});

    // Unchecking Free-Floating re-enables Layers and hides Thickness
    floatingCheckBox->setChecked(false);
    CHECK_FALSE(parameters.stairFloating());
    CHECK(layoutComboBox->isEnabled());
    CHECK(
      visibleControls() == std::vector<std::string>{"alienDepth", "alienSegments"});

    layoutComboBox->setCurrentIndex(1);
    CHECK(parameters.stairStepLayout() == StairStepLayout::VerticalColumns);

    styleComboBox->setCurrentIndex(0);
    CHECK(parameters.stairStyle() == StairStyle::Square);
    CHECK(visibleControls().empty());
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

TEST_CASE("BrushToolPalette.stairOrthogonalControls")
{
  using StairStyle = DrawShapeToolParameters::StairStyle;
  using StairStepLayout = DrawShapeToolParameters::StairStepLayout;

  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto tool = AssembleBrushTool{document};
  auto palette = BrushToolPalette{document, tool};
  auto& parameters = tool.extensionManager().parameters();

  palette.shapeButton(DrawShapeToolExtensionKind::Stairs)->click();

  auto* styleCombo = palette.findChild<QComboBox*>("stairStyleComboBox");
  auto* layoutCombo = palette.findChild<QComboBox*>("stairStepLayoutComboBox");
  auto* floatingCheck = palette.findChild<QCheckBox*>("stairFloatingCheckBox");
  auto* thicknessSpin = palette.findChild<QDoubleSpinBox*>("stairThickness");
  auto* turnSpin = palette.findChild<QDoubleSpinBox*>("spiralTurn");
  auto* turnDirCombo = palette.findChild<QComboBox*>("spiralTurnDirection");
  auto* stepShapeCombo = palette.findChild<QComboBox*>("spiralStepShape");
  auto* innerRadiusSpin = palette.findChild<QDoubleSpinBox*>("spiralInnerRadius");
  auto* alienDepthSpin = palette.findChild<QDoubleSpinBox*>("alienDepth");
  auto* alienSegmentsSpin = palette.findChild<QSpinBox*>("alienSegments");
  REQUIRE(styleCombo != nullptr);
  REQUIRE(layoutCombo != nullptr);
  REQUIRE(floatingCheck != nullptr);
  REQUIRE(thicknessSpin != nullptr);
  REQUIRE(turnSpin != nullptr);
  REQUIRE(turnDirCombo != nullptr);
  REQUIRE(stepShapeCombo != nullptr);
  REQUIRE(innerRadiusSpin != nullptr);
  REQUIRE(alienDepthSpin != nullptr);
  REQUIRE(alienSegmentsSpin != nullptr);

  REQUIRE(styleCombo->count() == 3);
  CHECK(styleCombo->itemText(0) == "Square");
  CHECK(styleCombo->itemText(1) == "Spiral");
  CHECK(styleCombo->itemText(2) == "Alien");

  REQUIRE(layoutCombo->count() == 2);
  CHECK(layoutCombo->isEnabled());
  CHECK(thicknessSpin->isHidden());

  layoutCombo->setCurrentIndex(1);
  CHECK(parameters.stairStepLayout() == StairStepLayout::VerticalColumns);

  floatingCheck->setChecked(true);
  CHECK(parameters.stairFloating());
  CHECK_FALSE(layoutCombo->isEnabled());
  CHECK_FALSE(thicknessSpin->isHidden());
  thicknessSpin->setValue(12.0);
  CHECK(parameters.stairThickness() == 12.0);

  styleCombo->setCurrentIndex(1);
  CHECK(parameters.stairStyle() == StairStyle::Spiral);
  CHECK_FALSE(thicknessSpin->isHidden());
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

  styleCombo->setCurrentIndex(2);
  CHECK(parameters.stairStyle() == StairStyle::Alien);
  CHECK_FALSE(thicknessSpin->isHidden());
  CHECK(turnSpin->isHidden());
  CHECK_FALSE(alienDepthSpin->isHidden());
  CHECK_FALSE(alienSegmentsSpin->isHidden());
  alienDepthSpin->setValue(40.0);
  alienSegmentsSpin->setValue(7);
  CHECK(parameters.alienDepth() == 40.0);
  CHECK(parameters.alienSegments() == 7u);

  floatingCheck->setChecked(false);
  CHECK_FALSE(parameters.stairFloating());
  CHECK(layoutCombo->isEnabled());
  CHECK(thicknessSpin->isHidden());
}

} // namespace tb::ui
