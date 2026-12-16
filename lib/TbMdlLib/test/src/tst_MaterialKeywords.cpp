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

#include "base/Logger.h"
#include "fs/TestEnvironment.h"
#include "mdl/CatchConfig.h"
#include "mdl/GameManager.h"
#include "mdl/MaterialAssembler.h"
#include "mdl/MaterialKeywords.h"

#include "kd/result.h"
#include "kd/string_compare.h"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{
namespace
{

const MaterialKeywordDef& findKeyword(
  const std::vector<MaterialKeywordDef>& table, const std::string_view name)
{
  const auto it = std::ranges::find_if(table, [&](const auto& kw) {
    return kdl::ci::str_is_equal(kw.name, name);
  });
  REQUIRE(it != table.end());
  return *it;
}

size_t findKeywordIndex(
  const std::vector<MaterialKeywordDef>& table, const std::string_view name)
{
  for (size_t i = 0; i < table.size(); ++i)
  {
    if (kdl::ci::str_is_equal(table[i].name, name))
    {
      return i;
    }
  }
  FAIL("Keyword not found in table: " << name);
  return 0u;
}

bool hasKeywordNamed(
  const std::vector<MaterialKeywordDef>& table, const std::string_view name)
{
  return std::ranges::any_of(table, [&](const auto& kw) {
    return kdl::ci::str_is_equal(kw.name, name);
  });
}

void writeMinimalGameConfig(
  fs::TestEnvironment& env,
  const std::filesystem::path& gamesDir,
  const std::string& gameDir,
  const std::string& gameName)
{
  env.createDirectory(gamesDir / gameDir);
  env.createFile(
    gamesDir / gameDir / "GameConfig.cfg",
    R"({
    "version": 9,
    "name": ")"
      + gameName + R"json(",
    "icon": "Icon.png",
    "fileformats": [ { "format": "Doom3 (Valve)" } ],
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
    "tags": { "brush": [], "brushface": [] }
})json");
}

} // namespace

TEST_CASE("MaterialKeywords")
{
  const auto& table = defaultMaterialKeywords();

  SECTION("defaultMaterialKeywords includes core engine keywords and excludes non-table ones")
  {
    CHECK(hasKeywordNamed(table, "ssr"));
    CHECK(hasKeywordNamed(table, "ppr"));
    CHECK(hasKeywordNamed(table, "emissive"));
    CHECK(hasKeywordNamed(table, "glow"));
    CHECK(hasKeywordNamed(table, "noGlow"));
    CHECK(hasKeywordNamed(table, "twoSided"));
    CHECK(hasKeywordNamed(table, "sort"));
    CHECK(hasKeywordNamed(table, "surfaceType"));
    CHECK(hasKeywordNamed(table, "ricochet"));
    CHECK(findKeyword(table, "ricochet").kind == MaterialKeywordKind::Flag);
    const auto& surfKw = findKeyword(table, "surfaceType");
    CHECK(std::ranges::find(surfKw.choices, "concrete") != surfKw.choices.end());
    CHECK(std::ranges::find(surfKw.choices, "ricochet") == surfKw.choices.end());
    CHECK(hasKeywordNamed(table, "slot"));
    CHECK(hasKeywordNamed(table, "caustics"));
    CHECK(hasKeywordNamed(table, "noShadows"));
    CHECK(hasKeywordNamed(table, "fogLight"));

    // Excluded image shortcuts (and ...2 forms), directives, and nested sub-words
    for (const auto* excluded : {
           "diffusemap",
           "basecolormap",
           "specularmap",
           "rmaomap",
           "reflectionmap",
           "pbrmap",
           "bumpmap",
           "normalmap",
           "emissivemap",
           "diffusemap2",
           "basecolormap2",
           "specularmap2",
           "rmaomap2",
           "pbrmap2",
           "bumpmap2",
           "normalmap2",
           "qer_editorimage",
           "guisurf",
           "deform",
           "decalInfo",
           "DECAL_MACRO",
           "renderbump",
           "lightFalloffImage",
           "offset",
           "pom",
           "curvature",
           "sss",
           "skin",
           "leaf",
           "thin",
           "red",
           "alpha",
           "blend",
         })
    {
      CHECK_FALSE(hasKeywordNamed(table, excluded));
    }

    // Group order matches specification
    auto groups = std::vector<std::string>{};
    for (const auto& kw : table)
    {
      if (groups.empty() || groups.back() != kw.group)
      {
        if (std::ranges::find(groups, kw.group) == groups.end())
        {
          groups.push_back(kw.group);
        }
      }
    }
    CHECK(
      groups
      == std::vector<std::string>{
        "Reflection",
        "Emissive and glow",
        "Shading model",
        "Shadows and AO",
        "Surface",
        "Lights and portals",
        "Other",
      });
  }

  SECTION("config serialization and parsing round-trip and error handling")
  {
    const auto cfg = defaultMaterialKeywordConfig();
    const auto text = serializeMaterialKeywordConfig(cfg);
    const auto parsed = parseMaterialKeywordConfig(text);
    REQUIRE(parsed.is_success());
    CHECK(parsed.value() == cfg);

    // Leading UTF-8 BOM is accepted
    const auto bomParsed =
      parseMaterialKeywordConfig(std::string{"\xEF\xBB\xBF", 3} + text);
    REQUIRE(bomParsed.is_success());
    CHECK(bomParsed.value() == cfg);

    // Custom keyword with quotes in description round-trips cleanly
    const auto custom = MaterialKeywordConfig{
      .keywords = {
        MaterialKeywordDef{
          .name = "customFlag",
          .group = "Custom",
          .kind = MaterialKeywordKind::Flag,
          .defaultArg = {},
          .choices = {},
          .description = "Quoted \"note\" \\ test",
        },
        MaterialKeywordDef{
          .name = "customMode",
          .group = "Custom",
          .kind = MaterialKeywordKind::Choice,
          .defaultArg = "fast",
          .choices = {"fast", "accurate"},
          .description = "Mode choice",
        },
      },
    };
    const auto customParsed =
      parseMaterialKeywordConfig(serializeMaterialKeywordConfig(custom));
    REQUIRE(customParsed.is_success());
    CHECK(customParsed.value() == custom);

    // Malformed configs fail cleanly
    CHECK(parseMaterialKeywordConfig("{ not valid json").is_error());
    CHECK(parseMaterialKeywordConfig(R"({ "version": 2, "keywords": [] })").is_error());
    CHECK(parseMaterialKeywordConfig(R"({ "version": 1 })").is_error());
    CHECK(
      parseMaterialKeywordConfig(
        R"({ "version": 1, "keywords": [ { "group": "G", "name": "x", "kind": "bogus" } ] })")
        .is_error());
    CHECK(
      parseMaterialKeywordConfig(
        R"({ "version": 1, "keywords": [ { "group": "G", "name": "x", "kind": "choice" } ] })")
        .is_error());
  }

  SECTION("GameManager loads MaterialKeywords.cfg and falls back on missing or broken file")
  {
    auto logger = NullLogger{};
    const auto gamesPath = std::filesystem::path{"games"};
    const auto userPath = std::filesystem::path{"user"};

    SECTION("missing file uses built-in table and ensureMaterialKeywordsFile writes it")
    {
      auto env = fs::TestEnvironment{};
      env.createDirectory(gamesPath);
      env.createDirectory(userPath);
      writeMinimalGameConfig(env, gamesPath, "Doom3", "Doom 3");

      initializeGameManager({env.dir() / gamesPath}, env.dir() / userPath)
        | kdl::transform([&](auto gameManager, const auto& warnings) {
            CHECK(warnings.empty());

            const auto* info = gameManager.gameInfo("Doom 3");
            REQUIRE(info != nullptr);
            CHECK_FALSE(info->materialKeywordConfigParseFailed);
            CHECK(info->materialKeywordConfig == defaultMaterialKeywordConfig());

            const auto fileRes = gameManager.ensureMaterialKeywordsFile("Doom 3", logger);
            REQUIRE(fileRes.is_success());
            CHECK(std::filesystem::is_regular_file(fileRes.value()));

            const auto diskText = readMtrTextFile(fileRes.value());
            REQUIRE(diskText.is_success());
            const auto reparsed = parseMaterialKeywordConfig(diskText.value());
            REQUIRE(reparsed.is_success());
            CHECK(reparsed.value() == defaultMaterialKeywordConfig());
          })
        | kdl::transform_error([](const auto& e) { FAIL(e); });
    }

    SECTION("broken file falls back to built-in table and sets parse-failed flag")
    {
      auto env = fs::TestEnvironment{};
      env.createDirectory(gamesPath);
      env.createDirectory(userPath / "Doom3");
      writeMinimalGameConfig(env, gamesPath, "Doom3", "Doom 3");
      env.createFile(userPath / "Doom3" / "MaterialKeywords.cfg", "{ broken config");

      initializeGameManager({env.dir() / gamesPath}, env.dir() / userPath)
        | kdl::transform([&](const auto& gameManager, const auto& warnings) {
            CHECK_FALSE(warnings.empty());

            const auto* info = gameManager.gameInfo("Doom 3");
            REQUIRE(info != nullptr);
            CHECK(info->materialKeywordConfigParseFailed);
            CHECK(info->materialKeywordConfig == defaultMaterialKeywordConfig());
          })
        | kdl::transform_error([](const auto& e) { FAIL(e); });
    }
  }

  SECTION("readMaterialKeywords reads top-level keywords and ignores comments, strings, and stages")
  {
    const auto decl = std::string{
      R"(textures/rock/cliff_a
{
    // ssr
    /*
     * ppr
     * noShadows
     */
    TWOSIDED glow
    emissive 1.5
    SoRt DeCaL
    anisotropy -0.5
    stone
    description "noGlow unlit"
    "fogLight"
    diffusemap glass
    qer_editorimage metal
    {
        blend diffusemap
        map textures/rock/cliff_a
        ssr
        ppr
        noShadows
    }
}
)"};

    const auto states = readMaterialKeywords(decl, table);
    REQUIRE(states.size() == table.size());

    // Present keywords (including case-insensitive and two-on-one-line)
    CHECK(states[findKeywordIndex(table, "twoSided")].present);
    CHECK(states[findKeywordIndex(table, "glow")].present);

    CHECK(states[findKeywordIndex(table, "emissive")].present);
    CHECK(states[findKeywordIndex(table, "emissive")].argText == "1.5");

    CHECK(states[findKeywordIndex(table, "sort")].present);
    CHECK(kdl::ci::str_is_equal(states[findKeywordIndex(table, "sort")].argText, "decal"));

    CHECK(states[findKeywordIndex(table, "anisotropy")].present);
    CHECK(states[findKeywordIndex(table, "anisotropy")].argText == "-0.5");

    CHECK(states[findKeywordIndex(table, "surfaceType")].present);
    CHECK(states[findKeywordIndex(table, "surfaceType")].argText == "stone");

    CHECK(states[findKeywordIndex(table, "description")].present);
    CHECK(states[findKeywordIndex(table, "description")].argText == "\"noGlow unlit\"");

    // Absent: inside // comment, /* */ comment, stage block, quoted string, or skipped image line
    CHECK_FALSE(states[findKeywordIndex(table, "ssr")].present);
    CHECK_FALSE(states[findKeywordIndex(table, "ppr")].present);
    CHECK_FALSE(states[findKeywordIndex(table, "noShadows")].present);
    CHECK_FALSE(states[findKeywordIndex(table, "noGlow")].present);
    CHECK_FALSE(states[findKeywordIndex(table, "unlit")].present);
    CHECK_FALSE(states[findKeywordIndex(table, "fogLight")].present);
  }

  SECTION("setMaterialKeyword edits only the target keyword and preserves every other byte")
  {
    const auto& ssr = findKeyword(table, "ssr");
    const auto& ppr = findKeyword(table, "ppr");
    const auto& twoSided = findKeyword(table, "twoSided");
    const auto& noShadows = findKeyword(table, "noShadows");
    const auto& emissive = findKeyword(table, "emissive");
    const auto& surfaceType = findKeyword(table, "surfaceType");
    const auto& polygonOffset = findKeyword(table, "polygonOffset");

    // Add to an empty block
    {
      const auto emptyDecl = std::string{"textures/rock/empty\n{\n}\n"};
      const auto withSsr = setMaterialKeyword(emptyDecl, ssr, true, "", table);
      CHECK(withSsr == "textures/rock/empty\n{\n\tssr\n}\n");

      // Add when already present (unchanged bytes)
      CHECK(setMaterialKeyword(withSsr, ssr, true, "", table) == withSsr);

      // Remove alone on its line -> line gone, exact original restored
      CHECK(setMaterialKeyword(withSsr, ssr, false, "", table) == emptyDecl);
    }

    // Add when present in another case -> byte-for-byte unchanged
    {
      const auto upperDecl = std::string{"textures/rock/a\n{\n    TWOSIDED\n}\n"};
      CHECK(setMaterialKeyword(upperDecl, twoSided, true, "", table) == upperDecl);
    }

    // Remove one of two keywords on one line -> the other stays
    {
      const auto pairDecl = std::string{"textures/rock/a\n{\n    ssr twoSided\n}\n"};
      CHECK(
        setMaterialKeyword(pairDecl, ssr, false, "", table)
        == "textures/rock/a\n{\n    twoSided\n}\n");
      CHECK(
        setMaterialKeyword(pairDecl, twoSided, false, "", table)
        == "textures/rock/a\n{\n    ssr\n}\n");
    }

    // Change argument of existing keyword (value, bare choice, optional numeric arg)
    {
      const auto argDecl = std::string{
        "textures/rock/a\n{\n    emissive 1.0\n    stone\n    polygonOffset\n}\n"};
      const auto step1 = setMaterialKeyword(argDecl, emissive, true, "2.5", table);
      CHECK(
        step1
        == "textures/rock/a\n{\n    emissive 2.5\n    stone\n    polygonOffset\n}\n");
      // Same argument -> byte-identical
      CHECK(setMaterialKeyword(step1, emissive, true, "2.5", table) == step1);

      const auto step2 = setMaterialKeyword(step1, surfaceType, true, "metal", table);
      CHECK(
        step2
        == "textures/rock/a\n{\n    emissive 2.5\n    metal\n    polygonOffset\n}\n");

      const auto step3 = setMaterialKeyword(step2, polygonOffset, true, "2", table);
      CHECK(
        step3
        == "textures/rock/a\n{\n    emissive 2.5\n    metal\n    polygonOffset 2\n}\n");

      const auto step4 = setMaterialKeyword(step3, polygonOffset, true, "", table);
      CHECK(
        step4
        == "textures/rock/a\n{\n    emissive 2.5\n    metal\n    polygonOffset\n}\n");
    }

    // CRLF text stays strictly CRLF, and comments/stages/indentation stay byte-for-byte
    {
      const auto prefix = std::string{"textures/rock/cliff\r\n{\r\n    // leading note\r\n    ssr\r\n"};
      const auto suffix = std::string{
        "    /* block\r\n       comment */\r\n"
        "\r\n"
        "    basecolormap textures/rock/cliff\r\n"
        "    {\r\n"
        "        blend bumpmap\r\n"
        "        map textures/rock/cliff_local\r\n"
        "    }\r\n"
        "}\r\n"};
      const auto original = prefix + suffix;

      // Adding ppr (same group "Reflection" as ssr) inserts right after ssr with 4-space indent & CRLF
      const auto withPpr = setMaterialKeyword(original, ppr, true, "", table);
      CHECK(withPpr == prefix + "    ppr\r\n" + suffix);

      // Verify zero bare LF bytes anywhere in the result
      for (size_t i = 0; i < withPpr.size(); ++i)
      {
        if (withPpr[i] == '\n')
        {
          REQUIRE(i > 0);
          CHECK(withPpr[i - 1] == '\r');
        }
      }

      // Removing ppr restores original byte-for-byte
      CHECK(setMaterialKeyword(withPpr, ppr, false, "", table) == original);

      // Adding noShadows (different group, not present yet) inserts right after '{'
      const auto withNoShadows = setMaterialKeyword(original, noShadows, true, "", table);
      CHECK(
        withNoShadows
        == "textures/rock/cliff\r\n{\r\n    noShadows\r\n    // leading note\r\n    ssr\r\n"
             + suffix);
      CHECK(setMaterialKeyword(withNoShadows, noShadows, false, "", table) == original);
    }
  }

  SECTION("keyword reading and editing handle tricky syntax without corrupting siblings")
  {
    const auto& ssr = findKeyword(table, "ssr");
    const auto& ppr = findKeyword(table, "ppr");
    const auto& anisotropy = findKeyword(table, "anisotropy");
    const auto& subsurface = findKeyword(table, "subsurface");
    const auto& description = findKeyword(table, "description");
    const auto& emissive = findKeyword(table, "emissive");
    const auto& emissiveMask = findKeyword(table, "emissiveMask");
    const auto& slot = findKeyword(table, "slot");
    const auto& dualHeightBlend = findKeyword(table, "dualHeightBlend");
    const auto& surfaceType = findKeyword(table, "surfaceType");
    const auto& ricochet = findKeyword(table, "ricochet");

    // Numbers kind consumes trailing incomplete '-', '.', '-.' prefixes cleanly
    CHECK(
      setMaterialKeyword(
        "textures/a\n{\n    anisotropy -\n}\n", anisotropy, true, "-0.5", table)
      == "textures/a\n{\n    anisotropy -0.5\n}\n");
    CHECK(
      setMaterialKeyword(
        "textures/a\n{\n    anisotropy .\n}\n", anisotropy, true, ".5", table)
      == "textures/a\n{\n    anisotropy .5\n}\n");
    CHECK(
      setMaterialKeyword(
        "textures/a\n{\n    anisotropy -.\n}\n", anisotropy, true, "-.5", table)
      == "textures/a\n{\n    anisotropy -.5\n}\n");
    CHECK(
      setMaterialKeyword(
        "textures/a\n{\n    subsurface 0.5 0.5 0.5 1.0 -\n}\n",
        subsurface,
        true,
        "0.5 0.5 0.5 1.0 -0.3",
        table)
      == "textures/a\n{\n    subsurface 0.5 0.5 0.5 1.0 -0.3\n}\n");

    // Multi-line block comment or stage '{' on anchor line does not swallow inserted keywords
    const auto headerCommentDecl = std::string{
      "textures/rock/cliff_a\n"
      "{ /* header note\n"
      "    second line */\n"
      "    basecolormap textures/rock/cliff_a\n"
      "}\n"};
    const auto withHeaderSsr =
      setMaterialKeyword(headerCommentDecl, ssr, true, "", table);
    CHECK(
      withHeaderSsr
      == "textures/rock/cliff_a\n"
         "{ /* header note\n"
         "    second line */\n"
         "    ssr\n"
         "    basecolormap textures/rock/cliff_a\n"
         "}\n");
    CHECK(
      readMaterialKeywords(withHeaderSsr, table)[findKeywordIndex(table, "ssr")].present);

    const auto sameGroupCommentDecl = std::string{
      "textures/rock/cliff_a\n"
      "{\n"
      "    ssr /* reflection note\n"
      "           second line */\n"
      "    basecolormap textures/rock/cliff_a\n"
      "}\n"};
    const auto withSameGroupPpr =
      setMaterialKeyword(sameGroupCommentDecl, ppr, true, "", table);
    CHECK(
      withSameGroupPpr
      == "textures/rock/cliff_a\n"
         "{\n"
         "    ssr /* reflection note\n"
         "           second line */\n"
         "    ppr\n"
         "    basecolormap textures/rock/cliff_a\n"
         "}\n");
    CHECK(
      readMaterialKeywords(withSameGroupPpr, table)[findKeywordIndex(table, "ppr")]
        .present);

    const auto inlineStageDecl = std::string{
      "textures/rock/cliff_a\n"
      "{ {\n"
      "    blend diffusemap\n"
      "    map textures/rock/cliff_a\n"
      "  }\n"
      "}\n"};
    const auto withInlineStageSsr =
      setMaterialKeyword(inlineStageDecl, ssr, true, "", table);
    CHECK(
      withInlineStageSsr
      == "textures/rock/cliff_a\n"
         "{ \n"
         "    ssr\n"
         "{\n"
         "    blend diffusemap\n"
         "    map textures/rock/cliff_a\n"
         "  }\n"
         "}\n");
    CHECK(
      readMaterialKeywords(withInlineStageSsr, table)[findKeywordIndex(table, "ssr")]
        .present);
    CHECK(
      validateEditedMaterialDecl("textures/rock/cliff_a", withInlineStageSsr).is_success());

    // FreeText keywords stop before sibling keywords on the same line
    const auto multiLineDecl = std::string{
      "textures/rock/multi\n"
      "{\n"
      "    description \"cliff face\" twoSided\n"
      "    emissive 1.5 ssr\n"
      "    emissiveMask gloss 0.8 noGlow\n"
      "    slot caustics 0.5 ppr\n"
      "    transmission glass 0.8\n"
      "    dualHeightBlend alpha 0.15 unlit\n"
      "}\n"};
    const auto multiStates = readMaterialKeywords(multiLineDecl, table);
    CHECK(multiStates[findKeywordIndex(table, "description")].present);
    CHECK(multiStates[findKeywordIndex(table, "description")].argText == "\"cliff face\"");
    CHECK(multiStates[findKeywordIndex(table, "twoSided")].present);
    CHECK(multiStates[findKeywordIndex(table, "emissive")].present);
    CHECK(multiStates[findKeywordIndex(table, "emissive")].argText == "1.5");
    CHECK(multiStates[findKeywordIndex(table, "ssr")].present);
    CHECK(multiStates[findKeywordIndex(table, "emissiveMask")].present);
    CHECK(multiStates[findKeywordIndex(table, "emissiveMask")].argText == "gloss 0.8");
    CHECK(multiStates[findKeywordIndex(table, "noGlow")].present);
    CHECK(multiStates[findKeywordIndex(table, "slot")].present);
    CHECK(multiStates[findKeywordIndex(table, "slot")].argText == "caustics 0.5");
    CHECK_FALSE(multiStates[findKeywordIndex(table, "caustics")].present);
    CHECK(multiStates[findKeywordIndex(table, "ppr")].present);
    CHECK(multiStates[findKeywordIndex(table, "transmission")].present);
    CHECK(multiStates[findKeywordIndex(table, "transmission")].argText == "glass 0.8");
    CHECK_FALSE(multiStates[findKeywordIndex(table, "surfaceType")].present);
    CHECK(multiStates[findKeywordIndex(table, "dualHeightBlend")].present);
    CHECK(multiStates[findKeywordIndex(table, "dualHeightBlend")].argText == "alpha 0.15");
    CHECK(multiStates[findKeywordIndex(table, "unlit")].present);

    CHECK(
      setMaterialKeyword(
        "textures/a\n{\n    description \"cliff face\" twoSided\n}\n",
        description,
        false,
        "",
        table)
      == "textures/a\n{\n    twoSided\n}\n");
    CHECK(
      setMaterialKeyword(
        "textures/a\n{\n    emissive 1.5 ssr\n}\n", emissive, false, "", table)
      == "textures/a\n{\n    ssr\n}\n");
    CHECK(
      setMaterialKeyword(
        "textures/a\n{\n    emissiveMask gloss 0.8 noGlow\n}\n",
        emissiveMask,
        true,
        "rough 0.4",
        table)
      == "textures/a\n{\n    emissiveMask rough 0.4 noGlow\n}\n");
    CHECK(
      setMaterialKeyword(
        "textures/a\n{\n    slot offset 0.03 ssr\n}\n", slot, false, "", table)
      == "textures/a\n{\n    ssr\n}\n");
    CHECK(
      setMaterialKeyword(
        "textures/a\n{\n    dualHeightBlend alpha 0.15 ssr\n}\n",
        dualHeightBlend,
        false,
        "",
        table)
      == "textures/a\n{\n    ssr\n}\n");

    // Combined stone + ricochet, concrete surface alias, and signed numeric sort
    const auto surfDecl = std::string{
      "textures/rock/combo\n"
      "{\n"
      "    stone\n"
      "    ricochet\n"
      "    sort -2\n"
      "}\n"};
    const auto surfStates = readMaterialKeywords(surfDecl, table);
    CHECK(surfStates[findKeywordIndex(table, "surfaceType")].present);
    CHECK(surfStates[findKeywordIndex(table, "surfaceType")].argText == "stone");
    CHECK(surfStates[findKeywordIndex(table, "ricochet")].present);
    CHECK(surfStates[findKeywordIndex(table, "sort")].present);
    CHECK(surfStates[findKeywordIndex(table, "sort")].argText == "-2");

    CHECK(
      setMaterialKeyword(surfDecl, surfaceType, true, "wood", table)
      == "textures/rock/combo\n{\n    wood\n    ricochet\n    sort -2\n}\n");
    CHECK(
      setMaterialKeyword(surfDecl, ricochet, false, "", table)
      == "textures/rock/combo\n{\n    stone\n    sort -2\n}\n");

    const auto concreteDecl = std::string{"textures/rock/conc\n{\n    concrete\n}\n"};
    const auto concreteStates = readMaterialKeywords(concreteDecl, table);
    CHECK(concreteStates[findKeywordIndex(table, "surfaceType")].present);
    CHECK(concreteStates[findKeywordIndex(table, "surfaceType")].argText == "concrete");
  }

  SECTION("validation, new, duplicate, delete, and move operations")
  {
    // validateEditedMaterialDecl
    CHECK(
      validateEditedMaterialDecl(
        "textures/rock/cliff_a",
        "textures/rock/cliff_a\n{\n  description \"brace } inside string\"\n  ssr\n}\n")
        .is_success());
    CHECK(
      validateEditedMaterialDecl(
        "textures/rock/cliff_a", "textures/rock/cliff_a\n{\n  ssr\n")
        .is_error());
    CHECK(
      validateEditedMaterialDecl(
        "textures/rock/cliff_a", "textures/rock/cliff_a\n{\n  ssr\n}\n}\n")
        .is_error());
    CHECK(
      validateEditedMaterialDecl(
        "textures/rock/cliff_a", "textures/rock/renamed\n{\n  ssr\n}\n")
        .is_error());
    // Unclosed block comment, unclosed string, trailing comments after '}', and unquoted
    // hyphenated decl names are rejected; LEXFL_NOSTRINGESCAPECHARS keeps \" literal.
    CHECK(
      validateEditedMaterialDecl(
        "textures/rock/cliff_a",
        "textures/rock/cliff_a\n{\n  ssr\n} /* unclosed comment")
        .is_error());
    CHECK(
      validateEditedMaterialDecl(
        "textures/rock/cliff_a",
        "textures/rock/cliff_a\n{\n  description \"unclosed\n  ssr\n}\n")
        .is_error());
    CHECK(
      validateEditedMaterialDecl(
        "textures/rock/cliff_a", "textures/rock/cliff_a\n{\n  ssr\n} // trailing note\n")
        .is_error());
    CHECK(
      validateEditedMaterialDecl(
        "textures/rock/cliff_a", "textures/rock/cliff_a\n{\n  ssr\n}\n/* trailing */\n")
        .is_error());
    CHECK(
      validateEditedMaterialDecl(
        "textures/rock/cliff_a",
        "textures/rock/cliff_a\n{\n  description \"textures\\rock\\\"\n  ssr\n}\n")
        .is_success());
    CHECK(
      validateEditedMaterialDecl(
        "textures/rock/cliff-a", "\"textures/rock/cliff-a\"\n{\n  ssr\n}\n")
        .is_success());
    CHECK(
      validateEditedMaterialDecl(
        "textures/rock/cliff-a", "textures/rock/cliff-a\n{\n  ssr\n}\n")
        .is_error());

    const auto fileA = std::string{
      "// file A header\n"
      "textures/rock/cliff_a\n"
      "{\n"
      "    ssr\n"
      "    basecolormap textures/rock/cliff_a\n"
      "}\n"
      "\n"
      "textures/rock/cliff_b\n"
      "{\n"
      "    twoSided\n"
      "}\n"};

    // New
    const auto afterNew = addNewMaterialToMtrText(fileA, "textures/rock/cliff_c");
    REQUIRE(afterNew.is_success());
    CHECK(
      materialDeclText(afterNew.value(), "textures/rock/cliff_c")
      == std::optional<std::string>{"textures/rock/cliff_c\n{\n}"});
    CHECK(
      materialDeclText(afterNew.value(), "textures/rock/cliff_a")
      == materialDeclText(fileA, "textures/rock/cliff_a"));
    // Duplicate and invalid names refused
    CHECK(addNewMaterialToMtrText(fileA, "TEXTURES/ROCK/CLIFF_A").is_error());
    CHECK(addNewMaterialToMtrText(fileA, "textures/rock/bad name!").is_error());
    CHECK(addNewMaterialToMtrText(fileA, "textures\\rock\\slash").is_error());

    // Duplicate
    const auto afterDup =
      duplicateMaterialInMtrText(fileA, "textures/rock/cliff_a", "textures/rock/cliff_a_copy");
    REQUIRE(afterDup.is_success());
    CHECK(
      materialDeclText(afterDup.value(), "textures/rock/cliff_a_copy")
      == std::optional<std::string>{
        "textures/rock/cliff_a_copy\n{\n    ssr\n    basecolormap textures/rock/cliff_a\n}"});
    CHECK(
      duplicateMaterialInMtrText(fileA, "textures/rock/cliff_a", "textures/rock/cliff_b")
        .is_error());

    // Delete
    const auto afterDel = deleteMaterialFromMtrText(fileA, "textures/rock/cliff_a");
    REQUIRE(afterDel.is_success());
    CHECK_FALSE(materialDeclText(afterDel.value(), "textures/rock/cliff_a").has_value());
    CHECK(
      materialDeclText(afterDel.value(), "textures/rock/cliff_b")
      == materialDeclText(fileA, "textures/rock/cliff_b"));
    CHECK(deleteMaterialFromMtrText(fileA, "textures/rock/nonexistent").is_error());

    // Move on texts
    const auto fileB = std::string{
      "textures/metal/plate_a\n"
      "{\n"
      "    metal\n"
      "}\n"};
    const auto moved =
      moveMaterialBetweenMtrTexts(fileA, fileB, "textures/rock/cliff_a");
    REQUIRE(moved.is_success());
    CHECK_FALSE(
      materialDeclText(moved.value().updatedSourceText, "textures/rock/cliff_a")
        .has_value());
    CHECK(
      materialDeclText(moved.value().updatedSourceText, "textures/rock/cliff_b")
      == materialDeclText(fileA, "textures/rock/cliff_b"));
    CHECK(
      materialDeclText(moved.value().updatedTargetText, "textures/rock/cliff_a")
      == materialDeclText(fileA, "textures/rock/cliff_a"));
    CHECK(
      materialDeclText(moved.value().updatedTargetText, "textures/metal/plate_a")
      == materialDeclText(fileB, "textures/metal/plate_a"));

    // Move refused if target already contains that name (case-insensitive)
    CHECK(
      moveMaterialBetweenMtrTexts(
        fileA,
        "TEXTURES/ROCK/CLIFF_A\n{\n}\n",
        "textures/rock/cliff_a")
        .is_error());

    // Move on disk (atomic, no .tmp left behind)
    auto env = fs::TestEnvironment{};
    const auto srcPath = env.dir() / "rock.mtr";
    const auto dstPath = env.dir() / "metal.mtr";
    REQUIRE(writeMtrTextFileAtomic(srcPath, fileA).is_success());
    REQUIRE(writeMtrTextFileAtomic(dstPath, fileB).is_success());

    REQUIRE(moveMaterialBetweenMtrFiles(srcPath, dstPath, "textures/rock/cliff_b").is_success());
    CHECK_FALSE(std::filesystem::exists(srcPath.string() + ".tmp"));
    CHECK_FALSE(std::filesystem::exists(dstPath.string() + ".tmp"));

    const auto srcAfter = readMtrTextFile(srcPath);
    const auto dstAfter = readMtrTextFile(dstPath);
    REQUIRE(srcAfter.is_success());
    REQUIRE(dstAfter.is_success());
    CHECK_FALSE(materialDeclText(srcAfter.value(), "textures/rock/cliff_b").has_value());
    CHECK(
      materialDeclText(dstAfter.value(), "textures/rock/cliff_b")
      == materialDeclText(fileA, "textures/rock/cliff_b"));
  }
}

} // namespace tb::mdl
