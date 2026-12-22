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

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{

TEST_CASE("DeclTextDocument and EntityDefWriter")
{
  SECTION("DeclTextDocument splits, finds, and splices losslessly")
  {
    const std::string text =
      "// header comment\n"
      "entityDef monster_a {\n"
      "\t\"inherit\"\t\"monster_default\"\n"
      "\t\"health\"\t\"100\"\n"
      "}\n\n"
      "model monster_a_model {\n"
      "\tmesh\tmodels/md5/monsters/a.md5mesh\n"
      "\tanim idle\tmodels/md5/monsters/a_idle.md5anim {\n"
      "\t\tframe 1\tsound_body snd_idle\n"
      "\t}\n"
      "}\n";

    auto docRes = DeclTextDocument::parse(text);
    REQUIRE(docRes.is_success());
    const auto& doc = docRes.value();
    CHECK(!doc.unterminatedBrace());
    CHECK(!doc.unclosedComment());
    REQUIRE(doc.blocks().size() == 2u);

    const auto* edBlock = doc.find("entitydef", "MONSTER_A");
    REQUIRE(edBlock != nullptr);
    auto edRes = parseEntityDefBody(edBlock->name, doc.body(*edBlock));
    REQUIRE(edRes.is_success());
    CHECK(edRes.value().entries.size() == 2u);

    const auto* modelBlock = doc.find("model", "monster_a_model");
    REQUIRE(modelBlock != nullptr);
    const auto md = parseModelDefBody(modelBlock->name, doc.body(*modelBlock));
    CHECK(md.mesh == "models/md5/monsters/a.md5mesh");
    REQUIRE(md.anims.size() == 1u);
    CHECK(md.anims[0].first == "idle");

    auto upserted = doc.upsert("entityDef", "monster_a", "entityDef monster_a {\n\t\"health\"\t\"250\"\n}");
    REQUIRE(upserted.is_success());
    CHECK(upserted.value().text().find("// header comment\n") == 0u);
    CHECK(upserted.value().text().find("model monster_a_model") != std::string::npos);
    CHECK(upserted.value().text().find("\"250\"") != std::string::npos);
  }

  SECTION("detects malformed braces and comments")
  {
    auto badBrace = DeclTextDocument::parse("entityDef broken {\n\t\"a\" \"b\"\n");
    REQUIRE(badBrace.is_success());
    CHECK(badBrace.value().unterminatedBrace());
    CHECK(badBrace.value().upsert("entityDef", "x", "entityDef x {}").is_error());

    auto badComment = DeclTextDocument::parse("/* unclosed comment\nentityDef a {}");
    REQUIRE(badComment.is_success());
    CHECK(badComment.value().unclosedComment());
  }

  SECTION("EntityDefWriter round-trip with blueprintFromEntityDef and merge")
  {
    auto bp = EntityBlueprint{};
    bp.kind = BlueprintClassKind::Point;
    bp.name = "monster_custom_flyer";
    bp.bases = {"monster_default"};
    bp.description = "Line one\nLine two";
    bp.color = RgbaF{1.0f, 0.5f, 0.0f, 1.0f};
    bp.size = vm::bbox3d{{-24, -24, 0}, {24, 24, 64}};

    auto pFly = BlueprintProperty{};
    pFly.key = "fly_speed";
    pFly.type = BlueprintValueType::Float;
    pFly.description = "Fly speed";
    pFly.defaultValue = "120";
    bp.properties.push_back(pFly);

    auto pSnd = BlueprintProperty{};
    pSnd.key = "snd_burn";
    pSnd.type = BlueprintValueType::String;
    pSnd.description = "Burn sound";
    pSnd.defaultValue = "monster_burn";
    bp.properties.push_back(pSnd);

    const auto defText = writeEntityDef(bp);
    CHECK(defText.find("\"inherit\"\t\"monster_default\"") != std::string::npos);
    CHECK(defText.find("\"editor_usage\"\t\"Line one\"") != std::string::npos);
    CHECK(defText.find("\"editor_usage1\"\t\"Line two\"") != std::string::npos);
    CHECK(defText.find("\"editor_float fly_speed\"\t\"Fly speed\"") != std::string::npos);
    CHECK(defText.find("\"editor_snd snd_burn\"\t\"Burn sound\"") != std::string::npos);
    CHECK(defText.find("\"fly_speed\"\t\"120\"") != std::string::npos);

    auto docRes = DeclTextDocument::parse(defText);
    REQUIRE(docRes.is_success());
    const auto* blk = docRes.value().find("entityDef", "monster_custom_flyer");
    REQUIRE(blk != nullptr);
    auto parsed = parseEntityDefBody(blk->name, docRes.value().body(*blk));
    REQUIRE(parsed.is_success());

    const auto roundTripped = blueprintFromEntityDef(parsed.value());
    CHECK(roundTripped.name == "monster_custom_flyer");
    CHECK(roundTripped.bases == std::vector<std::string>{"monster_default"});
    CHECK(roundTripped.description == "Line one\nLine two");
    REQUIRE(findProperty(roundTripped, "fly_speed") != nullptr);
    CHECK(findProperty(roundTripped, "fly_speed")->defaultValue == "120");
    CHECK(findProperty(roundTripped, "fly_speed")->type == BlueprintValueType::Float);
  }
}

} // namespace tb::mdl
