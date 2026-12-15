/*
 Copyright (C) 2024 Kristian Duske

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
#include "TestParserStatus.h"
#include "base/Logger.h"
#include "fs/DiskFileSystem.h"
#include "fs/TestEnvironment.h"
#include "fs/TestUtils.h"
#include "fs/VirtualFileSystem.h"
#include "fs/WadFileSystem.h"
#include "gl/Material.h"
#include "gl/MaterialCollection.h"
#include "gl/Resource.h"
#include "gl/Texture.h"
#include "mdl/CatchConfig.h"
#include "mdl/Doom3MaterialParser.h"
#include "mdl/GameConfig.h"
#include "mdl/GameConfigFixture.h"
#include "mdl/LoadMaterialCollections.h"
#include "mdl/LoadShaders.h"
#include "mdl/Quake3Shader.h"
#include "mdl/TestUtils.h"

#include "kd/path_hash.h"
#include "kd/ranges/to.h"
#include "kd/reflection_impl.h"
#include "kd/task_manager.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

namespace tb::mdl
{

namespace
{

struct MaterialInfo
{
  std::string name;
  size_t width;
  size_t height;

  kdl_reflect_inline(MaterialInfo, name, width, height);
};

struct MaterialCollectionInfo
{
  std::filesystem::path path;
  std::vector<std::optional<MaterialInfo>> materials;

  kdl_reflect_inline(MaterialCollectionInfo, path, materials);
};

MaterialCollectionInfo makeMaterialCollectionInfo(
  const gl::MaterialCollection& materialCollection)
{
  const auto toMaterialInfo = [](const auto& material) -> std::optional<MaterialInfo> {
    if (const auto* texture = material.texture())
    {
      return MaterialInfo{
        material.name(),
        material.texture()->width(),
        material.texture()->height(),
      };
    }
    return std::nullopt;
  };

  return MaterialCollectionInfo{
    materialCollection.path(),
    materialCollection.materials() | std::views::transform(toMaterialInfo)
      | kdl::ranges::to<std::vector>()};
}

class MaterialCollectionsMatcher
  : public Catch::Matchers::MatcherBase<Result<std::vector<gl::MaterialCollection>>>
{
private:
  std::vector<MaterialCollectionInfo> m_expected;

public:
  explicit MaterialCollectionsMatcher(std::vector<MaterialCollectionInfo> expected)
    : m_expected{std::move(expected)}
  {
  }

  bool match(const Result<std::vector<gl::MaterialCollection>>& result) const override
  {
    return result | kdl::transform([&](const auto& materialCollections) {
             return std::ranges::equal(
               materialCollections | std::views::transform(makeMaterialCollectionInfo),
               m_expected);
           })
           | kdl::transform_error([](auto) { return false; }) | kdl::value();
  }

  std::string describe() const override
  {
    auto str = std::stringstream{};
    str << "\nmatches\n" << kdl::make_streamable(m_expected);
    return str.str();
  }
};

auto MatchesMaterialCollections(std::vector<MaterialCollectionInfo> expected)
{
  return MaterialCollectionsMatcher{std::move(expected)};
}

auto createResource(gl::ResourceLoader<gl::Texture> resourceLoader)
{
  auto resource = std::make_shared<gl::TextureResource>(std::move(resourceLoader));
  resource->loadSync();
  return resource;
}

// Keeps every message; shader files are parsed and log on task threads.
class CollectingLogger : public Logger
{
private:
  mutable std::mutex m_mutex;
  std::vector<std::string> m_messages;

public:
  size_t countMessagesContaining(const std::string_view text) const
  {
    const auto lock = std::lock_guard{m_mutex};
    return size_t(std::ranges::count_if(m_messages, [&](const auto& message) {
      return message.find(text) != std::string::npos;
    }));
  }

private:
  void doLog(const LogLevel, const std::string_view message) override
  {
    const auto lock = std::lock_guard{m_mutex};
    m_messages.emplace_back(message);
  }
};

const gl::Material* findMaterial(
  const std::vector<gl::MaterialCollection>& materialCollections, const std::string& name)
{
  for (const auto& materialCollection : materialCollections)
  {
    if (const auto iMaterial =
          std::ranges::find(materialCollection.materials(), name, &gl::Material::name);
        iMaterial != materialCollection.materials().end())
    {
      return &*iMaterial;
    }
  }
  return nullptr;
}

const auto Doom3FixtureMaterialConfig = MaterialConfig{
  .root = "textures",
  .extensions = {".tga", ".png", ".jpg", ".dds"},
  .palette = "",
  .property = std::nullopt,
  .shaderSearchPath = "materials",
  .excludes = {"*_d", "*_ed", "*_add"},
  .shaderExtensions = {".mtr"},
  .shaderImageSearchPaths = {"_tb"},
};

} // namespace

TEST_CASE("LoadMaterialCollections")
{
  SECTION("loadMaterial")
  {
    auto fs = fs::VirtualFileSystem{};
    auto logger = NullLogger{};

    const auto fixtureRoot = getFixtureRoot();

    auto taskManager = kdl::task_manager{};

    const auto testDir = fixtureRoot / "test/io/LoadMaterial/files";
    fs.mount("", std::make_unique<fs::DiskFileSystem>(testDir));

    const auto materialConfig = mdl::MaterialConfig{
      .root = "textures",
      .extensions = {".png", ".jpg"},
      .palette = "",
      .property = std::nullopt,
      .shaderSearchPath = "scripts",
      .excludes = {},
    };

    CHECK(loadMaterial(
      fs,
      materialConfig,
      "material.jpg",
      createResource,
      std::vector<Quake3Shader>{},
      std::nullopt));

    SECTION("find alternative file extensions")
    {
      CHECK(loadMaterial(
        fs,
        materialConfig,
        "material.png",
        createResource,
        std::vector<Quake3Shader>{},
        std::nullopt));
    }

    SECTION(
      "a `{`-prefixed name on a MIP texture extension eagerly sets "
      "Material::effectiveAlphaFunc, without resolving the texture resource")
    {
      const auto mipMaterialConfig = mdl::MaterialConfig{
        .root = "textures",
        .extensions = {".D"},
        .palette = "",
        .property = std::nullopt,
        .shaderSearchPath = "scripts",
        .excludes = {},
      };

      auto lazyCreateResource = [](gl::ResourceLoader<gl::Texture> resourceLoader) {
        return std::make_shared<gl::TextureResource>(std::move(resourceLoader));
      };

      const auto material = loadMaterial(
                              fs,
                              mipMaterialConfig,
                              "textures/{fence.D",
                              lazyCreateResource,
                              std::vector<Quake3Shader>{},
                              std::nullopt)
                            | kdl::value();

      // the resource must still be unresolved, or the check below could also be
      // satisfied by Material::effectiveAlphaFunc()'s ImageAlphaDomain fallback
      CHECK(material.textureResource().get() == nullptr);
      CHECK(
        material.effectiveAlphaFunc()
        == gl::MaterialAlphaFunc{gl::MaterialAlphaFunc::Compare::GreaterEqual, 0.5f});
    }

    SECTION("a `{`-prefixed name on a non-MIP texture extension is not masked")
    {
      auto lazyCreateResource = [](gl::ResourceLoader<gl::Texture> resourceLoader) {
        return std::make_shared<gl::TextureResource>(std::move(resourceLoader));
      };

      const auto material = loadMaterial(
                              fs,
                              materialConfig,
                              "textures/{material.jpg",
                              lazyCreateResource,
                              std::vector<Quake3Shader>{},
                              std::nullopt)
                            | kdl::value();

      CHECK(!material.effectiveAlphaFunc());
    }

    SECTION("a Quake 3 shader stage's alphaFunc sets Material::effectiveAlphaFunc")
    {
      auto shader = Quake3Shader{};
      shader.shaderPath = "material";
      shader.editorImage = "material";
      shader.addStage().alphaFunc =
        gl::MaterialAlphaFunc{gl::MaterialAlphaFunc::Compare::Greater, 0.0f};

      const auto material =
        loadMaterial(
          fs, materialConfig, "material", createResource, {shader}, std::nullopt)
        | kdl::value();
      CHECK(
        material.effectiveAlphaFunc()
        == gl::MaterialAlphaFunc{gl::MaterialAlphaFunc::Compare::Greater, 0.0f});
    }

    SECTION("a Quake 3 shader's qer_alphaFunc alone sets Material::effectiveAlphaFunc")
    {
      auto shader = Quake3Shader{};
      shader.shaderPath = "material";
      shader.editorImage = "material";
      shader.qerAlphaFunc =
        gl::MaterialAlphaFunc{gl::MaterialAlphaFunc::Compare::GreaterEqual, 0.25f};

      const auto material =
        loadMaterial(
          fs, materialConfig, "material", createResource, {shader}, std::nullopt)
        | kdl::value();
      CHECK(
        material.effectiveAlphaFunc()
        == gl::MaterialAlphaFunc{gl::MaterialAlphaFunc::Compare::GreaterEqual, 0.25f});
    }

    SECTION("a Doom 3 material is found by its canonical name, whatever its root")
    {
      const auto doom3Dir = fixtureRoot / "test/mdl/LoadMaterialCollections/doom3";
      fs.mount("", std::make_unique<fs::DiskFileSystem>(doom3Dir / "fallback"));
      fs.mount("", std::make_unique<fs::DiskFileSystem>(doom3Dir));

      const auto shaders =
        loadShaders(fs, Doom3FixtureMaterialConfig, taskManager, logger) | kdl::value();

      // entity models name their materials like this; the case is ignored
      for (const auto* name : {"models/test/crate", "Models/Test/Crate"})
      {
        CAPTURE(name);

        const auto material =
          loadMaterial(
            fs, Doom3FixtureMaterialConfig, name, createResource, shaders, std::nullopt)
          | kdl::value();
        REQUIRE(material.texture() != nullptr);
        CHECK(material.texture()->width() == 8);
        CHECK(material.texture()->height() == 24);
        CHECK_FALSE(material.previewImageMissing());
      }
    }

    SECTION("the shaders indexed make the same material as the shaders scanned")
    {
      const auto doom3Dir = fixtureRoot / "test/mdl/LoadMaterialCollections/doom3";
      fs.mount("", std::make_unique<fs::DiskFileSystem>(doom3Dir / "fallback"));
      fs.mount("", std::make_unique<fs::DiskFileSystem>(doom3Dir));

      const auto shaders =
        loadShaders(fs, Doom3FixtureMaterialConfig, taskManager, logger) | kdl::value();
      const auto indexedShaders = IndexedShaders{shaders};

      for (const auto* name : {
             "models/test/crate",
             // a decl in another case
             "Models/Test/Crate",
             // editor images under _tb/ that count only if some material uses them in a
             // diffuse stage
             "textures/test/tb_editor",
             "textures/test/tb_editor_shared",
             // no decl of that name
             "models/test/nothing",
           })
      {
        CAPTURE(name);

        const auto scanned =
          loadMaterial(
            fs, Doom3FixtureMaterialConfig, name, createResource, shaders, std::nullopt)
          | kdl::value();
        const auto indexed = loadMaterial(
                               fs,
                               Doom3FixtureMaterialConfig,
                               name,
                               createResource,
                               indexedShaders,
                               std::nullopt)
                             | kdl::value();

        CHECK(indexed.name() == scanned.name());
        CHECK(indexed.relativePath() == scanned.relativePath());
        CHECK(indexed.previewImageMissing() == scanned.previewImageMissing());
        CHECK(indexed.surfaceParms() == scanned.surfaceParms());
        CHECK(indexed.culling() == scanned.culling());
        CHECK(indexed.effectiveBlendFunc() == scanned.effectiveBlendFunc());
        CHECK(indexed.effectiveAlphaFunc() == scanned.effectiveAlphaFunc());
        REQUIRE((indexed.texture() != nullptr) == (scanned.texture() != nullptr));
        if (indexed.texture())
        {
          CHECK(indexed.texture()->width() == scanned.texture()->width());
          CHECK(indexed.texture()->height() == scanned.texture()->height());
        }
      }
    }

    SECTION("Doom 3 references to generated images")
    {
      const auto fixtureDir = fixtureRoot / "test/mdl/LoadMaterialCollections";
      fs.mount("", std::make_unique<fs::DiskFileSystem>(fixtureDir / "doom3/fallback"));
      fs.mount("", std::make_unique<fs::DiskFileSystem>(fixtureDir / "doom3_generated"));

      const auto previewOf = [&](const std::filesystem::path& reference) {
        const auto shader = Quake3Shader{
          .shaderPath = "textures/test/generated",
          .stages = {Quake3ShaderStage{}},
          .format = Quake3Shader::Format::Doom3,
          .previewImages = {reference},
        };
        return loadMaterial(
                 fs,
                 Doom3FixtureMaterialConfig,
                 "textures/test/generated",
                 createResource,
                 {shader},
                 std::nullopt)
               | kdl::value();
      };

      // the engine's image manager maps _black and _white to files
      const auto black = previewOf("_black");
      REQUIRE(black.texture() != nullptr);
      CHECK(black.texture()->width() == 2);
      CHECK(black.texture()->height() == 4);
      CHECK_FALSE(black.previewImageMissing());

      const auto white = previewOf("_white");
      REQUIRE(white.texture() != nullptr);
      CHECK(white.texture()->width() == 4);
      CHECK(white.texture()->height() == 2);
      CHECK_FALSE(white.previewImageMissing());

      // the other generated images have no file
      for (const auto* reference : {"_default", "_flat"})
      {
        CAPTURE(reference);

        const auto generated = previewOf(reference);
        REQUIRE(generated.texture() != nullptr);
        CHECK(generated.texture()->width() == 32);
        CHECK(generated.previewImageMissing());
      }
    }

    SECTION("a stage's alphaFunc wins over the shader's qer_alphaFunc")
    {
      auto shader = Quake3Shader{};
      shader.shaderPath = "material";
      shader.editorImage = "material";
      shader.qerAlphaFunc =
        gl::MaterialAlphaFunc{gl::MaterialAlphaFunc::Compare::GreaterEqual, 0.25f};
      shader.addStage().alphaFunc =
        gl::MaterialAlphaFunc{gl::MaterialAlphaFunc::Compare::Less, 0.5f};

      const auto material =
        loadMaterial(
          fs, materialConfig, "material", createResource, {shader}, std::nullopt)
        | kdl::value();
      CHECK(
        material.effectiveAlphaFunc()
        == gl::MaterialAlphaFunc{gl::MaterialAlphaFunc::Compare::Less, 0.5f});
    }
  }

  SECTION("IndexedShaders")
  {
    const auto makeShader =
      [](std::filesystem::path shaderPath, std::filesystem::path map) {
        return Quake3Shader{
          .shaderPath = std::move(shaderPath),
          .stages = {Quake3ShaderStage{
            .map = std::move(map),
            .lighting = Quake3ShaderStage::Lighting::Diffuse,
          }},
          .format = Quake3Shader::Format::Doom3,
        };
      };

    const auto shaders = IndexedShaders{{
      makeShader("models/test/a", "Models/Test/A_d.tga"),
      makeShader("Models/Test/A", "models/test/other_d"),
      makeShader("textures/test/b", "_flat"),
    }};

    SECTION("findShader")
    {
      CHECK(shaders.findShader("models/test/a") == &shaders.shaders()[0]);
      // the case is ignored, and of two paths that differ only in case the first wins
      CHECK(shaders.findShader("MODELS/TEST/A") == &shaders.shaders()[0]);
      CHECK(shaders.findShader("textures/test/b") == &shaders.shaders()[2]);
      CHECK(shaders.findShader("textures/test/c") == nullptr);
      CHECK(IndexedShaders{}.findShader("models/test/a") == nullptr);
    }

    SECTION("diffuseImages")
    {
      // the engine's names, lowercase and without extension; generated images have none
      CHECK(
        shaders.diffuseImages()
        == std::unordered_set<std::filesystem::path, kdl::path_hash>{
          "models/test/a_d", "models/test/other_d"});
    }

    SECTION("a moved index still points into its shaders")
    {
      auto source = IndexedShaders{{makeShader("models/test/a", "models/test/a_d")}};
      const auto moved = std::move(source);
      CHECK(moved.findShader("models/test/a") == &moved.shaders()[0]);
    }

    SECTION("fileCount and unterminatedCount")
    {
      // what loadShaderFiles counted is kept for the summary of a load
      const auto loaded = IndexedShaders{LoadedShaders{
        .shaders = {makeShader("models/test/a", "models/test/a_d")},
        .fileCount = 3,
        .unterminatedCount = 1,
      }};
      CHECK(loaded.fileCount() == 3);
      CHECK(loaded.unterminatedCount() == 1);
      CHECK(loaded.findShader("models/test/a") == &loaded.shaders()[0]);
      CHECK(
        loaded.diffuseImages()
        == std::unordered_set<std::filesystem::path, kdl::path_hash>{"models/test/a_d"});

      // the other constructors count no files
      CHECK(shaders.fileCount() == 0);
      CHECK(shaders.unterminatedCount() == 0);
      CHECK(IndexedShaders{}.fileCount() == 0);
      CHECK(IndexedShaders{}.unterminatedCount() == 0);
    }
  }

  SECTION("shaderNamesWithPrefix")
  {
    const auto makeShader = [](std::filesystem::path shaderPath) {
      return Quake3Shader{
        .shaderPath = std::move(shaderPath),
        .format = Quake3Shader::Format::Doom3,
      };
    };

    const auto shaders = IndexedShaders{{
      makeShader("lights/squarelight1"),
      makeShader("textures/base_wall/lfwall13f3"),
      makeShader("Lights/BigLight"),
      makeShader("fogs/basic_fog"),
      makeShader("lightsabre/blade"),
      makeShader("lights/SquareLight1"),
    }};

    // sorted ignoring case; of two paths that differ only in case the first one stays
    CHECK(
      shaderNamesWithPrefix(shaders, {"lights/", "fogs/"})
      == std::vector<std::string>{
        "fogs/basic_fog", "Lights/BigLight", "lights/squarelight1"});

    // the prefixes ignore case, too
    CHECK(
      shaderNamesWithPrefix(shaders, {"FOGS/"})
      == std::vector<std::string>{"fogs/basic_fog"});

    CHECK(shaderNamesWithPrefix(shaders, {}).empty());
    CHECK(shaderNamesWithPrefix(IndexedShaders{}, {"lights/"}).empty());
  }

  SECTION("lightShaderFacts and fogLightShaderNames")
  {
    auto status = TestParserStatus{};
    const auto shaders = IndexedShaders{Doom3MaterialParser{R"(
fogs/basicFog
{
	fogLight
	noShadows
	{
		map		_fog
		colored
	}
}
fogs/delta1_fog
{
	fogLight
	{
		map		_fog
		alpha	0.5
		colored
	}
}
fogs/own_distance
{
	fogLight
	{
		map		_fog
		rgb		0.5
		alpha	0.5
	}
}
fogs/pitFog
{
	blendLight
	{
		blend	blend
		map		_fog
		colored
	}
}
lights/fog_in_lights
{
	FOGLIGHT
	{
		map		_fog
		colored
	}
}
lights/squarelight1
{
	{
		map		_fog
		colored
	}
}
fogs/no_stage
{
	fogLight
}
fogs/two_stages
{
	fogLight
	{
		map		_fog
		colored
	}
	{
		map		_fog
		alpha	0.5
	}
}
fogs/two_stages_reversed
{
	fogLight
	{
		map		_fog
		alpha	0.5
	}
	{
		map		_fog
		colored
	}
}
textures/fog_elsewhere
{
	fogLight
	{
		map		_fog
		colored
	}
}
)"}
                                          .parse(status)};
    REQUIRE(status.countStatus(LogLevel::Warn) == 0);

    CHECK(
      lightShaderFacts(shaders, "fogs/basicFog") == LightShaderFacts{true, true, true});
    // the last colour keyword wins, and the name ignores case
    CHECK(
      lightShaderFacts(shaders, "FOGS/DELTA1_FOG") == LightShaderFacts{true, true, true});
    CHECK(
      lightShaderFacts(shaders, "fogs/own_distance")
      == LightShaderFacts{true, false, false});
    CHECK(
      lightShaderFacts(shaders, "fogs/pitFog") == LightShaderFacts{false, true, true});
    CHECK(
      lightShaderFacts(shaders, "lights/squarelight1")
      == LightShaderFacts{false, true, true});
    CHECK(
      lightShaderFacts(shaders, "fogs/no_stage") == LightShaderFacts{true, false, false});
    CHECK(lightShaderFacts(shaders, "fogs/missing") == std::nullopt);
    // the first stage only, as the engine's Fog tab and FogPass read stage 0
    CHECK(
      lightShaderFacts(shaders, "fogs/two_stages") == LightShaderFacts{true, true, true});
    CHECK(
      lightShaderFacts(shaders, "fogs/two_stages_reversed")
      == LightShaderFacts{true, false, false});
    // a name the engine makes canonical: backslashes and an extension do not matter
    CHECK(
      lightShaderFacts(shaders, "Fogs\\basicFog.tga")
      == LightShaderFacts{true, true, true});
    // the facts of any shader, wherever it lies; only the list keeps to lights/ and fogs/
    CHECK(
      lightShaderFacts(shaders, "textures/fog_elsewhere")
      == LightShaderFacts{true, true, true});

    // the fog lights under lights/ and fogs/, in shaderNamesWithPrefix's order; the
    // parser keeps a decl's name in lowercase, as the engine's decl manager names it
    CHECK(
      fogLightShaderNames(shaders)
      == std::vector<std::string>{
        "fogs/basicfog",
        "fogs/delta1_fog",
        "fogs/no_stage",
        "fogs/own_distance",
        "fogs/two_stages",
        "fogs/two_stages_reversed",
        "lights/fog_in_lights"});
    CHECK(fogLightShaderNames(IndexedShaders{}).empty());

    // a fog light that the engine replaces with its default material is none
    auto defaultedStatus = TestParserStatus{};
    const auto defaulted = IndexedShaders{Doom3MaterialParser{R"(
fogs/defaulted
{
	fogLight
	{
		map		_fog
		colored
		fixture_unknown_keyword
	}
}
)"}
                                            .parse(defaultedStatus)};
    REQUIRE(defaulted.findShader("fogs/defaulted") != nullptr);
    REQUIRE(defaulted.findShader("fogs/defaulted")->engineDefaulted);
    CHECK(
      lightShaderFacts(defaulted, "fogs/defaulted")
      == LightShaderFacts{false, false, false});
    CHECK(fogLightShaderNames(defaulted).empty());
  }

  SECTION("findIdTech4Material")
  {
    auto fs = fs::DiskFileSystem{getFixtureRoot() / "test/mdl/LoadIdTech4ObjModel"};
    const auto& materialConfig = Doom3BFGGameInfo.gameConfig.materialConfig;

    const auto find =
      [&](const std::filesystem::path& materialName, const IndexedShaders& shaders) {
        return findIdTech4Material(
                 fs, materialConfig, materialName, createResource, shaders)
               | kdl::value();
      };

    // a record as the .mtr parser makes it, outside of the material root
    const auto wedgeShader = Quake3Shader{
      .shaderPath = "models/mapobjects/test/wedge",
      .editorImage = "models/mapobjects/test/wedge_ed.tga",
      .format = Quake3Shader::Format::Doom3,
      .previewImages = {"models/mapobjects/test/wedge_ed.tga"},
    };

    SECTION("a material decl of that name")
    {
      const auto material =
        find("models/mapobjects/test/wedge", IndexedShaders{{wedgeShader}});
      REQUIRE(material);
      CHECK(material->relativePath() == "models/mapobjects/test/wedge");
      // the editor image, 4x2
      REQUIRE(material->texture());
      CHECK(material->texture()->width() == 4u);
      CHECK(material->texture()->height() == 2u);
    }

    SECTION("a material decl whose name differs in case")
    {
      auto mixedCaseShader = wedgeShader;
      mixedCaseShader.shaderPath = "Models/MapObjects/Test/Wedge";

      const auto material =
        find("models/mapobjects/test/wedge", IndexedShaders{{mixedCaseShader}});
      REQUIRE(material);
      REQUIRE(material->texture());
      CHECK(material->texture()->width() == 4u);
    }

    SECTION("an image of that name is an implicit material")
    {
      const auto material = find("textures/base_wall/lfwall27d", {});
      REQUIRE(material);
      CHECK(material->name() == "base_wall/lfwall27d");
      CHECK(material->relativePath() == "textures/base_wall/lfwall27d");
      REQUIRE(material->texture());
      CHECK(material->texture()->width() == 2u);
      CHECK(material->texture()->height() == 2u);
    }

    SECTION("an image of that name under a search path is an implicit material too")
    {
      // _tb/models/mapobjects/test/bulb.tga, an image that only the engine's export has;
      // no shader uses it in a diffuse stage, but the engine loads it by this very name
      const auto checkBulb = [&](const IndexedShaders& shaders) {
        const auto material = find("models/mapobjects/test/bulb", shaders);
        REQUIRE(material);
        CHECK(material->relativePath() == "models/mapobjects/test/bulb");
        CHECK_FALSE(material->previewImageMissing());
        REQUIRE(material->texture());
        CHECK(material->texture()->width() == 2u);
        CHECK(material->texture()->height() == 4u);
      };

      checkBulb({});
      checkBulb(IndexedShaders{{wedgeShader}});
    }

    SECTION("an implicit material is the material that the engine generates")
    {
      // the text of idMaterial::SetDefaultText, read as a decl
      const auto name = std::string{"models/mapobjects/test/bulb"};
      auto status = TestParserStatus{};
      auto generatedShaders =
        Doom3MaterialParser{
          "material " + name + " { { blend blend colored map \"" + name + "\" clamp } }"}
          .parse(status);
      REQUIRE(generatedShaders.size() == 1u);

      const auto implicitMaterial = find(name, {});
      const auto generatedMaterial =
        find(name, IndexedShaders{std::move(generatedShaders)});
      REQUIRE(implicitMaterial);
      REQUIRE(generatedMaterial);

      CHECK(implicitMaterial->name() == generatedMaterial->name());
      CHECK(implicitMaterial->relativePath() == generatedMaterial->relativePath());
      CHECK(implicitMaterial->surfaceParms() == generatedMaterial->surfaceParms());
      CHECK(implicitMaterial->culling() == generatedMaterial->culling());
      CHECK(
        implicitMaterial->effectiveBlendFunc()
        == generatedMaterial->effectiveBlendFunc());
      CHECK(
        implicitMaterial->effectiveAlphaFunc()
        == generatedMaterial->effectiveAlphaFunc());
      REQUIRE(implicitMaterial->texture());
      REQUIRE(generatedMaterial->texture());
      CHECK(
        implicitMaterial->texture()->width() == generatedMaterial->texture()->width());
      CHECK(
        implicitMaterial->texture()->height() == generatedMaterial->texture()->height());

      // blended by the image's alpha, as the engine draws it
      CHECK(
        implicitMaterial->effectiveBlendFunc()
        == gl::MaterialBlendFunc{
          gl::MaterialBlendFunc::Enable::UseFactors,
          GL_SRC_ALPHA,
          GL_ONE_MINUS_SRC_ALPHA});
    }

    SECTION("neither the case of a configured extension nor that of a file matters")
    {
      auto env = fs::TestEnvironment{};
      env.createDirectory("models/mapobjects/test");
      std::filesystem::copy_file(
        getFixtureRoot()
          / "test/mdl/LoadIdTech4ObjModel/models/mapobjects/test/wedge_ed.tga",
        env.dir() / "models/mapobjects/test/wedge_ed.TGA");

      auto upperCaseFs = fs::DiskFileSystem{env.dir()};
      auto upperCaseConfig = materialConfig;
      upperCaseConfig.extensions = {".PNG", ".TGA"};

      const auto checkWedgeImage =
        [&](const std::filesystem::path& materialName, const IndexedShaders& shaders) {
          const auto material =
            findIdTech4Material(
              upperCaseFs, upperCaseConfig, materialName, createResource, shaders)
            | kdl::value();
          REQUIRE(material);
          CHECK_FALSE(material->previewImageMissing());
          REQUIRE(material->texture());
          CHECK(material->texture()->width() == 4u);
          CHECK(material->texture()->height() == 2u);
        };

      // the editor image as the decl names it, and the image of an implicit material,
      // which the configured extensions complete
      checkWedgeImage("models/mapobjects/test/wedge", IndexedShaders{{wedgeShader}});
      checkWedgeImage("models/mapobjects/test/wedge_ed", {});
    }

    SECTION("nothing of that name")
    {
      // wedge_ed.tga is not named like the decl
      CHECK(find("models/mapobjects/test/wedge", {}) == std::nullopt);
      CHECK(
        find("textures/does_not/exist", IndexedShaders{{wedgeShader}}) == std::nullopt);
      // neither a loose image nor one under the search path
      CHECK(find("models/mapobjects/test/nothing", {}) == std::nullopt);
    }
  }

  SECTION("loadMaterialCollections")
  {
    auto fs = fs::VirtualFileSystem{};
    auto logger = NullLogger{};

    const auto fixtureRoot = getFixtureRoot();

    auto taskManager = kdl::task_manager{};

    SECTION("WAD file")
    {
      const auto wadPath =
        fixtureRoot / "test/mdl/LoadMaterialCollections/wads/cr8_czg.wad";
      fs.mount(
        "", std::make_unique<fs::DiskFileSystem>(fixtureRoot)); // to find the palette
      fs.mount("textures", fs::openFS<fs::WadFileSystem>(wadPath));

      const auto materialConfig = mdl::MaterialConfig{
        .root = "textures",
        .extensions = {".D"},
        .palette = "test/mdl/LoadMaterialCollections/palette.lmp",
        .property = "wad",
        .shaderSearchPath = "",
        .excludes = {},
      };

      CHECK_THAT(
        loadMaterialCollections(fs, materialConfig, createResource, taskManager, logger),
        MatchesMaterialCollections({
          {
            "cr8_czg.wad",
            {
              MaterialInfo{"blowjob_machine", 128, 128},
              MaterialInfo{"bongs2", 128, 128},
              MaterialInfo{"can-o-jam", 64, 64},
              MaterialInfo{"cap4can-o-jam", 64, 64},
              MaterialInfo{"coffin1", 128, 128},
              MaterialInfo{"coffin2", 128, 128},
              MaterialInfo{"cr8_czg_1", 64, 64},
              MaterialInfo{"cr8_czg_2", 64, 64},
              MaterialInfo{"cr8_czg_3", 64, 128},
              MaterialInfo{"cr8_czg_4", 64, 128},
              MaterialInfo{"cr8_czg_5", 64, 128},
              MaterialInfo{"crackpipes", 128, 128},
              MaterialInfo{"czg_backhole", 128, 128},
              MaterialInfo{"czg_fronthole", 128, 128},
              MaterialInfo{"dex_5", 128, 128},
              MaterialInfo{"eat_me", 64, 64},
              MaterialInfo{"for_sux-m-ass", 64, 64},
              MaterialInfo{"lasthopeofhuman", 128, 128},
              MaterialInfo{"polished_turd", 64, 64},
              MaterialInfo{"speedM_1", 128, 128},
              MaterialInfo{"u_get_this", 64, 64},
            },
          },
        }));

      SECTION("Multiple WAD files with name conflicts")
      {
        const auto additionalWadPath =
          fixtureRoot / "test/mdl/LoadMaterialCollections/wads/cr8_a_excerpt.wad";
        fs.mount("textures", fs::openFS<fs::WadFileSystem>(additionalWadPath));

        // Overriding is determined by load order: Wads that are loaded later override
        // materials from other wads that were loaded before. But the material collections
        // are sorted by name and not by load order!
        CHECK_THAT(
          loadMaterialCollections(
            fs, materialConfig, createResource, taskManager, logger),
          MatchesMaterialCollections({
            {
              "cr8_a_excerpt.wad", // sorting does not depend on load order
              {
                MaterialInfo{"added", 128, 128},
                // overrides material from cr8_czg.wad
                MaterialInfo{"cr8_czg_1", 64, 128},
              },
            },
            {
              "cr8_czg.wad",
              {
                MaterialInfo{"blowjob_machine", 128, 128},
                MaterialInfo{"bongs2", 128, 128},
                MaterialInfo{"can-o-jam", 64, 64},
                MaterialInfo{"cap4can-o-jam", 64, 64},
                MaterialInfo{"coffin1", 128, 128},
                MaterialInfo{"coffin2", 128, 128},
                // overridden from cr8_a_excerpt.wad
                // MaterialInfo{"cr8_czg_1", 64, 64},
                MaterialInfo{"cr8_czg_2", 64, 64},
                MaterialInfo{"cr8_czg_3", 64, 128},
                MaterialInfo{"cr8_czg_4", 64, 128},
                MaterialInfo{"cr8_czg_5", 64, 128},
                MaterialInfo{"crackpipes", 128, 128},
                MaterialInfo{"czg_backhole", 128, 128},
                MaterialInfo{"czg_fronthole", 128, 128},
                MaterialInfo{"dex_5", 128, 128},
                MaterialInfo{"eat_me", 64, 64},
                MaterialInfo{"for_sux-m-ass", 64, 64},
                MaterialInfo{"lasthopeofhuman", 128, 128},
                MaterialInfo{"polished_turd", 64, 64},
                MaterialInfo{"speedM_1", 128, 128},
                MaterialInfo{"u_get_this", 64, 64},
              },
            },
          }));
      }
    }

    SECTION("Quake 3 shaders")
    {
      SECTION("Linking shaders with images")
      {
        SECTION("Shader with image")
        {
          const auto testDir =
            fixtureRoot / "test/mdl/LoadMaterialCollections/shaders/shader_with_image";
          fs.mount("", std::make_unique<fs::DiskFileSystem>(testDir));

          const auto materialConfig = mdl::MaterialConfig{
            .root = "textures",
            .extensions = {".tga", ".png", ".jpg", ".jpeg"},
            .palette = "",
            .property = std::nullopt,
            .shaderSearchPath = "scripts",
            .excludes = {},
          };

          CHECK_THAT(
            loadMaterialCollections(
              fs, materialConfig, createResource, taskManager, logger),
            MatchesMaterialCollections({
              {
                "textures/test",
                {
                  MaterialInfo{"test/editor_image", 128, 128}, // generated for image file
                  MaterialInfo{"test/some_shader", 128, 128},  // loaded from shader file
                },
              },
            }));

          const auto materialCollections =
            loadMaterialCollections(
              fs, materialConfig, createResource, taskManager, logger)
              .value();
          const auto* shaderMaterial =
            findMaterial(materialCollections, "test/some_shader");
          REQUIRE(shaderMaterial != nullptr);
          CHECK_FALSE(shaderMaterial->previewImageMissing());
          CHECK(shaderMaterial->declFile() == "scripts/test.shader");

          const auto* imageMaterial =
            findMaterial(materialCollections, "test/editor_image");
          REQUIRE(imageMaterial != nullptr);
          CHECK(imageMaterial->declFile().empty());
        }

        SECTION("Shader overrides image of same name")
        {
          const auto testDir =
          fixtureRoot
          / "test/mdl/LoadMaterialCollections/shaders/"
            "shader_with_image_same_name";
          fs.mount("", std::make_unique<fs::DiskFileSystem>(testDir));

          const auto materialConfig = mdl::MaterialConfig{
            .root = "textures",
            .extensions = {".tga", ".png", ".jpg", ".jpeg"},
            .palette = "",
            .property = std::nullopt,
            .shaderSearchPath = "scripts",
            .excludes = {},
          };

          CHECK_THAT(
            loadMaterialCollections(
              fs, materialConfig, createResource, taskManager, logger),
            MatchesMaterialCollections({
              {
                "textures/test",
                {
                  MaterialInfo{"test/editor_image", 128, 128}, // generated for image file
                  MaterialInfo{"test/image_exists_with_editor_image", 128, 128},
                  MaterialInfo{"test/image_exists_without_editor_image", 64, 64},
                },
              },
            }));
        }

        SECTION("Shader overrides image whose name differs in case")
        {
          const auto testDir =
            fixtureRoot
            / "test/mdl/LoadMaterialCollections/shaders/shader_with_image_other_case";
          fs.mount("", std::make_unique<fs::DiskFileSystem>(testDir));

          const auto materialConfig = mdl::MaterialConfig{
            .root = "textures",
            .extensions = {".tga", ".png", ".jpg", ".jpeg"},
            .palette = "",
            .property = std::nullopt,
            .shaderSearchPath = "scripts",
            .excludes = {},
          };

          // one material for the shader and the image upper_case.tga, not two that the
          // material manager can't tell apart
          CHECK_THAT(
            loadMaterialCollections(
              fs, materialConfig, createResource, taskManager, logger),
            MatchesMaterialCollections({
              {
                "textures/test",
                {
                  MaterialInfo{"test/Upper_Case", 128, 128},   // loaded from shader file
                  MaterialInfo{"test/editor_image", 128, 128}, // generated for image file
                },
              },
            }));
        }

        SECTION("Shader with missing image file")
        {
          const auto testDir =
            fixtureRoot
            / "test/mdl/LoadMaterialCollections/shaders/shader_with_missing_image";
          const auto fallbackDir = testDir / "fallback";

          // We need to mount the fallback dir so that we can find "__TB_empty.png" which
          // is automatically used when no texture can be found for a shader.
          fs.mount("", std::make_unique<fs::DiskFileSystem>(fallbackDir));
          fs.mount("", std::make_unique<fs::DiskFileSystem>(testDir));

          const auto materialConfig = mdl::MaterialConfig{
            .root = "textures",
            .extensions = {".tga", ".png", ".jpg", ".jpeg"},
            .palette = "",
            .property = std::nullopt,
            .shaderSearchPath = "scripts",
            .excludes = {},
          };

          CHECK_THAT(
            loadMaterialCollections(
              fs, materialConfig, createResource, taskManager, logger),
            MatchesMaterialCollections({
              {
                "textures",
                {
                  MaterialInfo{"__TB_empty", 32, 32}, // generated for fallback image
                },
              },
              {
                "textures/test",
                {
                  MaterialInfo{"test/some_shader", 32, 32}, // loaded from shader file
                },
              },
            }));

          const auto materialCollections =
            loadMaterialCollections(
              fs, materialConfig, createResource, taskManager, logger)
              .value();
          const auto* shaderMaterial =
            findMaterial(materialCollections, "test/some_shader");
          REQUIRE(shaderMaterial != nullptr);
          CHECK(shaderMaterial->previewImageMissing());

          const auto* imageMaterial = findMaterial(materialCollections, "__TB_empty");
          REQUIRE(imageMaterial != nullptr);
          CHECK_FALSE(imageMaterial->previewImageMissing());
        }
      }

      SECTION("Skip malformed shader files")
      {
        const auto testDir =
          fixtureRoot / "test/mdl/LoadMaterialCollections/shaders/malformed_shader";
        fs.mount("", std::make_unique<fs::DiskFileSystem>(testDir));

        const auto materialConfig = mdl::MaterialConfig{
          .root = "textures",
          .extensions = {".tga", ".png", ".jpg", ".jpeg"},
          .palette = "",
          .property = std::nullopt,
          .shaderSearchPath = "scripts",
          .excludes = {},
        };

        CHECK_THAT(
          loadMaterialCollections(
            fs, materialConfig, createResource, taskManager, logger),
          MatchesMaterialCollections({
            {
              "textures/test",
              {
                MaterialInfo{"test/editor_image", 128, 128}, // generated for image file
                MaterialInfo{"test/some_shader", 128, 128},  // loaded from shader file
              },
            },
          }));
      }

      SECTION("Find shader image")
      {
        const auto testDir =
          fixtureRoot / "test/mdl/LoadMaterialCollections/shaders/find_shader_image";
        const auto fallbackDir = testDir / "fallback";

        // We need to mount the fallback dir so that we can find "__TB_empty.png" which is
        // automatically used when no texture can be found for a shader.
        fs.mount("", std::make_unique<fs::DiskFileSystem>(fallbackDir));
        fs.mount("", std::make_unique<fs::DiskFileSystem>(testDir));

        const auto materialConfig = mdl::MaterialConfig{
          .root = "textures",
          .extensions = {".tga", ".png", ".jpg", ".jpeg"},
          .palette = "",
          .property = std::nullopt,
          .shaderSearchPath = "scripts",
          .excludes = {},
        };

        CHECK_THAT(
          loadMaterialCollections(
            fs, materialConfig, createResource, taskManager, logger),
          MatchesMaterialCollections({
            {
              "textures",
              {
                MaterialInfo{"__TB_empty", 32, 32}, // generated for fallback image
              },
            },
            {
              "textures/test",
              {
                MaterialInfo{"test/different_extension", 128, 128},
                MaterialInfo{"test/editor_image", 128, 128},
                MaterialInfo{"test/light_image", 128, 64},
                MaterialInfo{"test/missing_extension", 128, 128},
                MaterialInfo{"test/no_corresponding_image", 32, 32},
                MaterialInfo{"test/stage_map", 64, 128},
                MaterialInfo{"test/with_editor_image", 128, 128},
                MaterialInfo{"test/with_light_image", 128, 64},
                MaterialInfo{"test/with_shader_path", 64, 64},
                MaterialInfo{"test/with_stage_map", 64, 128},
              },
            },
          }));

        auto collectingLogger = CollectingLogger{};
        const auto materialCollections =
          loadMaterialCollections(
            fs, materialConfig, createResource, taskManager, collectingLogger)
            .value();
        const auto material = [&](const std::string& name) -> const gl::Material& {
          const auto* material = findMaterial(materialCollections, name);
          REQUIRE(material != nullptr);
          return *material;
        };

        // shaders that show the same image share its texture resource, but the image's
        // own material, which finds its file lazily, doesn't
        CHECK(
          &material("test/with_editor_image").textureResource()
          == &material("test/missing_extension").textureResource());
        CHECK(
          &material("test/with_editor_image").textureResource()
          == &material("test/different_extension").textureResource());
        CHECK(
          &material("test/with_editor_image").textureResource()
          != &material("test/editor_image").textureResource());
        CHECK(
          &material("test/with_editor_image").textureResource()
          != &material("test/with_stage_map").textureResource());

        // one summary line for the load
        CHECK(
          collectingLogger.countMessagesContaining(
            "Loaded 7 materials from 1 files (0 defaulted, 0 unterminated); 7 under "
            "textures/, 1 without a preview image")
          == 1);
      }
    }
  }

  SECTION("loadMaterialCollections with the Doom 3 BFG fixture")
  {
    auto fs = fs::VirtualFileSystem{};
    auto logger = NullLogger{};
    auto taskManager = kdl::task_manager{};

    fs.mount(
      "",
      std::make_unique<fs::DiskFileSystem>(
        getFixtureRoot() / "test/mdl/Game/Doom3BFG/base"));

    const auto result = loadMaterialCollections(
      fs,
      Doom3BFGGameInfo.gameConfig.materialConfig,
      createResource,
      taskManager,
      logger);

    // only the eight materials of tb_test.mtr, the one directly under textures/ in the
    // root collection; the loose images beside them, which the engine would make
    // translucent materials that don't seal, are only their previews
    CHECK_THAT(
      result,
      MatchesMaterialCollections({
        {
          "textures",
          {
            MaterialInfo{"tb_root", 8, 8},
          },
        },
        {
          "textures/tb_test",
          {
            MaterialInfo{"tb_test/bumped", 8, 8},
            MaterialInfo{"tb_test/dds", 8, 8},
            MaterialInfo{"tb_test/glass", 8, 8},
            MaterialInfo{"tb_test/grate", 8, 8},
            MaterialInfo{"tb_test/nonsolid", 8, 8},
            MaterialInfo{"tb_test/wall", 8, 8},
            MaterialInfo{"tb_test/wall_plain", 8, 8},
          },
        },
      }));

    // with implicit materials from images, the loose images are listed as well, since
    // this config doesn't exclude them
    auto implicitMaterialConfig = Doom3BFGGameInfo.gameConfig.materialConfig;
    implicitMaterialConfig.implicitMaterialsFromImages = true;
    CHECK_THAT(
      loadMaterialCollections(
        fs, implicitMaterialConfig, createResource, taskManager, logger),
      MatchesMaterialCollections({
        {
          "textures",
          {
            MaterialInfo{"tb_root", 8, 8},
          },
        },
        {
          "textures/tb_test",
          {
            MaterialInfo{"tb_test/bumped", 8, 8},
            MaterialInfo{"tb_test/dds", 8, 8},
            MaterialInfo{"tb_test/dds_d", 8, 8},
            MaterialInfo{"tb_test/glass", 8, 8},
            MaterialInfo{"tb_test/glass_d", 8, 8},
            MaterialInfo{"tb_test/grate", 8, 8},
            MaterialInfo{"tb_test/grate_d", 8, 8},
            MaterialInfo{"tb_test/nonsolid", 8, 8},
            MaterialInfo{"tb_test/wall", 8, 8},
            MaterialInfo{"tb_test/wall_d", 8, 8},
            MaterialInfo{"tb_test/wall_ed", 8, 8},
            MaterialInfo{"tb_test/wall_plain", 8, 8},
          },
        },
      }));

    REQUIRE(result.is_success());
    const auto& materialCollections = result.value();
    const auto material = [&](const std::string& name) -> const gl::Material& {
      const auto* material = findMaterial(materialCollections, name);
      REQUIRE(material != nullptr);
      return *material;
    };

    // every material finds its preview image
    for (const auto* name :
         {"tb_test/wall",
          "tb_test/wall_plain",
          "tb_test/grate",
          "tb_test/glass",
          "tb_test/bumped",
          "tb_test/dds",
          "tb_test/nonsolid",
          "tb_root"})
    {
      CAPTURE(name);
      CHECK_FALSE(material(name).previewImageMissing());
      CHECK(material(name).declFile() == "materials/tb_test.mtr");
    }

    REQUIRE(material("tb_test/dds").texture() != nullptr);
    CHECK(
      material("tb_test/dds").texture()->format() == GL_COMPRESSED_RGBA_S3TC_DXT1_EXT);
    CHECK(
      material("tb_test/grate").effectiveAlphaFunc()
      == gl::MaterialAlphaFunc{gl::MaterialAlphaFunc::Compare::GreaterEqual, 0.5f});
    CHECK(material("tb_test/grate").culling() == gl::MaterialCulling::None);
    CHECK(
      material("tb_test/glass").effectiveBlendFunc()
      == gl::MaterialBlendFunc{
        gl::MaterialBlendFunc::Enable::UseFactors, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA});
    CHECK(material("tb_test/nonsolid").surfaceParms().contains("nonsolid"));
  }

  SECTION("loadMaterialCollections with Doom 3 materials")
  {
    auto fs = fs::VirtualFileSystem{};
    auto logger = CollectingLogger{};

    const auto fixtureRoot = getFixtureRoot();

    auto taskManager = kdl::task_manager{};

    const auto testDir = fixtureRoot / "test/mdl/LoadMaterialCollections/doom3";

    // "__TB_empty.png" is the placeholder for materials without a preview image
    fs.mount("", std::make_unique<fs::DiskFileSystem>(testDir / "fallback"));
    fs.mount("", std::make_unique<fs::DiskFileSystem>(testDir));

    const auto result = loadMaterialCollections(
      fs, Doom3FixtureMaterialConfig, createResource, taskManager, logger);

    // Only materials under textures/ are shown, named without the root, in collections
    // named after their directories. The loose images are excluded by pattern or
    // replaced by the material of the same name.
    CHECK_THAT(
      result,
      MatchesMaterialCollections({
        {
          "textures",
          {
            MaterialInfo{"__TB_empty", 32, 32}, // generated for the placeholder image
          },
        },
        {
          "textures/test",
          {
            MaterialInfo{"test/alphatest", 32, 16},
            MaterialInfo{"test/alphatest_parm", 16, 32},
            MaterialInfo{"test/back_sided", 16, 32},
            MaterialInfo{"test/case_dir", 12, 4},
            MaterialInfo{"test/config_order", 16, 16},
            MaterialInfo{"test/dds_named", 20, 12},
            MaterialInfo{"test/dds_only", 20, 12},
            MaterialInfo{"test/duplicate", 32, 16},
            MaterialInfo{"test/first_stage", 48, 8},
            MaterialInfo{"test/generated_only", 32, 32},
            MaterialInfo{"test/invisible", 32, 32},
            MaterialInfo{"test/loose", 24, 8},
            MaterialInfo{"test/missing", 32, 32},
            MaterialInfo{"test/missing_editor", 16, 32},
            MaterialInfo{"test/mixed_case", 16, 32},
            MaterialInfo{"test/named_like_image", 32, 32},
            MaterialInfo{"test/nodraw", 8, 8},
            MaterialInfo{"test/opaque_binary_alpha", 8, 4},
            MaterialInfo{"test/precedence", 32, 16},
            MaterialInfo{"test/substituted", 8, 16},
            MaterialInfo{"test/table_declared", 16, 32},
            MaterialInfo{"test/table_undeclared", 32, 16},
            MaterialInfo{"test/tb_diffuse", 40, 8},
            MaterialInfo{"test/tb_editor", 16, 32},
            MaterialInfo{"test/tb_editor_shared", 24, 40},
            MaterialInfo{"test/translucent_lit", 16, 32},
            MaterialInfo{"test/two_sided", 16, 32},
            MaterialInfo{"test/unterminated", 32, 32},
          },
        },
      }));

    REQUIRE(result.is_success());
    const auto& materialCollections = result.value();
    const auto material = [&](const std::string& name) -> const gl::Material& {
      const auto* material = findMaterial(materialCollections, name);
      REQUIRE(material != nullptr);
      return *material;
    };
    const auto texture = [&](const std::string& name) -> const gl::Texture& {
      const auto* texture = material(name).texture();
      REQUIRE(texture != nullptr);
      return *texture;
    };

    SECTION("preview images")
    {
      // the editor image wins over the diffuse map
      CHECK(texture("test/precedence").width() == 32);

      // an editor image found only under _tb/ counts only if some material, here one
      // outside of the material root, uses it in a diffuse stage; otherwise the engine
      // can't load it and uses the diffuse map
      CHECK(texture("test/tb_editor").width() == 16);
      CHECK(texture("test/tb_editor_shared").width() == 24);

      // a missing editor image falls back to the diffuse map, and without an editor
      // image and a diffuse stage, the first stage's image is used
      CHECK(texture("test/missing_editor").width() == 16);
      CHECK(texture("test/first_stage").width() == 48);

      // a .tga in the script finds the .png on disk, and a diffuse map only under _tb/
      // is found
      CHECK(texture("test/substituted").width() == 8);
      CHECK(texture("test/tb_diffuse").width() == 40);

      // a .dds goes through the DDS loader
      CHECK(texture("test/dds_only").format() == GL_COMPRESSED_RGBA_S3TC_DXT1_EXT);

      // the file as named wins, then the order of the configured extensions decides
      CHECK(texture("test/dds_named").format() == GL_COMPRESSED_RGBA_S3TC_DXT1_EXT);
      CHECK(texture("test/config_order").width() == 16);
      CHECK(texture("test/config_order").format() != GL_COMPRESSED_RGBA_S3TC_DXT1_EXT);

      // neither the case nor the separators of a reference matter, and neither does the
      // case of a directory on disk
      CHECK(texture("test/mixed_case").width() == 16);
      CHECK(texture("test/case_dir").width() == 12);

      // the loose image textures/test/Loose.png and the material textures/test/loose
      // are one material
      CHECK(texture("test/loose").width() == 24);
      CHECK(findMaterial(materialCollections, "test/Loose") == nullptr);

      // the engine defaults this material for looking up an undeclared table; it keeps
      // its editor image
      CHECK(texture("test/table_undeclared").width() == 32);
      CHECK(
        material("test/table_undeclared").surfaceParms().contains("engine_defaulted"));

      // a material without stages and editor image falls back to an image of its own
      // name, but a material that names other images doesn't, and neither does one with
      // stages that show only generated images
      CHECK(texture("test/nodraw").width() == 8);
      CHECK(texture("test/named_like_image").width() == 32);
      CHECK(texture("test/generated_only").width() == 32);
      CHECK(material("test/generated_only").previewImageMissing());
    }

    SECTION("previewImageMissing")
    {
      auto missing = std::vector<std::string>{};
      for (const auto& materialCollection : materialCollections)
      {
        for (const auto& collectionMaterial : materialCollection.materials())
        {
          if (collectionMaterial.previewImageMissing())
          {
            missing.push_back(collectionMaterial.name());
          }
        }
      }

      CHECK(
        missing
        == std::vector<std::string>{
          "test/generated_only",
          "test/invisible",
          "test/missing",
          "test/named_like_image",
          "test/unterminated",
        });
    }

    SECTION("shared texture resources")
    {
      // materials that show the same image share one texture resource
      CHECK(
        &material("test/precedence").textureResource()
        == &material("test/alphatest").textureResource());
      CHECK(
        &material("test/precedence").textureResource()
        == &material("test/duplicate").textureResource());
      CHECK(
        &material("test/missing").textureResource()
        == &material("test/invisible").textureResource());
      CHECK(
        &material("test/precedence").textureResource()
        != &material("test/missing_editor").textureResource());
    }

    SECTION("render state")
    {
      // alpha tested: an explicit alpha function with the stage's threshold
      CHECK(
        material("test/alphatest").effectiveAlphaFunc()
        == gl::MaterialAlphaFunc{gl::MaterialAlphaFunc::Compare::GreaterEqual, 0.25f});

      // translucent and unlit: the stage's blend function
      CHECK(
        material("test/first_stage").effectiveBlendFunc()
        == gl::MaterialBlendFunc{
          gl::MaterialBlendFunc::Enable::UseFactors, GL_DST_COLOR, GL_ZERO});

      // translucent and lit: the image decides
      CHECK(
        material("test/translucent_lit").effectiveBlendFunc().enable
        == gl::MaterialBlendFunc::Enable::UseDefault);

      // opaque: never blended or alpha tested, even with an image with binary alpha
      CHECK(
        material("test/precedence").effectiveBlendFunc().enable
        == gl::MaterialBlendFunc::Enable::DisableBlend);
      CHECK(
        material("test/precedence").effectiveAlphaFunc()
        == gl::MaterialAlphaFunc{gl::MaterialAlphaFunc::Compare::GreaterEqual, 0.0f});
      REQUIRE(material("test/opaque_binary_alpha").texture() != nullptr);
      CHECK(
        texture("test/opaque_binary_alpha").alphaDomain()
        == img::ImageAlphaDomain::Binary);
      CHECK(
        material("test/opaque_binary_alpha").effectiveAlphaFunc()
        == gl::MaterialAlphaFunc{gl::MaterialAlphaFunc::Compare::GreaterEqual, 0.0f});
      CHECK(
        material("test/opaque_binary_alpha").effectiveBlendFunc().enable
        == gl::MaterialBlendFunc::Enable::DisableBlend);

      // an alpha test threshold that isn't a constant tests at 0.5
      CHECK(
        material("test/alphatest_parm").effectiveAlphaFunc()
        == gl::MaterialAlphaFunc{gl::MaterialAlphaFunc::Compare::GreaterEqual, 0.5f});

      // culling
      CHECK(material("test/precedence").culling() == gl::MaterialCulling::Back);
      CHECK(material("test/two_sided").culling() == gl::MaterialCulling::None);
      CHECK(material("test/back_sided").culling() == gl::MaterialCulling::Front);

      // the tag vocabulary reaches the material
      CHECK(
        material("test/invisible").surfaceParms()
        == kdl::flat_set<std::string>{"coverage_translucent", "nostages", "playerclip"});
    }

    SECTION("summary")
    {
      CHECK(
        logger.countMessagesContaining(
          "Loaded 30 materials from 3 files (2 defaulted, 1 unterminated); 28 under "
          "textures/, 5 without a preview image")
        == 1);
    }

    SECTION("from shaders parsed beforehand")
    {
      // the overload that the map calls with the shaders that it shares with the entity
      // models makes the same collections and logs the same summary
      auto indexedLogger = CollectingLogger{};
      const auto shaders = IndexedShaders{
        loadShaderFiles(fs, Doom3FixtureMaterialConfig, taskManager, indexedLogger)
        | kdl::value()};
      const auto indexedResult = loadMaterialCollections(
        fs, Doom3FixtureMaterialConfig, shaders, createResource, indexedLogger);

      CHECK_THAT(
        indexedResult,
        MatchesMaterialCollections(
          materialCollections | std::views::transform(makeMaterialCollectionInfo)
          | kdl::ranges::to<std::vector>()));

      const auto pathsAndPreviewFlags =
        [](const std::vector<gl::MaterialCollection>& collections) {
          auto result = std::vector<std::tuple<std::string, std::string, bool>>{};
          for (const auto& collection : collections)
          {
            for (const auto& material : collection.materials())
            {
              result.emplace_back(
                material.name(),
                material.relativePath().generic_string(),
                material.previewImageMissing());
            }
          }
          return result;
        };
      REQUIRE(indexedResult.is_success());
      CHECK(
        pathsAndPreviewFlags(indexedResult.value())
        == pathsAndPreviewFlags(materialCollections));

      CHECK(
        indexedLogger.countMessagesContaining(
          "Loaded 30 materials from 3 files (2 defaulted, 1 unterminated); 28 under "
          "textures/, 5 without a preview image")
        == 1);
    }

    SECTION("without implicit materials from images")
    {
      // without the patterns, the loose component images are listed
      auto materialConfig = Doom3FixtureMaterialConfig;
      materialConfig.excludes = {};
      auto nullLogger = NullLogger{};
      const auto unexcluded =
        loadMaterialCollections(
          fs, materialConfig, createResource, taskManager, nullLogger)
        | kdl::value();
      REQUIRE(findMaterial(unexcluded, "test/stage_add") != nullptr);

      // with implicit materials switched off, no image is listed, whatever the patterns
      materialConfig.implicitMaterialsFromImages = false;
      auto declLogger = CollectingLogger{};
      const auto declResult = loadMaterialCollections(
        fs, materialConfig, createResource, taskManager, declLogger);

      // exactly the materials that the scripts declare under textures/, which is what
      // the patterns left above, without the root collection that only holds the
      // placeholder image __TB_empty
      CHECK_THAT(
        declResult,
        MatchesMaterialCollections(
          materialCollections | std::views::filter([](const auto& materialCollection) {
            return materialCollection.path() != "textures";
          })
          | std::views::transform(makeMaterialCollectionInfo)
          | kdl::ranges::to<std::vector>()));

      REQUIRE(declResult.is_success());
      const auto& declCollections = declResult.value();
      CHECK(findMaterial(declCollections, "__TB_empty") == nullptr);
      CHECK(findMaterial(declCollections, "test/stage_add") == nullptr);
      CHECK(findMaterial(declCollections, "test/Loose") == nullptr);

      // the images are still found as the previews of the declared materials
      const auto* loose = findMaterial(declCollections, "test/loose");
      REQUIRE(loose != nullptr);
      REQUIRE(loose->texture() != nullptr);
      CHECK(loose->texture()->width() == 24);

      // the summary counts shaders, so it doesn't change
      CHECK(
        declLogger.countMessagesContaining(
          "Loaded 30 materials from 3 files (2 defaulted, 1 unterminated); 28 under "
          "textures/, 5 without a preview image")
        == 1);
    }
  }
}

TEST_CASE("ModelMaterialCache")
{
  // the fixture of the findIdTech4Material section above
  auto fs = fs::DiskFileSystem{getFixtureRoot() / "test/mdl/LoadIdTech4ObjModel"};
  const auto& materialConfig = Doom3BFGGameInfo.gameConfig.materialConfig;

  // two decls outside of the material root that show the same editor image, 4x2
  const auto wedgeShader = Quake3Shader{
    .shaderPath = "models/mapobjects/test/wedge",
    .editorImage = "models/mapobjects/test/wedge_ed.tga",
    .format = Quake3Shader::Format::Doom3,
    .previewImages = {"models/mapobjects/test/wedge_ed.tga"},
  };
  auto otherWedgeShader = wedgeShader;
  otherWedgeShader.shaderPath = "models/mapobjects/test/other_wedge";
  const auto shaders = std::make_shared<const IndexedShaders>(
    std::vector<Quake3Shader>{wedgeShader, otherWedgeShader});

  auto cache = ModelMaterialCache{fs, materialConfig, shaders, createResource};

  const auto find = [&](const std::filesystem::path& materialName) {
    return cache.findIdTech4Material(materialName) | kdl::value();
  };
  const auto load = [&](const std::filesystem::path& materialPath) {
    return cache.loadMaterial(materialPath) | kdl::value();
  };

  const auto checkSameMaterial = [](const gl::Material& lhs, const gl::Material& rhs) {
    CHECK(lhs.name() == rhs.name());
    CHECK(lhs.relativePath() == rhs.relativePath());
    CHECK(lhs.culling() == rhs.culling());
    CHECK(lhs.previewImageMissing() == rhs.previewImageMissing());
    CHECK(lhs.surfaceParms() == rhs.surfaceParms());
    CHECK(lhs.effectiveBlendFunc() == rhs.effectiveBlendFunc());
    CHECK(lhs.effectiveAlphaFunc() == rhs.effectiveAlphaFunc());
    REQUIRE(lhs.texture() != nullptr);
    REQUIRE(rhs.texture() != nullptr);
    CHECK(lhs.texture()->width() == rhs.texture()->width());
    CHECK(lhs.texture()->height() == rhs.texture()->height());
  };

  SECTION("findIdTech4Material")
  {
    SECTION("finds what the free function finds")
    {
      for (const auto* name : {
             "models/mapobjects/test/wedge",
             "Models/MapObjects/Test/Wedge",
             // implicit materials, of a loose image and of one under _tb/
             "textures/base_wall/lfwall27d",
             "models/mapobjects/test/bulb",
           })
      {
        CAPTURE(name);

        const auto cached = find(name);
        const auto expected =
          findIdTech4Material(fs, materialConfig, name, createResource, *shaders)
          | kdl::value();
        REQUIRE(cached);
        REQUIRE(expected);
        checkSameMaterial(*cached, *expected);
      }

      CHECK(
        (findIdTech4Material(
           fs, materialConfig, "models/mapobjects/test/nothing", createResource, *shaders)
         | kdl::value())
        == std::nullopt);
    }

    SECTION("a decl found twice shares one texture")
    {
      const auto first = find("models/mapobjects/test/wedge");
      const auto second = find("models/mapobjects/test/wedge");
      REQUIRE(first);
      REQUIRE(second);
      CHECK(&first->textureResource() == &second->textureResource());
      CHECK(cache.textureResourceCount() == 1u);
    }

    SECTION("decls that show the same image share its texture")
    {
      const auto wedge = find("models/mapobjects/test/wedge");
      const auto otherWedge = find("models/mapobjects/test/other_wedge");
      REQUIRE(wedge);
      REQUIRE(otherWedge);
      CHECK(otherWedge->relativePath() == "models/mapobjects/test/other_wedge");
      CHECK(&otherWedge->textureResource() == &wedge->textureResource());
      CHECK(cache.textureResourceCount() == 1u);
    }

    SECTION("a decl named in another case shares the texture of its canonical name")
    {
      const auto wedge = find("models/mapobjects/test/wedge");
      const auto mixedCase = find("Models/MapObjects/Test/Wedge");
      REQUIRE(wedge);
      REQUIRE(mixedCase);
      CHECK(mixedCase->relativePath() == "Models/MapObjects/Test/Wedge");
      CHECK(&mixedCase->textureResource() == &wedge->textureResource());
      CHECK(cache.textureResourceCount() == 1u);
    }

    SECTION("an implicit material found twice shares one texture")
    {
      const auto first = find("textures/base_wall/lfwall27d");
      const auto second = find("textures/base_wall/lfwall27d");
      REQUIRE(first);
      REQUIRE(second);
      CHECK(&first->textureResource() == &second->textureResource());
      CHECK(cache.textureResourceCount() == 1u);
    }

    SECTION("a name that resolves to nothing is nothing every time")
    {
      CHECK(find("models/mapobjects/test/nothing") == std::nullopt);
      CHECK(find("models/mapobjects/test/nothing") == std::nullopt);
      CHECK(cache.textureResourceCount() == 0u);
    }
  }

  SECTION("loadMaterial")
  {
    SECTION("loads what the free function loads")
    {
      for (const auto* path : {
             "models/mapobjects/test/wedge",
             // a decl, found without the extension
             "models/mapobjects/test/wedge.tga",
             // no decl: the image file at that path
             "textures/base_wall/lfwall27d.tga",
           })
      {
        CAPTURE(path);

        const auto cached = load(path);
        const auto expected =
          loadMaterial(fs, materialConfig, path, createResource, *shaders, std::nullopt)
          | kdl::value();
        checkSameMaterial(cached, expected);
      }
    }

    SECTION("a path loaded twice shares one texture")
    {
      for (const auto* path : {
             "models/mapobjects/test/wedge.tga",
             "textures/base_wall/lfwall27d.tga",
           })
      {
        CAPTURE(path);

        const auto first = load(path);
        const auto second = load(path);
        CHECK(&first.textureResource() == &second.textureResource());
      }
      CHECK(cache.textureResourceCount() == 2u);
    }

    SECTION("a decl shares its texture with the decl that findIdTech4Material finds")
    {
      const auto loaded = load("models/mapobjects/test/wedge.tga");
      const auto found = find("models/mapobjects/test/wedge");
      REQUIRE(found);
      CHECK(&loaded.textureResource() == &found->textureResource());
      CHECK(cache.textureResourceCount() == 1u);
    }
  }

  SECTION("defaultMaterial")
  {
    auto logger = CollectingLogger{};

    const auto first = cache.defaultMaterial("first", logger);
    const auto second = cache.defaultMaterial("second", logger);
    CHECK(first.name() == "first");
    CHECK(second.name() == "second");
    CHECK(&first.textureResource() == &second.textureResource());

    // textures/__TB_empty.png, decoded
    REQUIRE(first.texture() != nullptr);
    CHECK(first.texture()->width() == 32u);
    CHECK(first.texture()->buffersIfLoaded().size() == 1u);
    CHECK(logger.countMessagesContaining("Could not load default texture") == 0u);
    CHECK(cache.textureResourceCount() == 1u);
  }

  SECTION("several threads at once")
  {
    // counts the resources it makes, and takes its time, so that the threads that want
    // the same image come while it is being made
    auto madeCount = std::atomic<size_t>{0};
    const auto slowCreateResource = [&](gl::ResourceLoader<gl::Texture> resourceLoader) {
      ++madeCount;
      std::this_thread::sleep_for(std::chrono::milliseconds{10});
      return createResource(std::move(resourceLoader));
    };
    auto threadedCache =
      ModelMaterialCache{fs, materialConfig, shaders, slowCreateResource};

    const auto names = std::vector<std::filesystem::path>{
      "models/mapobjects/test/wedge",
      "models/mapobjects/test/other_wedge",
      "Models/MapObjects/Test/Wedge",
      "textures/base_wall/lfwall27d",
      "models/mapobjects/test/bulb",
      "models/mapobjects/test/nothing",
    };

    constexpr auto threadCount = size_t(8);

    // per thread, the texture resource of each name, or none
    auto resources = std::vector<std::vector<const gl::TextureResource*>>(
      threadCount, std::vector<const gl::TextureResource*>(names.size(), nullptr));
    auto waitingCount = std::atomic<size_t>{0};

    auto threads = std::vector<std::thread>{};
    for (size_t i = 0; i < threadCount; ++i)
    {
      threads.emplace_back([&, i]() {
        // start together, and each with another name
        ++waitingCount;
        while (waitingCount < threadCount)
        {
          std::this_thread::yield();
        }

        for (size_t j = 0; j < names.size(); ++j)
        {
          const auto n = (i + j) % names.size();
          if (
            const auto material =
              threadedCache.findIdTech4Material(names[n]) | kdl::value())
          {
            // the cache keeps the resource alive
            resources[i][n] = &material->textureResource();
          }
        }
      });
    }
    for (auto& thread : threads)
    {
      thread.join();
    }

    // wedge_ed.tga, lfwall27d.tga and bulb.tga
    CHECK(madeCount == 3u);
    CHECK(threadedCache.textureResourceCount() == 3u);

    const auto& expected = resources.front();
    CHECK(expected[0] != nullptr);
    CHECK(expected[1] == expected[0]);
    CHECK(expected[2] == expected[0]);
    CHECK(expected[3] != nullptr);
    CHECK(expected[3] != expected[0]);
    CHECK(expected[4] != nullptr);
    CHECK(expected[4] != expected[0]);
    CHECK(expected[4] != expected[3]);
    CHECK(expected[5] == nullptr);
    for (const auto& threadResources : resources)
    {
      CHECK(threadResources == expected);
    }
  }
}

} // namespace tb::mdl
