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

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextCursor>
#include <QtTest/QTest>

#include "base/PreferenceManager.h"
#include "fs/TestEnvironment.h"
#include "gl/GlManager.h"
#include "gl/Material.h"
#include "mdl/GameInfo.h"
#include "mdl/GameManager.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "mdl/MaterialAssembler.h"
#include "mdl/MaterialKeywords.h"
#include "ui/AppControllerFixture.h"
#include "ui/CatchConfig.h"
#include "ui/MapDocument.h"
#include "ui/MaterialBrowserView.h"
#include "ui/MtrFileEditor.h"

#include "kd/invoke.h"
#include "kd/result.h"

#include "vm/bbox.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

constexpr auto Doom3MtrEditorGameConfig = R"json({
    "version": 9,
    "name": "Doom 3 BFG",
    "icon": "Icon.png",
    "fileformats": [
        { "format": "Doom3 (Valve)" }
    ],
    "filesystem": {
        "searchpath": "base",
        "packageformat": { "extension": ".pk4", "format": "zip" }
    },
    "materials": {
        "root": "textures",
        "extensions": [".tga"],
        "shaderSearchPath": "materials",
        "shaderExtensions": [".mtr"]
    },
    "entities": {
        "definitions": [],
        "defaultcolor": "0.6 0.6 0.6 1.0"
    },
    "tags": {
        "brush": [],
        "brushface": []
    }
})json";

} // namespace

TEST_CASE("MtrFileEditor")
{
  // Heap-allocate large fixtures to respect the 8 MB stack limit on Windows.
  auto env = std::make_unique<fs::TestEnvironment>();
  env->createDirectory("base/materials");

  const auto rockInitial = std::string{
    "// Rock materials\n"
    "textures/rock/cliff_a\n"
    "{\n"
    "    stone\n"
    "    basecolormap textures/rock/cliff_a\n"
    "}\n"
    "\n"
    "textures/rock/cliff_b\n"
    "{\n"
    "    // untouched sibling\n"
    "    basecolormap textures/rock/cliff_b\n"
    "}\n"};
  const auto metalInitial = std::string{
    "textures/metal/plate_a\n"
    "{\n"
    "    metal\n"
    "    basecolormap textures/metal/plate_a\n"
    "}\n"};

  const auto rockPath = env->dir() / "base" / "materials" / "rock.mtr";
  const auto metalPath = env->dir() / "base" / "materials" / "metal.mtr";
  REQUIRE(mdl::writeMtrTextFileAtomic(rockPath, rockInitial).is_success());
  REQUIRE(mdl::writeMtrTextFileAtomic(metalPath, metalInitial).is_success());

  auto appControllerFixture =
    std::make_unique<AppControllerFixture>([](const auto& writeGameConfig) {
      writeGameConfig("Doom3BFG", Doom3MtrEditorGameConfig, std::nullopt, std::nullopt);
    });
  auto& appController = appControllerFixture->appController();
  const auto* gameInfo = appController.gameManager().gameInfo("Doom 3 BFG");
  REQUIRE(gameInfo != nullptr);

  auto& prefs = PreferenceManager::instance();
  const auto& gamePathPref = gameInfo->gamePathPreference;
  prefs.set(gamePathPref, env->dir());
  prefs.saveChanges();

  const auto resetPrefs = kdl::invoke_later{[&]() {
    prefs.set(gamePathPref, std::filesystem::path{});
    prefs.saveChanges();
  }};

  auto document = MapDocument::createDocument(
                    appController.environmentConfig(),
                    *gameInfo,
                    mdl::MapFormat::Doom3_Valve,
                    vm::bbox3d{8192.0},
                    appController.taskManager(),
                    appController.glManager().resourceManager())
                  | kdl::value();

  // A document made here does not load material collections from the temporary game
  // folder, so give it the three materials the two files declare, as
  // tst_MaterialBrowserView does.
  {
    auto materials = std::vector<gl::Material>{};
    const auto addMaterial = [&](const std::string& name, const char* declFile) {
      auto material = gl::Material{name, gl::createTextureResource(gl::Texture{4, 4})};
      material.setDeclFile(std::filesystem::path{declFile});
      materials.push_back(std::move(material));
    };
    addMaterial("rock/cliff_a", "materials/rock.mtr");
    addMaterial("rock/cliff_b", "materials/rock.mtr");
    addMaterial("metal/plate_a", "materials/metal.mtr");
    auto collections = std::vector<gl::MaterialCollection>{};
    collections.emplace_back("textures", std::move(materials));
    document->map().materialManager().setMaterialCollections(std::move(collections));
  }

  auto editor = std::make_unique<MtrFileEditor>(
    appController, *document, std::filesystem::path{"materials/rock.mtr"}, rockPath);

  auto* browserView = editor->findChild<MaterialBrowserView*>("MtrFileEditor_BrowserView");
  auto* nameLabel = editor->findChild<QLabel*>("MtrFileEditor_MaterialNameLabel");
  auto* textEdit = editor->findChild<QPlainTextEdit*>("MtrFileEditor_TextEdit");
  auto* statusLabel = editor->findChild<QLabel*>("MtrFileEditor_StatusLabel");
  auto* ssrCheck = editor->findChild<QCheckBox*>("MtrFileEditor_KwCheck_ssr");
  auto* twoSidedCheck = editor->findChild<QCheckBox*>("MtrFileEditor_KwCheck_twoSided");
  REQUIRE(browserView != nullptr);
  REQUIRE(nameLabel != nullptr);
  REQUIRE(textEdit != nullptr);
  REQUIRE(statusLabel != nullptr);
  REQUIRE(ssrCheck != nullptr);
  REQUIRE(twoSidedCheck != nullptr);

  SECTION("grid shows only rock.mtr materials and picking one fills the text")
  {
    const auto shown = browserView->displayedMaterials();
    REQUIRE(shown.size() == 2u);

    auto shownNames = std::vector<std::string>{};
    for (const auto* mat : shown)
    {
      shownNames.push_back(mat->name());
    }
    CHECK(std::ranges::find(shownNames, "rock/cliff_a") != shownNames.end());
    CHECK(std::ranges::find(shownNames, "rock/cliff_b") != shownNames.end());
    CHECK(std::ranges::find(shownNames, "metal/plate_a") == shownNames.end());

    const auto cliffBIt = std::ranges::find_if(
      shown, [](const auto* m) { return m->name() == "rock/cliff_b"; });
    REQUIRE(cliffBIt != shown.end());

    REQUIRE(editor->selectMaterial(*cliffBIt));
    CHECK(nameLabel->text() == "textures/rock/cliff_b");
    CHECK(
      textEdit->toPlainText().toStdString()
      == mdl::materialDeclText(rockInitial, "textures/rock/cliff_b").value());
  }

  SECTION("ticking ssr writes into the file while sibling materials stay byte-identical")
  {
    REQUIRE(editor->selectDeclByName("textures/rock/cliff_a"));
    CHECK_FALSE(ssrCheck->isChecked());

    ssrCheck->setChecked(true);
    CHECK(editor->isDirty());
    CHECK(textEdit->toPlainText().contains("ssr"));

    REQUIRE(editor->saveCurrentMaterial(false));
    CHECK_FALSE(editor->isDirty());

    const auto diskAfter = mdl::readMtrTextFile(rockPath);
    REQUIRE(diskAfter.is_success());
    const auto cliffAAfter =
      mdl::materialDeclText(diskAfter.value(), "textures/rock/cliff_a");
    REQUIRE(cliffAAfter.has_value());
    CHECK(cliffAAfter->find("ssr") != std::string::npos);

    // Sibling material in rock.mtr stayed byte-for-byte identical
    CHECK(
      mdl::materialDeclText(diskAfter.value(), "textures/rock/cliff_b")
      == mdl::materialDeclText(rockInitial, "textures/rock/cliff_b"));
    CHECK(diskAfter.value().starts_with("// Rock materials\n"));
  }

  SECTION("typing twoSided into the text ticks the checkbox")
  {
    REQUIRE(editor->selectDeclByName("textures/rock/cliff_a"));
    CHECK_FALSE(twoSidedCheck->isChecked());

    textEdit->setPlainText(
      "textures/rock/cliff_a\n{\n    twoSided\n    stone\n    basecolormap textures/rock/cliff_a\n}");
    for (int i = 0; i < 100 && !twoSidedCheck->isChecked(); ++i)
    {
      QTest::qWait(20);
    }

    CHECK(twoSidedCheck->isChecked());
    CHECK(editor->isDirty());
  }

  SECTION("Save refuses unbalanced braces, name changes, and external disk modifications")
  {
    REQUIRE(editor->selectDeclByName("textures/rock/cliff_a"));
    textEdit->setPlainText("textures/rock/cliff_a\n{\n    ssr\n");

    CHECK_FALSE(editor->saveCurrentMaterial(false));
    CHECK_FALSE(statusLabel->text().isEmpty());

    // Name line changed (no rename here)
    textEdit->setPlainText("textures/rock/renamed\n{\n    ssr\n}");
    CHECK_FALSE(editor->saveCurrentMaterial(false));
    CHECK_FALSE(statusLabel->text().isEmpty());

    const auto diskAfter = mdl::readMtrTextFile(rockPath);
    REQUIRE(diskAfter.is_success());
    CHECK(diskAfter.value() == rockInitial);

    // External disk modification refused without overwriting
    const auto externalEdit = rockInitial + "\n// external change\n";
    REQUIRE(mdl::writeMtrTextFileAtomic(rockPath, externalEdit).is_success());
    textEdit->setPlainText("textures/rock/cliff_a\n{\n    ssr\n    stone\n}");
    CHECK_FALSE(editor->saveCurrentMaterial(false));
    const auto diskStillExternal = mdl::readMtrTextFile(rockPath);
    REQUIRE(diskStillExternal.is_success());
    CHECK(diskStillExternal.value() == externalEdit);
  }

  SECTION("Delete removes the decl from the file")
  {
    REQUIRE(editor->selectDeclByName("textures/rock/cliff_b"));
    REQUIRE(editor->deleteCurrentMaterial(false));

    const auto diskAfter = mdl::readMtrTextFile(rockPath);
    REQUIRE(diskAfter.is_success());
    CHECK_FALSE(
      mdl::materialDeclText(diskAfter.value(), "textures/rock/cliff_b").has_value());
    CHECK(
      mdl::materialDeclText(diskAfter.value(), "textures/rock/cliff_a")
      == mdl::materialDeclText(rockInitial, "textures/rock/cliff_a"));
    // (the grid is refilled from disk by the reload, which finds nothing in this harness)
  }

  SECTION("Move puts the decl into the other file and removes it from this one")
  {
    REQUIRE(editor->selectDeclByName("textures/rock/cliff_a"));
    REQUIRE(editor->moveCurrentMaterialToFile(metalPath));

    const auto rockAfter = mdl::readMtrTextFile(rockPath);
    const auto metalAfter = mdl::readMtrTextFile(metalPath);
    REQUIRE(rockAfter.is_success());
    REQUIRE(metalAfter.is_success());

    CHECK_FALSE(
      mdl::materialDeclText(rockAfter.value(), "textures/rock/cliff_a").has_value());
    CHECK(
      mdl::materialDeclText(rockAfter.value(), "textures/rock/cliff_b")
      == mdl::materialDeclText(rockInitial, "textures/rock/cliff_b"));
    CHECK(
      mdl::materialDeclText(metalAfter.value(), "textures/rock/cliff_a")
      == mdl::materialDeclText(rockInitial, "textures/rock/cliff_a"));
    CHECK(
      mdl::materialDeclText(metalAfter.value(), "textures/metal/plate_a")
      == mdl::materialDeclText(metalInitial, "textures/metal/plate_a"));
  }

  SECTION("typing negative numbers or clearing defaulted fields does not write broken syntax")
  {
    auto* anisotropyCheck =
      editor->findChild<QCheckBox*>("MtrFileEditor_KwCheck_anisotropy");
    auto* anisotropyEdit =
      editor->findChild<QLineEdit*>("MtrFileEditor_KwEdit_anisotropy");
    auto* emissiveCheck =
      editor->findChild<QCheckBox*>("MtrFileEditor_KwCheck_emissive");
    auto* emissiveEdit =
      editor->findChild<QLineEdit*>("MtrFileEditor_KwEdit_emissive");
    REQUIRE(anisotropyCheck != nullptr);
    REQUIRE(anisotropyEdit != nullptr);
    REQUIRE(emissiveCheck != nullptr);
    REQUIRE(emissiveEdit != nullptr);

    REQUIRE(editor->selectDeclByName("textures/rock/cliff_a"));

    anisotropyCheck->setChecked(true);
    CHECK(textEdit->toPlainText().contains("anisotropy 0.5"));

    anisotropyEdit->setText("-");
    CHECK(textEdit->toPlainText().contains("anisotropy 0.5"));

    anisotropyEdit->setText("-0.5");
    CHECK(textEdit->toPlainText().contains("anisotropy -0.5"));
    CHECK_FALSE(textEdit->toPlainText().contains("anisotropy -0.5 -"));

    emissiveCheck->setChecked(true);
    CHECK(textEdit->toPlainText().contains("emissive 1.0"));

    emissiveEdit->setText("");
    CHECK(textEdit->toPlainText().contains("emissive 1.0"));

    emissiveEdit->setText("2.5");
    CHECK(textEdit->toPlainText().contains("emissive 2.5"));
  }

  SECTION("editorsForDocument tracks open editors for document close handling")
  {
    const auto editors = MtrFileEditor::editorsForDocument(document.get());
    CHECK(std::ranges::find(editors, editor.get()) != editors.end());
    CHECK_FALSE(editor->isClosing());
  }

  SECTION("clean editor refreshes from disk on material reload and resolves new materials")
  {
    REQUIRE(editor->selectDeclByName("textures/rock/cliff_a"));
    CHECK_FALSE(editor->isDirty());
    CHECK_FALSE(twoSidedCheck->isChecked());

    const auto updatedCliffA = mdl::setMaterialKeyword(
      mdl::materialDeclText(rockInitial, "textures/rock/cliff_a").value(),
      mdl::MaterialKeywordDef{
        .name = "twoSided",
        .group = "Surface",
        .kind = mdl::MaterialKeywordKind::Flag,
        .defaultArg = {},
        .choices = {},
        .description = {},
      },
      true,
      "",
      mdl::defaultMaterialKeywords());
    const auto withUpdatedA =
      mdl::upsertMaterialDecl(rockInitial, "textures/rock/cliff_a", updatedCliffA);
    const auto withAddedNew =
      mdl::addNewMaterialToMtrText(withUpdatedA, "textures/rock/cliff_new");
    REQUIRE(withAddedNew.is_success());
    REQUIRE(mdl::writeMtrTextFileAtomic(rockPath, withAddedNew.value()).is_success());

    auto newMat =
      gl::Material{"rock/cliff_new", gl::createTextureResource(gl::Texture{4, 4})};
    newMat.setCollectionName("textures");
    newMat.setDeclFile(std::filesystem::path{"materials/rock.mtr"});
    document->map().materialManager().insertMaterial(std::move(newMat));
    document->materialCollectionsDidChangeNotifier();

    CHECK(twoSidedCheck->isChecked());
    CHECK(textEdit->toPlainText().contains("twoSided"));

    const auto* newMatPtr =
      document->map().materialManager().material("rock/cliff_new");
    REQUIRE(newMatPtr != nullptr);
    REQUIRE(editor->selectMaterial(newMatPtr));
    CHECK(editor->currentDeclName() == "textures/rock/cliff_new");
  }

  SECTION("non-textures declarations remain reachable via the declaration selector")
  {
    auto* declCombo = editor->findChild<QComboBox*>("MtrFileEditor_DeclCombo");
    REQUIRE(declCombo != nullptr);
    CHECK(declCombo->isHidden());

    REQUIRE(editor->createNewMaterial("models/props/crate_a"));
    CHECK_FALSE(declCombo->isHidden());
    CHECK(declCombo->count() == 3);
    CHECK(declCombo->findText("models/props/crate_a") >= 0);

    REQUIRE(editor->selectDeclByName("textures/rock/cliff_a"));
    CHECK(editor->currentDeclName() == "textures/rock/cliff_a");

    REQUIRE(editor->selectDeclByName("models/props/crate_a"));
    CHECK(editor->currentDeclName() == "models/props/crate_a");
  }

  SECTION("numeric sort and stone+ricochet synchronize cleanly with keyword controls")
  {
    auto* sortCheck = editor->findChild<QCheckBox*>("MtrFileEditor_KwCheck_sort");
    auto* sortCombo = editor->findChild<QComboBox*>("MtrFileEditor_KwCombo_sort");
    auto* surfCheck =
      editor->findChild<QCheckBox*>("MtrFileEditor_KwCheck_surfaceType");
    auto* surfCombo =
      editor->findChild<QComboBox*>("MtrFileEditor_KwCombo_surfaceType");
    auto* ricochetCheck =
      editor->findChild<QCheckBox*>("MtrFileEditor_KwCheck_ricochet");
    REQUIRE(sortCheck != nullptr);
    REQUIRE(sortCombo != nullptr);
    REQUIRE(surfCheck != nullptr);
    REQUIRE(surfCombo != nullptr);
    REQUIRE(ricochetCheck != nullptr);

    REQUIRE(editor->selectDeclByName("textures/rock/cliff_a"));
    textEdit->setPlainText(
      "textures/rock/cliff_a\n{\n    stone\n    ricochet\n    sort 10\n}");
    for (int i = 0; i < 100 && !sortCheck->isChecked(); ++i)
    {
      QTest::qWait(20);
    }

    CHECK(surfCheck->isChecked());
    CHECK(surfCombo->currentText() == "stone");
    CHECK(ricochetCheck->isChecked());
    CHECK(sortCheck->isChecked());
    CHECK(sortCombo->currentText() == "10");

    sortCombo->setCurrentIndex(0);
    CHECK(textEdit->toPlainText().contains("sort subview"));
    CHECK_FALSE(textEdit->toPlainText().contains("sort 10"));
  }

  SECTION("keyword checkbox edits preserve text editor undo history")
  {
    REQUIRE(editor->selectDeclByName("textures/rock/cliff_a"));
    const auto initialText = textEdit->toPlainText();

    auto cursor = textEdit->textCursor();
    cursor.beginEditBlock();
    cursor.movePosition(QTextCursor::EndOfLine);
    cursor.insertText(" // manual");
    cursor.endEditBlock();
    const auto afterManualEdit = textEdit->toPlainText();
    REQUIRE(afterManualEdit != initialText);

    ssrCheck->setChecked(true);
    CHECK(textEdit->toPlainText().contains("ssr"));
    CHECK(textEdit->toPlainText().contains("// manual"));

    textEdit->undo();
    CHECK(textEdit->toPlainText() == afterManualEdit);

    textEdit->undo();
    CHECK(textEdit->toPlainText() == initialText);
  }
}

} // namespace tb::ui
