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
#include <QHBoxLayout>
#include <QLabel>
#include <QLayout>
#include <QSpinBox>
#include <QStackedWidget>
#include <QToolButton>
#include <QWidget>

#include "base/NotifierConnection.h"
#include "mdl/ArchShapes.h"
#include "ui/AssembleBrushTool.h"
#include "ui/BrushToolPalette.h"
#include "ui/CatchConfig.h"
#include "ui/DrawShapeToolExtensionKind.h"
#include "ui/DrawShapeToolExtensionPage.h"
#include "ui/DrawShapeToolExtensionPages.h"
#include "ui/DrawShapeToolParameters.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/PopupButton.h"

#include <algorithm>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{

TEST_CASE("DrawShapeToolArchShapeExtensionPage.presetAndOptionsPopupControls")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto parameters = DrawShapeToolParameters{};
  auto page = DrawShapeToolArchShapeExtensionPage{document, parameters};
  parameters.parametersDidChangeNotifier();

  auto* presetComboBox = page.findChild<QComboBox*>("archPresetComboBox");
  auto* keystoneCheckBox = page.findChild<QCheckBox*>("archKeystone");
  auto* optionsButton = page.findChild<PopupButton*>("archOptionsButton");
  REQUIRE(presetComboBox != nullptr);
  REQUIRE(keystoneCheckBox != nullptr);
  REQUIRE(optionsButton != nullptr);

  auto* spandrelCheckBox = static_cast<QCheckBox*>(nullptr);
  for (auto* checkBox : page.findChildren<QCheckBox*>())
  {
    if (checkBox->text() == "Spandrel")
    {
      spandrelCheckBox = checkBox;
    }
  }
  auto* thicknessLabel = static_cast<QLabel*>(nullptr);
  for (auto* label : page.findChildren<QLabel*>())
  {
    if (label->text() == "Thickness: ")
    {
      thicknessLabel = label;
    }
  }
  REQUIRE(spandrelCheckBox != nullptr);
  REQUIRE(thicknessLabel != nullptr);

  const auto presets = mdl::allArchPresets();

  SECTION("Single preset dropdown lists all cultural presets in order")
  {
    REQUIRE(presetComboBox->count() == int(presets.size()));
    const auto defaultIdx = int(
      std::ranges::find(presets, mdl::ArchPreset::RoundSegmental) - presets.begin());
    CHECK(presetComboBox->currentIndex() == defaultIdx);
    CHECK(presetComboBox->currentText() == "Round: Segmental");
    CHECK(presetComboBox->itemText(0) == "Flat");

    for (size_t i = 0; i < presets.size(); ++i)
    {
      const auto expectedName = mdl::archPresetDisplayName(presets[i]);
      CHECK(
        presetComboBox->itemText(int(i))
        == QString::fromUtf8(
          expectedName.data(), static_cast<qsizetype>(expectedName.size())));
    }
  }

  SECTION("Selecting presets updates profile and contextual visibility")
  {
    auto* lobesSpin = page.findChild<QSpinBox*>("archLobes");
    auto* shouldersSpin = page.findChild<QDoubleSpinBox*>("archShoulders");
    auto* drapingSpin = page.findChild<QDoubleSpinBox*>("archDraping");
    auto* drapeStepsSpin = page.findChild<QSpinBox*>("archDrapeSteps");
    auto* keelSpin = page.findChild<QDoubleSpinBox*>("archKeel");
    auto* ogeeSpin = page.findChild<QDoubleSpinBox*>("archOgee");
    auto* keystoneSizeSpin = page.findChild<QDoubleSpinBox*>("archKeystoneSize");
    auto* sillSpin = page.findChild<QDoubleSpinBox*>("archSillHeight");
    auto* flareHSpin = page.findChild<QDoubleSpinBox*>("archFlareHeight");
    auto* flareLSpin = page.findChild<QDoubleSpinBox*>("archFlareLength");
    REQUIRE(lobesSpin != nullptr);
    REQUIRE(shouldersSpin != nullptr);
    REQUIRE(drapingSpin != nullptr);
    REQUIRE(drapeStepsSpin != nullptr);
    REQUIRE(keelSpin != nullptr);
    REQUIRE(ogeeSpin != nullptr);
    REQUIRE(keystoneSizeSpin != nullptr);
    REQUIRE(sillSpin != nullptr);
    REQUIRE(flareHSpin != nullptr);
    REQUIRE(flareLSpin != nullptr);

    // Selecting Moon Gate shows sill height and keeps Spandrel + Thickness visible
    const auto moonIdx = int(
      std::ranges::find(presets, mdl::ArchPreset::OrientalMoonGate) - presets.begin());
    presetComboBox->setCurrentIndex(moonIdx);
    CHECK(parameters.archProfile().preset == mdl::ArchPreset::OrientalMoonGate);
    CHECK(parameters.archProfile().baseCurve == mdl::ArchBaseCurve::MoonGate);
    CHECK(parameters.archProfile().sillHeight == 0.0);
    CHECK_FALSE(spandrelCheckBox->isHidden());
    CHECK_FALSE(thicknessLabel->isHidden());
    CHECK_FALSE(sillSpin->isHidden());
    CHECK(flareHSpin->isHidden());

    // Selecting Flared Lintel hides Spandrel ONLY, keeps Thickness visible!
    const auto lintelIdx = int(
      std::ranges::find(presets, mdl::ArchPreset::OrientalFlaredLintel) - presets.begin());
    presetComboBox->setCurrentIndex(lintelIdx);
    CHECK(parameters.archProfile().preset == mdl::ArchPreset::OrientalFlaredLintel);
    CHECK(parameters.archProfile().baseCurve == mdl::ArchBaseCurve::FlaredLintel);
    CHECK(spandrelCheckBox->isHidden());
    CHECK_FALSE(thicknessLabel->isHidden());
    CHECK_FALSE(flareHSpin->isHidden());
    CHECK_FALSE(flareLSpin->isHidden());
    CHECK(sillSpin->isHidden());

    // Returning to Round Segmental restores standard modifiers
    const auto segmentalIdx = int(
      std::ranges::find(presets, mdl::ArchPreset::RoundSegmental) - presets.begin());
    presetComboBox->setCurrentIndex(segmentalIdx);
    CHECK(parameters.archProfile().preset == mdl::ArchPreset::RoundSegmental);
    CHECK(parameters.archProfile().baseCurve == mdl::ArchBaseCurve::Segmental);
    CHECK_FALSE(spandrelCheckBox->isHidden());
    CHECK_FALSE(shouldersSpin->isHidden());
    CHECK_FALSE(ogeeSpin->isHidden());
  }

  SECTION("Options popup modifiers mutate ArchProfile bidirectionally")
  {
    auto* lobesSpin = page.findChild<QSpinBox*>("archLobes");
    auto* lobeDepthSpin = page.findChild<QDoubleSpinBox*>("archLobeDepth");
    auto* shouldersSpin = page.findChild<QDoubleSpinBox*>("archShoulders");
    auto* drapingSpin = page.findChild<QDoubleSpinBox*>("archDraping");
    auto* drapeStepsSpin = page.findChild<QSpinBox*>("archDrapeSteps");
    auto* keelSpin = page.findChild<QDoubleSpinBox*>("archKeel");
    auto* ogeeSpin = page.findChild<QDoubleSpinBox*>("archOgee");
    auto* keystoneSizeSpin = page.findChild<QDoubleSpinBox*>("archKeystoneSize");
    auto* sharpnessSpin = page.findChild<QDoubleSpinBox*>("archSharpness");
    REQUIRE(lobesSpin != nullptr);
    REQUIRE(lobeDepthSpin != nullptr);
    REQUIRE(shouldersSpin != nullptr);
    REQUIRE(drapingSpin != nullptr);
    REQUIRE(drapeStepsSpin != nullptr);
    REQUIRE(keelSpin != nullptr);
    REQUIRE(ogeeSpin != nullptr);
    REQUIRE(keystoneSizeSpin != nullptr);
    REQUIRE(sharpnessSpin != nullptr);

    keystoneCheckBox->setChecked(true);
    CHECK(parameters.archProfile().keystone);
    CHECK(keystoneSizeSpin->isEnabled());
    keystoneSizeSpin->setValue(24.0);
    CHECK(parameters.archProfile().keystoneSize == 24.0);

    lobesSpin->setValue(5);
    CHECK(parameters.archProfile().lobes == 5u);
    CHECK(lobeDepthSpin->isEnabled());
    lobeDepthSpin->setValue(75.0);
    CHECK(parameters.archProfile().lobeDepth == 75.0);

    shouldersSpin->setValue(45.0);
    CHECK(parameters.archProfile().shoulders == 45.0);

    drapingSpin->setValue(60.0);
    CHECK(parameters.archProfile().draping == 60.0);
    CHECK(drapeStepsSpin->isEnabled());
    drapeStepsSpin->setValue(2);
    CHECK(parameters.archProfile().drapeSteps == 2u);

    keelSpin->setValue(55.0);
    CHECK(parameters.archProfile().keel == 55.0);

    ogeeSpin->setValue(-50.0);
    CHECK(parameters.archProfile().ogee == -50.0);

    CHECK(sharpnessSpin->minimum() == 0.50);
    sharpnessSpin->setValue(0.50);
    CHECK(parameters.archProfile().sharpness == 0.50);
  }
}

TEST_CASE("DrawShapeToolExtensionPages.archThicknessNotClampedByCylinderPage")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto parameters = DrawShapeToolParameters{};
  auto host = QWidget{};
  const auto pages = createDrawShapeToolExtensionPages(document, parameters, &host);
  REQUIRE(pages.size() == DrawShapeToolExtensionKinds.size());

  auto* archPage = pages[static_cast<size_t>(DrawShapeToolExtensionKind::Arch)];
  REQUIRE(archPage != nullptr);

  auto* archThicknessBox = static_cast<QDoubleSpinBox*>(nullptr);
  for (auto* box : archPage->findChildren<QDoubleSpinBox*>())
  {
    if (box->maximum() == 1024.0 && box->minimum() == 1.0 && box->decimals() == 2)
    {
      if (box->parentWidget() == archPage)
      {
        archThicknessBox = box;
      }
    }
  }
  REQUIRE(archThicknessBox != nullptr);

  auto notifyCount = size_t{0};
  auto conn = NotifierConnection{};
  conn += parameters.parametersDidChangeNotifier.connect([&]() { ++notifyCount; });

  archThicknessBox->setValue(256.0);
  CHECK(parameters.thickness() == 256.0);
  CHECK(archThicknessBox->value() == 256.0);
  CHECK(notifyCount == 1u);
}

TEST_CASE("BrushToolPalette.archPresetAndModifierControls")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto tool = AssembleBrushTool{document};
  auto palette = BrushToolPalette{document, tool};
  auto& parameters = tool.extensionManager().parameters();

  palette.shapeButton(DrawShapeToolExtensionKind::Arch)->click();

  auto* presetCombo = palette.findChild<QComboBox*>("archPresetComboBox");
  auto* keystoneCheck = palette.findChild<QCheckBox*>("archKeystone");
  auto* keystoneSizeSpin = palette.findChild<QDoubleSpinBox*>("archKeystoneSize");
  auto* lobesSpin = palette.findChild<QSpinBox*>("archLobes");
  auto* lobeDepthSpin = palette.findChild<QDoubleSpinBox*>("archLobeDepth");
  auto* shouldersSpin = palette.findChild<QDoubleSpinBox*>("archShoulders");
  auto* drapingSpin = palette.findChild<QDoubleSpinBox*>("archDraping");
  auto* drapeStepsSpin = palette.findChild<QSpinBox*>("archDrapeSteps");
  auto* keelSpin = palette.findChild<QDoubleSpinBox*>("archKeel");
  auto* ogeeSpin = palette.findChild<QDoubleSpinBox*>("archOgee");
  auto* sharpnessSpin = palette.findChild<QDoubleSpinBox*>("archSharpness");
  auto* sillSpin = palette.findChild<QDoubleSpinBox*>("archSillHeight");
  auto* flareHSpin = palette.findChild<QDoubleSpinBox*>("archFlareHeight");
  auto* flareLSpin = palette.findChild<QDoubleSpinBox*>("archFlareLength");

  REQUIRE(presetCombo != nullptr);
  REQUIRE(keystoneCheck != nullptr);
  REQUIRE(keystoneSizeSpin != nullptr);
  REQUIRE(lobesSpin != nullptr);
  REQUIRE(lobeDepthSpin != nullptr);
  REQUIRE(shouldersSpin != nullptr);
  REQUIRE(drapingSpin != nullptr);
  REQUIRE(drapeStepsSpin != nullptr);
  REQUIRE(keelSpin != nullptr);
  REQUIRE(ogeeSpin != nullptr);
  REQUIRE(sharpnessSpin != nullptr);
  REQUIRE(sillSpin != nullptr);
  REQUIRE(flareHSpin != nullptr);
  REQUIRE(flareLSpin != nullptr);

  const auto presets = mdl::allArchPresets();
  CHECK(presetCombo->count() == int(presets.size()));

  // Select Gothic Pointed
  const auto pointedIdx =
    int(std::ranges::find(presets, mdl::ArchPreset::GothicPointed) - presets.begin());
  presetCombo->setCurrentIndex(pointedIdx);
  CHECK(parameters.archProfile().preset == mdl::ArchPreset::GothicPointed);
  CHECK_FALSE(sharpnessSpin->isHidden());
  CHECK(sillSpin->isHidden());
  CHECK(flareHSpin->isHidden());

  keystoneCheck->setChecked(true);
  keystoneSizeSpin->setValue(20.0);
  lobesSpin->setValue(7);
  lobeDepthSpin->setValue(70.0);
  shouldersSpin->setValue(30.0);
  drapingSpin->setValue(40.0);
  drapeStepsSpin->setValue(2);
  keelSpin->setValue(50.0);
  ogeeSpin->setValue(-60.0);
  sharpnessSpin->setValue(0.50);

  CHECK(parameters.archProfile().keystone);
  CHECK(parameters.archProfile().keystoneSize == 20.0);
  CHECK(parameters.archProfile().lobes == 7u);
  CHECK(parameters.archProfile().lobeDepth == 70.0);
  CHECK(parameters.archProfile().shoulders == 30.0);
  CHECK(parameters.archProfile().draping == 40.0);
  CHECK(parameters.archProfile().drapeSteps == 2u);
  CHECK(parameters.archProfile().keel == 50.0);
  CHECK(parameters.archProfile().ogee == -60.0);
  CHECK(parameters.archProfile().sharpness == 0.50);

  // Select Moon Gate
  const auto moonIdx =
    int(std::ranges::find(presets, mdl::ArchPreset::OrientalMoonGate) - presets.begin());
  presetCombo->setCurrentIndex(moonIdx);
  CHECK(parameters.archProfile().baseCurve == mdl::ArchBaseCurve::MoonGate);
  CHECK_FALSE(sillSpin->isHidden());
  CHECK(flareHSpin->isHidden());
  sillSpin->setValue(16.0);
  CHECK(parameters.archProfile().sillHeight == 16.0);

  // Select Flared Lintel
  const auto lintelIdx = int(
    std::ranges::find(presets, mdl::ArchPreset::OrientalFlaredLintel) - presets.begin());
  presetCombo->setCurrentIndex(lintelIdx);
  CHECK(parameters.archProfile().baseCurve == mdl::ArchBaseCurve::FlaredLintel);
  CHECK_FALSE(flareHSpin->isHidden());
  CHECK_FALSE(flareLSpin->isHidden());
  CHECK(sillSpin->isHidden());
  flareHSpin->setValue(24.0);
  flareLSpin->setValue(56.0);
  CHECK(parameters.archProfile().flareHeight == 24.0);
  CHECK(parameters.archProfile().flareLength == 56.0);
}

TEST_CASE("DrawShapeToolStairsExtensionPage.enclosedCheckBoxSyncsAndSitsNextToFloating")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto parameters = DrawShapeToolParameters{};
  auto page = DrawShapeToolStairsExtensionPage{document, parameters};
  parameters.parametersDidChangeNotifier();

  auto* floatingCheckBox = page.findChild<QCheckBox*>("stairFloatingCheckBox");
  auto* enclosedCheckBox = page.findChild<QCheckBox*>("stairEnclosedCheckBox");
  REQUIRE(floatingCheckBox != nullptr);
  REQUIRE(enclosedCheckBox != nullptr);
  CHECK(enclosedCheckBox->text() == "Enclosed");
  CHECK_FALSE(enclosedCheckBox->isChecked());

  // Enclosed sits immediately after Free-Floating in the page layout
  auto* layout = page.layout();
  REQUIRE(layout != nullptr);
  const int floatingIdx = layout->indexOf(floatingCheckBox);
  const int enclosedIdx = layout->indexOf(enclosedCheckBox);
  REQUIRE(floatingIdx >= 0);
  CHECK(enclosedIdx == floatingIdx + 1);

  // UI -> parameters
  enclosedCheckBox->setChecked(true);
  CHECK(parameters.stairEnclosed());
  enclosedCheckBox->setChecked(false);
  CHECK_FALSE(parameters.stairEnclosed());

  // parameters -> UI
  parameters.setStairEnclosed(true);
  CHECK(enclosedCheckBox->isChecked());
  parameters.setStairEnclosed(false);
  CHECK_FALSE(enclosedCheckBox->isChecked());
}

TEST_CASE("BrushToolPalette.stairEnclosedAndStackSizePolicy")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto tool = AssembleBrushTool{document};
  auto palette = BrushToolPalette{document, tool};
  auto& parameters = tool.extensionManager().parameters();

  palette.shapeButton(DrawShapeToolExtensionKind::Stairs)->click();

  auto* floatingCheck = palette.findChild<QCheckBox*>("stairFloatingCheckBox");
  auto* enclosedCheck = palette.findChild<QCheckBox*>("stairEnclosedCheckBox");
  REQUIRE(floatingCheck != nullptr);
  REQUIRE(enclosedCheck != nullptr);
  CHECK(enclosedCheck->text() == "Enclosed");
  CHECK_FALSE(enclosedCheck->isChecked());

  // Both checkboxes share the same inline row container, with Enclosed right next to Free-Floating
  REQUIRE(floatingCheck->parentWidget() != nullptr);
  CHECK(floatingCheck->parentWidget() == enclosedCheck->parentWidget());
  auto* rowLayout = qobject_cast<QHBoxLayout*>(floatingCheck->parentWidget()->layout());
  REQUIRE(rowLayout != nullptr);
  CHECK(rowLayout->indexOf(floatingCheck) == 0);
  CHECK(rowLayout->indexOf(enclosedCheck) == 1);

  // Bidirectional sync
  enclosedCheck->setChecked(true);
  CHECK(parameters.stairEnclosed());
  parameters.setStairEnclosed(false);
  CHECK_FALSE(enclosedCheck->isChecked());
  parameters.setStairEnclosed(true);
  CHECK(enclosedCheck->isChecked());

  // Verify QStackedWidget vertical size policy ignores inactive pages (so Arch never inflates height)
  auto* paramStack = palette.findChild<QStackedWidget*>();
  REQUIRE(paramStack != nullptr);
  const int stairsIdx = paramStack->currentIndex();
  for (int i = 0; i < paramStack->count(); ++i)
  {
    const auto expectedV =
      (i == stairsIdx) ? QSizePolicy::Preferred : QSizePolicy::Ignored;
    CHECK(paramStack->widget(i)->sizePolicy().verticalPolicy() == expectedV);
  }

  palette.shapeButton(DrawShapeToolExtensionKind::Arch)->click();
  const int archIdx = paramStack->currentIndex();
  CHECK(archIdx != stairsIdx);
  CHECK(paramStack->widget(archIdx)->sizePolicy().verticalPolicy() == QSizePolicy::Preferred);
  CHECK(paramStack->widget(stairsIdx)->sizePolicy().verticalPolicy() == QSizePolicy::Ignored);
}

} // namespace tb::ui
