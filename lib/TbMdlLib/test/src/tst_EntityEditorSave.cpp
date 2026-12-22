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

#include "mdl/DeclTextDocument.h"
#include "mdl/EntityDefWriter.h"
#include "mdl/EntityEditorSave.h"
#include "mdl/EntityFgdCollection.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{
namespace
{

struct SaveTempDir
{
  std::filesystem::path path;
  explicit SaveTempDir(const std::string& tag)
  {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path()
           / ("tb_ent_save_" + tag + "_" + std::to_string(stamp));
    std::filesystem::create_directories(path);
  }
  ~SaveTempDir()
  {
    auto ec = std::error_code{};
    std::filesystem::remove_all(path, ec);
  }
};

std::string readAll(const std::filesystem::path& p)
{
  auto in = std::ifstream{p, std::ios::binary};
  return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

void writeAll(const std::filesystem::path& p, const std::string& s)
{
  std::filesystem::create_directories(p.parent_path());
  auto out = std::ofstream{p, std::ios::binary};
  out.write(s.data(), static_cast<std::streamsize>(s.size()));
}

} // namespace

TEST_CASE("EntityEditorSave planning, atomic commit, backup, and conflict checks")
{
  auto tmp = SaveTempDir{"commit"};

  auto paths = EntityEditorPaths{};
  paths.gamePath = tmp.path;
  paths.modDir = tmp.path / "mymod";
  paths.gameConfigDir = tmp.path / "cfg";

  const auto targetFgd = paths.fgdDir() / "mymod.fgd";
  writeAll(targetFgd, "// Custom overlay\r\n");

  const auto entryScript = paths.scriptFile("mod_main.script");
  writeAll(entryScript, "void doom_main() {\n}\n");

  auto bp = EntityBlueprint{};
  bp.kind = BlueprintClassKind::Point;
  bp.name = "monster_custom_bat";
  bp.bases = {"monster_default"};
  bp.description = "Flying bat";
  bp.color = RgbaF{0.8f, 0.2f, 0.2f, 1.0f};
  bp.size = vm::bbox3d{{-16, -16, 0}, {16, 16, 48}};
  bp.script.mode = ScriptMode::Generated;
  bp.script.objectName = "monster_custom_bat";
  bp.script.baseObject = "monster_base";

  auto req = EntitySaveRequest{};
  req.blueprint = bp;
  req.targetFgdPath = targetFgd;
  req.targetFgdOrigin = CollectionOrigin::User;
  req.paths = paths;
  req.writeDef = true;
  req.writeScript = true;
  req.scriptRegistration = ScriptRegistration::ModMain;

  SECTION("planEntitySave orders writes [Script, Def, ScriptAggregator, ScriptEntry, Fgd]")
  {
    auto planRes = planEntitySave(req);
    REQUIRE(planRes.is_success());
    const auto& plan = planRes.value();
    REQUIRE(plan.writes.size() == 5u);
    CHECK(plan.writes[0].role == PlannedFileRole::Script);
    CHECK(plan.writes[1].role == PlannedFileRole::Def);
    CHECK(plan.writes[2].role == PlannedFileRole::ScriptAggregator);
    CHECK(plan.writes[3].role == PlannedFileRole::ScriptEntry);
    CHECK(plan.writes[4].role == PlannedFileRole::Fgd);

    // Commit writes all files and creates .sbbak for pre-existing files
    auto reportRes = commitEntitySave(plan);
    REQUIRE(reportRes.is_success());
    CHECK(reportRes.value().writtenFiles.size() == 5u);
    CHECK(std::filesystem::exists(targetFgd.string() + ".sbbak"));
    CHECK(std::filesystem::exists(entryScript.string() + ".sbbak"));

    // Verify FGD preserved CRLF and contains entity
    const auto fgdContent = readAll(targetFgd);
    CHECK(fgdContent.find("\r\n") != std::string::npos);
    CHECK(fgdContent.find("monster_custom_bat") != std::string::npos);

    // Verify mod_main.script registered the aggregator before doom_main
    const auto entryContent = readAll(entryScript);
    CHECK(entryContent.find("#include \"script/sinkbroom_custom.script\"") != std::string::npos);
  }

  SECTION("refuses to write to read-only collections")
  {
    auto roReq = req;
    roReq.targetFgdPath = paths.fgdDir() / "DOOM-3-slim.fgd";
    CHECK(planEntitySave(roReq).is_error());
  }

  SECTION("detects concurrent external edits before writing")
  {
    auto planRes = planEntitySave(req);
    REQUIRE(planRes.is_success());

    // Mutate targetFgd externally after planning
    writeAll(targetFgd, "// External edit!\r\n");

    auto commitRes = commitEntitySave(planRes.value());
    CHECK(commitRes.is_error());
    // External edit must remain intact
    CHECK(readAll(targetFgd) == "// External edit!\r\n");
  }

  SECTION("rejects unsafe traversal paths in defFile and scriptFile")
  {
    auto badDefReq = req;
    badDefReq.blueprint.defFile = "../escape.def";
    CHECK(planEntitySave(badDefReq).is_error());

    auto badScriptReq = req;
    badScriptReq.blueprint.scriptFile = "../../escape.script";
    CHECK(planEntitySave(badScriptReq).is_error());
  }

  SECTION("EntityFgdCollection allows @include into allowedIncludeRoots and rejects escapes")
  {
    const auto parentFgd = tmp.path / "builtin" / "base.fgd";
    writeAll(parentFgd, "@PointClass = info_parent : \"Parent\" []\n");

    const auto overlayFgd = tmp.path / "mymod" / "fgd" / "overlay.fgd";
    writeAll(overlayFgd, "@include \"../../builtin/base.fgd\"\n@PointClass = info_child : \"Child\" []\n");

    // Without allowedIncludeRoots, escaping host dir is rejected
    CHECK(EntityFgdCollection::loadFromDisk(overlayFgd, CollectionOrigin::User).is_error());

    // With builtin dir in allowedIncludeRoots, overlay loads cleanly
    const auto loaded = EntityFgdCollection::loadFromDisk(
      overlayFgd, CollectionOrigin::User, {tmp.path / "builtin"});
    REQUIRE(loaded.is_success());
    CHECK(loaded.value().findClass("info_parent") != nullptr);
    CHECK(loaded.value().findClass("info_child") != nullptr);
  }

  SECTION("EntityDefWriter quotes double quotes as single quotes and DeclTextDocument preserves backslashes")
  {
    auto qbp = EntityBlueprint{};
    qbp.name = "info_quote_test";
    qbp.description = "Says \"hello\" cleanly";
    const auto defText = writeEntityDef(qbp);
    CHECK(defText.find("Says 'hello' cleanly") != std::string::npos);
    CHECK(defText.find("\\\"") == std::string::npos);

    const auto parsed = parseEntityDefBody("test", "\"path\" \"models\\md5\\imp.md5mesh\"");
    REQUIRE(parsed.is_success());
    REQUIRE(parsed.value().entries.size() == 1u);
    CHECK(parsed.value().entries[0].second == "models\\md5\\imp.md5mesh");
  }
}

} // namespace tb::mdl
