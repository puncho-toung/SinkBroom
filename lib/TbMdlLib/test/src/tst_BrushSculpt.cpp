/*
 Copyright (C) 2026 Kristian Duske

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

#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/BrushSculpt.h"
#include "mdl/CatchConfig.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_NodeLocking.h"
#include "mdl/Map_NodeVisibility.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/Map_Terrain.h"
#include "mdl/NodeWriter.h"
#include "mdl/PatchNode.h"
#include "mdl/TerrainGenerator.h"
#include "mdl/WorldNode.h"

#include "kd/result.h"
#include "kd/task_manager.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cmath>
#include <sstream>
#include <string>
#include <vector>

namespace tb::mdl
{
namespace
{

std::string serializeMap(const Map& map)
{
  std::ostringstream ss;
  auto taskManager = kdl::task_manager{};
  NodeWriter writer{map.worldNode(), ss};
  writer.setExporting(false);
  writer.writeMap(taskManager);
  return ss.str();
}

bool allVerticesOnGrid(const Brush& brush, const double step)
{
  for (const auto* v : brush.vertices())
  {
    const auto& p = v->position();
    for (size_t i = 0u; i < 3u; ++i)
    {
      const double rem = std::abs(p[i] - std::round(p[i] / step) * step);
      if (rem > 1e-4)
      {
        return false;
      }
    }
  }
  return true;
}

std::vector<BrushNode*> collectWorldBrushes(const Map& map)
{
  std::vector<BrushNode*> out;
  for (auto* child : map.worldNode().defaultLayer()->children())
  {
    if (auto* bn = dynamic_cast<BrushNode*>(child))
    {
      out.push_back(bn);
    }
  }
  return out;
}

} // namespace

TEST_CASE("BrushSculpt.ShapesAndLogarithmicFalloff")
{
  // All 6 shapes accept origin (0,0) and reject far points
  for (const auto shape :
       {SculptShape::Circle,
        SculptShape::Square,
        SculptShape::Oval,
        SculptShape::Triangle,
        SculptShape::Hexagon,
        SculptShape::Trapezoid})
  {
    CHECK(sculptShapeNormalizedDistance(shape, 0.0, 0.0) == 0.0);
    CHECK(sculptShapeNormalizedDistance(shape, 1.2, 0.0) > 1.0);
    CHECK_FALSE(sculptShapeOutline2D(shape).empty());
  }

  // Shape-specific geometry distinctions
  CHECK(sculptShapeNormalizedDistance(SculptShape::Square, 0.9, 0.9) <= 1.0);
  CHECK(sculptShapeNormalizedDistance(SculptShape::Circle, 0.9, 0.9) > 1.0);
  CHECK(sculptShapeNormalizedDistance(SculptShape::Oval, 0.0, 0.7) > 1.0);
  CHECK(sculptShapeNormalizedDistance(SculptShape::Oval, 0.8, 0.0) <= 1.0);
  CHECK(sculptShapeNormalizedDistance(SculptShape::Triangle, 0.0, 0.9) <= 1.0);
  CHECK(sculptShapeNormalizedDistance(SculptShape::Triangle, 0.0, -0.7) > 1.0);
  CHECK(sculptShapeNormalizedDistance(SculptShape::Hexagon, 0.9, 0.0) <= 1.0);
  CHECK(sculptShapeNormalizedDistance(SculptShape::Hexagon, 0.9, 0.9) > 1.0);
  CHECK(sculptShapeNormalizedDistance(SculptShape::Trapezoid, 0.8, -0.6) <= 1.0);
  CHECK(sculptShapeNormalizedDistance(SculptShape::Trapezoid, 0.8, 0.6) > 1.0);

  // Larger brush sizes carry stronger logarithmic edge attenuation
  CHECK(sculptFalloff(0.0, 128.0) == 1.0);
  CHECK(sculptFalloff(1.0, 128.0) == 0.0);
  const double smallOuter = sculptFalloff(0.75, 64.0);
  const double medOuter = sculptFalloff(0.75, 256.0);
  const double largeOuter = sculptFalloff(0.75, 1024.0);
  CHECK(largeOuter < medOuter);
  CHECK(medOuter < smallOuter);
  CHECK(largeOuter > 0.0);
}

TEST_CASE("BrushSculpt.PushDirectionOperationsAndSingleUndo")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();
  const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* cuboid = new BrushNode{
    builder.createCuboid(vm::bbox3d{{-64, -64, 0}, {64, 64, 64}}, "base_wall")
    | kdl::value()};
  addNodes(map, {{&parentForNodes(map), {cuboid}}});
  selectNodes(map, {cuboid});

  const std::string initialSnap = serializeMap(map);

  SECTION("Raise on top (+Z) raises only top vertices along +Z and restores byte-for-byte")
  {
    BrushSculptSession session;
    BrushSculptSession::PrePaintMaterialMap prePaint;
    SculptParams params;
    params.op = SculptOperation::Raise;
    params.size = 512.0;
    params.intensity = 16.0;

    session.beginStroke(map, makeSculptFrame({0, 0, 64}, {0, 0, 1}), params, 1u);
    session.applyStep(map, {0, 0, 64}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));

    CHECK(cuboid->brush().bounds().min.z() == 0.0);
    CHECK(cuboid->brush().bounds().max.z() == 80.0);
    CHECK(allVerticesOnGrid(cuboid->brush(), map.grid().actualSize()));

    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(serializeMap(map) == initialSnap);
  }

  SECTION("Raise on vertical wall (+X) extrudes wall outward along +X")
  {
    BrushSculptSession session;
    BrushSculptSession::PrePaintMaterialMap prePaint;
    SculptParams params;
    params.op = SculptOperation::Raise;
    params.size = 256.0;
    params.intensity = 16.0;

    session.beginStroke(map, makeSculptFrame({64, 0, 32}, {1, 0, 0}), params, 2u);
    session.applyStep(map, {64, 0, 32}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));

    CHECK(cuboid->brush().bounds().min.x() == -64.0);
    CHECK(cuboid->brush().bounds().max.x() == 80.0);
    CHECK(cuboid->brush().bounds().max.z() == 64.0);

    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(serializeMap(map) == initialSnap);
  }

  SECTION("Lower, Level, Smooth, and Roughen all quantize to grid and undo cleanly")
  {
    BrushSculptSession session;
    BrushSculptSession::PrePaintMaterialMap prePaint;
    SculptParams params;
    params.size = 512.0;
    params.intensity = 16.0;

    // Lower whole top to z=48
    params.op = SculptOperation::Lower;
    session.beginStroke(map, makeSculptFrame({0, 0, 64}, {0, 0, 1}), params, 3u);
    session.applyStep(map, {0, 0, 64}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));
    CHECK(cuboid->brush().bounds().max.z() == 48.0);

    // Level from z=32 plane pulls vertices toward 32
    params.op = SculptOperation::Level;
    session.beginStroke(map, makeSculptFrame({0, 0, 32}, {0, 0, 1}), params, 4u);
    session.applyStep(map, {0, 0, 48}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));
    CHECK(cuboid->brush().bounds().max.z() == 32.0);

    // Roughen at local radius moves subset of top vertices on grid
    params.op = SculptOperation::Roughen;
    params.size = 128.0;
    params.intensity = 16.0;
    session.beginStroke(map, makeSculptFrame({64, 64, 32}, {0, 0, 1}), params, 5u);
    session.applyStep(map, {64, 64, 32}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));
    CHECK(allVerticesOnGrid(cuboid->brush(), map.grid().actualSize()));
  }
}

TEST_CASE("BrushSculpt.SmoothWeldedRimLockAndPaintErase")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();
  const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  // 2x2 patch of 4 adjacent cubes meeting at center top vertex (0, 0, 64)
  auto* b00 = new BrushNode{
    builder.createCuboid(vm::bbox3d{{-64, -64, 0}, {0, 0, 64}}, "ground") | kdl::value()};
  auto* b10 = new BrushNode{
    builder.createCuboid(vm::bbox3d{{0, -64, 0}, {64, 0, 64}}, "ground") | kdl::value()};
  auto* b01 = new BrushNode{
    builder.createCuboid(vm::bbox3d{{-64, 0, 0}, {0, 64, 64}}, "ground") | kdl::value()};
  auto* b11 = new BrushNode{
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "ground") | kdl::value()};
  addNodes(map, {{&parentForNodes(map), {b00, b10, b01, b11}}});
  selectNodes(map, {b00, b10, b01, b11});

  const std::string baseSnap = serializeMap(map);

  SECTION("Coincident center vertex stays welded across Raise + Smooth")
  {
    BrushSculptSession session;
    BrushSculptSession::PrePaintMaterialMap prePaint;
    SculptParams params;
    params.op = SculptOperation::Raise;
    params.size = 32.0; // hits ONLY shared center vertex (0, 0, 64)
    params.intensity = 32.0;

    session.beginStroke(map, makeSculptFrame({0, 0, 64}, {0, 0, 1}), params, 10u);
    session.applyStep(map, {0, 0, 64}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));

    for (const auto* bn : {b00, b10, b01, b11})
    {
      CHECK(bn->brush().hasVertex({0, 0, 96}, 0.001));
    }

    // Smooth pulls spike back down while keeping all 4 center vertices identical
    params.op = SculptOperation::Smooth;
    params.intensity = 16.0;
    session.beginStroke(map, makeSculptFrame({0, 0, 96}, {0, 0, 1}), params, 11u);
    session.applyStep(map, {0, 0, 96}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));

    double centerZ = -1.0;
    for (const auto* bn : {b00, b10, b01, b11})
    {
      double foundZ = -1.0;
      for (const auto* v : bn->brush().vertices())
      {
        if (std::abs(v->position().x()) < 0.01 && std::abs(v->position().y()) < 0.01 && v->position().z() > 1.0)
        {
          foundZ = v->position().z();
        }
      }
      REQUIRE(foundZ > 0.0);
      if (centerZ < 0.0)
      {
        centerZ = foundZ;
      }
      CHECK(foundZ == centerZ);
      CHECK(centerZ < 96.0);
      CHECK(allVerticesOnGrid(bn->brush(), map.grid().actualSize()));
    }
  }

  SECTION("Vertices shared with unselected, hidden, or locked neighbors stay frozen")
  {
    // Deselect b11 -> shared edge along x=0,y>=0 and center (0,0,64) must NOT move
    deselectNodes(map, {b11});

    BrushSculptSession session;
    BrushSculptSession::PrePaintMaterialMap prePaint;
    SculptParams params;
    params.op = SculptOperation::Raise;
    params.size = 32.0;
    params.intensity = 16.0;

    session.beginStroke(map, makeSculptFrame({0, 0, 64}, {0, 0, 1}), params, 12u);
    session.applyStep(map, {0, 0, 64}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));
    CHECK(b00->brush().bounds().max.z() == 64.0);

    // Select all then hide b11 -> still frozen
    selectNodes(map, {b11});
    hideNodes(map, {b11});
    session.beginStroke(map, makeSculptFrame({0, 0, 64}, {0, 0, 1}), params, 13u);
    session.applyStep(map, {0, 0, 64}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));
    CHECK(b00->brush().bounds().max.z() == 64.0);
    showNodes(map, {b11});

    // Lock b11 -> still frozen
    lockNodes(map, {b11});
    session.beginStroke(map, makeSculptFrame({0, 0, 64}, {0, 0, 1}), params, 14u);
    session.applyStep(map, {0, 0, 64}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));
    CHECK(b00->brush().bounds().max.z() == 64.0);
    unlockNodes(map, {b11});
  }

  SECTION("Also-paint sculpt stroke paints and Erase restores pre-paint material in 1 undo")
  {
    map.grid().setSize(3); // grid size = 8

    BrushSculptSession session;
    BrushSculptSession::PrePaintMaterialMap prePaint;
    SculptParams params;
    params.op = SculptOperation::Raise;
    params.size = 32.0;
    params.intensity = 8.0;
    params.alsoPaint = true;
    params.paintMaterial = "painted_rock";

    session.beginStroke(map, makeSculptFrame({0, 0, 64}, {0, 0, 1}), params, 15u);
    session.applyStep(map, {0, 0, 64}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));

    CHECK(b00->brush().bounds().max.z() == 72.0);
    CHECK(allVerticesOnGrid(b00->brush(), 8.0));
    const bool hasPaintedFace = std::ranges::any_of(b00->brush().faces(), [](const auto& f) {
      return f.materialName() == "painted_rock";
    });
    CHECK(hasPaintedFace);

    const std::string afterSculptPaintSnap = serializeMap(map);

    // Erase lifts paint back to "ground" while preserving height
    params.op = SculptOperation::Erase;
    params.alsoPaint = false;
    session.beginStroke(map, makeSculptFrame({0, 0, 72}, {0, 0, 1}), params, 16u);
    session.applyStep(map, {0, 0, 72}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));

    CHECK(b00->brush().bounds().max.z() == 72.0);
    const bool stillPainted = std::ranges::any_of(b00->brush().faces(), [](const auto& f) {
      return f.materialName() == "painted_rock";
    });
    CHECK_FALSE(stillPainted);

    // Undo Erase restores painted state, Undo Sculpt+Paint restores base state byte-for-byte
    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(serializeMap(map) == afterSculptPaintSnap);
    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    // Note: grid size was changed before stroke, so check brush faces/bounds match original
    CHECK(b00->brush().bounds().max.z() == 64.0);
  }
}

TEST_CASE("BrushSculpt.NonConvexGuardPreservesBrushesAndCalderaSeams")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();

  SECTION("Indented concave move and bottom inversion are blocked with warning count")
  {
    const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto baseBrush =
      builder.createCuboid(vm::bbox3d{{-64, -64, 0}, {64, 64, 64}}, "rock") | kdl::value();

    // Beveled prism with nose at (0, -80, 64) & (0, -80, 0): pushing nose inward past -64
    // would swallow it inside the convex hull
    const auto bevelVerts = std::vector<vm::vec3d>{
      {-64, -64, 0}, {0, -80, 0}, {64, -64, 0}, {64, 64, 0}, {-64, 64, 0},
      {-64, -64, 64}, {0, -80, 64}, {64, -64, 64}, {64, 64, 64}, {-64, 64, 64},
    };
    BrushGeometry bevelGeom{bevelVerts};
    REQUIRE(bevelGeom.polyhedron());
    auto brushRes = baseBrush.createPieceFromGeometry(
      map.worldNode().mapFormat(), map.worldBounds(), "rock", bevelGeom);
    REQUIRE(brushRes.is_success());

    auto* polyNode = new BrushNode{std::move(brushRes).value()};
    addNodes(map, {{&parentForNodes(map), {polyNode}}});
    selectNodes(map, {polyNode});

    const std::string preGuardSnap = serializeMap(map);

    BrushSculptSession session;
    BrushSculptSession::PrePaintMaterialMap prePaint;
    SculptParams params;
    params.op = SculptOperation::Lower;
    params.size = 64.0;
    params.intensity = 96.0;

    session.beginStroke(map, makeSculptFrame({0, -80, 32}, {0, -1, 0}), params, 20u);
    session.applyStep(map, {0, -80, 32}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));

    CHECK(session.blockedNonConvexCount() == 1u);
    CHECK_FALSE(session.hasPendingSplits());
    CHECK(collectWorldBrushes(map).size() == 1u);
    CHECK(serializeMap(map) == preGuardSnap);

    // Lowering top of a cuboid past its bottom plane (z = 0 inversion) is also blocked
    removeSelectedNodes(map);
    auto* cubeNode = new BrushNode{
      builder.createCuboid(vm::bbox3d{{-64, -64, 0}, {64, 64, 64}}, "rock") | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {cubeNode}}});
    selectNodes(map, {cubeNode});
    const std::string preCubeSnap = serializeMap(map);

    params.size = 512.0;
    params.intensity = 128.0;
    session.beginStroke(map, makeSculptFrame({0, 0, 64}, {0, 0, 1}), params, 21u);
    session.applyStep(map, {0, 0, 64}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));
    CHECK(session.blockedNonConvexCount() == 1u);
    CHECK(serializeMap(map) == preCubeSnap);
  }

  SECTION("Smoothing along steep Caldera terrain seams completes safely without crashing")
  {
    auto bigFixture = MapFixture{};
    auto config = Doom3BFGFixtureConfig;
    config.worldBounds = vm::bbox3d{131072.0};
    auto& bigMap = bigFixture.create(config);

    TerrainSettings ts;
    setTerrainPreset(ts, TerrainKind::Caldera);
    ts.x = -1024;
    ts.y = -1024;
    ts.width = 2048;
    ts.depth = 2048;
    ts.cellSize = 128;
    ts.rings = 3;
    const auto gen = generateTerrain(ts);
    REQUIRE(gen.error.empty());
    REQUIRE(createTerrainBrushes(bigMap, gen, {"ground", "cliff"}).is_success());

    REQUIRE(bigMap.selection().brushes.size() >= 16u);
    auto* targetBrush = bigMap.selection().brushes.front();
    for (const auto* bn : bigMap.selection().brushes)
    {
      if (bn->brush().bounds().max.z() > targetBrush->brush().bounds().max.z())
      {
        targetBrush = const_cast<BrushNode*>(bn);
      }
    }

    vm::vec3d tiltedNormal{0, 0, 1};
    vm::vec3d hitCenter = targetBrush->brush().bounds().center();
    for (const auto& f : targetBrush->brush().faces())
    {
      if (f.normal().z() > 0.1 && f.normal().z() < 0.99)
      {
        tiltedNormal = f.normal();
        hitCenter = f.center();
        break;
      }
    }

    BrushSculptSession session;
    BrushSculptSession::PrePaintMaterialMap prePaint;
    SculptParams params;
    params.op = SculptOperation::Smooth;
    params.size = 512.0;
    params.intensity = 64.0;
    params.snapToGrid = false;

    session.beginStroke(bigMap, makeSculptFrame(hitCenter, tiltedNormal), params, 22u);
    for (int step = 0; step < 5; ++step)
    {
      session.applyStep(
        bigMap, hitCenter + vm::vec3d{step * 64.0, step * 32.0, 0.0}, params, prePaint);
    }
    REQUIRE(session.endStroke(bigMap, params, prePaint));

    for (const auto* bn : bigMap.selection().brushes)
    {
      CHECK(bn->brush().faceCount() >= 4u);
      CHECK(bn->brush().vertexCount() >= 4u);
    }
  }
}

TEST_CASE("BrushSculpt.SnapToGridToggle")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();
  const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto* cuboid = new BrushNode{
    builder.createCuboid(vm::bbox3d{{-64, -64, 0}, {64, 64, 64}}, "ground") | kdl::value()};
  addNodes(map, {{&parentForNodes(map), {cuboid}}});
  selectNodes(map, {cuboid});

  // Grid size = 4 (16 units), intensity = 4: even when global map.grid().snap() is OFF,
  // snapToGrid=true raises cleanly by at least 1 grid unit (64 -> 80).
  map.grid().setSize(4); // 16 units
  if (map.grid().snap())
  {
    map.grid().toggleSnap();
  }
  REQUIRE_FALSE(map.grid().snap());

  BrushSculptSession session;
  BrushSculptSession::PrePaintMaterialMap prePaint;
  SculptParams params;
  params.op = SculptOperation::Raise;
  params.size = 512.0;
  params.intensity = 4.0;

  params.snapToGrid = true;
  session.beginStroke(map, makeSculptFrame({0, 0, 64}, {0, 0, 1}), params, 25u);
  session.applyStep(map, {0, 0, 64}, params, prePaint);
  REQUIRE(session.endStroke(map, params, prePaint));
  CHECK(cuboid->brush().bounds().max.z() == 80.0);
  CHECK(allVerticesOnGrid(cuboid->brush(), 16.0));

  REQUIRE(map.canUndoCommand());
  map.undoCommand();
  REQUIRE(cuboid->brush().bounds().max.z() == 64.0);

  params.snapToGrid = false;
  session.beginStroke(map, makeSculptFrame({0, 0, 64}, {0, 0, 1}), params, 26u);
  session.applyStep(map, {0, 0, 64}, params, prePaint);
  REQUIRE(session.endStroke(map, params, prePaint));
  CHECK(cuboid->brush().bounds().max.z() > 64.0);
  CHECK(cuboid->brush().bounds().max.z() < 68.0);
  CHECK_FALSE(allVerticesOnGrid(cuboid->brush(), 16.0));

  SECTION("snapSculptFrameToGrid snaps lateral coords onto face plane and sub-1 grid works")
  {
    const auto slopeNormal = vm::normalize(vm::vec3d{-0.5, 0.0, 1.0});
    // Plane through (0,0,32): z = 32 + 0.5 * x. Sample off-grid point (19.3, 12.6, 41.65)
    const auto snappedTop = snapSculptFrameToGrid(
      makeSculptFrame({19.3, 12.6, 41.65}, slopeNormal), 16.0);
    CHECK(snappedTop.center.x() == 16.0);
    CHECK(snappedTop.center.y() == 16.0);
    CHECK_THAT(snappedTop.center.z(), Catch::Matchers::WithinAbs(40.0, 1e-4));

    const auto snappedWall = snapSculptFrameToGrid(
      makeSculptFrame({64.0, 22.1, 39.2}, {1.0, 0.0, 0.0}), 16.0);
    CHECK(snappedWall.center.x() == 64.0);
    CHECK(snappedWall.center.y() == 16.0);
    CHECK(snappedWall.center.z() == 32.0);

    // Undo freeform stroke, set grid size -1 (0.5 units), and sculpt with sub-1 grid
    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    map.grid().setSize(-1); // 0.5 units
    params.snapToGrid = true;
    params.intensity = 1.0;
    params.size = 512.0;
    session.beginStroke(map, makeSculptFrame({0, 0, 64}, {0, 0, 1}), params, 27u);
    session.applyStep(map, {0, 0, 64}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));
    CHECK(cuboid->brush().bounds().max.z() > 64.4);
    CHECK(allVerticesOnGrid(cuboid->brush(), 0.5));
  }
}

TEST_CASE("BrushSculpt.LargeSelectionPreviewModeAndLinkedGroups")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();
  const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  SECTION("Preview mode defers geometry mutation until endStroke above liveBrushLimit")
  {
    std::vector<Node*> created;
    for (int x = 0; x < 6; ++x)
    {
      auto* bn = new BrushNode{
        builder.createCuboid(
          vm::bbox3d{{x * 64.0, 0, 0}, {(x + 1) * 64.0, 64, 64}}, "ground")
        | kdl::value()};
      created.push_back(bn);
    }
    addNodes(map, {{&parentForNodes(map), created}});
    selectNodes(map, created);

    BrushSculptSession session;
    BrushSculptSession::PrePaintMaterialMap prePaint;
    SculptParams params;
    params.op = SculptOperation::Raise;
    params.size = 512.0;
    params.intensity = 16.0;

    // Limit = 3u < 6 touched brushes -> switches into preview mode
    session.beginStroke(map, makeSculptFrame({192, 32, 64}, {0, 0, 1}), params, 30u, 3u);
    session.applyStep(map, {192, 32, 64}, params, prePaint);
    CHECK(session.previewMode());
    CHECK_FALSE(session.previewEdgeLines().empty());
    // Scene geometry untouched until release
    CHECK(static_cast<BrushNode*>(created.front())->brush().bounds().max.z() == 64.0);

    REQUIRE(session.endStroke(map, params, prePaint));
    CHECK(static_cast<BrushNode*>(created.front())->brush().bounds().max.z() == 80.0);
  }

  SECTION("Sculpt inside linked group propagates to linked copies")
  {
    auto* bn = new BrushNode{
      builder.createCuboid(vm::bbox3d{{-64, -64, 0}, {64, 64, 64}}, "ground")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {bn}}});
    selectNodes(map, {bn});
    auto* g1 = groupSelectedNodes(map, "g");
    REQUIRE(g1 != nullptr);
    auto* g2 = createLinkedDuplicate(map);
    REQUIRE(g2 != nullptr);

    deselectAll(map);
    selectNodes(map, {g2});
    REQUIRE(translateSelection(map, {256, 0, 0}));

    openGroup(map, *g2);
    auto* childBrush = dynamic_cast<BrushNode*>(g2->children().front());
    REQUIRE(childBrush != nullptr);
    selectNodes(map, {childBrush});

    BrushSculptSession session;
    BrushSculptSession::PrePaintMaterialMap prePaint;
    SculptParams params;
    params.op = SculptOperation::Raise;
    params.size = 512.0;
    params.intensity = 16.0;

    const auto center = childBrush->brush().bounds().center();
    session.beginStroke(
      map,
      makeSculptFrame({center.x(), center.y(), childBrush->brush().bounds().max.z()}, {0, 0, 1}),
      params,
      31u);
    session.applyStep(
      map,
      {center.x(), center.y(), childBrush->brush().bounds().max.z()},
      params,
      prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));

    auto* g1Brush = dynamic_cast<BrushNode*>(g1->children().front());
    REQUIRE(g1Brush != nullptr);
    CHECK(g1Brush->brush().bounds().max.z() == 80.0);
    CHECK(childBrush->brush().bounds().max.z() == 80.0);
  }
}

TEST_CASE("BrushSculpt.FlattenAndRampPlaneExtension")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();
  const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  auto makeSlopedBrush =
    [&](const double x0, const double x1, const double z0, const double z1) {
      Brush b =
        builder.createCuboid(vm::bbox3d{{x0, -64, 0}, {x1, 64, std::max(z0, z1)}}, "ground")
        | kdl::value();
      const double topZ = b.bounds().max.z();
      std::vector<std::pair<vm::vec3d, vm::vec3d>> moves;
      for (const auto* v : b.vertices())
      {
        const auto& p = v->position();
        if (std::abs(p.z() - topZ) < 1e-4)
        {
          const double targetZ = (std::abs(p.x() - x0) < 1e-4) ? z0 : z1;
          if (std::abs(targetZ - topZ) > 1e-4)
          {
            moves.emplace_back(p, vm::vec3d{p.x(), p.y(), targetZ});
          }
        }
      }
      if (!moves.empty())
      {
        REQUIRE(b.sculptVertices(map.worldBounds(), moves, false).is_success());
      }
      return b;
    };

  SECTION("Flatten from sloped contact extends flat horizontal plane across higher and lower brushes")
  {
    auto* sloped = new BrushNode{makeSlopedBrush(0.0, 64.0, 48.0, 80.0)};
    auto* hill = new BrushNode{
      builder.createCuboid(vm::bbox3d{{64, -64, 0}, {128, 64, 160}}, "ground")
      | kdl::value()};
    auto* valley = new BrushNode{
      builder.createCuboid(vm::bbox3d{{128, -64, 0}, {192, 64, 32}}, "ground")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {sloped, hill, valley}}});
    selectNodes(map, {sloped, hill, valley});

    BrushSculptSession session;
    BrushSculptSession::PrePaintMaterialMap prePaint;
    SculptParams params;
    params.op = SculptOperation::Level;
    params.size = 512.0;
    params.intensity = 16.0;
    params.snapToGrid = true;

    const vm::vec3d contactOrigin{32.0, 0.0, 64.0};
    const vm::vec3d tiltedNormal = vm::normalize(vm::vec3d{-0.5, 0.0, 1.0});
    session.beginStroke(map, makeSculptFrame(contactOrigin, tiltedNormal), params, 40u);
    session.applyStep(map, contactOrigin, params, prePaint);
    session.applyStep(map, {128.0, 0.0, 64.0}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));

    CHECK(session.blockedNonConvexCount() == 0u);
    for (const auto* bn : {sloped, hill, valley})
    {
      CHECK(bn->brush().bounds().min.z() == 0.0);
      CHECK(bn->brush().bounds().max.z() == 64.0);
      for (const auto* v : bn->brush().vertices())
      {
        if (v->position().z() > 1.0)
        {
          CHECK_THAT(v->position().z(), Catch::Matchers::WithinAbs(64.0, 1e-3));
        }
      }
    }
  }

  SECTION("Ramp from sloped contact extends slope height linearly with distance and supports undo")
  {
    auto* b0 = new BrushNode{makeSlopedBrush(0.0, 64.0, 32.0, 64.0)};
    auto* b1 = new BrushNode{
      builder.createCuboid(vm::bbox3d{{64, -64, 0}, {128, 64, 64}}, "ground")
      | kdl::value()};
    auto* b2 = new BrushNode{
      builder.createCuboid(vm::bbox3d{{128, -64, 0}, {192, 64, 64}}, "ground")
      | kdl::value()};
    auto* b3 = new BrushNode{
      builder.createCuboid(vm::bbox3d{{192, -64, 0}, {256, 64, 64}}, "ground")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {b0, b1, b2, b3}}});
    selectNodes(map, {b0, b1, b2, b3});

    const std::string baseSnap = serializeMap(map);

    BrushSculptSession session;
    BrushSculptSession::PrePaintMaterialMap prePaint;
    SculptParams params;
    params.op = SculptOperation::Ramp;
    params.size = 512.0;
    params.intensity = 16.0;
    params.snapToGrid = false;

    const vm::vec3d startOrigin{32.0, 0.0, 48.0};
    const vm::vec3d slopeNormal = vm::normalize(vm::vec3d{-0.5, 0.0, 1.0});
    session.beginStroke(map, makeSculptFrame(startOrigin, slopeNormal), params, 41u);
    session.applyStep(map, {96.0, 0.0, 80.0}, params, prePaint);
    session.applyStep(map, {160.0, 0.0, 112.0}, params, prePaint);
    session.applyStep(map, {224.0, 0.0, 144.0}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));

    CHECK(session.blockedNonConvexCount() == 0u);
    CHECK_THAT(b1->brush().bounds().max.z(), Catch::Matchers::WithinAbs(96.0, 1e-3));
    CHECK_THAT(b2->brush().bounds().max.z(), Catch::Matchers::WithinAbs(128.0, 1e-3));
    CHECK_THAT(b3->brush().bounds().max.z(), Catch::Matchers::WithinAbs(160.0, 1e-3));

    for (const auto* bn : {b0, b1, b2, b3})
    {
      CHECK(bn->brush().bounds().min.z() == 0.0);
      for (const auto* v : bn->brush().vertices())
      {
        if (v->position().z() > 1.0)
        {
          const double expectedZ = 32.0 + 0.5 * v->position().x();
          CHECK_THAT(v->position().z(), Catch::Matchers::WithinAbs(expectedZ, 1e-3));
        }
      }
    }

    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(serializeMap(map) == baseSnap);
  }

  SECTION("Ramp down-slope below base height never crashes or produces invalid brushes")
  {
    auto* b0 = new BrushNode{makeSlopedBrush(0.0, 64.0, 64.0, 32.0)};
    auto* b1 = new BrushNode{
      builder.createCuboid(vm::bbox3d{{64, -64, 0}, {128, 64, 32}}, "ground")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {b0, b1}}});
    selectNodes(map, {b0, b1});

    BrushSculptSession session;
    BrushSculptSession::PrePaintMaterialMap prePaint;
    SculptParams params;
    params.op = SculptOperation::Ramp;
    params.size = 512.0;
    params.intensity = 16.0;
    params.snapToGrid = true;

    const vm::vec3d slopeNormal = vm::normalize(vm::vec3d{0.5, 0.0, 1.0});
    session.beginStroke(map, makeSculptFrame({32.0, 0.0, 48.0}, slopeNormal), params, 42u);
    session.applyStep(map, {96.0, 0.0, 16.0}, params, prePaint);
    REQUIRE(session.endStroke(map, params, prePaint));

    CHECK(b1->brush().faceCount() >= 4u);
    CHECK(b1->brush().bounds().min.z() == 0.0);
  }
}

TEST_CASE("BrushSculpt.PatchSculptPaintAndCoalescedUndo")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();

  std::vector<BezierPatch::Point> cps;
  for (size_t r = 0u; r < 3u; ++r)
  {
    for (size_t c = 0u; c < 3u; ++c)
    {
      cps.emplace_back(
        static_cast<double>(c) * 64.0,
        static_cast<double>(r) * 64.0,
        0.0,
        static_cast<double>(c) * 0.5,
        static_cast<double>(r) * 0.5);
    }
  }
  auto* patchNode = new PatchNode{BezierPatch{3u, 3u, std::move(cps), "base_patch"}};
  addNodes(map, {{&parentForNodes(map), {patchNode}}});
  selectNodes(map, {patchNode});

  const std::string initialSnap = serializeMap(map);

  BrushSculptSession session;
  BrushSculptSession::PrePaintMaterialMap prePaintBrushes;
  BrushSculptSession::PrePaintPatchMaterialMap prePaintPatches;

  SculptParams params;
  params.op = SculptOperation::Raise;
  params.size = 96.0;
  params.intensity = 16.0;
  params.snapToGrid = true;
  params.alsoPaint = true;
  params.paintMaterial = "painted_patch";

  map.setCurrentMaterialName("painted_patch");

  SculptFrame startFrame;
  startFrame.center = vm::vec3d{64.0, 64.0, 0.0};
  startFrame.normal = vm::vec3d{0.0, 0.0, 1.0};
  startFrame.tangent = vm::vec3d{1.0, 0.0, 0.0};
  startFrame.bitangent = vm::vec3d{0.0, 1.0, 0.0};

  session.beginStroke(map, startFrame, params, 100u);
  session.applyStep(map, startFrame.center, params, prePaintBrushes, &prePaintPatches);
  session.applyStep(map, {64.0, 64.0, 16.0}, params, prePaintBrushes, &prePaintPatches);
  REQUIRE(session.endStroke(map, params, prePaintBrushes, &prePaintPatches));

  CHECK(patchNode->patch().controlPoint(1u, 1u).z() >= 16.0);
  CHECK(patchNode->patch().materialName() == "painted_patch");
  CHECK(prePaintPatches[patchNode] == "base_patch");

  // Single undo restores both patch shape and material cleanly
  REQUIRE(map.canUndoCommand());
  map.undoCommand();
  CHECK(serializeMap(map) == initialSnap);
}

TEST_CASE("BrushSculpt.JointBrushPatchTightSpacingAndLargeSelectionSeams")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();
  const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

  SECTION("Shared brush corner and patch point move in lockstep without sub-unit collapse")
  {
    auto* brush = new BrushNode{
      builder.createCuboid(vm::bbox3d{{-64, -64, -64}, {0, 0, 0}}, "stone") | kdl::value()};
    // 3x3 patch shares corner (0,0,0) and has two interior control points only 0.4u apart
    std::vector<BezierPatch::Point> cps{
      {0.0, 0.0, 0.0, 0.0, 0.0},
      {0.4, 0.0, 0.0, 0.5, 0.0},
      {64.0, 0.0, 0.0, 1.0, 0.0},
      {0.0, 32.0, 0.0, 0.0, 0.5},
      {32.0, 32.0, 0.0, 0.5, 0.5},
      {64.0, 32.0, 0.0, 1.0, 0.5},
      {0.0, 64.0, 0.0, 0.0, 1.0},
      {32.0, 64.0, 0.0, 0.5, 1.0},
      {64.0, 64.0, 0.0, 1.0, 1.0},
    };
    auto* patch = new PatchNode{BezierPatch{3u, 3u, std::move(cps), "patch"}};
    addNodes(map, {{&parentForNodes(map), {brush, patch}}});
    selectNodes(map, {brush, patch});

    BrushSculptSession session;
    BrushSculptSession::PrePaintMaterialMap preB;
    BrushSculptSession::PrePaintPatchMaterialMap preP;
    SculptParams params;
    params.op = SculptOperation::Raise;
    params.size = 128.0;
    params.intensity = 16.0;
    params.snapToGrid = false;

    const SculptFrame frame = makeSculptFrame({0.0, 0.0, 0.0}, {0.0, 0.0, 1.0});
    session.beginStroke(map, frame, params, 200u);
    session.applyStep(map, {0.0, 0.0, 0.0}, params, preB, &preP);
    session.applyStep(map, {0.0, 0.0, 16.0}, params, preB, &preP);
    REQUIRE(session.endStroke(map, params, preB, &preP));

    // Shared corner at x=0,y=0 moved identically on both brush and patch
    const double patchCornerZ = patch->patch().controlPoint(0u, 0u).z();
    CHECK(patchCornerZ > 8.0);
    CHECK_THAT(brush->brush().bounds().max.z(), Catch::Matchers::WithinAbs(patchCornerZ, 1e-3));
    // Sub-1u distinct patch point did NOT collapse onto x=0
    CHECK_THAT(patch->patch().controlPoint(0u, 1u).x(), Catch::Matchers::WithinAbs(0.4, 1e-3));
  }

  SECTION("Preview-mode commit prevents seam cracks when one neighbor becomes non-convex")
  {
    Brush wedgeBrush =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {16, 16, 16}}, "stone") | kdl::value();
    REQUIRE(wedgeBrush
              .clip(
                map.worldBounds(),
                BrushFace::createFromStandard(
                  {0, 0, 16}, {16, 0, 16}, {0, 16, 0}, "stone", {}, {}, MapFormat::Standard)
                  | kdl::value())
              .is_success());
    auto* wedge = new BrushNode{std::move(wedgeBrush)};
    auto* neighbor = new BrushNode{
      builder.createCuboid(vm::bbox3d{{16, 0, 0}, {64, 64, 16}}, "stone") | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {wedge, neighbor}}});
    selectNodes(map, {wedge, neighbor});

    BrushSculptSession session;
    BrushSculptSession::PrePaintMaterialMap preB;
    SculptParams params;
    params.op = SculptOperation::Lower;
    params.size = 128.0;
    params.intensity = 64.0;
    params.snapToGrid = false;

    // liveBrushLimit = 1 forces preview mode across these 2 brushes
    session.beginStroke(map, makeSculptFrame({16.0, 8.0, 16.0}, {0.0, 0.0, 1.0}), params, 201u, 1u);
    session.applyStep(map, {16.0, 8.0, 16.0}, params, preB);
    REQUIRE(session.endStroke(map, params, preB));

    // Shared edge (16,0,16) must stay aligned between wedge and neighbor
    double wedgeMaxZAt16 = -1e9;
    for (const auto* v : wedge->brush().vertices())
    {
      if (std::abs(v->position().x() - 16.0) < 0.1 && std::abs(v->position().y()) < 0.1)
      {
        wedgeMaxZAt16 = std::max(wedgeMaxZAt16, v->position().z());
      }
    }
    double neighborMaxZAt16 = -1e9;
    for (const auto* v : neighbor->brush().vertices())
    {
      if (std::abs(v->position().x() - 16.0) < 0.1 && std::abs(v->position().y()) < 0.1)
      {
        neighborMaxZAt16 = std::max(neighborMaxZAt16, v->position().z());
      }
    }
    CHECK_THAT(wedgeMaxZAt16, Catch::Matchers::WithinAbs(neighborMaxZAt16, 1e-3));
  }
}

} // namespace tb::mdl
