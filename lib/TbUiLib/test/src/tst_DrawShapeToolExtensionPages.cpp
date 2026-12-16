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
#include <QLabel>
#include <QSpinBox>
#include <QStringList>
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

#include <map>
#include <set>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{

TEST_CASE("DrawShapeToolArchShapeExtensionPage.styleAndShapeControls")
{
  using mdl::ArchShape;

  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto parameters = DrawShapeToolParameters{};
  auto page = DrawShapeToolArchShapeExtensionPage{document, parameters};
  parameters.parametersDidChangeNotifier();

  auto* styleComboBox = page.findChild<QComboBox*>("archStyleComboBox");
  auto* shapeComboBox = page.findChild<QComboBox*>("archShapeComboBox");
  REQUIRE(styleComboBox);
  REQUIRE(shapeComboBox);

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
  REQUIRE(spandrelCheckBox);
  REQUIRE(thicknessLabel);

  const auto optionNames = std::vector<std::string>{
    "archClosing",
    "archSharpness",
    "archLobes",
    "archOgeeBulge",
    "archOnionBulge",
    "archTipHeight",
    "archFlatness",
    "archLobeSize",
    "archCusps",
    "archCuspDepth",
    "archSillHeight",
    "archBeamDepth",
    "archFlareHeight",
    "archFlareLength",
  };

  const auto shown = [&](const std::string& name) {
    auto* widget = page.findChild<QWidget*>(QString::fromStdString(name));
    REQUIRE(widget);
    return !widget->isHidden();
  };

  const auto shownOptions = [&]() {
    auto result = std::set<std::string>{};
    for (const auto& name : optionNames)
    {
      if (shown(name))
      {
        result.insert(name);
      }
    }
    return result;
  };

  const auto shapeItems = [&]() {
    auto result = QStringList{};
    for (int i = 0; i < shapeComboBox->count(); ++i)
    {
      result << shapeComboBox->itemText(i);
    }
    return result;
  };

  SECTION("Round shows only the controls it had before")
  {
    CHECK(styleComboBox->currentIndex() == 0);
    CHECK(styleComboBox->count() == 4);
    CHECK_FALSE(shown("archShape"));
    CHECK(shownOptions().empty());
    CHECK_FALSE(spandrelCheckBox->isHidden());
    CHECK_FALSE(thicknessLabel->isHidden());
  }

  SECTION("Each style lists its shapes")
  {
    styleComboBox->setCurrentIndex(1);
    CHECK(parameters.archProfile().shape == ArchShape::Horseshoe);
    CHECK(shown("archShape"));
    CHECK(shapeItems() == QStringList{"Horseshoe", "Pointed horseshoe", "Multifoil"});

    styleComboBox->setCurrentIndex(2);
    CHECK(parameters.archProfile().shape == ArchShape::Pointed);
    CHECK(
      shapeItems() == QStringList{"Pointed", "Ogee", "Tudor (four-centred)", "Trefoil"});

    styleComboBox->setCurrentIndex(3);
    CHECK(parameters.archProfile().shape == ArchShape::Onion);
    CHECK(
      shapeItems()
      == QStringList{"Onion (ogee)", "Cusped (scalloped)", "Moon gate", "Flared lintel"});

    shapeComboBox->setCurrentIndex(2);
    CHECK(parameters.archProfile().shape == ArchShape::MoonGate);
    CHECK(shapeComboBox->currentIndex() == 2);

    styleComboBox->setCurrentIndex(0);
    CHECK(parameters.archProfile().shape == ArchShape::Round);
    CHECK_FALSE(shown("archShape"));
  }

  SECTION("Each shape shows its own controls")
  {
    using Names = std::set<std::string>;
    const auto expected = std::map<ArchShape, Names>{
      {ArchShape::Horseshoe, Names{"archClosing"}},
      {ArchShape::PointedHorseshoe, Names{"archClosing", "archSharpness"}},
      {ArchShape::Multifoil, Names{"archLobes"}},
      {ArchShape::Pointed, Names{"archSharpness"}},
      {ArchShape::Ogee, Names{"archOgeeBulge", "archTipHeight"}},
      {ArchShape::Tudor, Names{"archFlatness"}},
      {ArchShape::Trefoil, Names{"archLobeSize"}},
      {ArchShape::Onion, Names{"archOnionBulge", "archTipHeight"}},
      {ArchShape::Cusped, Names{"archCusps", "archCuspDepth"}},
      {ArchShape::MoonGate, Names{"archSillHeight"}},
      {ArchShape::FlaredLintel,
       Names{"archBeamDepth", "archFlareHeight", "archFlareLength"}},
    };

    for (const auto& [shape, names] : expected)
    {
      CAPTURE(int(shape));
      auto profile = parameters.archProfile();
      profile.shape = shape;
      parameters.setArchProfile(profile);

      CHECK(styleComboBox->currentIndex() == int(mdl::archStyle(shape)));
      CHECK(shown("archShape"));
      CHECK(shownOptions() == names);

      const auto lintel = shape == ArchShape::FlaredLintel;
      CHECK(spandrelCheckBox->isHidden() == lintel);
      CHECK(thicknessLabel->isHidden() == lintel);
    }
  }

  SECTION("The controls change the parameters and follow them")
  {
    auto profile = parameters.archProfile();
    profile.shape = ArchShape::Cusped;
    parameters.setArchProfile(profile);

    auto* cuspsBox = page.findChild<QWidget*>("archCusps")->findChild<QSpinBox*>();
    auto* depthBox =
      page.findChild<QWidget*>("archCuspDepth")->findChild<QDoubleSpinBox*>();
    REQUIRE(cuspsBox);
    REQUIRE(depthBox);
    CHECK(cuspsBox->value() == 8);
    CHECK(depthBox->value() == 40.0);

    cuspsBox->setValue(12);
    depthBox->setValue(75.0);
    CHECK(parameters.archProfile().cusps == 12u);
    CHECK(parameters.archProfile().cuspDepth == 75.0);

    profile = parameters.archProfile();
    profile.cusps = 5;
    parameters.setArchProfile(profile);
    CHECK(cuspsBox->value() == 5);
  }

  SECTION("Sharpness allows 0.50 as advertised by its tooltip")
  {
    auto profile = parameters.archProfile();
    profile.shape = ArchShape::Pointed;
    parameters.setArchProfile(profile);

    auto* sharpnessBox =
      page.findChild<QWidget*>("archSharpness")->findChild<QDoubleSpinBox*>();
    REQUIRE(sharpnessBox);
    CHECK(sharpnessBox->minimum() == 0.50);
    sharpnessBox->setValue(0.50);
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
      // The shared Thickness spinbox has default QDoubleSpinBox decimals (2) and no
      // objectName, whereas styled arch options sit inside named wrapper widgets.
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

TEST_CASE("BrushToolPalette.archStyleAndShapeControls")
{
  using mdl::ArchShape;

  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto tool = AssembleBrushTool{document};
  auto palette = BrushToolPalette{document, tool};
  auto& parameters = tool.extensionManager().parameters();

  palette.shapeButton(DrawShapeToolExtensionKind::Arch)->click();

  auto* styleCombo = palette.findChild<QComboBox*>("archStyleComboBox");
  auto* shapeCombo = palette.findChild<QComboBox*>("archShapeComboBox");
  auto* sharpnessSpin = palette.findChild<QDoubleSpinBox*>("archSharpness");
  auto* beamDepthSpin = palette.findChild<QDoubleSpinBox*>("archBeamDepth");
  REQUIRE(styleCombo != nullptr);
  REQUIRE(shapeCombo != nullptr);
  REQUIRE(sharpnessSpin != nullptr);
  REQUIRE(beamDepthSpin != nullptr);

  CHECK(styleCombo->count() == 4);
  CHECK(shapeCombo->isHidden());

  styleCombo->setCurrentIndex(2); // Gothic
  CHECK(parameters.archProfile().shape == ArchShape::Pointed);
  CHECK_FALSE(shapeCombo->isHidden());
  CHECK_FALSE(sharpnessSpin->isHidden());
  CHECK(beamDepthSpin->isHidden());
  CHECK(sharpnessSpin->minimum() == 0.50);

  sharpnessSpin->setValue(0.50);
  CHECK(parameters.archProfile().sharpness == 0.50);

  styleCombo->setCurrentIndex(3); // Oriental
  shapeCombo->setCurrentIndex(3); // Flared lintel
  CHECK(parameters.archProfile().shape == ArchShape::FlaredLintel);
  CHECK_FALSE(beamDepthSpin->isHidden());
  CHECK(sharpnessSpin->isHidden());

  beamDepthSpin->setValue(24.0);
  CHECK(parameters.archProfile().beamDepth == 24.0);
}

} // namespace tb::ui
