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

#include "lit/MaterialPreviewScene.h"
#include "lit/SinkBridgeBackend.h"
#include "sink_render_bridge.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace tb::lit
{
namespace
{

SnapshotString pushString(Snapshot& snap, const std::string_view text)
{
  const auto off = static_cast<std::uint32_t>(snap.strings.size());
  snap.strings.append(text.data(), text.size());
  return SnapshotString{off, static_cast<std::uint32_t>(text.size())};
}

void pushKeyValue(Snapshot& snap, const std::string_view k, const std::string_view v)
{
  SnapshotKeyValue kv{};
  kv.key = pushString(snap, k);
  kv.value = pushString(snap, v);
  snap.keyValues.push_back(kv);
}

} // namespace

TEST_CASE("normalizeBridgeMaterialName follows Doom 3 material prefix conventions")
{
  CHECK(normalizeBridgeMaterialName("base_wall/concrete01") == "textures/base_wall/concrete01");
  CHECK(normalizeBridgeMaterialName("textures/base_wall/concrete01") == "textures/base_wall/concrete01");
  CHECK(normalizeBridgeMaterialName("models/props/crate") == "models/props/crate");
  CHECK(normalizeBridgeMaterialName("guis/assets/white") == "guis/assets/white");
  CHECK(normalizeBridgeMaterialName("_white") == "_white");
  CHECK(normalizeBridgeMaterialName("") == "_default");
  CHECK(normalizeBridgeMaterialName("__TB_empty") == "_default");
  CHECK(normalizeBridgeMaterialName("  \\base_floor\\metal01  ") == "textures/base_floor/metal01");
}

TEST_CASE("triangulateBrushFaceForBridge reverses TB CCW winding to Doom 3 CW and computes Valve220 texel UVs")
{
  // Face at x = 128 facing -X (toward camera at x = -120).
  // TB polygon winds CCW when viewed from -X (outward normal):
  // looking from -X toward +X: left is +Y, right is -Y, up is +Z.
  // CCW from -X: (128, +64, 0) -> (128, -64, 0) -> (128, -64, 128) -> (128, +64, 128)
  std::vector<vm::vec3d> verts = {
    {128.0, 64.0, 0.0},
    {128.0, -64.0, 0.0},
    {128.0, -64.0, 128.0},
    {128.0, 64.0, 128.0},
  };

  SnapshotFace face{};
  face.polygon = SnapshotRange{0u, 4u};
  face.plane = vm::plane3d{-128.0, vm::vec3d{-1.0, 0.0, 0.0}};
  face.uAxis = vm::vec3f{0.0f, 1.0f, 0.0f};
  face.vAxis = vm::vec3f{0.0f, 0.0f, 1.0f};
  face.offset = vm::vec2f{16.0f, 8.0f};
  face.scale = vm::vec2f{2.0f, 4.0f};

  std::vector<srb_vertex_t> outVerts;
  std::vector<std::uint32_t> outIndices;
  triangulateBrushFaceForBridge(face, verts, outVerts, outIndices);

  REQUIRE(outVerts.size() == 4u);
  REQUIRE(outIndices.size() == 6u);

  // Verify CW winding when viewed from normal (-1, 0, 0):
  // (v1 - v0) x (v2 - v0) should point OPPOSITE to the outward normal (i.e. +X in Doom 3 CW)
  const auto& v0 = outVerts[outIndices[0]];
  const auto& v1 = outVerts[outIndices[1]];
  const auto& v2 = outVerts[outIndices[2]];
  const vm::vec3f e1{v1.pos[0] - v0.pos[0], v1.pos[1] - v0.pos[1], v1.pos[2] - v0.pos[2]};
  const vm::vec3f e2{v2.pos[0] - v0.pos[0], v2.pos[1] - v0.pos[1], v2.pos[2] - v0.pos[2]};
  const vm::vec3f cross{
    e1.y() * e2.z() - e1.z() * e2.y(),
    e1.z() * e2.x() - e1.x() * e2.z(),
    e1.x() * e2.y() - e1.y() * e2.x()};
  CHECK(cross.x() > 0.0f);

  // Verify Valve220 texel UV formula on first reversed vertex (128, +64, 128)
  CHECK(outVerts[0].uv[0] == Catch::Approx(64.0f / 2.0f + 16.0f).margin(1e-4f));
  CHECK(outVerts[0].uv[1] == Catch::Approx(128.0f / 4.0f + 8.0f).margin(1e-4f));
}

TEST_CASE("subdividePatchForBridge subdivides a 3x3 Bezier patch cleanly")
{
  SnapshotPatch patch{};
  patch.rows = 3;
  patch.columns = 3;
  patch.controlPoints = SnapshotRange{0u, 9u};
  patch.explicitSubdivisions = true;
  patch.horizontalSubdivisions = 2;
  patch.verticalSubdivisions = 2;

  std::vector<vm::vec<double, 5>> cps;
  for (int r = 0; r < 3; ++r)
  {
    for (int c = 0; c < 3; ++c)
    {
      cps.push_back(vm::vec<double, 5>{
        c * 64.0, r * 64.0, (r == 1 && c == 1) ? 32.0 : 0.0, c * 0.5, r * 0.5});
    }
  }

  std::vector<srb_vertex_t> outVerts;
  std::vector<std::uint32_t> outIndices;
  std::string err;
  REQUIRE(subdividePatchForBridge(patch, cps, outVerts, outIndices, &err));
  CHECK(err.empty());
  CHECK(outVerts.size() >= 9u);
  CHECK(outIndices.size() >= 24u);
  CHECK((outIndices.size() % 3u) == 0u);
}

TEST_CASE("hasSinkBridgeHooks and discoverSinkBridgeInFolder probe binaries without spawning")
{
  const auto tempRoot =
    std::filesystem::temp_directory_path() / "tb_srb_discovery_unit_test";
  std::error_code ec;
  std::filesystem::remove_all(tempRoot, ec);
  std::filesystem::create_directories(tempRoot, ec);

  const auto writeFile = [](const std::filesystem::path& p, const std::string_view bytes) {
    std::ofstream ofs{p, std::ios::binary};
    ofs.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  };

  const std::string fakeHookedBinary =
    std::string("MZ\0\0padding", 11)
    + std::string("SINK_RENDER_BRIDGE_CAPS_V1\0api=1;wire=1;cli=--render-bridge\0", 60);
  const std::string fakeOldBinary = "MZ\0\0vanilla doom3 bfg without hooks";

  SECTION("NoGamePath when empty or non-existent")
  {
    CHECK(discoverSinkBridgeInFolder({}).status == SinkBridgeDiscoveryStatus::NoGamePath);
    CHECK(
      discoverSinkBridgeInFolder(tempRoot / "missing_dir").status
      == SinkBridgeDiscoveryStatus::NoGamePath);
  }

  SECTION("NotFound when folder has no engine binary")
  {
    const auto dir = tempRoot / "empty_game";
    std::filesystem::create_directories(dir, ec);
    CHECK(discoverSinkBridgeInFolder(dir).status == SinkBridgeDiscoveryStatus::NotFound);
  }

  SECTION("FoundWithoutHooks when folder has old RBDoom3BFG.exe without marker")
  {
    const auto dir = tempRoot / "old_game";
    std::filesystem::create_directories(dir, ec);
    const auto oldExe = dir / "RBDoom3BFG.exe";
    writeFile(oldExe, fakeOldBinary);
    CHECK_FALSE(hasSinkBridgeHooks(oldExe));

    const auto res = discoverSinkBridgeInFolder(dir);
    CHECK(res.status == SinkBridgeDiscoveryStatus::FoundWithoutHooks);
    CHECK(res.exePath.filename() == "RBDoom3BFG.exe");

    // srb_create must reject unhooked exe immediately and preserve human-readable error
    srb_init_desc_t desc{};
    desc.api_version = SRB_API_VERSION;
    const auto oldExeStr = oldExe.string();
    desc.engine_exe_path = oldExeStr.c_str();
    srb_context_t* ctx = nullptr;
    CHECK(srb_create(&desc, &ctx) == SRB_ERR_UNSUPPORTED_ENGINE);
    CHECK(ctx == nullptr);
    const std::string err = srb_get_last_error(nullptr);
    CHECK(err.find("SINK_RENDER_BRIDGE_CAPS_V1") != std::string::npos);
  }

  SECTION("Found via direct Sink.exe even if old RBDoom3BFG.exe also exists")
  {
    const auto dir = tempRoot / "mixed_game";
    std::filesystem::create_directories(dir, ec);
    writeFile(dir / "RBDoom3BFG.exe", fakeOldBinary);
    writeFile(dir / "Sink.exe", fakeHookedBinary);
    CHECK(hasSinkBridgeHooks(dir / "Sink.exe"));

    const auto res = discoverSinkBridgeInFolder(dir);
    CHECK(res.status == SinkBridgeDiscoveryStatus::Found);
    CHECK(res.exePath.filename() == "Sink.exe");
  }

  SECTION("Found via sink_render_bridge.json relative manifest redirect")
  {
    const auto dir = tempRoot / "manifest_game";
    const auto buildDir = tempRoot / "out_build";
    std::filesystem::create_directories(dir, ec);
    std::filesystem::create_directories(buildDir, ec);
    writeFile(dir / "RBDoom3BFG.exe", fakeOldBinary);
    writeFile(buildDir / "RBDoom3BFG.exe", fakeHookedBinary);
    writeFile(
      dir / "sink_render_bridge.json",
      "{\"schema\": 1, \"exe\": \"../out_build/RBDoom3BFG.exe\"}\n");

    const auto res = discoverSinkBridgeInFolder(dir);
    CHECK(res.status == SinkBridgeDiscoveryStatus::Found);
    CHECK(std::filesystem::equivalent(res.exePath, buildDir / "RBDoom3BFG.exe"));
  }

  std::filesystem::remove_all(tempRoot, ec);
}

TEST_CASE("buildMaterialPreviewMesh produces valid CW Doom 3 geometry for all 4 shapes")
{
  const std::array<MaterialPreviewGeometryKind, 4> kinds = {
    MaterialPreviewGeometryKind::Sphere,
    MaterialPreviewGeometryKind::RoundedCube,
    MaterialPreviewGeometryKind::Cylinder,
    MaterialPreviewGeometryKind::FlatQuad,
  };

  auto dot3 = [](const vm::vec3f& a, const vm::vec3f& b) {
    return a.x() * b.x() + a.y() * b.y() + a.z() * b.z();
  };
  auto cross3 = [](const vm::vec3f& a, const vm::vec3f& b) {
    return vm::vec3f{
      a.y() * b.z() - a.z() * b.y(),
      a.z() * b.x() - a.x() * b.z(),
      a.x() * b.y() - a.y() * b.x()};
  };

  for (const auto kind : kinds)
  {
    const auto surfs1 = buildMaterialPreviewMesh(kind, "textures/test_mat", 1.0f);
    REQUIRE(surfs1.size() == 1u);
    const auto& s1 = surfs1[0];
    REQUIRE(s1.materialName == "textures/test_mat");
    REQUIRE_FALSE(s1.vertices.empty());
    REQUIRE_FALSE(s1.indices.empty());
    REQUIRE((s1.indices.size() % 3u) == 0u);
    REQUIRE(s1.hasNormal);
    REQUIRE(s1.hasTangent);
    REQUIRE_FALSE(s1.texelUv);

    float maxU1 = 0.0f;
    float maxV1 = 0.0f;
    for (const auto& v : s1.vertices)
    {
      CHECK(std::isfinite(v.pos.x()));
      CHECK(std::isfinite(v.pos.y()));
      CHECK(std::isfinite(v.pos.z()));
      CHECK(std::isfinite(v.uv.x()));
      CHECK(std::isfinite(v.uv.y()));
      maxU1 = std::max(maxU1, v.uv.x());
      maxV1 = std::max(maxV1, v.uv.y());

      const float nLen = std::sqrt(dot3(v.normal, v.normal));
      CHECK(std::isfinite(nLen));
      CHECK(nLen == Catch::Approx(1.0f).margin(1e-3f));

      const vm::vec3f t3{v.tangent.x(), v.tangent.y(), v.tangent.z()};
      const float tLen = std::sqrt(dot3(t3, t3));
      CHECK(std::isfinite(tLen));
      CHECK(tLen == Catch::Approx(1.0f).margin(1e-3f));
      CHECK(std::abs(v.tangent.w()) == Catch::Approx(1.0f).margin(1e-4f));
    }

    std::size_t nonDegenTris = 0;
    for (std::size_t i = 0; i < s1.indices.size(); i += 3u)
    {
      const std::uint32_t i0 = s1.indices[i + 0u];
      const std::uint32_t i1 = s1.indices[i + 1u];
      const std::uint32_t i2 = s1.indices[i + 2u];
      REQUIRE(i0 < s1.vertices.size());
      REQUIRE(i1 < s1.vertices.size());
      REQUIRE(i2 < s1.vertices.size());

      const auto& v0 = s1.vertices[i0];
      const auto& v1 = s1.vertices[i1];
      const auto& v2 = s1.vertices[i2];
      const vm::vec3f c = cross3(v1.pos - v0.pos, v2.pos - v0.pos);
      if (dot3(c, c) > 1e-10f)
      {
        ++nonDegenTris;
        const vm::vec3f avgN = v0.normal + v1.normal + v2.normal;
        // Doom 3 CW front-face winding: cross(v1 - v0, v2 - v0) points opposite to outward normal
        CHECK(dot3(c, avgN) < 0.0f);
      }
    }
    CHECK(nonDegenTris > 0u);

    // UV scale 2.0f must double max U and max V range
    const auto surfs2 = buildMaterialPreviewMesh(kind, "textures/test_mat", 2.0f);
    REQUIRE(surfs2.size() == 1u);
    float maxU2 = 0.0f;
    float maxV2 = 0.0f;
    for (const auto& v : surfs2[0].vertices)
    {
      maxU2 = std::max(maxU2, v.uv.x());
      maxV2 = std::max(maxV2, v.uv.y());
    }
    CHECK(maxU2 == Catch::Approx(maxU1 * 2.0f).margin(1e-3f));
    CHECK(maxV2 == Catch::Approx(maxV1 * 2.0f).margin(1e-3f));
  }
}

TEST_CASE("buildMaterialStudioSnapshot builds valid light rigs across all 4 presets")
{
  const std::array<StudioLightPreset, 4> presets = {
    StudioLightPreset::ThreePoint,
    StudioLightPreset::Sunlight,
    StudioLightPreset::Softbox,
    StudioLightPreset::DarkEmissive,
  };

  for (const auto preset : presets)
  {
    StudioLightRigParams params{};
    params.preset = preset;
    params.azimuthDeg = 35.0f;
    params.elevationDeg = 10.0f;
    params.intensity = 1.25f;

    const auto specs = buildStudioLightSpecs(params);
    REQUIRE(specs.size() == 3u);

    // Verify azimuth/elevation rotation preserves distance from origin
    StudioLightRigParams baseParams{};
    baseParams.preset = preset;
    const auto baseSpecs = buildStudioLightSpecs(baseParams);
    REQUIRE(baseSpecs.size() == 3u);
    for (std::size_t i = 0; i < 3u; ++i)
    {
      const float d0 = std::sqrt(
        baseSpecs[i].position.x() * baseSpecs[i].position.x()
        + baseSpecs[i].position.y() * baseSpecs[i].position.y()
        + baseSpecs[i].position.z() * baseSpecs[i].position.z());
      const float d1 = std::sqrt(
        specs[i].position.x() * specs[i].position.x()
        + specs[i].position.y() * specs[i].position.y()
        + specs[i].position.z() * specs[i].position.z());
      CHECK(d1 == Catch::Approx(d0).margin(1e-2f));
      CHECK(specs[i].color.x() == Catch::Approx(baseSpecs[i].color.x() * 1.25f).margin(1e-4f));
    }

    const auto initSnap = buildMaterialStudioSnapshot(1u, 1u, true, params);
    REQUIRE(initSnap != nullptr);
    CHECK(initSnap->generation == 1u);
    CHECK(initSnap->sequence == 1u);
    REQUIRE(initSnap->entities.size() == 4u);
    CHECK(initSnap->entities[0].id == 1u);
    CHECK(initSnap->string(initSnap->entities[0].classname) == "worldspawn");
    REQUIRE(initSnap->nodes.size() == 3u);

    for (std::size_t i = 0; i < 3u; ++i)
    {
      const auto& ent = initSnap->entities[i + 1u];
      const auto& node = initSnap->nodes[i];
      CHECK(ent.id == 10u + i);
      CHECK(initSnap->string(ent.classname) == "light");
      CHECK(node.id == 10u + i);
      CHECK(node.kind == SnapshotNodeKind::Light);

      std::string noShadowsVal;
      for (std::uint32_t ki = 0; ki < ent.keys.count; ++ki)
      {
        const auto& kv = initSnap->keyValues[ent.keys.first + ki];
        if (initSnap->string(kv.key) == "noshadows")
        {
          noShadowsVal = std::string{initSnap->string(kv.value)};
        }
      }
      CHECK(noShadowsVal == (i == 0u ? "0" : "1"));
    }

    const auto deltaSnap = buildMaterialStudioSnapshot(1u, 2u, false, params);
    REQUIRE(deltaSnap != nullptr);
    CHECK(deltaSnap->entities.size() == 3u);
    CHECK(deltaSnap->nodes.size() == 3u);
  }
}

TEST_CASE("buildOrbitCamera produces an orthonormal camera basis pointing at the origin")
{
  auto dot3 = [](const vm::vec3f& a, const vm::vec3f& b) {
    return a.x() * b.x() + a.y() * b.y() + a.z() * b.z();
  };

  const std::array<std::pair<float, float>, 4> angles = {{
    {0.0f, 0.0f},
    {45.0f, 25.0f},
    {-130.0f, -35.0f},
    {180.0f, 75.0f},
  }};

  for (const auto& [yaw, pitch] : angles)
  {
    const LitCamera cam = buildOrbitCamera(yaw, pitch, 180.0f, 50.0f, 640u, 480u);
    const float dist = std::sqrt(dot3(cam.position, cam.position));
    CHECK(dist == Catch::Approx(180.0f).margin(1e-3f));
    CHECK(std::sqrt(dot3(cam.direction, cam.direction)) == Catch::Approx(1.0f).margin(1e-4f));
    CHECK(std::sqrt(dot3(cam.right, cam.right)) == Catch::Approx(1.0f).margin(1e-4f));
    CHECK(std::sqrt(dot3(cam.up, cam.up)) == Catch::Approx(1.0f).margin(1e-4f));
    CHECK(dot3(cam.direction, cam.right) == Catch::Approx(0.0f).margin(1e-4f));
    CHECK(dot3(cam.direction, cam.up) == Catch::Approx(0.0f).margin(1e-4f));
    CHECK(dot3(cam.right, cam.up) == Catch::Approx(0.0f).margin(1e-4f));

    // Camera direction must point directly from position toward origin
    const vm::vec3f toOrigin = -cam.position * (1.0f / dist);
    CHECK(dot3(cam.direction, toOrigin) == Catch::Approx(1.0f).margin(1e-4f));
    CHECK(cam.zoomedFovDeg == Catch::Approx(50.0f));
    CHECK(cam.nearPlane == Catch::Approx(1.0f));
    CHECK(cam.farPlane == Catch::Approx(4096.0f));
    CHECK(cam.viewportWidthPx == 640u);
    CHECK(cam.viewportHeightPx == 480u);
  }
}

TEST_CASE("SinkBridgeBackend live E2E renders lit Snapshot, material override, and fx_volume")
{
  const char* engineExe = std::getenv("SRB_TEST_ENGINE_EXE");
  const char* basepath = std::getenv("SRB_TEST_BASEPATH");
  if (!engineExe || !*engineExe || !basepath || !*basepath)
  {
    SUCCEED("Skipped live Sink Render Bridge E2E (set SRB_TEST_ENGINE_EXE and SRB_TEST_BASEPATH)");
    return;
  }

  const char* extraArgs = std::getenv("SRB_TEST_EXTRA_ARGS");

  SinkBridgeConfig cfg{};
  cfg.engineExePath = engineExe;
  cfg.basepath = basepath;
  cfg.extraArgs = extraArgs ? std::string{extraArgs} : std::string{};
  cfg.initialWidth = 320;
  cfg.initialHeight = 180;
  cfg.timeoutMs = 60000;

  SinkBridgeBackend backend{cfg};

  std::atomic<int> frameCount{0};
  backend.setFrameReadyCallback([&]() { frameCount.fetch_add(1, std::memory_order_relaxed); });

  LitCamera cam{};
  cam.position = vm::vec3f{-120.0f, 0.0f, 48.0f};
  cam.direction = vm::vec3f{1.0f, 0.0f, 0.0f};
  cam.right = vm::vec3f{0.0f, -1.0f, 0.0f};
  cam.up = vm::vec3f{0.0f, 0.0f, 1.0f};
  cam.zoomedFovDeg = 90.0f;
  cam.nearPlane = 1.0f;
  cam.farPlane = 8000.0f;
  cam.viewportWidthPx = 320;
  cam.viewportHeightPx = 180;
  backend.setCamera(cam);
  backend.setFxPlaying(false);

  REQUIRE(backend.start());

  // Wait for connection
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{45};
  while (std::chrono::steady_clock::now() < deadline)
  {
    const auto st = backend.status();
    if (st.connected)
    {
      break;
    }
    REQUIRE(st.lastError.empty());
    std::this_thread::sleep_for(std::chrono::milliseconds{50});
  }
  REQUIRE(backend.status().connected);

  // Build Snapshot with worldspawn + wall brush at x=128 + bright light + fx_volume
  auto snap = std::make_shared<Snapshot>();
  snap->generation = 1;
  snap->sequence = 1;

  // Entity 1: worldspawn
  {
    SnapshotEntity ws{};
    ws.id = 1;
    ws.classname = pushString(*snap, "worldspawn");
    ws.keys.first = static_cast<std::uint32_t>(snap->keyValues.size());
    pushKeyValue(*snap, "classname", "worldspawn");
    ws.keys.count = 1;
    snap->entities.push_back(ws);
  }

  // Brush 2 on worldspawn: back wall at x=128 facing -X (TB CCW winding)
  {
    SnapshotNode bn{};
    bn.id = 2;
    bn.entity = 1;
    bn.kind = SnapshotNodeKind::Brush;
    bn.visible = true;
    bn.elements.first = static_cast<std::uint32_t>(snap->faces.size());

    SnapshotFace f{};
    f.polygon.first = static_cast<std::uint32_t>(snap->vertices.size());
    snap->vertices.push_back({128.0, 256.0, 0.0});
    snap->vertices.push_back({128.0, -256.0, 0.0});
    snap->vertices.push_back({128.0, -256.0, 256.0});
    snap->vertices.push_back({128.0, 256.0, 256.0});
    f.polygon.count = 4;
    f.plane = vm::plane3d{-128.0, vm::vec3d{-1.0, 0.0, 0.0}};
    f.material = pushString(*snap, "srb_bridge_test");
    f.uAxis = vm::vec3f{0.0f, 1.0f, 0.0f};
    f.vAxis = vm::vec3f{0.0f, 0.0f, 1.0f};
    f.scale = vm::vec2f{1.0f, 1.0f};
    snap->faces.push_back(f);

    bn.elements.count = 1;
    snap->nodes.push_back(bn);
  }

  // Entity 3: bright point light in front of wall
  {
    SnapshotEntity le{};
    le.id = 3;
    le.classname = pushString(*snap, "light");
    le.keys.first = static_cast<std::uint32_t>(snap->keyValues.size());
    pushKeyValue(*snap, "classname", "light");
    pushKeyValue(*snap, "origin", "0 0 96");
    pushKeyValue(*snap, "light_radius", "400 400 400");
    pushKeyValue(*snap, "_color", "1 1 1");
    le.keys.count = 4;
    snap->entities.push_back(le);

    SnapshotNode ln{};
    ln.id = 3;
    ln.entity = 3;
    ln.kind = SnapshotNodeKind::Light;
    ln.visible = true;
    snap->nodes.push_back(ln);
  }

  // Entity 4: fx_volume with a brush defining its AABB
  {
    SnapshotEntity fe{};
    fe.id = 4;
    fe.classname = pushString(*snap, "fx_volume");
    fe.keys.first = static_cast<std::uint32_t>(snap->keyValues.size());
    pushKeyValue(*snap, "classname", "fx_volume");
    pushKeyValue(*snap, "opacity", "0.5");
    pushKeyValue(*snap, "color", "0.2 0.8 1.0");
    fe.keys.count = 3;
    snap->entities.push_back(fe);

    SnapshotNode fb{};
    fb.id = 5;
    fb.entity = 4;
    fb.kind = SnapshotNodeKind::Brush;
    fb.visible = true;
    fb.elements.first = static_cast<std::uint32_t>(snap->faces.size());
    SnapshotFace ff{};
    ff.polygon.first = static_cast<std::uint32_t>(snap->vertices.size());
    snap->vertices.push_back({64.0, 128.0, 16.0});
    snap->vertices.push_back({96.0, 192.0, 80.0});
    snap->vertices.push_back({96.0, 128.0, 80.0});
    ff.polygon.count = 3;
    ff.plane = vm::plane3d{-64.0, vm::vec3d{-1.0, 0.0, 0.0}};
    ff.material = pushString(*snap, "common/nodraw");
    snap->faces.push_back(ff);
    fb.elements.count = 1;
    snap->nodes.push_back(fb);
  }

  // Register opaque lit material before offering the Snapshot
  backend.overrideDeclText(
    SRB_DECL_MATERIAL,
    "textures/srb_bridge_test",
    std::string{"{\n  diffusemap _white\n}\n"});

  const int beforeSnapFrames = frameCount.load();
  REQUIRE(backend.offerSnapshot(snap));

  // Wait for rendered frame after snapshot
  const auto renderDeadline = std::chrono::steady_clock::now() + std::chrono::seconds{15};
  bool gotLitFrame = false;
  float centerDepth = 0.0f;
  double avgLuma = 0.0;
  while (std::chrono::steady_clock::now() < renderDeadline)
  {
    if (frameCount.load() > beforeSnapFrames)
    {
      backend.withLatestFrame([&](const LitFrameView& f) {
        if (f.width == 320 && f.height == 180 && f.colorRgba && f.depthR32F)
        {
          double sum = 0.0;
          for (std::uint32_t y = 0; y < f.height; ++y)
          {
            const auto* row = f.colorRgba + static_cast<std::size_t>(y) * f.colorPitch;
            for (std::uint32_t x = 0; x < f.width; ++x)
            {
              sum += (row[x * 4 + 0] + row[x * 4 + 1] + row[x * 4 + 2]) / 3.0;
            }
          }
          avgLuma = sum / static_cast<double>(f.width * f.height);
          centerDepth = f.depthR32F[(f.height / 2) * f.width + (f.width / 2)];
          if (avgLuma > 5.0 && centerDepth > 0.001f)
          {
            gotLitFrame = true;
          }
        }
      });
      if (gotLitFrame)
      {
        break;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{30});
  }

  CHECK(gotLitFrame);
  CHECK(avgLuma > 10.0);
  // Wall is at x=128, camera at x=-120 => dEye = 248, zNear = 1 => dSink ~= 1/248 = 0.004032
  CHECK(centerDepth == Catch::Approx(1.0f / 248.0f).margin(0.001f));

  // Live .mtr override to green
  const int beforeOverride = frameCount.load();
  backend.overrideDeclText(
    SRB_DECL_MATERIAL,
    "textures/srb_bridge_test",
    std::string{
      "{\n"
      "  {\n"
      "    blend diffusemap\n"
      "    map _white\n"
      "    red 0.1\n"
      "    green 1.0\n"
      "    blue 0.1\n"
      "  }\n"
      "}\n"});

  bool sawGreen = false;
  const auto ovDeadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
  while (std::chrono::steady_clock::now() < ovDeadline)
  {
    if (frameCount.load() > beforeOverride)
    {
      backend.withLatestFrame([&](const LitFrameView& f) {
        if (f.colorRgba && f.width > 0 && f.height > 0)
        {
          const auto* px = f.colorRgba + (f.height / 2) * f.colorPitch + (f.width / 2) * 4;
          if (px[1] > px[0] + 30 && px[1] > px[2] + 30)
          {
            sawGreen = true;
          }
        }
      });
      if (sawGreen)
      {
        break;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{30});
  }
  CHECK(sawGreen);

  // Verify entityDef + modelDef + MD5 bind-pose skinning + static .lwo model + DECL_FX live rendering
  backend.overrideDeclText(
    SRB_DECL_FX,
    "fx/srb_test_fx",
    std::string{
      "fx fx/srb_test_fx {\n"
      "  {\n"
      "    delay 0\n"
      "    duration 10\n"
      "    restart 1\n"
      "    light \"lights/defaultPointLight\", 1.0, 0.7, 0.2, 160\n"
      "  }\n"
      "}\n"});

  auto snap2 = std::make_shared<Snapshot>();
  snap2->generation = 1;
  snap2->sequence = 2;

  // Entity 10: MD5 monster directly in front of camera (NO explicit "model" key — resolved from entityDef + modelDef)
  {
    SnapshotEntity imp{};
    imp.id = 10;
    imp.classname = pushString(*snap2, "monster_demon_imp");
    imp.keys.first = static_cast<std::uint32_t>(snap2->keyValues.size());
    pushKeyValue(*snap2, "classname", "monster_demon_imp");
    pushKeyValue(*snap2, "name", "srb_test_imp");
    pushKeyValue(*snap2, "origin", "0 0 0");
    pushKeyValue(*snap2, "angle", "180");
    imp.keys.count = 4;
    snap2->entities.push_back(imp);

    SnapshotNode in{};
    in.id = 10;
    in.entity = 10;
    in.kind = SnapshotNodeKind::PointEntity;
    in.visible = true;
    snap2->nodes.push_back(in);
  }

  // Entity 11: Static .lwo pickup (NO explicit "model" key — resolved from entityDef)
  {
    SnapshotEntity ammo{};
    ammo.id = 11;
    ammo.classname = pushString(*snap2, "ammo_cells_large");
    ammo.keys.first = static_cast<std::uint32_t>(snap2->keyValues.size());
    pushKeyValue(*snap2, "classname", "ammo_cells_large");
    pushKeyValue(*snap2, "name", "srb_test_ammo");
    pushKeyValue(*snap2, "origin", "24 -40 0");
    ammo.keys.count = 3;
    snap2->entities.push_back(ammo);

    SnapshotNode an{};
    an.id = 11;
    an.entity = 11;
    an.kind = SnapshotNodeKind::PointEntity;
    an.visible = true;
    snap2->nodes.push_back(an);
  }

  // Entity 12: func_fx driven by overridden DECL_FX
  {
    SnapshotEntity fxEnt{};
    fxEnt.id = 12;
    fxEnt.classname = pushString(*snap2, "func_fx");
    fxEnt.keys.first = static_cast<std::uint32_t>(snap2->keyValues.size());
    pushKeyValue(*snap2, "classname", "func_fx");
    pushKeyValue(*snap2, "name", "srb_test_fx_ent");
    pushKeyValue(*snap2, "origin", "-16 40 48");
    pushKeyValue(*snap2, "fx", "fx/srb_test_fx");
    fxEnt.keys.count = 4;
    snap2->entities.push_back(fxEnt);

    SnapshotNode fn{};
    fn.id = 12;
    fn.entity = 12;
    fn.kind = SnapshotNodeKind::PointEntity;
    fn.visible = true;
    snap2->nodes.push_back(fn);
  }

  backend.setFxPlaying(true);
  const int beforeEntities = frameCount.load();
  REQUIRE(backend.offerSnapshot(snap2));

  bool sawCloserImp = false;
  float impCenterDepth = 0.0f;
  std::uint32_t impNumDraws = 0;
  const auto entDeadline = std::chrono::steady_clock::now() + std::chrono::seconds{15};
  while (std::chrono::steady_clock::now() < entDeadline)
  {
    if (frameCount.load() > beforeEntities)
    {
      backend.withLatestFrame([&](const LitFrameView& f) {
        if (f.width == 320 && f.height == 180 && f.colorRgba && f.depthR32F)
        {
          // Sample a small central cross around (width/2, height/2) for the imp torso at x=0, z=48
          float maxDepth = 0.0f;
          const std::uint32_t cx = f.width / 2;
          const std::uint32_t cy = f.height / 2;
          for (std::uint32_t dy = 0; dy <= 16; dy += 2)
          {
            for (std::uint32_t dx = 0; dx <= 16; dx += 2)
            {
              const float d = f.depthR32F[(cy - 8 + dy) * f.width + (cx - 8 + dx)];
              if (d > maxDepth)
              {
                maxDepth = d;
              }
            }
          }
          impCenterDepth = maxDepth;
          impNumDraws = f.numDraws;
          if (maxDepth > (1.0f / 180.0f) && f.numDraws > 0)
          {
            sawCloserImp = true;
          }
        }
      });
      if (sawCloserImp)
      {
        break;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{30});
  }
  INFO("impCenterDepth=" << impCenterDepth << " impNumDraws=" << impNumDraws);
  CHECK(sawCloserImp);

  // Regression 1: Idle identical setCamera() spam with fxPlaying == false must not cause a render storm
  backend.setFxPlaying(false);
  std::this_thread::sleep_for(std::chrono::milliseconds{150});
  const int idleStartFrames = frameCount.load();
  for (int i = 0; i < 20; ++i)
  {
    backend.setCamera(cam);
    std::this_thread::sleep_for(std::chrono::milliseconds{15});
  }
  const int idleDeltaFrames = frameCount.load() - idleStartFrames;
  INFO("idleDeltaFrames=" << idleDeltaFrames);
  CHECK(idleDeltaFrames <= 1);

  // Regression 2: Debounced burst resize under fxPlaying == false must wake cleanly and settle without disconnecting
  {
    backend.setViewportSize(400, 220);
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
    backend.setViewportSize(512, 384);
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
    backend.setViewportSize(480, 270);

    bool saw480 = false;
    const auto resizeDeadline1 = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    while (std::chrono::steady_clock::now() < resizeDeadline1)
    {
      backend.withLatestFrame([&](const LitFrameView& f) {
        if (f.width == 480 && f.height == 270 && f.colorRgba && f.numDraws > 0)
        {
          saw480 = true;
        }
      });
      if (saw480)
      {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds{30});
    }
    CHECK(saw480);
    CHECK(backend.status().connected);
    CHECK(backend.status().lastError.empty());

    // Burst back to 320x180
    backend.setViewportSize(640, 480);
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
    backend.setViewportSize(320, 180);

    bool saw320 = false;
    const auto resizeDeadline2 = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    while (std::chrono::steady_clock::now() < resizeDeadline2)
    {
      backend.withLatestFrame([&](const LitFrameView& f) {
        if (f.width == 320 && f.height == 180 && f.colorRgba && f.numDraws > 0)
        {
          saw320 = true;
        }
      });
      if (saw320)
      {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds{30});
    }
    CHECK(saw320);
    CHECK(backend.status().connected);
    CHECK(backend.status().lastError.empty());
  }

  // Regression 3 & 4: def_head entity (monster_zombie_maint_bald), rotated+scaled entity,
  // fx_volume with an origin brush away from (0,0,0), and reloadAllImages(true) safety.
  {
    auto snap3 = std::make_shared<Snapshot>();
    snap3->generation = 1;
    snap3->sequence = 3;

    // Worldspawn + back wall at x=128 + light
    {
      SnapshotEntity ws{};
      ws.id = 1;
      ws.classname = pushString(*snap3, "worldspawn");
      ws.keys.first = static_cast<std::uint32_t>(snap3->keyValues.size());
      pushKeyValue(*snap3, "classname", "worldspawn");
      ws.keys.count = 1;
      snap3->entities.push_back(ws);

      SnapshotNode bn{};
      bn.id = 2;
      bn.entity = 1;
      bn.kind = SnapshotNodeKind::Brush;
      bn.visible = true;
      bn.elements.first = static_cast<std::uint32_t>(snap3->faces.size());
      SnapshotFace f{};
      f.polygon.first = static_cast<std::uint32_t>(snap3->vertices.size());
      snap3->vertices.push_back({128.0, 256.0, 0.0});
      snap3->vertices.push_back({128.0, -256.0, 0.0});
      snap3->vertices.push_back({128.0, -256.0, 256.0});
      snap3->vertices.push_back({128.0, 256.0, 256.0});
      f.polygon.count = 4;
      f.plane = vm::plane3d{-128.0, vm::vec3d{-1.0, 0.0, 0.0}};
      f.material = pushString(*snap3, "srb_bridge_test");
      f.uAxis = vm::vec3f{0.0f, 1.0f, 0.0f};
      f.vAxis = vm::vec3f{0.0f, 0.0f, 1.0f};
      f.scale = vm::vec2f{1.0f, 1.0f};
      snap3->faces.push_back(f);
      bn.elements.count = 1;
      snap3->nodes.push_back(bn);

      SnapshotEntity le{};
      le.id = 3;
      le.classname = pushString(*snap3, "light");
      le.keys.first = static_cast<std::uint32_t>(snap3->keyValues.size());
      pushKeyValue(*snap3, "classname", "light");
      pushKeyValue(*snap3, "origin", "0 0 96");
      pushKeyValue(*snap3, "light_radius", "400 400 400");
      pushKeyValue(*snap3, "_color", "1 1 1");
      le.keys.count = 4;
      snap3->entities.push_back(le);

      SnapshotNode ln{};
      ln.id = 3;
      ln.entity = 3;
      ln.kind = SnapshotNodeKind::Light;
      ln.visible = true;
      snap3->nodes.push_back(ln);
    }

    // Entity 20: monster_zombie_maint_bald (has def_head = head_bloodybald on Shoulders)
    {
      SnapshotEntity zombie{};
      zombie.id = 20;
      zombie.classname = pushString(*snap3, "monster_zombie_maint_bald");
      zombie.keys.first = static_cast<std::uint32_t>(snap3->keyValues.size());
      pushKeyValue(*snap3, "classname", "monster_zombie_maint_bald");
      pushKeyValue(*snap3, "name", "srb_test_zombie");
      pushKeyValue(*snap3, "origin", "0 0 0");
      pushKeyValue(*snap3, "angle", "180");
      zombie.keys.count = 4;
      snap3->entities.push_back(zombie);

      SnapshotNode zn{};
      zn.id = 20;
      zn.entity = 20;
      zn.kind = SnapshotNodeKind::PointEntity;
      zn.visible = true;
      snap3->nodes.push_back(zn);
    }

    // Entity 21: Rotated + scaled entity (angles + modelscale)
    {
      SnapshotEntity scaled{};
      scaled.id = 21;
      scaled.classname = pushString(*snap3, "ammo_cells_large");
      scaled.keys.first = static_cast<std::uint32_t>(snap3->keyValues.size());
      pushKeyValue(*snap3, "classname", "ammo_cells_large");
      pushKeyValue(*snap3, "name", "srb_test_scaled_ammo");
      pushKeyValue(*snap3, "origin", "16 -48 0");
      pushKeyValue(*snap3, "angles", "0 90 0");
      pushKeyValue(*snap3, "modelscale", "2.0");
      scaled.keys.count = 5;
      snap3->entities.push_back(scaled);

      SnapshotNode sn{};
      sn.id = 21;
      sn.entity = 21;
      sn.kind = SnapshotNodeKind::PointEntity;
      sn.visible = true;
      snap3->nodes.push_back(sn);
    }

    // Entity 22: fx_volume with a volume brush + a separate common/origin brush away from (0,0,0)
    {
      SnapshotEntity fv{};
      fv.id = 22;
      fv.classname = pushString(*snap3, "fx_volume");
      fv.keys.first = static_cast<std::uint32_t>(snap3->keyValues.size());
      pushKeyValue(*snap3, "classname", "fx_volume");
      pushKeyValue(*snap3, "name", "srb_test_fx_origin_brush");
      pushKeyValue(*snap3, "opacity", "0.5");
      pushKeyValue(*snap3, "color", "0.2 0.8 1.0");
      fv.keys.count = 4;
      snap3->entities.push_back(fv);

      // Volume brush
      SnapshotNode vb{};
      vb.id = 23;
      vb.entity = 22;
      vb.kind = SnapshotNodeKind::Brush;
      vb.visible = true;
      vb.elements.first = static_cast<std::uint32_t>(snap3->faces.size());
      SnapshotFace vf{};
      vf.polygon.first = static_cast<std::uint32_t>(snap3->vertices.size());
      snap3->vertices.push_back({64.0, 40.0, 16.0});
      snap3->vertices.push_back({96.0, 88.0, 64.0});
      snap3->vertices.push_back({96.0, 40.0, 64.0});
      vf.polygon.count = 3;
      vf.plane = vm::plane3d{-64.0, vm::vec3d{-1.0, 0.0, 0.0}};
      vf.material = pushString(*snap3, "common/nodraw");
      snap3->faces.push_back(vf);
      vb.elements.count = 1;
      snap3->nodes.push_back(vb);

      // Origin brush centered around (84, 64, 40)
      SnapshotNode ob{};
      ob.id = 24;
      ob.entity = 22;
      ob.kind = SnapshotNodeKind::Brush;
      ob.visible = true;
      ob.elements.first = static_cast<std::uint32_t>(snap3->faces.size());
      SnapshotFace of{};
      of.polygon.first = static_cast<std::uint32_t>(snap3->vertices.size());
      snap3->vertices.push_back({80.0, 60.0, 36.0});
      snap3->vertices.push_back({88.0, 68.0, 44.0});
      snap3->vertices.push_back({88.0, 60.0, 44.0});
      of.polygon.count = 3;
      of.plane = vm::plane3d{-80.0, vm::vec3d{-1.0, 0.0, 0.0}};
      of.material = pushString(*snap3, "common/origin");
      snap3->faces.push_back(of);
      ob.elements.count = 1;
      snap3->nodes.push_back(ob);
    }

    const int beforeSnap3 = frameCount.load();
    REQUIRE(backend.offerSnapshot(snap3));

    bool sawZombieHead = false;
    float headMaxDepth = 0.0f;
    const auto zDeadline = std::chrono::steady_clock::now() + std::chrono::seconds{15};
    while (std::chrono::steady_clock::now() < zDeadline)
    {
      if (frameCount.load() > beforeSnap3)
      {
        backend.withLatestFrame([&](const LitFrameView& f) {
          if (f.width == 320 && f.height == 180 && f.colorRgba && f.depthR32F)
          {
            // Sample upper-center head band above torso (z ~= 60..76 at x=0 => y ~= 40..78)
            float maxD = 0.0f;
            const std::uint32_t cx = f.width / 2;
            for (std::uint32_t y = 40; y <= 78; y += 2)
            {
              for (std::uint32_t x = cx - 20; x <= cx + 20; x += 2)
              {
                const float d = f.depthR32F[y * f.width + x];
                if (d > maxD)
                {
                  maxD = d;
                }
              }
            }
            headMaxDepth = maxD;
            if (maxD > (1.0f / 180.0f) && f.numDraws > 0)
            {
              sawZombieHead = true;
            }
          }
        });
        if (sawZombieHead)
        {
          break;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds{30});
    }
    INFO("headMaxDepth=" << headMaxDepth);
    CHECK(sawZombieHead);

    // Reload all images via backend and verify FBO textures stay intact
    const int beforeReloadImg = frameCount.load();
    backend.reloadAllImages(true);
    bool postReloadLit = false;
    const auto reloadDeadline = std::chrono::steady_clock::now() + std::chrono::seconds{15};
    while (std::chrono::steady_clock::now() < reloadDeadline)
    {
      if (frameCount.load() > beforeReloadImg)
      {
        backend.withLatestFrame([&](const LitFrameView& f) {
          if (f.width == 320 && f.height == 180 && f.colorRgba)
          {
            double sum = 0.0;
            for (std::uint32_t y = 0; y < f.height; ++y)
            {
              const auto* row = f.colorRgba + static_cast<std::size_t>(y) * f.colorPitch;
              for (std::uint32_t x = 0; x < f.width; ++x)
              {
                sum += (row[x * 4 + 0] + row[x * 4 + 1] + row[x * 4 + 2]) / 3.0;
              }
            }
            if (sum / static_cast<double>(f.width * f.height) > 5.0)
            {
              postReloadLit = true;
            }
          }
        });
        if (postReloadLit)
        {
          break;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds{30});
    }
    CHECK(postReloadLit);
    CHECK(backend.status().connected);
    CHECK(backend.status().lastError.empty());
  }

  // Material preview studio scene: custom Sphere mesh + 64x64 live image override + wantDepth=false
  {
    backend.setFxPlaying(false);
    backend.setWantDepth(false);
    backend.setExposureStops(0.0f);
    backend.setCamera(buildOrbitCamera(0.0f, 15.0f, 180.0f, 55.0f, 320u, 180u));

    std::vector<std::uint8_t> albedo64(64u * 64u * 4u);
    for (std::size_t i = 0; i < 64u * 64u; ++i)
    {
      albedo64[i * 4u + 0u] = 240u;
      albedo64[i * 4u + 1u] = 160u;
      albedo64[i * 4u + 2u] = 60u;
      albedo64[i * 4u + 3u] = 255u;
    }

    backend.overrideDeclText(
      SRB_DECL_MATERIAL,
      "textures/srb_studio_preview_mat",
      std::string{"{\n  diffusemap textures/srb_studio_preview_d\n}\n"});
    backend.overrideImageRgba8("textures/srb_studio_preview_d", 64u, 64u, std::move(albedo64));

    const auto studioSnap =
      buildMaterialStudioSnapshot(2u, 1u, true, StudioLightRigParams{});
    const int beforeStudio = frameCount.load();
    REQUIRE(backend.offerSnapshot(studioSnap));
    backend.upsertCustomMesh(
      1u,
      buildMaterialPreviewMesh(
        MaterialPreviewGeometryKind::Sphere, "textures/srb_studio_preview_mat", 1.0f));

    bool sawStudioSphere = false;
    const auto studioDeadline = std::chrono::steady_clock::now() + std::chrono::seconds{15};
    while (std::chrono::steady_clock::now() < studioDeadline)
    {
      if (frameCount.load() > beforeStudio)
      {
        backend.withLatestFrame([&](const LitFrameView& f) {
          if (f.width == 320 && f.height == 180 && f.colorRgba && f.depthR32F == nullptr)
          {
            std::uint32_t nonBlack = 0;
            for (std::uint32_t y = 0; y < f.height; ++y)
            {
              const auto* row = f.colorRgba + static_cast<std::size_t>(y) * f.colorPitch;
              for (std::uint32_t x = 0; x < f.width; ++x)
              {
                if (row[x * 4u + 0u] > 5u || row[x * 4u + 1u] > 5u || row[x * 4u + 2u] > 5u)
                {
                  ++nonBlack;
                }
              }
            }
            if (nonBlack > 1000u && f.numDraws > 0u)
            {
              sawStudioSphere = true;
            }
          }
        });
        if (sawStudioSphere)
        {
          break;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds{30});
    }

    CHECK(sawStudioSphere);
    CHECK(backend.status().connected);
    CHECK(backend.status().lastError.empty());

    backend.destroyCustomMesh(1u);
    backend.overrideImageRgba8("textures/srb_studio_preview_d", 0u, 0u, {});
    backend.overrideDeclText(
      SRB_DECL_MATERIAL, "textures/srb_studio_preview_mat", std::nullopt);
  }

  backend.stop();
  CHECK_FALSE(backend.isRunning());
}

} // namespace tb::lit
