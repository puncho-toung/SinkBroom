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
#include "mdl/EntityFgdCollection.h"
#include "mdl/EntityFgdWriter.h"
#include "mdl/FgdDocument.h"

#include "kd/result.h"

#include <string>
#include <unordered_map>

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{

TEST_CASE("FgdDocument lossless scanning and splicing")
{
  SECTION("preserves unrelated bytes and CRLF when splicing")
  {
    const std::string original =
      "// Leading comment\r\n"
      "@include \"base.fgd\"\r\n"
      "\r\n"
      "// @sinkbroom v1 caps=move.fly def=def/custom.def mode=generated\r\n"
      "@PointClass color(255 128 0) size(-16 -16 0, 16 16 64) model({ \"path\": \"models/foo.lwo\" }) = monster_a : \"First\"\r\n"
      "[\r\n"
      "\thealth(integer) : \"HP\" : 100\r\n"
      "\tflags(flags) =\r\n"
      "\t[\r\n"
      "\t\t1 : \"Ambush\" : 0\r\n"
      "\t]\r\n"
      "]\r\n"
      "\r\n"
      "// Trailing comment preserved verbatim\r\n"
      "@SolidClass = func_b : \"Second\"\r\n"
      "[\r\n"
      "\ttarget(target_destination) : \"Target\"\r\n"
      "]\r\n";

    auto docRes = FgdDocument::parse(original);
    REQUIRE(docRes.is_success());
    const auto& doc = docRes.value();

    CHECK(doc.lineEnding() == "\r\n");
    CHECK(doc.includes() == std::vector<std::string>{"base.fgd"});

    const auto* blockA = doc.findClass(FgdBlock::Kind::PointClass, "monster_a");
    REQUIRE(blockA != nullptr);
    CHECK(blockA->rawModelExpression.has_value());
    CHECK(*blockA->rawModelExpression == R"({ "path": "models/foo.lwo" })");
    CHECK(blockA->metaComment.find("caps=move.fly") != std::string::npos);

    // Byte-identical splice when replacing block with its own text
    auto sameRes = doc.upsertClass(
      FgdBlock::Kind::PointClass, "monster_a", doc.blockTextWithMeta(*blockA));
    REQUIRE(sameRes.is_success());
    CHECK(sameRes.value().text() == original);

    // Replace monster_a and ensure func_b + trailing comment remain byte-identical
    const std::string replacement =
      "@PointClass color(0 255 0) = monster_a : \"Updated\"\r\n[\r\n\thealth(integer) : \"HP\" : 250\r\n]";
    auto updatedRes = doc.upsertClass(FgdBlock::Kind::PointClass, "monster_a", replacement);
    REQUIRE(updatedRes.is_success());
    CHECK(updatedRes.value().text().find("// Trailing comment preserved verbatim\r\n@SolidClass = func_b") != std::string::npos);
    CHECK(updatedRes.value().text().find("250") != std::string::npos);

    // withInclude places new @include before classes and avoids duplicates
    auto incRes = updatedRes.value().withInclude("extra.fgd");
    REQUIRE(incRes.is_success());
    CHECK(incRes.value().includes() == std::vector<std::string>{"base.fgd", "extra.fgd"});
    auto dupIncRes = incRes.value().withInclude("extra.fgd");
    REQUIRE(dupIncRes.is_success());
    CHECK(dupIncRes.value().text() == incRes.value().text());
  }

  SECTION("scans bundled Doom 3 BFG FGD fixtures cleanly and splices byte-identically")
  {
    const auto fgdPath = getFixtureRoot() / "games/Doom3BFG/DOOM-3-slim.fgd";
    auto file = fs::Disk::openFile(fgdPath) | kdl::value();
    auto reader = file->reader().buffer();
    const auto text = std::string{reader.stringView()};

    auto docRes = FgdDocument::parse(text);
    REQUIRE(docRes.is_success());
    const auto& doc = docRes.value();
    CHECK(doc.blocks().size() > 50u);

    const auto* attackCone = doc.findClass(FgdBlock::Kind::PointClass, "ai_attackcone");
    REQUIRE(attackCone != nullptr);
    REQUIRE(attackCone->rawModelExpression.has_value());
    CHECK(attackCone->rawModelExpression->find("sprites/ai.png") != std::string::npos);

    // Splicing an existing block with its exact text must produce byte-identical output
    auto spliced = doc.upsertClass(
      FgdBlock::Kind::PointClass, "ai_attackcone", doc.blockTextWithMeta(*attackCone));
    REQUIRE(spliced.is_success());
    CHECK(spliced.value().text() == text);
  }

  SECTION("EntityFgdCollection include resolution, shadowing, and round-trip")
  {
    const auto root = std::filesystem::path{"/virtual/fgd/my_mod.fgd"};
    const auto base = std::filesystem::path{"/virtual/fgd/base.fgd"};

    const auto files = std::unordered_map<std::string, std::string>{
      {base.lexically_normal().generic_string(),
       R"(
@BaseClass = BaseAI
[
  health(integer) : "Hit points" : 100
  use_aas(string) : "AAS" : "aas48"
]
@PointClass base(BaseAI) = monster_imp : "Original Imp"
[
  melee_range(float) : "Range" : "64"
]
)"},
      {root.lexically_normal().generic_string(),
       R"(
@include "base.fgd"
// @sinkbroom v1 caps=move.walk,combat.melee def=def/custom_monster.def mode=generated
@PointClass base(BaseAI) color(255 100 50) size(-16 -16 0, 16 16 72) = monster_imp : "Override Imp"
[
  melee_range(float) : "Range" : "96"
]
)"},
    };

    const ReadTextFileFn reader = [&](const std::filesystem::path& p) -> Result<std::string> {
      if (const auto it = files.find(p.lexically_normal().generic_string()); it != files.end())
      {
        return it->second;
      }
      return Error{"not found"};
    };

    auto collRes = EntityFgdCollection::load(root, CollectionOrigin::User, reader);
    REQUIRE(collRes.is_success());
    const auto& coll = collRes.value();

    const auto* impCls = coll.findClass("monster_imp");
    REQUIRE(impCls != nullptr);
    CHECK(impCls->file == 0u);
    CHECK(!impCls->shadowed);

    auto bpRes = coll.blueprint(*impCls, RgbaF{0.6f, 0.6f, 0.6f, 1.0f});
    REQUIRE(bpRes.is_success());
    const auto& bp = bpRes.value();
    CHECK(bp.name == "monster_imp");
    CHECK(bp.description == "Override Imp");
    CHECK(bp.capabilities == std::vector<std::string>{"move.walk", "combat.melee"});
    CHECK(bp.defFile == "def/custom_monster.def");
    CHECK(bp.script.mode == ScriptMode::Generated);

    // Effective default inherits from BaseAI
    CHECK(coll.effectiveDefault(bp, "use_aas", RgbaF{0.6f, 0.6f, 0.6f, 1.0f}) == "aas48");
    CHECK(coll.effectiveDefault(bp, "melee_range", RgbaF{0.6f, 0.6f, 0.6f, 1.0f}) == "96");

    // Grouping & filtering
    const auto groups = groupCollectionClasses(coll, "imp", false);
    REQUIRE(groups.size() == 1u);
    CHECK(groups[0].displayName == "Monster");
    REQUIRE(groups[0].classes.size() == 1u);

    // Writer round-trip
    const auto written = writeFgdClassWithMetadata(bp);
    CHECK(written.find("// @sinkbroom v1 caps=move.walk,combat.melee") != std::string::npos);
    CHECK(written.find("@PointClass base(BaseAI) color(255 100 50)") != std::string::npos);
  }
}

} // namespace tb::mdl
