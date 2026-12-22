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

#include "TestEnvironment.h"
#include "fs/DiskIO.h"
#include "fs/Reader.h"
#include "mdl/EntityCapabilityCatalog.h"
#include "mdl/EntityEditorDocument.h"

#include "kd/result.h"

#include <algorithm>

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{

TEST_CASE("EntityCapabilityCatalog and EntityEditorDocument")
{
  const auto cfgPath = getFixtureRoot() / "games/Doom3BFG/EntityCapabilities.cfg";
  auto file = fs::Disk::openFile(cfgPath) | kdl::value();
  auto reader = file->reader().buffer();

  auto catRes = EntityCapabilityCatalog::parse(reader.stringView());
  REQUIRE(catRes.is_success());
  const auto& catalog = catRes.value();

  SECTION("loads all 17 Doom 3 BFG capabilities with Sink defaults")
  {
    CHECK(catalog.capabilities().size() == 17u);

    const auto* fly = catalog.find("move.fly");
    REQUIRE(fly != nullptr);
    CHECK(fly->script.has_value());
    CHECK(fly->script->moveType == "MOVETYPE_FLY");
  }

  SECTION("withCapability adds defaults, resolves conflicts, and withoutCapability preserves user edits")
  {
    auto bp = EntityBlueprint{};
    bp.kind = BlueprintClassKind::Point;
    bp.name = "monster_wraith_flyer";

    bp = catalog.withCapability(bp, "move.walk");
    CHECK(findProperty(bp, "turn_rate") != nullptr);

    // Adding move.fly must remove conflicting move.walk and its unmodified defaults
    bp = catalog.withCapability(bp, "move.fly");
    CHECK(findProperty(bp, "turn_rate") == nullptr);
    REQUIRE(findProperty(bp, "fly_speed") != nullptr);
    CHECK(findProperty(bp, "fly_speed")->defaultValue == "100");
    CHECK(findProperty(bp, "fly_speed")->owner == "move.fly");
    CHECK(findProperty(bp, "bone_flytilt")->defaultValue == "Body2");

    // Edit fly_speed; removing move.fly must keep edited fly_speed but remove untouched fly_offset
    findProperty(bp, "fly_speed")->defaultValue = "220";
    bp = catalog.withoutCapability(bp, "move.fly");
    CHECK(findProperty(bp, "fly_speed") != nullptr);
    CHECK(findProperty(bp, "fly_speed")->defaultValue == "220");
    CHECK(findProperty(bp, "fly_offset") == nullptr);
  }

  SECTION("detect infers capabilities from existing keys")
  {
    auto bp = EntityBlueprint{};
    bp.name = "monster_caco_clone";
    bp.properties.push_back(BlueprintProperty{"fly_speed", BlueprintValueType::Float, "", "", "100"});
    bp.properties.push_back(BlueprintProperty{"def_projectile", BlueprintValueType::String, "", "", "projectile_caco"});
    bp.properties.push_back(BlueprintProperty{"burnaway", BlueprintValueType::Float, "", "", "0.25"});

    const auto detected = catalog.detect(bp);
    CHECK(std::ranges::find(detected, "move.fly") != detected.end());
    CHECK(std::ranges::find(detected, "combat.ranged") != detected.end());
    CHECK(std::ranges::find(detected, "death.burnaway") != detected.end());
  }

  SECTION("EntityEditorDocument undo/redo and notifications")
  {
    auto bp = EntityBlueprint{};
    bp.name = "monster_test";
    auto doc = EntityEditorDocument{bp, false};
    int changeCount = 0;
    auto conn = doc.didChangeNotifier.connect([&]() { ++changeCount; });

    CHECK(!doc.modified());
    CHECK(!doc.canUndo());

    auto next = doc.blueprint();
    next.description = "Edited";
    doc.apply(next);
    CHECK(doc.modified());
    CHECK(doc.canUndo());
    CHECK(!doc.canRedo());
    CHECK(changeCount == 1);

    CHECK(doc.undo());
    CHECK(!doc.modified());
    CHECK(doc.canRedo());
    CHECK(doc.blueprint().description.empty());

    CHECK(doc.redo());
    CHECK(doc.blueprint().description == "Edited");

    doc.markSaved();
    CHECK(!doc.modified());
  }
}

} // namespace tb::mdl
