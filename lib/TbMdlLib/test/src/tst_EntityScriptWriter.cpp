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
#include "mdl/EntityScriptWriter.h"
#include "mdl/ScriptIncludeRegistry.h"

#include "kd/result.h"

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{

TEST_CASE("EntityScriptWriter and ScriptIncludeRegistry")
{
  const auto cfgPath = getFixtureRoot() / "games/Doom3BFG/EntityCapabilities.cfg";
  auto file = fs::Disk::openFile(cfgPath) | kdl::value();
  auto reader = file->reader().buffer();
  const auto catalog = EntityCapabilityCatalog::parse(reader.stringView()) | kdl::value();

  SECTION("writeMonsterScript stamps hash and passes balance check")
  {
    auto bp = EntityBlueprint{};
    bp.name = "monster_sky_imp";
    bp.capabilities = {"move.fly", "combat.ranged"};
    bp.script.mode = ScriptMode::Generated;
    bp.script.objectName = "monster_sky_imp";
    bp.script.baseObject = "monster_base";

    const auto gen = writeMonsterScript(bp, catalog);
    CHECK(gen.text.find("MOVETYPE_FLY") != std::string::npos);
    CHECK(gen.text.find("Torso_Fly") != std::string::npos);
    CHECK(gen.text.find("Torso_RangeAttack") != std::string::npos);
    CHECK(!checkScriptBalance(gen.text).has_value());

    const auto stamp = scriptStamp(gen.text);
    REQUIRE(stamp.has_value());
    CHECK(stamp->version == 1);
    CHECK(stamp->hashHex.size() == 8u);
    CHECK(scriptIsUnmodifiedGenerated(gen.text));

    // Modifying body invalidates unmodified stamp check
    auto modified = gen.text + "\n// user edit\n";
    CHECK(!scriptIsUnmodifiedGenerated(modified));
  }

  SECTION("checkScriptBalance catches unclosed braces/parens/quotes and ignores comments")
  {
    CHECK(!checkScriptBalance("void foo() { /* { ( \" */ // {\n string s = \"{\"; }\n").has_value());
    CHECK(checkScriptBalance("void foo() {\n  if (x) {\n}\n").has_value());
    CHECK(checkScriptBalance("void foo() { string s = \"unterminated; }").has_value());
    CHECK(checkScriptBalance("void foo() { ( } ) }").has_value());
  }

  SECTION("ScriptIncludeRegistry inserts before doom_main and orders dependencies")
  {
    const std::string doomMain =
      "#include \"script/ai_base.script\"\n"
      "#include \"script/ai_monster_base.script\"\n"
      "\n"
      "void doom_main() {\n"
      "}\n";

    const auto updated = withScriptInclude(doomMain, "script/sinkbroom_custom.script");
    const auto includes = parseScriptIncludes(updated);
    REQUIRE(includes.size() == 3u);
    CHECK(includes[2] == "script/sinkbroom_custom.script");
    CHECK(updated.find("#include \"script/sinkbroom_custom.script\"") < updated.find("void doom_main()"));

    // Idempotent
    CHECK(withScriptInclude(updated, "script/sinkbroom_custom.script") == updated);

    // Removal
    const auto removed = withoutScriptInclude(updated, "script/sinkbroom_custom.script");
    CHECK(removed == doomMain);

    // Aggregator dependency ordering
    std::string agg = "#include \"script/ai_child.script\"\n#include \"script/ai_base_custom.script\"\n";
    agg = withAggregatorInclude(agg, "script/ai_child.script", {"script/ai_base_custom.script"});
    const auto aggIncs = parseScriptIncludes(agg);
    REQUIRE(aggIncs.size() == 2u);
    CHECK(aggIncs[0] == "script/ai_base_custom.script");
    CHECK(aggIncs[1] == "script/ai_child.script");
  }
}

} // namespace tb::mdl
