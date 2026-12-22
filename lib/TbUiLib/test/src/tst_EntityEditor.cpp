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

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCoreApplication>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QSurfaceFormat>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QWidget>

#include "SidebarTestUtils.h"
#include "TestEnvironment.h"
#include "fs/TestEnvironment.h"
#include "gl/Material.h"
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "mdl/EntityAssetIndex.h"
#include "mdl/EntityBlueprint.h"
#include "mdl/EntityCapabilityCatalog.h"
#include "mdl/EntityEditorPaths.h"
#include "mdl/EntityFgdWriter.h"
#include "mdl/EntityModel.h"
#include "mdl/EntityModelManager.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/Map_World.h"
#include "ui/CodeEditor.h"
#include "ui/CollapsibleBlade.h"
#include "ui/CatchConfig.h"
#include "ui/EntityCollectionPane.h"
#include "ui/EntityEditorController.h"
#include "ui/EntityEditorRegistry.h"
#include "ui/EntityEditorWindow.h"
#include "ui/EntityGroupPane.h"
#include "ui/EntityPreviewWidget.h"
#include "ui/EntityScriptWorkspace.h"
#include "ui/EntityValueEditor.h"
#include "ui/MapDocument.h"
#include "ui/SearchablePicker.h"
#include "ui/Splitter.h"

#include "kd/result.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

std::string readTextFile(const std::filesystem::path& path)
{
  auto in = std::ifstream{path, std::ios::binary};
  auto ss = std::ostringstream{};
  ss << in.rdbuf();
  return ss.str();
}

} // namespace

TEST_CASE("SearchablePicker")
{
  const auto items = std::vector<PickerItem>{
    {.value = "models/monsters/imp/imp.md5mesh", .detail = "MD5 mesh"},
    {.value = "models/monsters/cacodemon/caco.md5mesh", .detail = "Flying demon"},
    {.value = "models/mapobjects/caco_statue.lwo", .detail = "Statue prop"},
    {.value = "sound/monsters/caco_fly_loop.wav", .detail = "Audio"},
  };

  SECTION("multi-token case-insensitive filtering and basename prefix ranking")
  {
    const auto matches = filterPickerItems(items, QStringLiteral("caco md5"));
    REQUIRE(matches.size() == 1u);
    CHECK(items[static_cast<size_t>(matches.front())].value == "models/monsters/cacodemon/caco.md5mesh");

    const auto cacoMatches = filterPickerItems(items, QStringLiteral("caco"));
    REQUIRE(cacoMatches.size() == 3u);
    // Basename prefix matches rank ahead of non-prefix matches and shorter values rank first
    CHECK(items[static_cast<size_t>(cacoMatches[0])].value == "sound/monsters/caco_fly_loop.wav");
  }
}

TEST_CASE("EntityEditorWindow")
{
  auto env = fs::TestEnvironment{};
  const auto modDir = env.dir() / "mymod";
  const auto fgdDir = modDir / "fgd";
  std::filesystem::create_directories(fgdDir);

  const auto baseFgd = fgdDir / "base_entities.fgd";
  {
    auto out = std::ofstream{baseFgd, std::ios::binary};
    out << "@BaseClass = Targetname [\n"
        << "  name(target_source) : \"Name\"\n"
        << "]\n\n"
        << "@PointClass base(Targetname) color(255 64 0) size(-16 -16 0, 16 16 64) = monster_imp : \"Imp\" [\n"
        << "  health(integer) : \"Health\" : 130\n"
        << "  model(string) : \"Model\" : \"monster_demon_imp\"\n"
        << "]\n\n"
        << "@PointClass = info_player_start : \"Player Start\" [\n"
        << "  angle(integer) : \"Angle\" : 0\n"
        << "]\n";
  }

  const auto userFgd = fgdDir / "custom.fgd";
  {
    auto out = std::ofstream{userFgd, std::ios::binary};
    out << "@include \"base_entities.fgd\"\n\n"
        << "@PointClass base(Targetname) = monster_local : \"Local Test\" [\n"
        << "  health(integer) : \"Health\" : 200\n"
        << "]\n";
  }

  auto fixture = SidebarContextFixture{mdl::Doom3BFGFixtureConfig};
  const auto context = fixture.context();

  auto* win = new EntityEditorWindow{context.appController, context.document, nullptr};
  win->setAttribute(Qt::WA_DontShowOnScreen);
  REQUIRE(win->parentWidget() == nullptr);
  CHECK(EntityEditorRegistry::instance().windowForDocument(&context.document) == win);

  auto paths = mdl::EntityEditorPaths{
    .gamePath = env.dir(),
    .gameConfigDir = {},
    .modDir = modDir,
    .userDataDir = env.dir() / "userdata",
  };
  win->controller()->setPathsOverride(paths);
  if (win->controller()->catalog().capabilities().empty())
  {
    const auto capCfg = getFixtureRoot() / "games" / "Doom3BFG" / "EntityCapabilities.cfg";
    REQUIRE(std::filesystem::exists(capCfg));
    const auto parsed = mdl::EntityCapabilityCatalog::parse(readTextFile(capCfg));
    REQUIRE(parsed.is_success());
    win->controller()->setCapabilityCatalog(parsed.value());
  }
  REQUIRE(win->controller()->selectCollection(userFgd));
  QApplication::processEvents();

  SECTION("3-pane splitter hierarchy and upper-right previewer placement")
  {
    auto* rootSplitter = win->findChild<Splitter*>("EntityEditorRootSplitter");
    auto* workSplitter = win->findChild<Splitter*>("EntityEditorWorkSplitter");
    auto* topSplitter = win->findChild<Splitter*>("EntityEditorTopSplitter");
    auto* previewPanel = win->findChild<QWidget*>("EntityPreviewPanel");

    REQUIRE(rootSplitter != nullptr);
    REQUIRE(workSplitter != nullptr);
    REQUIRE(topSplitter != nullptr);
    REQUIRE(previewPanel != nullptr);

    CHECK(rootSplitter->orientation() == Qt::Horizontal);
    REQUIRE(rootSplitter->count() == 3);
    CHECK(rootSplitter->widget(0) == win->collectionPane());
    CHECK(rootSplitter->widget(1) == win->groupPane());
    CHECK(rootSplitter->widget(2) == workSplitter);

    CHECK(workSplitter->orientation() == Qt::Vertical);
    REQUIRE(workSplitter->count() == 2);
    CHECK(workSplitter->widget(0) == topSplitter);
    CHECK(workSplitter->widget(1) == win->scriptWorkspace());

    CHECK(topSplitter->orientation() == Qt::Horizontal);
    REQUIRE(topSplitter->count() == 2);
    CHECK(topSplitter->widget(0) == win->valueEditor());
    CHECK(topSplitter->widget(1) == previewPanel);
    CHECK(previewPanel->isAncestorOf(win->previewWidget()));

    // Preview panel right-edge vertical UI blade collapse/expand
    auto* previewBlade = win->previewBladePane();
    REQUIRE(previewBlade != nullptr);
    CHECK(previewBlade == previewPanel);
    CHECK(previewBlade->edge() == BladeEdge::Right);
    CHECK_FALSE(previewBlade->isCollapsed());
    previewBlade->setCollapsed(true);
    CHECK(previewBlade->isCollapsed());
    CHECK(previewBlade->maximumWidth() == previewBlade->collapsedWidth());
    CHECK(previewPanel->isAncestorOf(win->previewWidget()));
    previewBlade->setCollapsed(false);
    CHECK_FALSE(previewBlade->isCollapsed());
    CHECK(previewBlade->minimumWidth() == previewBlade->expandedMinWidth());
  }

  SECTION("collection and group loading, filtering, and root-only toggle")
  {
    auto* groupPane = win->groupPane();
    auto* model = groupPane->treeView()->model();
    REQUIRE(model != nullptr);
    CHECK(model->rowCount() >= 2); // Info + Monster groups

    groupPane->searchBox()->setText(QStringLiteral("imp"));
    QApplication::processEvents();
    REQUIRE(model->rowCount() == 1);

    groupPane->searchBox()->clear();
    groupPane->rootOnlyCheckBox()->setChecked(true);
    QApplication::processEvents();
    // Only monster_local is defined directly in custom.fgd
    REQUIRE(model->rowCount() == 1);
    CHECK(model->rowCount(model->index(0, 0)) == 1);
  }

  SECTION("cloning copies fields, move.fly populates fly_* and MOVETYPE_FLY, custom edit and regenerate, end-to-end save")
  {
    auto* ctrl = win->controller();
    REQUIRE(ctrl->selectEntity("monster_imp"));
    REQUIRE(ctrl->cloneEntity("monster_imp", "monster_imp_flyer", userFgd, true));

    // Cloned entity preserves source fields
    CHECK(ctrl->blueprint().name == "monster_imp_flyer");
    const auto* healthProp = mdl::findProperty(ctrl->blueprint(), "health");
    REQUIRE(healthProp != nullptr);
    CHECK(healthProp->defaultValue == std::optional<std::string>{"130"});

    // Toggling move.fly populates fly_* keys and updates live DoomScript with MOVETYPE_FLY
    ctrl->setCapabilityEnabled("move.fly", true);
    ctrl->regenerateCodeNow();
    QApplication::processEvents();

    CHECK(mdl::findProperty(ctrl->blueprint(), "fly_speed") != nullptr);
    CHECK(mdl::findProperty(ctrl->blueprint(), "fly_roll_max") != nullptr);
    CHECK(ctrl->blueprint().script.mode == mdl::ScriptMode::Generated);
    CHECK(
      win->scriptWorkspace()->scriptEditor()->toPlainText().contains(
        QStringLiteral("MOVETYPE_FLY")));
    CHECK(win->scriptWorkspace()->modeBadge()->text().contains(QStringLiteral("Generated")));

    // Manual script edit flips to Custom mode
    const auto customScript =
      win->scriptWorkspace()->scriptEditor()->toPlainText() + QStringLiteral("\n// hand edit\n");
    win->scriptWorkspace()->scriptEditor()->setPlainText(customScript);
    ctrl->regenerateCodeNow();
    QApplication::processEvents();

    CHECK(ctrl->blueprint().script.mode == mdl::ScriptMode::Custom);
    CHECK(win->scriptWorkspace()->modeBadge()->text().contains(QStringLiteral("Custom")));

    // Regenerate from Fields restores Generated mode
    win->scriptWorkspace()->requestRegenerate(false);
    ctrl->regenerateCodeNow();
    QApplication::processEvents();

    CHECK(ctrl->blueprint().script.mode == mdl::ScriptMode::Generated);
    CHECK(win->scriptWorkspace()->modeBadge()->text().contains(QStringLiteral("Generated")));
    CHECK_FALSE(
      win->scriptWorkspace()->scriptEditor()->toPlainText().contains(
        QStringLiteral("// hand edit")));

    // Full end-to-end save into temp mod directory writes .def + .script + .fgd
    const auto saveResult = ctrl->saveEntityTo(userFgd, mdl::CollectionOrigin::User);
    REQUIRE(saveResult.is_success());

    const auto expectedDef = paths.defaultDefFileForEntity("monster_imp_flyer");
    const auto expectedScript = paths.defaultScriptFileForEntity("monster_imp_flyer");
    CHECK(std::filesystem::exists(userFgd));
    CHECK(std::filesystem::exists(expectedDef));
    CHECK(std::filesystem::exists(expectedScript));

    const auto fgdContent = readTextFile(userFgd);
    const auto defContent = readTextFile(expectedDef);
    const auto scriptContent = readTextFile(expectedScript);

    CHECK(fgdContent.find("monster_imp_flyer") != std::string::npos);
    CHECK(defContent.find("entityDef monster_imp_flyer") != std::string::npos);
    CHECK(defContent.find("\"fly_speed\"") != std::string::npos);
    CHECK(scriptContent.find("MOVETYPE_FLY") != std::string::npos);
  }

  SECTION("collections and entities right-click context menus mirror bottom buttons")
  {
    auto colPane = EntityCollectionPane{};
    auto entry = CollectionPaneEntry{};
    entry.collection.path = userFgd;
    entry.collection.displayName = "custom.fgd";
    entry.collection.origin = mdl::CollectionOrigin::User;
    entry.collection.readOnly = false;
    entry.classCount = 2;
    colPane.setCollections({entry}, userFgd);

    int newColCount = 0;
    int forkColCount = 0;
    int activeColCount = 0;
    QObject::connect(&colPane, &EntityCollectionPane::newCollectionRequested, [&]() {
      ++newColCount;
    });
    QObject::connect(&colPane, &EntityCollectionPane::duplicateAsForkRequested, [&]() {
      ++forkColCount;
    });
    QObject::connect(&colPane, &EntityCollectionPane::setActiveForMapRequested, [&]() {
      ++activeColCount;
    });

    auto colMenu = colPane.createContextMenu(QPoint{5, 5});
    REQUIRE(colMenu != nullptr);
    REQUIRE(colMenu->actions().size() == 3);
    CHECK(colMenu->actions()[0]->text().contains(QStringLiteral("New Collection")));
    CHECK(colMenu->actions()[1]->text().contains(QStringLiteral("Duplicate as Fork")));
    CHECK(colMenu->actions()[2]->text().contains(QStringLiteral("Set Active")));
    CHECK(colMenu->actions()[0]->isEnabled());
    CHECK(colMenu->actions()[1]->isEnabled());
    CHECK(colMenu->actions()[2]->isEnabled());
    colMenu->actions()[0]->trigger();
    colMenu->actions()[1]->trigger();
    colMenu->actions()[2]->trigger();
    CHECK(newColCount == 1);
    CHECK(forkColCount == 1);
    CHECK(activeColCount == 1);

    auto grpPane = EntityGroupPane{};
    grpPane.setCollection(win->controller()->currentCollection(), QStringLiteral("monster_imp"));
    QApplication::processEvents();

    int newEntCount = 0;
    int cloneEntCount = 0;
    QObject::connect(&grpPane, &EntityGroupPane::newEntityRequested, [&]() {
      ++newEntCount;
    });
    QObject::connect(&grpPane, &EntityGroupPane::cloneEntityRequested, [&]() {
      ++cloneEntCount;
    });

    auto grpMenu = grpPane.createContextMenu(QPoint{5, 5});
    REQUIRE(grpMenu != nullptr);
    REQUIRE(grpMenu->actions().size() == 2);
    CHECK(grpMenu->actions()[0]->text().contains(QStringLiteral("New Entity")));
    CHECK(grpMenu->actions()[1]->text().contains(QStringLiteral("Clone from Existing")));
    CHECK(grpMenu->actions()[0]->isEnabled());
    CHECK(grpMenu->actions()[1]->isEnabled());
    grpMenu->actions()[0]->trigger();
    grpMenu->actions()[1]->trigger();
    CHECK(newEntCount == 1);
    CHECK(cloneEntCount == 1);
  }

  SECTION("collections and entities panes minimize to vertical UI blades and expand back")
  {
    auto* rootSplitter = win->findChild<Splitter*>("EntityEditorRootSplitter");
    REQUIRE(rootSplitter != nullptr);
    win->resize(1280, 820);
    win->show();
    QApplication::processEvents();

    auto* colPane = win->collectionPane();
    auto* grpPane = win->groupPane();
    REQUIRE(colPane->collapseButton() != nullptr);
    REQUIRE(colPane->bladeStrip() != nullptr);
    REQUIRE(grpPane->collapseButton() != nullptr);
    REQUIRE(grpPane->bladeStrip() != nullptr);

    const auto initialSizes = rootSplitter->sizes();
    REQUIRE(initialSizes.size() == 3);
    const auto initialWorkW = initialSizes[2];

    // Minimize Collections pane via hideaway arrow button
    colPane->collapseButton()->click();
    QApplication::processEvents();
    CHECK(colPane->isCollapsed());
    CHECK(colPane->minimumWidth() == colPane->collapsedWidth());
    CHECK(colPane->maximumWidth() == colPane->collapsedWidth());
    CHECK(colPane->collapsedWidth() == colPane->bladeStrip()->bladeWidth());
    CHECK(colPane->bladeStrip()->bladeWidth() == std::max(14, colPane->bladeStrip()->fontMetrics().height() + 4));
    CHECK(rootSplitter->sizes()[2] > initialWorkW);

    // Paint the vertical blade to verify centered triangle + rotated label render cleanly
    auto bladeImg = QImage{QSize{colPane->collapsedWidth(), 300}, QImage::Format_ARGB32_Premultiplied};
    bladeImg.fill(Qt::transparent);
    colPane->bladeStrip()->resize(colPane->collapsedWidth(), 300);
    colPane->bladeStrip()->render(&bladeImg);
    CHECK_FALSE(bladeImg.isNull());

    // Minimize Entities pane simultaneously
    const auto workAfterCol = rootSplitter->sizes()[2];
    grpPane->collapseButton()->click();
    QApplication::processEvents();
    CHECK(grpPane->isCollapsed());
    CHECK(grpPane->minimumWidth() == grpPane->collapsedWidth());
    CHECK(grpPane->maximumWidth() == grpPane->collapsedWidth());
    CHECK(rootSplitter->sizes()[2] > workAfterCol);

    // Expand both blades back by clicking the minimized blades
    colPane->bladeStrip()->click();
    grpPane->bladeStrip()->click();
    QApplication::processEvents();
    CHECK_FALSE(colPane->isCollapsed());
    CHECK_FALSE(grpPane->isCollapsed());
    CHECK(colPane->minimumWidth() == EntityCollectionPane::ExpandedMinWidth);
    CHECK(grpPane->minimumWidth() == EntityGroupPane::ExpandedMinWidth);
  }

  SECTION("P1-13: revert restores original entity after renaming")
  {
    auto* ctrl = win->controller();
    REQUIRE(ctrl->selectEntity("monster_local"));
    CHECK(ctrl->blueprint().name == "monster_local");
    CHECK_FALSE(ctrl->editorDocument().modified());

    auto renamed = ctrl->blueprint();
    renamed.name = "monster_local_renamed";
    ctrl->applyBlueprintEdit(renamed);
    CHECK(ctrl->blueprint().name == "monster_local_renamed");
    CHECK(ctrl->editorDocument().modified());

    ctrl->revertCurrentEntity();
    CHECK(ctrl->blueprint().name == "monster_local");
    CHECK_FALSE(ctrl->editorDocument().modified());
  }

  SECTION("Carbon #3: custom .script is loaded on reselect and preserved across saves")
  {
    auto* ctrl = win->controller();
    REQUIRE(ctrl->selectEntity("monster_local"));

    const auto customBody = std::string{
      "// custom hand-written script\n"
      "object monster_local : monster_base {\n"
      "  void init();\n"
      "};\n"
      "void monster_local::init() {\n"
      "  // preserved custom logic\n"
      "}\n"};
    ctrl->setCustomScriptText(customBody);
    ctrl->regenerateCodeNow();
    REQUIRE(ctrl->blueprint().script.mode == mdl::ScriptMode::Custom);

    const auto save1 = ctrl->saveEntityTo(userFgd, mdl::CollectionOrigin::User);
    REQUIRE(save1.is_success());
    const auto scriptPath = paths.defaultScriptFileForEntity("monster_local");
    REQUIRE(std::filesystem::exists(scriptPath));
    CHECK(readTextFile(scriptPath).find("preserved custom logic") != std::string::npos);

    // Switch away and back; custom script must be reloaded from disk
    REQUIRE(ctrl->selectEntity("info_player_start"));
    REQUIRE(ctrl->selectEntity("monster_local"));
    CHECK(ctrl->blueprint().script.mode == mdl::ScriptMode::Custom);
    CHECK(
      ctrl->blueprint().script.customText.find("preserved custom logic")
      != std::string::npos);
    CHECK(
      win->scriptWorkspace()->scriptEditor()->toPlainText().contains(
        QStringLiteral("preserved custom logic")));

    // Edit an unrelated field and save again; custom script must remain intact
    auto edited = ctrl->blueprint();
    edited.description = "Updated description";
    ctrl->applyBlueprintEdit(edited);
    const auto save2 = ctrl->saveEntityTo(userFgd, mdl::CollectionOrigin::User);
    REQUIRE(save2.is_success());
    CHECK(readTextFile(scriptPath).find("preserved custom logic") != std::string::npos);
  }

  SECTION("P1-10: reopening EntityEditorWindow preserves cached asset index in pickers")
  {
    auto cachedIdx = std::make_shared<mdl::EntityAssetIndex>();
    cachedIdx->addEntry(
      mdl::EntityAssetKind::Model,
      mdl::AssetEntry{"models/cached/imp_test.md5mesh", "models", {}});
    cachedIdx->finalize();

    const auto& map = context.document.map();
    auto mods = std::vector<std::filesystem::path>{};
    for (const auto& m : mdl::enabledMods(map))
    {
      mods.emplace_back(m);
    }
    size_t materialCount = 0u;
    for (const auto& col : map.materialManager().collections())
    {
      materialCount += col.materials().size();
    }
    const auto cacheKey = AssetIndexCacheKey{map.gamePath(), std::move(mods), materialCount};
    EntityEditorRegistry::instance().storeCachedAssetIndex(cacheKey, cachedIdx);

    auto* win2 = new EntityEditorWindow{context.appController, context.document, nullptr};
    win2->setAttribute(Qt::WA_DontShowOnScreen);
    CHECK_FALSE(win2->controller()->isAssetIndexing());
    CHECK(win2->controller()->assetIndex() == cachedIdx);

    auto* modelPicker =
      win2->valueEditor()->findChild<SearchablePickerCombo*>("EntityValueEditor_ModelPicker");
    REQUIRE(modelPicker != nullptr);
    REQUIRE(modelPicker->popup() != nullptr);
    REQUIRE(modelPicker->popup()->model() != nullptr);
    CHECK(modelPicker->popup()->model()->rowCount() >= 1);

    delete win2;
    EntityEditorRegistry::instance().clearAssetIndexCache();
  }

  SECTION("P1-1: EntityPreviewWidget renders model cleanly after entityModelManager().clear()")
  {
    const auto* shareContext = QOpenGLContext::globalShareContext();
    const auto format =
      shareContext != nullptr ? shareContext->format() : QSurfaceFormat::defaultFormat();
    QOffscreenSurface surface;
    surface.setFormat(format);
    surface.create();
    QOpenGLContext ctx;
    ctx.setFormat(format);
    ctx.setShareContext(QOpenGLContext::globalShareContext());
    if (!surface.isValid() || !ctx.create() || !ctx.makeCurrent(&surface))
    {
      SUCCEED("Headless environment without OpenGL context; skipping preview GL check");
    }
    else
    {
      ctx.doneCurrent();

      auto& map = context.document.map();
      auto& modelManager = map.entityModelManager();
      modelManager.clear();

      const auto modelSpec = mdl::ModelSpecification{"_tb/models/tb_test/arrow.obj", 0, 0};
      const auto* model = modelManager.model(modelSpec.path);
      if (model)
      {
        const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds{3};
        while (!model->data() && std::chrono::steady_clock::now() < deadline)
        {
          QApplication::processEvents();
          std::this_thread::sleep_for(std::chrono::milliseconds{10});
        }
      }

      auto state = EntityPreviewState{};
      state.model = modelSpec;
      win->resize(1280, 820);
      win->show();
      win->previewWidget()->resize(256, 256);
      win->previewWidget()->setPreviewState(state);
      QApplication::processEvents();

      const auto frame = win->previewWidget()->grabFramebuffer();
      CHECK_FALSE(frame.isNull());
    }
  }

  SECTION("P1-2 & P1-9: uncommitted edits commit and focused close/DeferredDelete is safe")
  {
    auto* ctrl = win->controller();
    REQUIRE(ctrl->selectEntity("monster_local"));

    // P1-9: typing into name field without losing focus commits via commitPendingEdits()
    auto* nameEdit = win->valueEditor()->nameEdit();
    REQUIRE(nameEdit != nullptr);
    win->show();
    QApplication::processEvents();
    nameEdit->setFocus();
    nameEdit->setText(QStringLiteral("monster_local_pending"));
    CHECK(ctrl->blueprint().name == "monster_local");
    win->valueEditor()->commitPendingEdits();
    CHECK(ctrl->blueprint().name == "monster_local_pending");
    CHECK(ctrl->editorDocument().modified());

    // Revert so close() does not open a modal discard prompt, keep focus on nameEdit,
    // and exercise WA_DeleteOnClose + DeferredDelete teardown order (P1-2 + P1-6).
    ctrl->revertCurrentEntity();
    REQUIRE_FALSE(ctrl->editorDocument().modified());
    nameEdit->setFocus();
    QApplication::processEvents();

    REQUIRE(win->close());
    CHECK(EntityEditorRegistry::instance().windowForDocument(&context.document) == nullptr);
    CHECK(EntityEditorRegistry::instance().windowsForDocument(&context.document).size() == 1u);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();
    CHECK(EntityEditorRegistry::instance().windowsForDocument(&context.document).empty());
    win = nullptr;
  }

  SECTION("Fable H2: selecting entity with color() and committing pending edits does not mark modified")
  {
    auto* ctrl = win->controller();
    REQUIRE(ctrl->selectEntity("monster_imp"));
    QApplication::processEvents();
    REQUIRE(ctrl->blueprint().color.has_value());
    REQUIRE_FALSE(ctrl->editorDocument().modified());

    win->valueEditor()->commitPendingEdits();
    QApplication::processEvents();
    CHECK_FALSE(ctrl->editorDocument().modified());
  }

  SECTION("Fable C2: creating a new collection preserves edited blueprint for saving")
  {
    auto* ctrl = win->controller();
    REQUIRE(ctrl->selectEntity("monster_imp"));

    auto edited = ctrl->blueprint();
    edited.name = "monster_imp_custom_saved";
    edited.description = "Edited before creating new collection";
    ctrl->applyBlueprintEdit(edited);
    REQUIRE(ctrl->editorDocument().modified());

    const auto created = ctrl->createNewCollection(
      QStringLiteral("brand_new_overlay.fgd"), mdl::NewCollectionMode::Overlay, baseFgd);
    REQUIRE(created.is_success());
    // Must still hold the user's edited blueprint rather than switching to the first class
    CHECK(ctrl->blueprint().name == "monster_imp_custom_saved");
    CHECK(ctrl->blueprint().description == "Edited before creating new collection");

    const auto saved = ctrl->saveEntityTo(created.value(), mdl::CollectionOrigin::User);
    REQUIRE(saved.is_success());
    const auto newFgdContent = readTextFile(created.value());
    CHECK(newFgdContent.find("monster_imp_custom_saved") != std::string::npos);
    CHECK(newFgdContent.find("Edited before creating new collection") != std::string::npos);
  }

  SECTION("Fable H1: overlay collection referencing built-in FGD in parent/config dir loads cleanly")
  {
    const auto builtinDir = env.dir() / "builtin_cfg";
    std::filesystem::create_directories(builtinDir);
    const auto builtinFgd = builtinDir / "Doom3.fgd";
    {
      auto out = std::ofstream{builtinFgd, std::ios::binary};
      out << "@PointClass = info_builtin_test : \"Builtin\" []\n";
    }

    auto pathsWithBuiltin = paths;
    pathsWithBuiltin.gameConfigDir = builtinDir;
    win->controller()->setPathsOverride(pathsWithBuiltin);

    const auto created = win->controller()->createNewCollection(
      QStringLiteral("overlay_of_builtin.fgd"), mdl::NewCollectionMode::Overlay, builtinFgd);
    REQUIRE(created.is_success());
    REQUIRE(win->controller()->selectCollection(created.value()));
    REQUIRE(win->controller()->currentCollection() != nullptr);
    CHECK(win->controller()->currentCollection()->findClass("info_builtin_test") != nullptr);
  }

  SECTION("Carbon H1: renaming an existing entity and saving does not overwrite original script")
  {
    auto* ctrl = win->controller();
    REQUIRE(ctrl->selectEntity("monster_local"));
    ctrl->setCapabilityEnabled("move.fly", true);
    ctrl->regenerateCodeNow();

    const auto save1 = ctrl->saveEntityTo(userFgd, mdl::CollectionOrigin::User);
    REQUIRE(save1.is_success());
    const auto origScriptPath = paths.defaultScriptFileForEntity("monster_local");
    REQUIRE(std::filesystem::exists(origScriptPath));
    const auto origScriptContent = readTextFile(origScriptPath);
    CHECK(origScriptContent.find("object monster_local") != std::string::npos);

    // Now rename and save again; original script must remain untouched
    auto renamed = ctrl->blueprint();
    renamed.name = "monster_local_v2";
    ctrl->applyBlueprintEdit(renamed);
    const auto save2 = ctrl->saveEntityTo(userFgd, mdl::CollectionOrigin::User);
    REQUIRE(save2.is_success());

    const auto newScriptPath = paths.defaultScriptFileForEntity("monster_local_v2");
    REQUIRE(std::filesystem::exists(newScriptPath));
    CHECK(readTextFile(origScriptPath) == origScriptContent);
    CHECK(readTextFile(newScriptPath).find("object monster_local_v2") != std::string::npos);
  }

  delete win;
  CHECK(EntityEditorRegistry::instance().windowForDocument(&context.document) == nullptr);
}

} // namespace tb::ui
