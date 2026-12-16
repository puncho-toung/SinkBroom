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

#include <QLineEdit>
#include <QListWidget>
#include <QScrollBar>

#include "SidebarTestUtils.h"
#include "gl/ResourceId.h"
#include "gl/FontDescriptor.h"
#include "gl/Material.h"
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "mdl/GameConfigFixture.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Assets.h"
#include "mdl/UtilityMaterialConfig.h"
#include "ui/CatchConfig.h"
#include "ui/MapDocument.h"
#include "ui/MaterialBrowser.h"
#include "ui/MaterialBrowserScope.h"
#include "ui/MaterialBrowserView.h"
#include "ui/Splitter.h"

#include "vm/bbox.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{

TEST_CASE("MaterialBrowserView")
{
  SECTION("filterMaterials")
  {
    auto used = gl::Material{"base/used", gl::createTextureResource(gl::Texture{4, 4})};
    used.incUsageCount();

    auto missing =
      gl::Material{"base/missing", gl::createTextureResource(gl::Texture{4, 4})};
    missing.setPreviewImageMissing(true);

    const auto plain =
      gl::Material{"other/plain", gl::createTextureResource(gl::Texture{4, 4})};

    const auto all = std::vector<const gl::Material*>{&used, &missing, &plain};

    CHECK(filterMaterials(all, false, false, "") == all);
    CHECK(
      filterMaterials(all, true, false, "") == std::vector<const gl::Material*>{&used});
    CHECK(
      filterMaterials(all, false, true, "")
      == std::vector<const gl::Material*>{&used, &plain});
    CHECK(
      filterMaterials(all, true, true, "") == std::vector<const gl::Material*>{&used});

    // a name must contain one of the words, ignoring case
    CHECK(
      filterMaterials(all, false, false, "BASE")
      == std::vector<const gl::Material*>{&used, &missing});
    CHECK(
      filterMaterials(all, false, true, "base plain")
      == std::vector<const gl::Material*>{&used, &plain});

    // the scope sorts out the game's utility materials
    auto caulk =
      gl::Material{"common/caulk", gl::createTextureResource(gl::Texture{4, 4})};
    caulk.incUsageCount();
    const auto nodraw =
      gl::Material{"common/nodraw", gl::createTextureResource(gl::Texture{4, 4})};
    const auto withUtility =
      std::vector<const gl::Material*>{&used, &caulk, &plain, &nodraw};
    const auto utilityMaterials = std::vector<mdl::UtilityMaterialConfig>{
      {.pattern = "common/caulk", .description = "Seals the map."},
      {.pattern = "common/*", .description = ""},
    };

    // All, the default, ignores the list
    CHECK(filterMaterials(withUtility, false, false, "") == withUtility);
    CHECK(
      filterMaterials(
        withUtility, false, false, "", MaterialBrowserScope::All, utilityMaterials)
      == withUtility);

    // Regular hides the utility materials, Utility lists them alone
    CHECK(
      filterMaterials(
        withUtility, false, false, "", MaterialBrowserScope::Regular, utilityMaterials)
      == std::vector<const gl::Material*>{&used, &plain});
    CHECK(
      filterMaterials(
        withUtility, false, false, "", MaterialBrowserScope::Utility, utilityMaterials)
      == std::vector<const gl::Material*>{&caulk, &nodraw});

    // the other filters apply within the scope
    CHECK(
      filterMaterials(
        withUtility, true, false, "", MaterialBrowserScope::Utility, utilityMaterials)
      == std::vector<const gl::Material*>{&caulk});
    CHECK(
      filterMaterials(
        withUtility,
        false,
        false,
        "NODRAW",
        MaterialBrowserScope::Utility,
        utilityMaterials)
      == std::vector<const gl::Material*>{&nodraw});
    CHECK(filterMaterials(
            withUtility,
            false,
            false,
            "common",
            MaterialBrowserScope::Regular,
            utilityMaterials)
            .empty());

    // a game without utility materials: the regular browser lists everything, the
    // utility browser nothing
    CHECK(
      filterMaterials(withUtility, false, false, "", MaterialBrowserScope::Regular, {})
      == withUtility);
    CHECK(
      filterMaterials(withUtility, false, false, "", MaterialBrowserScope::Utility, {})
        .empty());

    // decl file filter: nullopt keeps all, a path keeps only that file (ignoring case),
    // and an empty path keeps only image-only materials without a decl file
    auto wallMat =
      gl::Material{"base/wall", gl::createTextureResource(gl::Texture{4, 4})};
    wallMat.setDeclFile("materials/base_wall.mtr");
    wallMat.incUsageCount();

    auto floorMat =
      gl::Material{"base/floor", gl::createTextureResource(gl::Texture{4, 4})};
    floorMat.setDeclFile("materials/floors.mtr");

    const auto imageOnly =
      gl::Material{"loose/img", gl::createTextureResource(gl::Texture{4, 4})};

    const auto byFile =
      std::vector<const gl::Material*>{&wallMat, &floorMat, &imageOnly};

    CHECK(
      filterMaterials(
        byFile, false, false, "", MaterialBrowserScope::All, {}, std::nullopt)
      == byFile);
    CHECK(
      filterMaterials(
        byFile,
        false,
        false,
        "",
        MaterialBrowserScope::All,
        {},
        std::filesystem::path{"materials/base_wall.mtr"})
      == std::vector<const gl::Material*>{&wallMat});
    CHECK(
      filterMaterials(
        byFile,
        false,
        false,
        "",
        MaterialBrowserScope::All,
        {},
        std::filesystem::path{"MATERIALS/BASE_WALL.MTR"})
      == std::vector<const gl::Material*>{&wallMat});
    CHECK(
      filterMaterials(
        byFile,
        false,
        false,
        "",
        MaterialBrowserScope::All,
        {},
        std::filesystem::path{"materials\\base_wall.mtr"})
      == std::vector<const gl::Material*>{&wallMat});
    CHECK(
      filterMaterials(
        byFile,
        false,
        false,
        "",
        MaterialBrowserScope::All,
        {},
        std::filesystem::path{})
      == std::vector<const gl::Material*>{&imageOnly});
    // other filters combine on top of the decl file filter
    CHECK(
      filterMaterials(
        byFile,
        true,
        false,
        "",
        MaterialBrowserScope::All,
        {},
        std::filesystem::path{"materials/floors.mtr"})
        .empty());
  }

  SECTION("matchesMaterialFileFilter")
  {
    CHECK(matchesMaterialFileFilter("base_wall.mtr", ""));
    CHECK(matchesMaterialFileFilter("base_wall.mtr", "wall"));
    CHECK(matchesMaterialFileFilter("walls_old.mtr", "wall"));
    CHECK(matchesMaterialFileFilter("Base_Wall.MTR", "WALL"));
    CHECK(matchesMaterialFileFilter("base_wall.mtr", "base wall"));
    CHECK_FALSE(matchesMaterialFileFilter("walls_old.mtr", "base wall"));
    CHECK_FALSE(matchesMaterialFileFilter("doors.mtr", "wall"));
  }

  SECTION("MaterialBrowser file side panel")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();

    // Game without shader files: list has only All materials and panel starts collapsed
    REQUIRE(context.document.create(
      context.appController.environmentConfig(),
      mdl::QuakeGameInfo,
      mdl::MapFormat::Valve,
      vm::bbox3d{8192.0}));
    {
      auto quakeBrowser = MaterialBrowser{context.appController, context.document};
      const auto* splitter =
        quakeBrowser.findChild<Splitter*>("MaterialBrowser_Splitter");
      const auto* fileList =
        quakeBrowser.findChild<QListWidget*>("MaterialBrowser_FileList");
      REQUIRE(splitter != nullptr);
      REQUIRE(fileList != nullptr);
      REQUIRE(splitter->sizes().size() == 2);
      CHECK(splitter->sizes()[0] == 0);
      REQUIRE(fileList->count() == 1);
      CHECK(fileList->item(0)->text().startsWith("[-] All materials ("));
    }

    // Game with shader files: panel opens and lists files sorted ignoring case
    static const auto doom3GameInfo = [] {
      auto result = mdl::Doom3BFGGameInfo;
      result.gameConfig.materialConfig.root = "no_materials";
      return result;
    }();
    REQUIRE(context.document.create(
      context.appController.environmentConfig(),
      doom3GameInfo,
      mdl::MapFormat::Doom3_Valve,
      vm::bbox3d{8192.0}));

    auto mats = std::vector<gl::Material>{};
    {
      auto m1 =
        gl::Material{"base/wall1", gl::createTextureResource(gl::Texture{4, 4})};
      m1.setDeclFile("materials/Zebra_Wall.mtr");
      mats.push_back(std::move(m1));

      auto m2 =
        gl::Material{"base/wall2", gl::createTextureResource(gl::Texture{4, 4})};
      m2.setDeclFile("materials/alpha_wall.mtr");
      mats.push_back(std::move(m2));

      auto m3 =
        gl::Material{"loose/img", gl::createTextureResource(gl::Texture{4, 4})};
      mats.push_back(std::move(m3));
    }
    auto cols = std::vector<gl::MaterialCollection>{};
    cols.emplace_back("textures/base", std::move(mats));
    context.document.map().materialManager().setMaterialCollections(std::move(cols));

    auto doom3Browser = MaterialBrowser{
      context.appController, context.document, MaterialBrowserScope::Regular};
    const auto* splitter = doom3Browser.findChild<Splitter*>("MaterialBrowser_Splitter");
    const auto* fileList =
      doom3Browser.findChild<QListWidget*>("MaterialBrowser_FileList");
    auto* fileFilterBox =
      doom3Browser.findChild<QLineEdit*>("MaterialBrowser_FileFilterBox");
    REQUIRE(splitter != nullptr);
    REQUIRE(fileList != nullptr);
    REQUIRE(fileFilterBox != nullptr);
    CHECK(fileFilterBox->placeholderText() == "Files...");
    REQUIRE(splitter->sizes().size() == 2);
    CHECK(splitter->sizes()[0] > 0);

    REQUIRE(fileList->count() == 4);
    CHECK(fileList->item(0)->text() == "[-] All materials (3)");
    CHECK(fileList->item(1)->text() == "[+] alpha_wall.mtr (1)");
    CHECK(fileList->item(2)->text() == "[+] Zebra_Wall.mtr (1)");
    CHECK(fileList->item(3)->text() == "[+] (no .mtr file) (1)");

    // Partial middle-of-name search filters only the file list
    fileFilterBox->setText("wall");
    REQUIRE(fileList->count() == 3);
    CHECK(fileList->item(0)->text() == "[-] All materials (3)");
    CHECK(fileList->item(1)->text() == "[+] alpha_wall.mtr (1)");
    CHECK(fileList->item(2)->text() == "[+] Zebra_Wall.mtr (1)");

    // Clearing the filter restores all 4 rows
    fileFilterBox->setText("");
    REQUIRE(fileList->count() == 4);

    // File list is NOT rebuilt on documentDidChangeNotifier (map edits) or
    // resourcesWereProcessedNotifier (preview image uploads), but IS rebuilt when
    // collections change or a document is loaded
    auto setCollectionsWith = [&](const std::vector<std::filesystem::path>& extraDecls) {
      auto updatedMats = std::vector<gl::Material>{};
      auto addMat = [&](const std::string& name, const std::filesystem::path& declFile) {
        auto m = gl::Material{name, gl::createTextureResource(gl::Texture{4, 4})};
        if (!declFile.empty())
        {
          m.setDeclFile(declFile);
        }
        updatedMats.push_back(std::move(m));
      };
      addMat("base/wall1", "materials/Zebra_Wall.mtr");
      addMat("base/wall2", "materials/alpha_wall.mtr");
      addMat("loose/img", {});
      for (size_t i = 0; i < extraDecls.size(); ++i)
      {
        addMat("base/extra" + std::to_string(i), extraDecls[i]);
      }
      auto updatedCols = std::vector<gl::MaterialCollection>{};
      updatedCols.emplace_back("textures/base", std::move(updatedMats));
      context.document.map().materialManager().setMaterialCollections(
        std::move(updatedCols));
    };

    setCollectionsWith({"materials/beta_wall.mtr"});
    context.document.documentDidChangeNotifier();
    CHECK(fileList->count() == 4);

    context.document.materialCollectionsDidChangeNotifier();
    REQUIRE(fileList->count() == 5);
    CHECK(fileList->item(2)->text() == "[+] beta_wall.mtr (1)");

    setCollectionsWith({"materials/beta_wall.mtr", "materials/gamma_wall.mtr"});
    context.document.resourcesWereProcessedNotifier(std::vector<gl::ResourceId>{});
    CHECK(fileList->count() == 5);

    setCollectionsWith(
      {"materials/beta_wall.mtr", "materials/gamma_wall.mtr", "materials/delta_wall.mtr"});
    context.document.documentWasLoadedNotifier();
    REQUIRE(fileList->count() == 7);
    CHECK(fileList->item(3)->text() == "[+] delta_wall.mtr (1)");
  }

  SECTION("MaterialBrowser updates file list when collections are toggled and skips unrelated edits")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();

    static const auto doom3GameInfo = [] {
      auto result = mdl::Doom3BFGGameInfo;
      result.gameConfig.materialConfig.root = "no_materials";
      return result;
    }();
    REQUIRE(context.document.create(
      context.appController.environmentConfig(),
      doom3GameInfo,
      mdl::MapFormat::Doom3_Valve,
      vm::bbox3d{8192.0}));

    auto baseMats = std::vector<gl::Material>{};
    {
      auto m = gl::Material{"base/wall1", gl::createTextureResource(gl::Texture{4, 4})};
      m.setDeclFile("materials/alpha_wall.mtr");
      baseMats.push_back(std::move(m));
    }
    auto extraMats = std::vector<gl::Material>{};
    {
      auto m = gl::Material{"extra/trim1", gl::createTextureResource(gl::Texture{4, 4})};
      m.setDeclFile("materials/extra_trim.mtr");
      extraMats.push_back(std::move(m));
    }
    auto cols = std::vector<gl::MaterialCollection>{};
    cols.emplace_back("textures/base", std::move(baseMats));
    cols.emplace_back("textures/extra", std::move(extraMats));
    context.document.map().materialManager().setMaterialCollections(std::move(cols));

    auto browser = MaterialBrowser{
      context.appController, context.document, MaterialBrowserScope::Regular};
    auto* fileList = browser.findChild<QListWidget*>("MaterialBrowser_FileList");
    auto* view = browser.findChild<MaterialBrowserView*>();
    REQUIRE(fileList != nullptr);
    REQUIRE(view != nullptr);
    auto* scrollBar = view->parentWidget()->findChild<QScrollBar*>();
    REQUIRE(scrollBar != nullptr);

    REQUIRE(fileList->count() == 3);
    CHECK(fileList->item(0)->text() == "[-] All materials (2)");
    CHECK(fileList->item(1)->text() == "[+] alpha_wall.mtr (1)");
    CHECK(fileList->item(2)->text() == "[+] extra_trim.mtr (1)");

    // Select extra_trim.mtr as the active file filter
    emit fileList->itemClicked(fileList->item(2));
    REQUIRE(view->declFileFilter() == std::filesystem::path{"materials/extra_trim.mtr"});

    // Disabling textures/extra updates the file list and resets the vanished active filter
    mdl::setEnabledMaterialCollections(
      context.document.map(), {std::filesystem::path{"textures/base"}});
    REQUIRE(fileList->count() == 2);
    CHECK(fileList->item(0)->text() == "[-] All materials (1)");
    CHECK(fileList->item(1)->text() == "[+] alpha_wall.mtr (1)");
    CHECK_FALSE(view->declFileFilter().has_value());

    // Re-enabling both collections restores the file list entry
    mdl::setEnabledMaterialCollections(
      context.document.map(),
      {std::filesystem::path{"textures/base"}, std::filesystem::path{"textures/extra"}});
    REQUIRE(fileList->count() == 3);
    CHECK(fileList->item(0)->text() == "[-] All materials (2)");

    // An unrelated documentDidChangeNotifier neither invalidates the view nor clobbers selection
    const auto* pickedMat = context.document.map().materialManager().material("base/wall1");
    REQUIRE(pickedMat != nullptr);
    browser.setSelectedMaterial(pickedMat);
    REQUIRE(browser.selectedMaterial() == pickedMat);

    view->clear();
    scrollBar->setMaximum(12345);
    context.document.documentDidChangeNotifier();
    view->scrollToCell([](const auto&) { return false; });
    CHECK(scrollBar->maximum() == 12345);
    CHECK(browser.selectedMaterial() == pickedMat);
  }

  SECTION("wrapWords")
  {
    // every character 7 units wide
    const auto measureWidth = [](const std::string& text) {
      return float(text.size()) * 7.0f;
    };

    // a text that fits stays on one line
    CHECK(wrapWords("Seals the map.", 252.0f, measureWidth) == "Seals the map.");
    CHECK(wrapWords("Seals the map.", 98.0f, measureWidth) == "Seals the map.");

    // a long text breaks between words, each line as long as it can be
    CHECK(
      wrapWords("Invisible and solid; seals the map.", 70.0f, measureWidth)
      == "Invisible\nand solid;\nseals the\nmap.");
    CHECK(
      wrapWords("Invisible and solid; seals the map.", 140.0f, measureWidth)
      == "Invisible and solid;\nseals the map.");

    // a word wider than a line stands alone on its own line
    CHECK(
      wrapWords("a trigger_once_entityname b", 35.0f, measureWidth)
      == "a\ntrigger_once_entityname\nb");
    CHECK(
      wrapWords("trigger_once_entityname", 35.0f, measureWidth)
      == "trigger_once_entityname");

    // an empty text has no lines
    CHECK(wrapWords("", 70.0f, measureWidth).empty());
    CHECK(wrapWords("   ", 70.0f, measureWidth).empty());

    // repeated, leading and trailing spaces do not make empty words
    CHECK(wrapWords("  Seals   the  map.  ", 252.0f, measureWidth) == "Seals the map.");
    CHECK(wrapWords("Seals    the map.", 63.0f, measureWidth) == "Seals the\nmap.");
  }

  SECTION("materialBorder")
  {
    const auto plain =
      gl::Material{"base/plain", gl::createTextureResource(gl::Texture{4, 4})};

    auto used = gl::Material{"base/used", gl::createTextureResource(gl::Texture{4, 4})};
    used.incUsageCount();

    auto translucent =
      gl::Material{"base/glass", gl::createTextureResource(gl::Texture{4, 4})};
    translucent.setSurfaceParms({"coverage_translucent"});

    auto usedTranslucent =
      gl::Material{"base/decal", gl::createTextureResource(gl::Texture{4, 4})};
    usedTranslucent.setSurfaceParms({"coverage_translucent", "nonsolid"});
    usedTranslucent.incUsageCount();

    // an alpha tested material is perforated, which doesn't seal either
    auto grate = gl::Material{"base/grate", gl::createTextureResource(gl::Texture{4, 4})};
    grate.setSurfaceParms({"coverage_perforated", "metal"});

    // other surface parms don't matter
    auto opaque =
      gl::Material{"base/opaque", gl::createTextureResource(gl::Texture{4, 4})};
    opaque.setSurfaceParms({"coverage_opaque", "metal"});

    // only the coverage counts, not the alpha or blend function of the preview
    auto blended =
      gl::Material{"base/blended", gl::createTextureResource(gl::Texture{4, 4})};
    blended.setAlphaFunc(gl::MaterialAlphaFunc::Compare::GreaterEqual, 0.5f);
    blended.setBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    CHECK(materialBorder(plain, false) == MaterialBorder::Default);
    CHECK(materialBorder(opaque, false) == MaterialBorder::Default);
    CHECK(materialBorder(blended, false) == MaterialBorder::Default);
    CHECK(materialBorder(used, false) == MaterialBorder::Used);
    CHECK(materialBorder(translucent, false) == MaterialBorder::NonSealing);
    CHECK(materialBorder(grate, false) == MaterialBorder::NonSealing);

    blended.incUsageCount();
    CHECK(materialBorder(blended, false) == MaterialBorder::Used);

    // the leak warning wins over the usage
    CHECK(materialBorder(usedTranslucent, false) == MaterialBorder::NonSealing);

    // the selection wins over everything
    CHECK(materialBorder(plain, true) == MaterialBorder::Selected);
    CHECK(materialBorder(usedTranslucent, true) == MaterialBorder::Selected);
  }

  SECTION("utility materials tile with concise titles and keep hover tooltips")
  {
    struct TestableMaterialBrowserView : public MaterialBrowserView
    {
      using MaterialBrowserView::MaterialBrowserView;

      void initLayoutForTest(Layout& layout) { doInitLayout(layout); }
      std::string cellTitleForTest(
        const gl::Material& material, float maxWidth, const gl::FontDescriptor& font)
      {
        return cellTitle(material, maxWidth, font);
      }
      QString tooltipForTest(const Cell& cell) { return tooltip(cell); }
    };

    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();

    // Load Doom3BFG game config without scanning disk materials (no GL font needed)
    static const auto doom3GameInfo = [] {
      auto result = mdl::Doom3BFGGameInfo;
      result.gameConfig.materialConfig.root = "no_materials";
      return result;
    }();
    REQUIRE(context.document.create(
      context.appController.environmentConfig(),
      doom3GameInfo,
      mdl::MapFormat::Doom3_Valve,
      vm::bbox3d{8192.0}));

    auto regularView = TestableMaterialBrowserView{
      context.appController, nullptr, context.document, MaterialBrowserScope::Regular};
    auto utilityView = TestableMaterialBrowserView{
      context.appController, nullptr, context.document, MaterialBrowserScope::Utility};

    auto regularLayout = CellLayout{};
    regularLayout.setWidth(320.0f);
    regularView.initLayoutForTest(regularLayout);

    auto utilityLayout = CellLayout{};
    utilityLayout.setWidth(320.0f);
    utilityView.initLayoutForTest(utilityLayout);

    // Utility textures use the same compact tile width as regular materials
    CHECK(utilityLayout.maxCellWidth() == regularLayout.maxCellWidth());

    const auto caulk =
      gl::Material{"common/caulk", gl::createTextureResource(gl::Texture{64, 64})};
    const auto font = gl::FontDescriptor{"", 12u};

    // Concise filename-only title (no description embedded in tile title)
    const auto title =
      utilityView.cellTitleForTest(caulk, utilityLayout.maxCellWidth() - 4.0f, font);
    CHECK(title == "caulk");
    CHECK(title.find('\n') == std::string::npos);

    // Hover tooltip retains the full utility material name and description
    utilityLayout.addItem(
      &caulk, title, 64.0f, 64.0f, utilityLayout.maxCellWidth(), 16.0f);
    REQUIRE(!utilityLayout.groups().empty());
    REQUIRE(!utilityLayout.groups().front().rows().empty());
    REQUIRE(!utilityLayout.groups().front().rows().front().cells().empty());

    const auto tip = utilityView.tooltipForTest(
      utilityLayout.groups().front().rows().front().cells().front());
    CHECK(tip.contains("common/caulk"));
    CHECK(tip.contains("Seals the map."));
  }
}

} // namespace tb::ui
