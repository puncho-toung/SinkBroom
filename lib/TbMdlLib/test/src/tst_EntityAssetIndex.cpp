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

#include "fs/DiskFileSystem.h"
#include "mdl/EntityAssetIndex.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{
namespace
{

struct AssetTempDir
{
  std::filesystem::path path;
  explicit AssetTempDir(const std::string& tag)
  {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path()
           / ("tb_asset_idx_" + tag + "_" + std::to_string(stamp));
    std::filesystem::create_directories(path);
  }
  ~AssetTempDir()
  {
    auto ec = std::error_code{};
    std::filesystem::remove_all(path, ec);
  }
};

void writeText(const std::filesystem::path& p, const std::string& text)
{
  std::filesystem::create_directories(p.parent_path());
  auto out = std::ofstream{p, std::ios::binary};
  out << text;
}

} // namespace

TEST_CASE("EntityAssetIndex scans filesystem and mines entityDef values")
{
  auto tmp = AssetTempDir{"scan"};

  writeText(
    tmp.path / "def/monster_test.def",
    R"(
model monster_test_base {
  mesh models/md5/monsters/test.md5mesh
  anim idle models/md5/monsters/idle.md5anim
}

model monster_test_child {
  inherit monster_test_base
  anim range_attack1 models/md5/monsters/attack.md5anim
}

entityDef monster_test {
  "model" "monster_test_child"
  "snd_burn" "mined_burn_sound"
  "smoke_burnParticleSystem" "mined_burn.prt"
  "ragdoll" "monster_test_af"
}
)");

  writeText(tmp.path / "models/md5/monsters/test.md5mesh", "MD5Version 10\n");
  writeText(tmp.path / "sound/custom.sndshd", "snd_custom_roar {\n  sound/roar.wav\n}\n");
  writeText(tmp.path / "script/ai_test.script", "object monster_test_ai : monster_base {\n}\n");
  writeText(tmp.path / "guis/console.gui", "windowDef Desktop {}\n");

  const auto diskFs = fs::DiskFileSystem{tmp.path};
  auto opts = AssetIndexOptions{};
  opts.materialNames = {"textures/common/caulk", "lights/muzzleflash"};

  const auto index = buildEntityAssetIndex(diskFs, opts);

  CHECK(index.contains(EntityAssetKind::EntityDef, "monster_test"));
  CHECK(index.contains(EntityAssetKind::Model, "monster_test_child"));
  CHECK(index.contains(EntityAssetKind::Sound, "snd_custom_roar"));
  CHECK(index.contains(EntityAssetKind::Sound, "mined_burn_sound"));
  CHECK(index.contains(EntityAssetKind::Particle, "mined_burn.prt"));
  CHECK(index.contains(EntityAssetKind::Ragdoll, "monster_test_af"));
  CHECK(index.contains(EntityAssetKind::ScriptObject, "monster_test_ai"));
  CHECK(index.contains(EntityAssetKind::Gui, "guis/console.gui"));
  CHECK(index.contains(EntityAssetKind::Material, "lights/muzzleflash"));

  const auto anims = index.animationsForModel("monster_test_child");
  REQUIRE(anims.size() == 2u);
  CHECK(std::ranges::find(anims, "idle") != anims.end());
  CHECK(std::ranges::find(anims, "range_attack1") != anims.end());

  const auto previewPath = resolvePreviewModelPath(index, diskFs, "monster_test_child");
  REQUIRE(previewPath.has_value());
  CHECK(previewPath->generic_string() == "models/md5/monsters/test.md5mesh");
}

TEST_CASE("scanScriptObjects handles C++ scope resolution colons without hanging")
{
  const auto objs = scanScriptObjects(
    "object a : b { void f() { string s = \"hi \\\"quote\\\"\"; } }; void a::init() { }",
    std::filesystem::path{"script/test.script"});
  REQUIRE(objs.size() == 1u);
  CHECK(objs[0].name == "a");
  CHECK(objs[0].base == "b");
  CHECK(objs[0].sourcePath == std::filesystem::path{"script/test.script"});
}

TEST_CASE("buildEntityAssetIndex honors cancellation immediately")
{
  auto tmp = AssetTempDir{"cancel"};
  writeText(tmp.path / "def/monster_cancel.def", "entityDef monster_cancel {\n  \"health\" \"100\"\n}\n");
  writeText(tmp.path / "script/ai_cancel.script", "object cancel_ai : monster_base {\n}\n");
  writeText(tmp.path / "models/prop.lwo", "dummy");
  writeText(tmp.path / "guis/hud.gui", "windowDef Desktop {}\n");

  const auto diskFs = fs::DiskFileSystem{tmp.path};
  auto progress = AssetIndexProgress{};
  progress.cancelled.store(true);

  const auto index = buildEntityAssetIndex(diskFs, {}, &progress);
  CHECK(progress.filesScanned.load() == 0u);
  CHECK_FALSE(index.contains(EntityAssetKind::EntityDef, "monster_cancel"));
  CHECK_FALSE(index.contains(EntityAssetKind::ScriptObject, "cancel_ai"));
  CHECK_FALSE(index.contains(EntityAssetKind::Model, "models/prop.lwo"));
  CHECK_FALSE(index.contains(EntityAssetKind::Gui, "guis/hud.gui"));
}

} // namespace tb::mdl
