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

#include "render/Grid3DRenderer.h"

#include "TestPreferenceStore.h"
#include "base/PreferenceManager.h"
#include "gl/MockGl.h"
#include "gl/PerspectiveCamera.h"
#include "gl/TestUtils.h"
#include "gl/VboManager.h"
#include "prefs/Preferences.h"

#include "vm/approx.h"
#include "vm/bbox.h"
#include "vm/vec.h"
#include "vm/vec_io.h"

#include <memory>

#include <catch2/catch_test_macros.hpp>

namespace tb::render
{
namespace
{
struct PreferenceManagerInstance
{
  PreferenceManagerInstance()
  {
    PreferenceManager::createInstance(std::make_unique<TestPreferenceStore>(), true);
  }

  ~PreferenceManagerInstance() { PreferenceManager::destroyInstance(); }
};
} // namespace

TEST_CASE("Grid3DRenderer math helpers")
{
  const auto worldBounds = vm::bbox3d{{-4096, -4096, -4096}, {4096, 4096, 4096}};

  SECTION("computeGrid3DLodSteps scales fine and coarse steps by power of 2")
  {
    const auto closeLod = computeGrid3DLodSteps(8.0, 0.5f);
    CHECK(closeLod.fineStep == 8.0);
    CHECK(closeLod.coarseStep == 64.0);

    const auto midLod = computeGrid3DLodSteps(1.0, 2.0f);
    CHECK(midLod.fineStep == 16.0);
    CHECK(midLod.coarseStep == 64.0);

    const auto largeGridLod = computeGrid3DLodSteps(128.0, 1.0f);
    CHECK(largeGridLod.fineStep == 128.0);
    CHECK(largeGridLod.coarseStep == 128.0);
  }

  SECTION("computeClosestGrid3DAxisSegments interior cursor")
  {
    const auto cursor = vm::vec3d{10.0, 20.0, 35.0};
    const auto camera = vm::vec3d{100.0, 100.0, 100.0};
    const auto segs =
      computeClosestGrid3DAxisSegments(cursor, camera, 16.0, 64.0, worldBounds);

    // Closest grid vertex is (16, 16, 32)
    REQUIRE(segs[0].valid);
    CHECK(segs[0].start == vm::approx{vm::vec3d{0.0, 16.0, 32.0}});
    CHECK(segs[0].end == vm::approx{vm::vec3d{16.0, 16.0, 32.0}});

    REQUIRE(segs[1].valid);
    CHECK(segs[1].start == vm::approx{vm::vec3d{16.0, 16.0, 32.0}});
    CHECK(segs[1].end == vm::approx{vm::vec3d{16.0, 32.0, 32.0}});

    REQUIRE(segs[2].valid);
    CHECK(segs[2].start == vm::approx{vm::vec3d{16.0, 16.0, 32.0}});
    CHECK(segs[2].end == vm::approx{vm::vec3d{16.0, 16.0, 48.0}});
  }

  SECTION("computeClosestGrid3DAxisSegments camera-side brush-face tie-break")
  {
    // Cursor lies directly on floor face z = 64
    const auto cursor = vm::vec3d{10.0, 20.0, 64.0};

    // Camera above floor (z = 128 >= 64) -> Z segment rises into [64, 80]
    const auto segsAbove = computeClosestGrid3DAxisSegments(
      cursor, vm::vec3d{10.0, 20.0, 128.0}, 16.0, 64.0, worldBounds);
    REQUIRE(segsAbove[2].valid);
    CHECK(segsAbove[2].start == vm::approx{vm::vec3d{16.0, 16.0, 64.0}});
    CHECK(segsAbove[2].end == vm::approx{vm::vec3d{16.0, 16.0, 80.0}});

    // Camera below ceiling (z = 0 < 64) -> Z segment extends down into [48, 64]
    const auto segsBelow = computeClosestGrid3DAxisSegments(
      cursor, vm::vec3d{10.0, 20.0, 0.0}, 16.0, 64.0, worldBounds);
    REQUIRE(segsBelow[2].valid);
    CHECK(segsBelow[2].start == vm::approx{vm::vec3d{16.0, 16.0, 48.0}});
    CHECK(segsBelow[2].end == vm::approx{vm::vec3d{16.0, 16.0, 64.0}});
  }

  SECTION("computeGrid3DSphereRadius scales by grid step and turns off at 0")
  {
    CHECK(Preferences::Grid3DHighlightRadius.defaultValue == 2);
    CHECK(computeGrid3DSphereRadius(16.0, 2) == 32.0);
    CHECK(computeGrid3DSphereRadius(64.0, 2) == 128.0);
    CHECK(computeGrid3DSphereRadius(16.0, 0) == 0.0);
    CHECK(computeGrid3DSphereRadius(16.0, -3) == 0.0);
    CHECK(computeGrid3DSphereRadius(0.0, 4) == 0.0);
  }

  SECTION("Grid3DRenderer prepares buffers cleanly with MockGl")
  {
    auto preferenceManager = PreferenceManagerInstance{};
    auto gl = gl::MockGl{};
    gl::installVboSupport(gl);
    auto vboManager = gl::VboManager{};

    const auto camera = gl::PerspectiveCamera{
      90.0f,
      1.0f,
      8192.0f,
      gl::Camera::Viewport{0, 0, 800, 600},
      vm::vec3f{-128, -128, 128},
      vm::normalize(vm::vec3f{1, 1, -1}),
      vm::vec3f{0, 0, 1}};

    {
      auto renderer = Grid3DRenderer{};
      // Default radius is 2 grid squares -> scales with used grid step
      renderer.update(camera, vm::vec3d{0, 0, 0}, 16.0, worldBounds);
      CHECK(renderer.highlightsEnabled());
      CHECK(renderer.activeSphereRadius() == 32.0);
      renderer.prepare(gl, vboManager);

      renderer.update(camera, vm::vec3d{0, 0, 0}, 64.0, worldBounds);
      CHECK(renderer.highlightsEnabled());
      CHECK(renderer.activeSphereRadius() == 128.0);
      renderer.prepare(gl, vboManager);

      // Radius 0 disables cursor sphere and axis highlights cleanly
      PreferenceManager::instance().set(Preferences::Grid3DHighlightRadius, 0);
      renderer.update(camera, vm::vec3d{0, 0, 0}, 16.0, worldBounds);
      CHECK_FALSE(renderer.highlightsEnabled());
      CHECK(renderer.activeSphereRadius() == 0.0);
      renderer.prepare(gl, vboManager);

      // Restoring non-zero radius re-enables highlights
      PreferenceManager::instance().set(Preferences::Grid3DHighlightRadius, 4);
      renderer.update(camera, vm::vec3d{0, 0, 0}, 16.0, worldBounds);
      CHECK(renderer.highlightsEnabled());
      CHECK(renderer.activeSphereRadius() == 64.0);
      renderer.prepare(gl, vboManager);

      // Update without cursor should still be safe
      renderer.update(camera, std::nullopt, 16.0, worldBounds);
      CHECK_FALSE(renderer.highlightsEnabled());
      renderer.prepare(gl, vboManager);
    }
    vboManager.destroyPendingVbos(gl);
  }

  SECTION("Show3DGridLattice and Grid3DHighlightRadius toggle independently")
  {
    auto preferenceManager = PreferenceManagerInstance{};
    auto gl = gl::MockGl{};
    gl::installVboSupport(gl);
    auto vboManager = gl::VboManager{};

    const auto camera = gl::PerspectiveCamera{
      90.0f,
      1.0f,
      8192.0f,
      gl::Camera::Viewport{0, 0, 800, 600},
      vm::vec3f{-128, -128, 128},
      vm::normalize(vm::vec3f{1, 1, -1}),
      vm::vec3f{0, 0, 1}};

    CHECK(Preferences::Show3DGridLattice.defaultValue == true);

    {
      auto renderer = Grid3DRenderer{};

      // 1. Lattice ON, highlights ON
      PreferenceManager::instance().set(Preferences::Show3DGridLattice, true);
      PreferenceManager::instance().set(Preferences::Grid3DHighlightRadius, 2);
      renderer.update(camera, vm::vec3d{0, 0, 0}, 16.0, worldBounds);
      CHECK(renderer.latticeEnabled());
      CHECK(renderer.highlightsEnabled());
      CHECK(renderer.activeSphereRadius() == 32.0);
      renderer.prepare(gl, vboManager);

      // 2. Lattice OFF, highlights ON
      PreferenceManager::instance().set(Preferences::Show3DGridLattice, false);
      PreferenceManager::instance().set(Preferences::Grid3DHighlightRadius, 2);
      renderer.update(camera, vm::vec3d{0, 0, 0}, 16.0, worldBounds);
      CHECK_FALSE(renderer.latticeEnabled());
      CHECK(renderer.highlightsEnabled());
      CHECK(renderer.activeSphereRadius() == 32.0);
      renderer.prepare(gl, vboManager);

      // 3. Lattice ON, highlights OFF
      PreferenceManager::instance().set(Preferences::Show3DGridLattice, true);
      PreferenceManager::instance().set(Preferences::Grid3DHighlightRadius, 0);
      renderer.update(camera, vm::vec3d{0, 0, 0}, 16.0, worldBounds);
      CHECK(renderer.latticeEnabled());
      CHECK_FALSE(renderer.highlightsEnabled());
      CHECK(renderer.activeSphereRadius() == 0.0);
      renderer.prepare(gl, vboManager);

      // 4. Lattice OFF, highlights OFF
      PreferenceManager::instance().set(Preferences::Show3DGridLattice, false);
      PreferenceManager::instance().set(Preferences::Grid3DHighlightRadius, 0);
      renderer.update(camera, vm::vec3d{0, 0, 0}, 16.0, worldBounds);
      CHECK_FALSE(renderer.latticeEnabled());
      CHECK_FALSE(renderer.highlightsEnabled());
      CHECK(renderer.activeSphereRadius() == 0.0);
      renderer.prepare(gl, vboManager);
    }
    vboManager.destroyPendingVbos(gl);
  }
}

} // namespace tb::render
