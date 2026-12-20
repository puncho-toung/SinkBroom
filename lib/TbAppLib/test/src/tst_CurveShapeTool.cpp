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

#include "base/NotifierConnection.h"
#include "base/PreferenceManager.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "gl/Material.h"
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "gl/OrthographicCamera.h"
#include "gl/PerspectiveCamera.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Picking.h"
#include "mdl/Map_Selection.h"
#include "mdl/PickResult.h"
#include "mdl/Selection.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "ui/CurveShapeGeometry.h"
#include "ui/CurveShapeTool.h"
#include "ui/CurveShapeToolController.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/PickRequest.h"

#include "kd/invoke.h"
#include "kd/result.h"

#include "vm/bbox.h"
#include "vm/plane.h"
#include "vm/ray.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace tb::ui
{
namespace
{

vm::vec2f worldToScreen(
  const gl::Camera& camera, const gl::Camera::Viewport& viewport, const vm::vec3d& point)
{
  const auto proj = camera.project(vm::vec3f{point});
  return vm::vec2f{proj.x(), static_cast<float>(viewport.height) - proj.y()};
}

InputState makeInputStateAt(
  const gl::Camera& camera, mdl::Map& map, const vm::vec2f& screenPos)
{
  auto inputState = InputState{screenPos.x(), screenPos.y()};
  auto pickResult = mdl::PickResult::byDistance();
  const auto pickRequest = PickRequest{
    vm::ray3d{camera.pickRay(screenPos.x(), screenPos.y())}, camera};
  mdl::pick(map, pickRequest.pickRay(), pickResult);
  inputState.setPickRequest(pickRequest);
  inputState.setPickResult(std::move(pickResult));
  return inputState;
}

bool isOnGridStep(const double value, const double step)
{
  const double snapped = std::round(value / step) * step;
  return std::abs(value - snapped) < 1e-4;
}

double cross2DTest(const vm::vec2d& a, const vm::vec2d& b)
{
  return a.x() * b.y() - a.y() * b.x();
}

double polygonArea2D(const std::vector<vm::vec2d>& poly)
{
  if (poly.size() < 3u)
  {
    return 0.0;
  }
  double sum = 0.0;
  for (size_t i = 0u; i < poly.size(); ++i)
  {
    sum += cross2DTest(poly[i], poly[(i + 1u) % poly.size()]);
  }
  return 0.5 * sum;
}

double minInteriorAngleRadians(const std::vector<vm::vec2d>& poly)
{
  const size_t n = poly.size();
  double minAngle = std::numeric_limits<double>::max();
  for (size_t i = 0u; i < n; ++i)
  {
    const auto& prev = poly[(i + n - 1u) % n];
    const auto& curr = poly[i];
    const auto& next = poly[(i + 1u) % n];
    const auto vNext = next - curr;
    const auto vPrev = prev - curr;
    const double angle = std::atan2(cross2DTest(vNext, vPrev), vm::dot(vNext, vPrev));
    minAngle = std::min(minAngle, angle);
  }
  return minAngle;
}

double polygonOverlapArea(
  const std::vector<vm::vec2d>& subject, const std::vector<vm::vec2d>& clip)
{
  auto poly = subject;
  const size_t cn = clip.size();
  for (size_t ci = 0u; ci < cn && !poly.empty(); ++ci)
  {
    const auto& c0 = clip[ci];
    const auto& c1 = clip[(ci + 1u) % cn];
    const auto edge = c1 - c0;

    auto out = std::vector<vm::vec2d>{};
    out.reserve(poly.size() + 2u);
    const size_t pn = poly.size();
    for (size_t pi = 0u; pi < pn; ++pi)
    {
      const auto& a = poly[pi];
      const auto& b = poly[(pi + 1u) % pn];
      const double da = cross2DTest(edge, a - c0);
      const double db = cross2DTest(edge, b - c0);
      const bool inA = da >= -1e-9;
      const bool inB = db >= -1e-9;

      if (inA && inB)
      {
        out.push_back(b);
      }
      else if (inA && !inB)
      {
        const double denom = da - db;
        if (std::abs(denom) > 1e-12)
        {
          out.push_back(a + (da / denom) * (b - a));
        }
      }
      else if (!inA && inB)
      {
        const double denom = da - db;
        if (std::abs(denom) > 1e-12)
        {
          out.push_back(a + (da / denom) * (b - a));
        }
        out.push_back(b);
      }
    }
    poly = std::move(out);
  }

  return std::abs(polygonArea2D(poly));
}

bool sharesExactEdge(const std::vector<vm::vec2d>& a, const std::vector<vm::vec2d>& b)
{
  constexpr double EpsSq = 1e-8;
  const size_t an = a.size();
  const size_t bn = b.size();
  for (size_t i = 0u; i < an; ++i)
  {
    const auto& a0 = a[i];
    const auto& a1 = a[(i + 1u) % an];
    for (size_t j = 0u; j < bn; ++j)
    {
      const auto& b0 = b[j];
      const auto& b1 = b[(j + 1u) % bn];
      if (
        vm::squared_distance(a0, b1) <= EpsSq && vm::squared_distance(a1, b0) <= EpsSq)
      {
        return true;
      }
    }
  }
  return false;
}

} // namespace

TEST_CASE("CurveShapeGeometry")
{
  const auto xyPlane = vm::horizontal_plane(vm::vec3d{0.0, 0.0, 0.0});

  SECTION("single piece")
  {
    auto grid = mdl::Grid{1}; // Grid 2 (fine, un-snapped)
    const auto params = CurveShapeParameters{32.0, CurveCornerStyle::Square, 4u};
    const auto band = buildCurveBandGeometry(
      {{0.0, 0.0, 0.0}, {128.0, 0.0, 0.0}}, false, xyPlane, params, grid);

    REQUIRE(band.polygons2D.size() == 1u);
    REQUIRE(band.polygons3D.size() == 1u);
    CHECK(isConvexCcwPolygon(band.polygons2D.front()));
    CHECK(band.polygons2D.front().size() == 4u);

    const auto bounds = vm::bbox3d::build(band.polygons3D.front());
    REQUIRE(bounds.has_value());
    CHECK(bounds->min.x() == Catch::Approx(0.0));
    CHECK(bounds->max.x() == Catch::Approx(128.0));
    CHECK(bounds->min.y() == Catch::Approx(-16.0));
    CHECK(bounds->max.y() == Catch::Approx(16.0));
  }

  SECTION("90 degree square and rounded bends")
  {
    auto grid = mdl::Grid{1}; // Grid 2 (fine)
    const auto pts = std::vector<vm::vec3d>{
      {0.0, 0.0, 0.0}, {128.0, 0.0, 0.0}, {128.0, 128.0, 0.0}};

    const auto squareBand = buildCurveBandGeometry(
      pts, false, xyPlane, CurveShapeParameters{32.0, CurveCornerStyle::Square, 4u}, grid);
    REQUIRE(squareBand.polygons2D.size() == 3u);
    for (const auto& poly : squareBand.polygons2D)
    {
      CHECK(isConvexCcwPolygon(poly));
      CHECK(poly.size() == 4u);
    }

    const auto roundedBand = buildCurveBandGeometry(
      pts, false, xyPlane, CurveShapeParameters{32.0, CurveCornerStyle::Rounded, 4u}, grid);
    // 2 straight pieces + 1 convex rounded corner fan brush (I + 5 arc vertices = 6 verts)
    REQUIRE(roundedBand.polygons2D.size() == 3u);
    bool foundCornerFan = false;
    for (const auto& poly : roundedBand.polygons2D)
    {
      CHECK(isConvexCcwPolygon(poly));
      if (poly.size() == 6u)
      {
        foundCornerFan = true;
      }
    }
    CHECK(foundCornerFan);

    // 45 degree bend scales faces proportionally (2 outer facets -> 1 convex 4-vert fan brush)
    const auto bend45Pts = std::vector<vm::vec3d>{
      {0.0, 0.0, 0.0}, {128.0, 0.0, 0.0}, {256.0, 128.0, 0.0}};
    const auto bend45 = buildCurveBandGeometry(
      bend45Pts,
      false,
      xyPlane,
      CurveShapeParameters{32.0, CurveCornerStyle::Rounded, 4u},
      grid);
    REQUIRE(bend45.polygons2D.size() == 3u);
    for (const auto& poly : bend45.polygons2D)
    {
      CHECK(isConvexCcwPolygon(poly));
      CHECK(poly.size() == 4u);
    }
  }

  SECTION("sharp 150 degree flat-cut mitre and rounded inner-corner fan")
  {
    auto grid = mdl::Grid{1}; // Grid 2 (fine)
    // Deflection 150 degrees (interior angle 30 degrees)
    const double rad = vm::to_radians(150.0);
    const auto outDir = vm::vec3d{std::cos(rad), std::sin(rad), 0.0};
    const auto pts =
      std::vector<vm::vec3d>{{0.0, 0.0, 0.0}, {160.0, 0.0, 0.0}, vm::vec3d{160.0, 0.0, 0.0} + 160.0 * outDir};

    const auto squareBand = buildCurveBandGeometry(
      pts, false, xyPlane, CurveShapeParameters{32.0, CurveCornerStyle::Square, 4u}, grid);
    REQUIRE(squareBand.polygons2D.size() == 3u);
    bool foundPentagon = false;
    for (const auto& poly : squareBand.polygons2D)
    {
      CHECK(isConvexCcwPolygon(poly));
      if (poly.size() == 5u)
      {
        foundPentagon = true;
      }
      // Flat cutoff caps the mitre so no vertex spikes far past the corner
      for (const auto& v : poly)
      {
        CHECK(v.x() <= 160.0 + 32.0);
      }
    }
    CHECK(foundPentagon);

    const auto roundedBand = buildCurveBandGeometry(
      pts, false, xyPlane, CurveShapeParameters{32.0, CurveCornerStyle::Rounded, 4u}, grid);
    // 2 straight pieces + 1 convex rounded corner fan brush (I + 8 arc vertices = 9 verts)
    REQUIRE(roundedBand.polygons2D.size() == 3u);
    bool foundRoundedFan = false;
    for (const auto& poly : roundedBand.polygons2D)
    {
      CHECK(isConvexCcwPolygon(poly));
      if (poly.size() >= 7u)
      {
        foundRoundedFan = true;
      }
    }
    CHECK(foundRoundedFan);
  }

  SECTION("thin shallow-angle corner merge")
  {
    auto grid = mdl::Grid{2}; // Grid 4 -> tauMin = 4.0
    // Very shallow ~2 degree bend: outer chord < 4.0 merges into bisector mitre
    const auto pts = std::vector<vm::vec3d>{
      {0.0, 0.0, 0.0}, {128.0, 0.0, 0.0}, {256.0, 4.0, 0.0}};

    const auto band = buildCurveBandGeometry(
      pts, false, xyPlane, CurveShapeParameters{32.0, CurveCornerStyle::Rounded, 4u}, grid);
    // Corner is merged: only the 2 straight segments remain, no thin corner sliver
    CHECK(band.polygons2D.size() == 2u);
    for (const auto& poly : band.polygons2D)
    {
      CHECK(isConvexCcwPolygon(poly));
    }
  }

  SECTION("short-segment setback clamping and bisector clip")
  {
    auto grid = mdl::Grid{1}; // Grid 2
    // Middle segment length (24) is shorter than sum of two 90 deg setbacks (16 + 16 = 32)
    const auto pts = std::vector<vm::vec3d>{
      {0.0, 0.0, 0.0},
      {128.0, 0.0, 0.0},
      {128.0, 24.0, 0.0},
      {0.0, 24.0, 0.0},
    };

    const auto band = buildCurveBandGeometry(
      pts, false, xyPlane, CurveShapeParameters{32.0, CurveCornerStyle::Square, 4u}, grid);
    // Middle straight piece drops (rem == 0), leaving 2 outer straights + 2 corners = 4 pieces
    CHECK(band.polygons2D.size() == 4u);
    for (const auto& poly : band.polygons2D)
    {
      CHECK(isConvexCcwPolygon(poly));
    }
  }

  SECTION("closed square and triangle loops")
  {
    auto grid = mdl::Grid{1}; // Grid 2
    const auto squarePts = std::vector<vm::vec3d>{
      {0.0, 0.0, 0.0},
      {128.0, 0.0, 0.0},
      {128.0, 128.0, 0.0},
      {0.0, 128.0, 0.0},
    };

    const auto squareLoop = buildCurveBandGeometry(
      squarePts,
      true,
      xyPlane,
      CurveShapeParameters{32.0, CurveCornerStyle::Square, 4u},
      grid);
    CHECK(squareLoop.polygons2D.size() == 8u);
    for (const auto& poly : squareLoop.polygons2D)
    {
      CHECK(isConvexCcwPolygon(poly));
    }

    const auto trianglePts = std::vector<vm::vec3d>{
      {0.0, 0.0, 0.0},
      {160.0, 0.0, 0.0},
      {80.0, 138.564, 0.0},
    };
    const auto triangleLoop = buildCurveBandGeometry(
      trianglePts,
      true,
      xyPlane,
      CurveShapeParameters{24.0, CurveCornerStyle::Rounded, 3u},
      grid);
    // 3 straight pieces + 3 single-brush convex rounded corners
    REQUIRE(triangleLoop.polygons2D.size() == 6u);
    size_t multiVertCorners = 0u;
    for (const auto& poly : triangleLoop.polygons2D)
    {
      CHECK(isConvexCcwPolygon(poly));
      if (poly.size() >= 5u)
      {
        ++multiVertCorners;
      }
    }
    CHECK(multiVertCorners == 3u);
  }

  SECTION("coarse grid snapping and outer-arc convexification")
  {
    auto grid = mdl::Grid{4}; // Grid 16 (coarse >= 4)
    REQUIRE(effectiveCurveSnapGrid(grid, 32.0) == Catch::Approx(16.0));

    const auto pts = std::vector<vm::vec3d>{
      {0.0, 0.0, 0.0}, {128.0, 0.0, 0.0}, {128.0, 128.0, 0.0}};
    const auto band = buildCurveBandGeometry(
      pts, false, xyPlane, CurveShapeParameters{32.0, CurveCornerStyle::Rounded, 4u}, grid);

    REQUIRE(band.polygons2D.size() >= 3u);
    for (size_t i = 0u; i < band.polygons2D.size(); ++i)
    {
      CHECK(isConvexCcwPolygon(band.polygons2D[i]));
      for (const auto& v3 : band.polygons3D[i])
      {
        CHECK(isOnGridStep(v3.x(), 16.0));
        CHECK(isOnGridStep(v3.y(), 16.0));
        CHECK(v3.z() == Catch::Approx(0.0));
      }
    }
  }

  SECTION("fine grid leaves generated offsets smooth")
  {
    auto grid = mdl::Grid{1}; // Grid 2 (< 4)
    CHECK(effectiveCurveSnapGrid(grid, 32.0) == Catch::Approx(0.0));

    const auto pts = std::vector<vm::vec3d>{
      {0.0, 0.0, 0.0}, {128.0, 0.0, 0.0}, {128.0, 128.0, 0.0}};
    const auto band = buildCurveBandGeometry(
      pts, false, xyPlane, CurveShapeParameters{32.0, CurveCornerStyle::Rounded, 4u}, grid);

    // Inner corner I = (112, 16), radius R = 32; intermediate arc points lie off integer grid
    bool foundNonGridArcPoint = false;
    for (const auto& poly : band.polygons3D)
    {
      for (const auto& v : poly)
      {
        if (!isOnGridStep(v.x(), 2.0) || !isOnGridStep(v.y(), 2.0))
        {
          foundNonGridArcPoint = true;
        }
      }
    }
    CHECK(foundNonGridArcPoint);
  }

  SECTION("narrow width step-down guard")
  {
    auto grid = mdl::Grid{4}; // Grid 16
    CHECK(effectiveCurveSnapGrid(grid, 32.0) == Catch::Approx(16.0));
    CHECK(effectiveCurveSnapGrid(grid, 16.0) == Catch::Approx(8.0));
    CHECK(effectiveCurveSnapGrid(grid, 12.0) == Catch::Approx(4.0));
    CHECK(effectiveCurveSnapGrid(grid, 3.0) == Catch::Approx(1.0));
    CHECK(effectiveCurveSnapGrid(grid, 1.5) == Catch::Approx(0.0));

    // Narrow band (width 8 on Grid 16) steps down to snap 4 and does not collapse
    const auto band = buildCurveBandGeometry(
      {{0.0, 0.0, 0.0}, {128.0, 0.0, 0.0}},
      false,
      xyPlane,
      CurveShapeParameters{8.0, CurveCornerStyle::Square, 4u},
      grid);
    REQUIRE(band.polygons2D.size() == 1u);
    CHECK(isConvexCcwPolygon(band.polygons2D.front()));
  }

  SECTION("shallow 12-segment arc merges to plain mitres without needle wedges")
  {
    auto arcPts = std::vector<vm::vec3d>{};
    arcPts.reserve(13u);
    auto cursor = vm::vec3d{0.0, 0.0, 0.0};
    arcPts.push_back(cursor);
    for (size_t i = 0u; i < 12u; ++i)
    {
      const double angle = vm::to_radians(static_cast<double>(i) * 7.5);
      cursor = cursor + 16.0 * vm::vec3d{std::cos(angle), std::sin(angle), 0.0};
      arcPts.push_back(cursor);
    }

    const auto params = CurveShapeParameters{32.0, CurveCornerStyle::Rounded, 4u};
    const double minApexRad = vm::to_radians(15.0);

    for (const int gridSizeExp : {0, 2}) // Grid 1 and Grid 4
    {
      auto grid = mdl::Grid{gridSizeExp};
      const auto band = buildCurveBandGeometry(arcPts, false, xyPlane, params, grid);

      // Every 7.5 deg bend is under half of (90 / 4) = 11.25 deg -> 12 mitred straights, 0 wedges
      REQUIRE(band.polygons2D.size() == 12u);
      for (size_t i = 0u; i < band.polygons2D.size(); ++i)
      {
        CHECK(isConvexCcwPolygon(band.polygons2D[i]));
        CHECK(minInteriorAngleRadians(band.polygons2D[i]) >= minApexRad);
        if (i + 1u < band.polygons2D.size())
        {
          CHECK(sharesExactEdge(band.polygons2D[i], band.polygons2D[i + 1u]));
        }
        for (size_t j = i + 1u; j < band.polygons2D.size(); ++j)
        {
          CHECK(polygonOverlapArea(band.polygons2D[i], band.polygons2D[j]) < 1e-4);
        }
      }
    }

    // Also verify when clicked points are snapped to Grid 4 first
    auto grid4 = mdl::Grid{2};
    auto snappedArcPts = std::vector<vm::vec3d>{};
    snappedArcPts.reserve(arcPts.size());
    for (const auto& pt : arcPts)
    {
      snappedArcPts.push_back(grid4.snap(pt, xyPlane));
    }
    const auto snappedBand =
      buildCurveBandGeometry(snappedArcPts, false, xyPlane, params, grid4);
    REQUIRE(snappedBand.polygons2D.size() >= 8u);
    for (size_t i = 0u; i < snappedBand.polygons2D.size(); ++i)
    {
      CHECK(isConvexCcwPolygon(snappedBand.polygons2D[i]));
      CHECK(minInteriorAngleRadians(snappedBand.polygons2D[i]) >= minApexRad);
      bool hasSharedNeighbor = false;
      for (size_t j = 0u; j < snappedBand.polygons2D.size(); ++j)
      {
        if (i == j)
        {
          continue;
        }
        if (sharesExactEdge(snappedBand.polygons2D[i], snappedBand.polygons2D[j]))
        {
          hasSharedNeighbor = true;
        }
        if (j > i)
        {
          CHECK(
            polygonOverlapArea(snappedBand.polygons2D[i], snappedBand.polygons2D[j])
            < 1e-4);
        }
      }
      CHECK(hasSharedNeighbor);
    }
  }

  SECTION("180 degree collinear reversal preserves full band width")
  {
    auto grid = mdl::Grid{4}; // Grid 16
    const auto pts = std::vector<vm::vec3d>{
      {0.0, 0.0, 0.0}, {128.0, 0.0, 0.0}, {64.0, 0.0, 0.0}};
    const auto band = buildCurveBandGeometry(
      pts, false, xyPlane, CurveShapeParameters{32.0, CurveCornerStyle::Rounded, 4u}, grid);

    REQUIRE(band.polygons2D.size() >= 3u);
    bool foundFullWidthFirstSeg = false;
    for (size_t i = 0u; i < band.polygons2D.size(); ++i)
    {
      CHECK(isConvexCcwPolygon(band.polygons2D[i]));
      const auto bounds = vm::bbox3d::build(band.polygons3D[i]);
      REQUIRE(bounds.has_value());
      if (bounds->min.x() == Catch::Approx(0.0))
      {
        CHECK(bounds->min.y() == Catch::Approx(-16.0));
        CHECK(bounds->max.y() == Catch::Approx(16.0));
        foundFullWidthFirstSeg = true;
      }
    }
    CHECK(foundFullWidthFirstSeg);
  }
}

TEST_CASE("CurveShapeTool")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  map.grid().setSize(4); // Grid 16

  auto& prefs = PreferenceManager::instance();
  prefs.resetToDefault(Preferences::GroupBrushesCreatedByShapeTool);
  const auto restoreGroupPref = kdl::invoke_later{[&]() {
    prefs.resetToDefault(Preferences::GroupBrushesCreatedByShapeTool);
  }};

  auto tool = CurveShapeTool{document};
  auto controller2D = CurveShapeToolController2D{tool};
  auto controller3D = CurveShapeToolController3D{tool};

  const auto viewport = gl::Camera::Viewport{0, 0, 800, 600};

  SECTION("2D clicks, closing loop, local undo and redo")
  {
    REQUIRE(tool.activate());

    auto camXY = gl::OrthographicCamera{
      1.0f,
      8000.0f,
      viewport,
      vm::vec3f{64.0f, 64.0f, 512.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};

    const auto click2D = [&](const vm::vec3d& pt) {
      const auto sp = worldToScreen(camXY, viewport, pt);
      auto st = makeInputStateAt(camXY, map, sp);
      st.mouseDown(MouseButtons::Left);
      const bool handled = controller2D.mouseClick(st);
      st.mouseUp(MouseButtons::Left);
      return handled;
    };

    REQUIRE(click2D({0.0, 0.0, 0.0}));
    CHECK(tool.points().size() == 1u);
    CHECK(tool.bandGeometry().polygons2D.empty());

    REQUIRE(click2D({128.0, 0.0, 0.0}));
    CHECK(tool.points().size() == 2u);
    CHECK(tool.bandGeometry().polygons2D.size() == 1u);

    REQUIRE(click2D({128.0, 128.0, 0.0}));
    CHECK(tool.points().size() == 3u);
    CHECK_FALSE(tool.closed());
    CHECK(tool.bandGeometry().polygons2D.size() >= 3u);

    // Click near P0 to close loop
    REQUIRE(click2D({0.0, 0.0, 0.0}));
    CHECK(tool.closed());
    CHECK(tool.points().size() == 3u);

    // Local undo / redo
    REQUIRE(tool.canUndo());
    REQUIRE(tool.undo());
    CHECK_FALSE(tool.closed());
    REQUIRE(tool.undo());
    CHECK(tool.points().size() == 2u);

    REQUIRE(tool.canRedo());
    REQUIRE(tool.redo());
    CHECK(tool.points().size() == 3u);
    REQUIRE(tool.redo());
    CHECK(tool.closed());
  }

  SECTION("3D empty-space fallback plane and brush-face plane")
  {
    REQUIRE(tool.activate());

    auto cam3D = gl::PerspectiveCamera{
      90.0f,
      1.0f,
      8000.0f,
      viewport,
      vm::vec3f{0.0f, -200.0f, 200.0f},
      vm::normalize(vm::vec3f{0.0f, 200.0f, -200.0f}),
      vm::normalize(vm::vec3f{0.0f, 200.0f, 200.0f})};

    // Click empty space -> horizontal fallback plane at z = 0
    {
      const auto sp = worldToScreen(cam3D, viewport, {0.0, 0.0, 0.0});
      auto st = makeInputStateAt(cam3D, map, sp);
      st.mouseDown(MouseButtons::Left);
      REQUIRE(controller3D.mouseClick(st));
      st.mouseUp(MouseButtons::Left);
    }
    REQUIRE(tool.plane().has_value());
    CHECK(tool.plane()->normal == vm::vec3d{0.0, 0.0, 1.0});
    CHECK(tool.points().front().z() == Catch::Approx(0.0));

    // Add a brush with top face at z = 64, clear curve, click brush top -> locks z = 64
    tool.clearCurve();
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* floorBrush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-128.0, -128.0, 0.0}, {128.0, 128.0, 64.0}}, "stone")
      | kdl::value()};
    REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), {floorBrush}}}).empty());

    {
      const auto sp = worldToScreen(cam3D, viewport, {0.0, 0.0, 64.0});
      auto st = makeInputStateAt(cam3D, map, sp);
      REQUIRE(!st.pickResult().empty());
      st.mouseDown(MouseButtons::Left);
      REQUIRE(controller3D.mouseClick(st));
      st.mouseUp(MouseButtons::Left);
    }
    REQUIRE(tool.plane().has_value());
    CHECK(tool.points().front().z() == Catch::Approx(64.0));
  }

  SECTION("Shift+drag extrusion preview, Enter commit, single undo step and grouping")
  {
    REQUIRE(tool.activate());
    tool.setWidth(32.0);
    tool.setCornerStyle(CurveCornerStyle::Square);

    auto camXY = gl::OrthographicCamera{
      1.0f,
      8000.0f,
      viewport,
      vm::vec3f{64.0f, 64.0f, 512.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};

    const auto xyPlane = vm::horizontal_plane(vm::vec3d{0.0, 0.0, 0.0});
    REQUIRE(tool.addPoint({0.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 128.0, 0.0}, xyPlane));

    // Enter on flat line does nothing and sets hint flag
    CHECK_FALSE(tool.commitBrushes());
    CHECK(tool.needsExtrudeHint());
    CHECK(map.worldNode().defaultLayer()->childCount() == 0u);

    // Plain (non-Shift) drag is rejected (Trap 6)
    const auto bandScreenPos = worldToScreen(camXY, viewport, {64.0, 0.0, 0.0});
    {
      auto plainDrag = makeInputStateAt(camXY, map, bandScreenPos);
      plainDrag.mouseDown(MouseButtons::Left);
      CHECK(controller2D.acceptMouseDrag(plainDrag) == nullptr);
    }

    // Shift+left drag in face-on 2D view extrudes live preview (Trap 2)
    auto dragStart = makeInputStateAt(camXY, map, bandScreenPos);
    dragStart.mouseDown(MouseButtons::Left);
    dragStart.setModifierKeys(ModifierKeys::Shift);
    auto tracker = controller2D.acceptMouseDrag(dragStart);
    REQUIRE(tracker != nullptr);
    CHECK_FALSE(tracker->needsPickResult());

    // Drag upward by 64 pixels
    const auto dragMovedPos = vm::vec2f{bandScreenPos.x(), bandScreenPos.y() - 64.0f};
    auto dragMove = makeInputStateAt(camXY, map, dragMovedPos);
    dragMove.mouseDown(MouseButtons::Left);
    dragMove.setModifierKeys(ModifierKeys::Shift);
    REQUIRE(tracker->update(dragMove));
    tracker->end(dragMove);

    // Preview stays live after Shift+drag release; nothing added to map yet
    CHECK(tool.extrudeHeight() > 0.0);
    CHECK(tool.hasBrushes());
    CHECK(tool.builtBrushCount() == 3u);
    CHECK(map.worldNode().defaultLayer()->childCount() == 0u);

    // Commit on Enter creates brushes in one undo step grouped under "Curve"
    REQUIRE(tool.commitBrushes());
    CHECK_FALSE(tool.hasBrushes());
    CHECK(tool.points().empty());
    CHECK_FALSE(tool.canUndo()); // local history cleared so Ctrl+Z undoes map transaction

    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Create Brush");
    REQUIRE(map.selection().groups.size() == 1u);
    const auto* groupNode = map.selection().groups.front();
    CHECK(groupNode->name() == "Curve");
    CHECK(groupNode->childCount() == 3u);

    // Single undo removes the entire created curve group
    map.undoCommand();
    CHECK(map.worldNode().defaultLayer()->childCount() == 0u);
  }

  SECTION("Escape step-back sequence and inactive cancel guard")
  {
    // Inactive tool must never intercept cancel() (Trap 1)
    CHECK_FALSE(tool.active());
    CHECK_FALSE(controller2D.cancel());
    CHECK_FALSE(controller3D.cancel());

    REQUIRE(tool.activate());
    const auto xyPlane = vm::horizontal_plane(vm::vec3d{0.0, 0.0, 0.0});
    REQUIRE(tool.addPoint({0.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 128.0, 0.0}, xyPlane));
    REQUIRE(tool.closeCurve());
    tool.commitExtrudeHeight(0.0, 64.0);
    REQUIRE(tool.hasBrushes());

    // 1st Esc (A5): cancels the entire in-progress curve and extrusion in one step
    CHECK(controller2D.cancel());
    CHECK(tool.extrudeHeight() == Catch::Approx(0.0));
    CHECK_FALSE(tool.hasBrushes());
    CHECK_FALSE(tool.closed());
    CHECK(tool.points().empty());
    CHECK_FALSE(tool.plane().has_value());

    // 2nd Esc: nothing left -> returns false so ToolBox deactivates the tool
    CHECK_FALSE(controller2D.cancel());
    // Clear Curve stays undoable via Ctrl+Z while the tool remains active, then clears on deactivate
    CHECK(tool.canUndo());
    CHECK_FALSE(tool.canRedo());
    CHECK(tool.deactivate());
    CHECK_FALSE(tool.canUndo());
    CHECK_FALSE(tool.canRedo());
  }

  SECTION("3D empty-space first click farther than 8192 units is refused with hint")
  {
    REQUIRE(tool.activate());

    auto cam3DFar = gl::PerspectiveCamera{
      90.0f,
      1.0f,
      32768.0f,
      viewport,
      vm::vec3f{0.0f, 0.0f, 100.0f},
      vm::normalize(vm::vec3f{0.0f, 200.0f, -1.0f}),
      vm::normalize(vm::vec3f{0.0f, 1.0f, 200.0f})};

    // Center ray hits z = 0 around y = 20000 (> 8192 from camera)
    {
      auto st = makeInputStateAt(cam3DFar, map, vm::vec2f{400.0f, 300.0f});
      st.mouseDown(MouseButtons::Left);
      CHECK_FALSE(controller3D.mouseClick(st));
      st.mouseUp(MouseButtons::Left);
    }
    CHECK(tool.points().empty());
    CHECK_FALSE(tool.plane().has_value());
    CHECK(tool.farClickHint());

    // Clicking nearer clears the hint and places the first point
    auto cam3DNear = gl::PerspectiveCamera{
      90.0f,
      1.0f,
      8000.0f,
      viewport,
      vm::vec3f{0.0f, -200.0f, 200.0f},
      vm::normalize(vm::vec3f{0.0f, 200.0f, -200.0f}),
      vm::normalize(vm::vec3f{0.0f, 200.0f, 200.0f})};
    {
      const auto sp = worldToScreen(cam3DNear, viewport, {0.0, 0.0, 0.0});
      auto st = makeInputStateAt(cam3DNear, map, sp);
      st.mouseDown(MouseButtons::Left);
      REQUIRE(controller3D.mouseClick(st));
      st.mouseUp(MouseButtons::Left);
    }
    CHECK(tool.points().size() == 1u);
    CHECK_FALSE(tool.farClickHint());
  }

  SECTION("3D face-on Shift+drag uses face-on fallback without full-map pick")
  {
    REQUIRE(tool.activate());
    tool.setWidth(32.0);
    const auto xyPlane = vm::horizontal_plane(vm::vec3d{0.0, 0.0, 0.0});
    REQUIRE(tool.addPoint({0.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 0.0, 0.0}, xyPlane));

    auto cam3DTop = gl::PerspectiveCamera{
      90.0f,
      1.0f,
      8000.0f,
      viewport,
      vm::vec3f{64.0f, 0.0f, 512.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};

    const auto bandSp = worldToScreen(cam3DTop, viewport, {64.0, 0.0, 0.0});
    auto dragStart = makeInputStateAt(cam3DTop, map, bandSp);
    dragStart.mouseDown(MouseButtons::Left);
    dragStart.setModifierKeys(ModifierKeys::Shift);

    auto tracker = controller3D.acceptMouseDrag(dragStart);
    REQUIRE(tracker != nullptr);
    CHECK_FALSE(tracker->needsPickResult());

    const auto movedSp = vm::vec2f{bandSp.x(), bandSp.y() - 64.0f};
    auto dragMove = makeInputStateAt(cam3DTop, map, movedSp);
    dragMove.mouseDown(MouseButtons::Left);
    dragMove.setModifierKeys(ModifierKeys::Shift);
    REQUIRE(tracker->update(dragMove));
    tracker->end(dragMove);

    CHECK(tool.extrudeHeight() > 0.0);
    CHECK(tool.hasBrushes());
  }

  SECTION("extruded preview brushes resolve current material on faces")
  {
    auto materials = std::vector<gl::Material>{};
    materials.emplace_back("curve_preview_mat", gl::createTextureResource(gl::Texture{4, 4}));
    auto collections = std::vector<gl::MaterialCollection>{};
    collections.emplace_back(std::move(materials));
    map.materialManager().setMaterialCollections(std::move(collections));

    const auto* mat = map.materialManager().material("curve_preview_mat");
    REQUIRE(mat != nullptr);
    CHECK(mat->usageCount() == 0u);

    map.setCurrentMaterialName("curve_preview_mat");
    REQUIRE(tool.activate());
    const auto xyPlane = vm::horizontal_plane(vm::vec3d{0.0, 0.0, 0.0});
    REQUIRE(tool.addPoint({0.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 0.0, 0.0}, xyPlane));
    tool.commitExtrudeHeight(0.0, 64.0);

    REQUIRE(tool.hasBrushes());
    CHECK(tool.builtBrushCount() == 1u);
    CHECK(map.worldNode().defaultLayer()->childCount() == 0u);
    // All 6 faces of the uncommitted cuboid preview brush reference the resolved material
    CHECK(mat->usageCount() == 6u);

    // Changing the game path notifies materialCollectionsWillChange before clearing
    // materials, so CurveShapeTool releases all AssetReferences before destruction.
    size_t willChangeObserved = 0u;
    size_t didChangeObserved = 0u;
    auto conn = NotifierConnection{};
    conn += document.materialCollectionsWillChangeNotifier.connect([&]() {
      ++willChangeObserved;
      CHECK_FALSE(tool.hasBrushes());
      CHECK(mat->usageCount() == 0u);
    });
    conn += document.materialCollectionsDidChangeNotifier.connect(
      [&]() { ++didChangeObserved; });

    map.setGamePath(map.gamePath() / "changed_curve_game_path");
    CHECK(willChangeObserved == 1u);
    CHECK(didChangeObserved == 1u);
    CHECK(tool.hasBrushes());
    CHECK(tool.builtBrushCount() == 1u);

    tool.clearCurve();
  }

  SECTION("sub-0.25 extrusion produces no sliver brushes")
  {
    if (map.grid().snap())
    {
      map.grid().toggleSnap();
    }
    REQUIRE(tool.activate());
    const auto xyPlane = vm::horizontal_plane(vm::vec3d{0.0, 0.0, 0.0});
    REQUIRE(tool.addPoint({0.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 0.0, 0.0}, xyPlane));

    tool.setExtrudeHeightPreview(0.1);
    CHECK_FALSE(tool.isExtruded());
    CHECK_FALSE(tool.hasBrushes());
    CHECK_FALSE(tool.commitBrushes());
    CHECK(tool.needsExtrudeHint());

    tool.commitExtrudeHeight(0.0, 0.1);
    CHECK(tool.extrudeHeight() == Catch::Approx(0.0));
    CHECK_FALSE(tool.hasBrushes());

    tool.commitExtrudeHeight(0.0, 0.25);
    CHECK(tool.isExtruded());
    CHECK(tool.hasBrushes());
    CHECK(tool.builtBrushCount() == 1u);
  }

  SECTION("3D Shift+drag grabs extruded side faces and modifierKeyChange updates hover")
  {
    REQUIRE(tool.activate());
    tool.setWidth(32.0);
    const auto xyPlane = vm::horizontal_plane(vm::vec3d{0.0, 0.0, 0.0});
    REQUIRE(tool.addPoint({0.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 0.0, 0.0}, xyPlane));
    tool.commitExtrudeHeight(0.0, 256.0);
    REQUIRE(tool.hasBrushes());

    // Side-on horizontal camera at z = 128: ray misses both z = 0 and z = 256 cap planes
    auto cam3DSide = gl::PerspectiveCamera{
      90.0f,
      1.0f,
      8000.0f,
      viewport,
      vm::vec3f{64.0f, -200.0f, 128.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f},
      vm::vec3f{0.0f, 0.0f, 1.0f}};

    const auto wallSp = worldToScreen(cam3DSide, viewport, {64.0, -16.0, 128.0});
    auto stNoShift = makeInputStateAt(cam3DSide, map, wallSp);
    const auto sideHit = tool.pickFlatBand(stNoShift.pickRay());
    REQUIRE(sideHit.has_value());
    CHECK(sideHit->z() == Catch::Approx(128.0));

    controller3D.modifierKeyChange(stNoShift);
    CHECK_FALSE(controller3D.shiftHoverBand());

    auto stShift = stNoShift;
    stShift.setModifierKeys(ModifierKeys::Shift);
    controller3D.modifierKeyChange(stShift);
    CHECK(controller3D.shiftHoverBand());

    auto dragStart = stShift;
    dragStart.mouseDown(MouseButtons::Left);
    auto tracker = controller3D.acceptMouseDrag(dragStart);
    REQUIRE(tracker != nullptr);
    CHECK_FALSE(tracker->needsPickResult());

    const auto dragMovedSp = vm::vec2f{wallSp.x(), wallSp.y() - 48.0f};
    auto dragMove = makeInputStateAt(cam3DSide, map, dragMovedSp);
    dragMove.mouseDown(MouseButtons::Left);
    dragMove.setModifierKeys(ModifierKeys::Shift);
    REQUIRE(tracker->update(dragMove));
    tracker->end(dragMove);

    CHECK(tool.extrudeHeight() > 256.0);
  }

  SECTION("hover state clears on closeCurve, Esc below 3 points, clearCurve, and reactivation")
  {
    REQUIRE(tool.activate());

    auto camXY = gl::OrthographicCamera{
      1.0f,
      8000.0f,
      viewport,
      vm::vec3f{64.0f, 64.0f, 512.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};

    const auto xyPlane = vm::horizontal_plane(vm::vec3d{0.0, 0.0, 0.0});
    REQUIRE(tool.addPoint({0.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 128.0, 0.0}, xyPlane));

    // Hover start vertex P0 in 2D pane
    const auto sp0 = worldToScreen(camXY, viewport, {0.0, 0.0, 0.0});
    auto hoverStart = makeInputStateAt(camXY, map, sp0);
    controller2D.mouseMove(hoverStart);
    REQUIRE(controller2D.hoverPoint().has_value());
    REQUIRE(controller2D.hoveringStartPoint());

    // Closing the curve clears hoverPoint and hoveringStartPoint without moving the mouse
    hoverStart.mouseDown(MouseButtons::Left);
    REQUIRE(controller2D.mouseClick(hoverStart));
    CHECK(tool.closed());
    CHECK_FALSE(controller2D.hoverPoint().has_value());
    CHECK_FALSE(controller2D.hoveringStartPoint());

    // Reopen via Backspace/removeLastPoint, re-hover start point, then drop below 3 points
    REQUIRE(tool.removeLastPoint()); // opens loop
    CHECK_FALSE(tool.closed());
    auto hoverAgain = makeInputStateAt(camXY, map, sp0);
    controller2D.mouseMove(hoverAgain);
    REQUIRE(controller2D.hoveringStartPoint());

    REQUIRE(tool.removeLastPoint()); // removes 3rd point -> 2 points left
    CHECK(tool.points().size() == 2u);
    CHECK_FALSE(controller2D.hoveringStartPoint());

    // Hover in 2D pane, then Esc cancels the curve and clears hover state
    const auto spMid = worldToScreen(camXY, viewport, {64.0, 64.0, 0.0});
    auto hoverMid = makeInputStateAt(camXY, map, spMid);
    controller2D.mouseMove(hoverMid);
    REQUIRE(controller2D.hoverPoint().has_value());

    REQUIRE(controller2D.cancel());
    CHECK(tool.points().empty());
    CHECK_FALSE(controller2D.hoverPoint().has_value());
    CHECK_FALSE(controller2D.hoveringStartPoint());
    CHECK_FALSE(controller2D.shiftHoverBand());

    // Hover again then deactivate -> clears stale hoverPoint
    controller2D.mouseMove(hoverMid);
    REQUIRE(controller2D.hoverPoint().has_value());
    REQUIRE(tool.deactivate());
    CHECK_FALSE(controller2D.hoverPoint().has_value());
    CHECK_FALSE(controller2D.hoveringStartPoint());
    CHECK_FALSE(controller2D.shiftHoverBand());

    REQUIRE(tool.activate());
    CHECK_FALSE(controller2D.hoverPoint().has_value());
  }

  SECTION("brush-tracking inactive without selected brushes, active on any brush when >= 1 brush is selected")
  {
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushA = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{-128.0, -128.0, 0.0}, {-16.0, 128.0, 64.0}}, "stone")
      | kdl::value()};
    auto* brushB = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{16.0, -128.0, 0.0}, {128.0, 128.0, 128.0}}, "stone")
      | kdl::value()};
    REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushA, brushB}}}).empty());

    auto cam3D = gl::PerspectiveCamera{
      90.0f,
      1.0f,
      8000.0f,
      viewport,
      vm::vec3f{0.0f, -320.0f, 320.0f},
      vm::normalize(vm::vec3f{0.0f, 320.0f, -256.0f}),
      vm::normalize(vm::vec3f{0.0f, 256.0f, 320.0f})};

    const auto click3D = [&](const vm::vec3d& target) {
      const auto sp = worldToScreen(cam3D, viewport, target);
      auto st = makeInputStateAt(cam3D, map, sp);
      st.mouseDown(MouseButtons::Left);
      const bool ok = controller3D.mouseClick(st);
      st.mouseUp(MouseButtons::Left);
      return ok;
    };

    // No brush selected -> brush-tracking inactive; 2nd click stays on 1st click's locked plane
    mdl::deselectAll(map);
    REQUIRE(tool.activate());
    CHECK_FALSE(tool.isBrushTrackingActive());

    REQUIRE(click3D({-64.0, 0.0, 64.0}));
    REQUIRE(tool.points().size() == 1u);
    CHECK(tool.points()[0].z() == Catch::Approx(64.0));

    REQUIRE(click3D({64.0, 0.0, 128.0}));
    REQUIRE(tool.points().size() == 2u);
    CHECK(tool.points()[1].z() == Catch::Approx(64.0));
    CHECK(tool.isCoplanar());

    // Select ONLY brushA -> brush-tracking active and picks ANY brush (including unselected brushB)
    tool.clearCurve();
    mdl::selectNodes(map, {brushA});
    CHECK(tool.isBrushTrackingActive());

    // Hover over unselected brushB reports live brush hover point + normal
    {
      const auto spB = worldToScreen(cam3D, viewport, {64.0, 0.0, 128.0});
      auto hoverSt = makeInputStateAt(cam3D, map, spB);
      controller3D.mouseMove(hoverSt);
      REQUIRE(controller3D.hoverPoint().has_value());
      REQUIRE(controller3D.hoverNormal().has_value());
      CHECK(controller3D.hoverOnBrush());
      CHECK(controller3D.hoverPoint()->z() == Catch::Approx(128.0));
      CHECK(controller3D.hoverNormal()->z() == Catch::Approx(1.0));
    }

    REQUIRE(click3D({-64.0, 0.0, 64.0}));
    REQUIRE(click3D({64.0, 0.0, 128.0}));
    REQUIRE(tool.points().size() == 2u);
    CHECK(tool.points()[0].z() == Catch::Approx(64.0));
    CHECK(tool.points()[1].z() == Catch::Approx(128.0));
    CHECK_FALSE(tool.isCoplanar());
  }

  SECTION("brush-tracking keeps face normal coplanar and stores vertex/edge seam normals")
  {
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* cube = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0.0, 0.0, 0.0}, {128.0, 128.0, 128.0}}, "stone")
      | kdl::value()};
    REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), {cube}}}).empty());
    mdl::selectNodes(map, {cube});

    const auto camPos = vm::vec3f{-160.0f, -160.0f, 280.0f};
    const auto camDir = vm::normalize(vm::vec3f{64.0f, 64.0f, 64.0f} - camPos);
    const auto camRight = vm::normalize(vm::cross(camDir, vm::vec3f{0.0f, 0.0f, 1.0f}));
    const auto camUp = vm::normalize(vm::cross(camRight, camDir));
    auto cam3D = gl::PerspectiveCamera{90.0f, 1.0f, 8000.0f, viewport, camPos, camDir, camUp};

    const auto click3D = [&](const vm::vec3d& target) {
      const auto sp = worldToScreen(cam3D, viewport, target);
      auto st = makeInputStateAt(cam3D, map, sp);
      REQUIRE(!st.pickResult().empty());
      st.mouseDown(MouseButtons::Left);
      const bool ok = controller3D.mouseClick(st);
      st.mouseUp(MouseButtons::Left);
      return ok;
    };

    REQUIRE(tool.activate());
    REQUIRE(tool.isBrushTrackingActive());

    // Click top face interior -> exact top face normal (0, 0, 1), no seam normal
    REQUIRE(click3D({64.0, 64.0, 128.0}));
    REQUIRE(tool.points().size() == 1u);
    CHECK(tool.points()[0].x() == Catch::Approx(64.0));
    CHECK(tool.points()[0].y() == Catch::Approx(64.0));
    CHECK(tool.points()[0].z() == Catch::Approx(128.0));
    CHECK(tool.pointNormalAt(0u).x() == Catch::Approx(0.0).margin(1e-4));
    CHECK(tool.pointNormalAt(0u).y() == Catch::Approx(0.0).margin(1e-4));
    CHECK(tool.pointNormalAt(0u).z() == Catch::Approx(1.0).margin(1e-4));
    CHECK_FALSE(tool.pointSeamNormalAt(0u).has_value());

    // Click right near corner vertex (0, 0, 128) -> snaps to exact vertex, preserves
    // face normal (0, 0, 1) and coplanarity while storing seam normal normalize(-1, -1, 1)
    REQUIRE(click3D({0.5, 0.5, 128.0}));
    REQUIRE(tool.points().size() == 2u);
    CHECK(tool.points()[1].x() == Catch::Approx(0.0).margin(1e-4));
    CHECK(tool.points()[1].y() == Catch::Approx(0.0).margin(1e-4));
    CHECK(tool.points()[1].z() == Catch::Approx(128.0).margin(1e-4));
    CHECK(tool.pointNormalAt(1u).z() == Catch::Approx(1.0).margin(1e-4));
    REQUIRE(tool.pointSeamNormalAt(1u).has_value());
    const auto expectedVertexNormal = vm::normalize(vm::vec3d{-1.0, -1.0, 1.0});
    CHECK(tool.pointSeamNormalAt(1u)->x() == Catch::Approx(expectedVertexNormal.x()).margin(1e-4));
    CHECK(tool.pointSeamNormalAt(1u)->y() == Catch::Approx(expectedVertexNormal.y()).margin(1e-4));
    CHECK(tool.pointSeamNormalAt(1u)->z() == Catch::Approx(expectedVertexNormal.z()).margin(1e-4));
    CHECK(tool.isCoplanar());

    // Orthogonal extrusion builds clean coplanar brush(es)
    tool.commitExtrudeHeight(0.0, 32.0);
    CHECK(tool.hasBrushes());
    CHECK(tool.builtBrushCount() == 1u);
    CHECK(tool.skippedBrushCount() == 0u);

    // Click near top-front edge (y = 0, z = 128) -> snaps to edge with face normal (0, 0, 1)
    // and seam normal normalize(0, -1, 1)
    tool.clearCurve();
    REQUIRE(click3D({64.0, 0.5, 128.0}));
    REQUIRE(tool.points().size() == 1u);
    CHECK(tool.points()[0].y() == Catch::Approx(0.0).margin(1e-4));
    CHECK(tool.points()[0].z() == Catch::Approx(128.0).margin(1e-4));
    CHECK(tool.pointNormalAt(0u).z() == Catch::Approx(1.0).margin(1e-4));
    REQUIRE(tool.pointSeamNormalAt(0u).has_value());
    const auto expectedEdgeNormal = vm::normalize(vm::vec3d{0.0, -1.0, 1.0});
    CHECK(tool.pointSeamNormalAt(0u)->x() == Catch::Approx(expectedEdgeNormal.x()).margin(1e-4));
    CHECK(tool.pointSeamNormalAt(0u)->y() == Catch::Approx(expectedEdgeNormal.y()).margin(1e-4));
    CHECK(tool.pointSeamNormalAt(0u)->z() == Catch::Approx(expectedEdgeNormal.z()).margin(1e-4));
  }

  SECTION("non-coplanar multi-face curve tracking builds valid positive-volume brushes")
  {
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* cube = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0.0, 0.0, 0.0}, {128.0, 128.0, 128.0}}, "stone")
      | kdl::value()};
    REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), {cube}}}).empty());
    mdl::selectNodes(map, {cube});

    REQUIRE(tool.activate());
    tool.setWidth(32.0);
    tool.setCornerStyle(CurveCornerStyle::Square);

    const auto topPlane = vm::plane3d{vm::vec3d{0.0, 0.0, 128.0}, vm::vec3d{0.0, 0.0, 1.0}};
    const auto frontPlane = vm::plane3d{vm::vec3d{0.0, 0.0, 0.0}, vm::vec3d{0.0, -1.0, 0.0}};
    const auto foldNormal = vm::normalize(vm::vec3d{0.0, -1.0, 1.0});

    REQUIRE(tool.addPoint({64.0, 96.0, 128.0}, topPlane, vm::vec3d{0.0, 0.0, 1.0}));
    REQUIRE(tool.addPoint({64.0, 0.0, 128.0}, topPlane, foldNormal));
    REQUIRE(tool.addPoint({64.0, 0.0, 32.0}, frontPlane, vm::vec3d{0.0, -1.0, 0.0}));

    CHECK_FALSE(tool.isCoplanar());
    CHECK(tool.bandGeometry().polygons3D.size() == 2u);

    // Flat ribbon pick works on both the top segment and the vertical wall segment
    CHECK(tool.pickFlatBand(vm::ray3d{{64.0, 48.0, 256.0}, {0.0, 0.0, -1.0}}).has_value());
    CHECK(tool.pickFlatBand(vm::ray3d{{64.0, -128.0, 64.0}, {0.0, 1.0, 0.0}}).has_value());

    tool.commitExtrudeHeight(0.0, 32.0);
    REQUIRE(tool.hasBrushes());
    CHECK(tool.builtBrushCount() >= 2u);
    CHECK(tool.skippedBrushCount() == 0u);

    setPref(Preferences::GroupBrushesCreatedByShapeTool, false);
    REQUIRE(tool.commitBrushes());
    REQUIRE(map.selection().brushes.size() >= 2u);
    for (const auto* createdBrush : map.selection().brushes)
    {
      CHECK(createdBrush->brush().faceCount() >= 4u);
      const auto sz = createdBrush->logicalBounds().size();
      CHECK(sz.x() > 1.0);
      CHECK(sz.y() > 1.0);
      CHECK(sz.z() > 1.0);
    }
  }

  SECTION("extrusion orientations Orthogonal, X, Y, Z extrude along exact expected axes")
  {
    setPref(Preferences::GroupBrushesCreatedByShapeTool, false);
    map.grid().setSize(1); // Grid 2 (fine, un-quantized band offsets on tilted plane)
    REQUIRE(tool.activate());
    tool.setWidth(32.0);
    tool.setCornerStyle(CurveCornerStyle::Square);

    // 45-degree sloped plane with normal (1, 0, 1)/sqrt(2)
    const auto rampNormal = vm::normalize(vm::vec3d{1.0, 0.0, 1.0});
    const auto rampPlane = vm::plane3d{vm::vec3d{0.0, 0.0, 0.0}, rampNormal};
    const double halfWidthProj = 16.0 * std::sqrt(0.5); // ~11.3137

    const auto commitAndGetBounds = [&](const CurveExtrudeOrientation orient) {
      tool.clearCurve();
      tool.setExtrudeOrientation(orient);
      REQUIRE(tool.addPoint({0.0, 0.0, 0.0}, rampPlane));
      REQUIRE(tool.addPoint({0.0, 128.0, 0.0}, rampPlane));
      tool.commitExtrudeHeight(0.0, 32.0);
      REQUIRE(tool.hasBrushes());
      REQUIRE(tool.builtBrushCount() == 1u);
      REQUIRE(tool.commitBrushes());
      REQUIRE(map.selection().brushes.size() == 1u);
      const auto bounds = map.selection().brushes.front()->logicalBounds();
      map.undoCommand();
      return bounds;
    };

    // Orthogonal: extends along (+1, 0, +1)/sqrt(2) by 32
    {
      const auto b = commitAndGetBounds(CurveExtrudeOrientation::Orthogonal);
      CHECK(b.min.x() == Catch::Approx(-halfWidthProj).margin(0.5));
      CHECK(b.max.x() == Catch::Approx(halfWidthProj + 32.0 * std::sqrt(0.5)).margin(0.5));
      CHECK(b.min.z() == Catch::Approx(-halfWidthProj).margin(0.5));
      CHECK(b.max.z() == Catch::Approx(halfWidthProj + 32.0 * std::sqrt(0.5)).margin(0.5));
    }

    // X: extends strictly along +X by 32 (Z unchanged)
    {
      const auto b = commitAndGetBounds(CurveExtrudeOrientation::X);
      CHECK(b.max.x() == Catch::Approx(halfWidthProj + 32.0).margin(0.5));
      CHECK(b.max.z() == Catch::Approx(halfWidthProj).margin(0.5));
    }

    // Z: extends strictly along +Z by 32 (X unchanged)
    {
      const auto b = commitAndGetBounds(CurveExtrudeOrientation::Z);
      CHECK(b.max.z() == Catch::Approx(halfWidthProj + 32.0).margin(0.5));
      CHECK(b.max.x() == Catch::Approx(halfWidthProj).margin(0.5));
    }

    // Y on vertical XZ plane (normal = +Y): extends strictly along +Y by 32
    {
      tool.clearCurve();
      tool.setExtrudeOrientation(CurveExtrudeOrientation::Y);
      const auto xzPlane = vm::plane3d{vm::vec3d{0.0, 0.0, 0.0}, vm::vec3d{0.0, 1.0, 0.0}};
      REQUIRE(tool.addPoint({0.0, 0.0, 0.0}, xzPlane));
      REQUIRE(tool.addPoint({128.0, 0.0, 0.0}, xzPlane));
      tool.commitExtrudeHeight(0.0, 32.0);
      REQUIRE(tool.hasBrushes());
      REQUIRE(tool.commitBrushes());
      REQUIRE(map.selection().brushes.size() == 1u);
      const auto b = map.selection().brushes.front()->logicalBounds();
      CHECK(b.min.y() == Catch::Approx(0.0).margin(1e-3));
      CHECK(b.max.y() == Catch::Approx(32.0).margin(1e-3));
      map.undoCommand();
    }

    // Degenerate parallel extrusion (X on horizontal XY plane): skips gracefully without crash
    {
      tool.clearCurve();
      const auto xyPlane = vm::horizontal_plane(vm::vec3d{0.0, 0.0, 0.0});
      REQUIRE(tool.addPoint({0.0, 0.0, 0.0}, xyPlane));
      REQUIRE(tool.addPoint({128.0, 0.0, 0.0}, xyPlane));
      tool.setExtrudeOrientation(CurveExtrudeOrientation::X);
      tool.commitExtrudeHeight(0.0, 32.0);
      CHECK_FALSE(tool.hasBrushes());
      CHECK(tool.builtBrushCount() == 0u);
      CHECK(tool.skippedBrushCount() == 1u);
    }
  }

  SECTION("mouse wheel adjusts width and Shift+Scroll cycles extrusion orientation")
  {
    auto cam3D = gl::PerspectiveCamera{
      90.0f,
      1.0f,
      8000.0f,
      viewport,
      vm::vec3f{64.0f, -200.0f, 200.0f},
      vm::normalize(vm::vec3f{0.0f, 200.0f, -200.0f}),
      vm::normalize(vm::vec3f{0.0f, 200.0f, 200.0f})};

    const auto makeScrollInput =
      [&](const float scrollX, const float scrollY, const ModifierKeyState mods) {
        auto st = makeInputStateAt(cam3D, map, vm::vec2f{400.0f, 300.0f});
        st.setModifierKeys(mods);
        st.scroll(ScrollSource::Mouse, scrollX, scrollY, 3.0f);
        return st;
      };

    // Inactive controller must never consume scroll
    CHECK_FALSE(controller3D.handleMouseScroll(
      makeScrollInput(0.0f, 3.0f, ModifierKeys::Shift)));

    REQUIRE(tool.activate());
    tool.setWidth(32.0);
    tool.setExtrudeOrientation(CurveExtrudeOrientation::Orthogonal);

    // Idle with no points + plain scroll: does not consume (camera zoom stays free)
    CHECK_FALSE(controller3D.handleMouseScroll(
      makeScrollInput(0.0f, 3.0f, ModifierKeys::None)));
    CHECK(tool.parameters().width == Catch::Approx(32.0));

    // Shift+Scroll cycles Orthogonal -> X -> Y -> Z -> Orthogonal
    CHECK(controller3D.handleMouseScroll(makeScrollInput(0.0f, 3.0f, ModifierKeys::Shift)));
    CHECK(tool.parameters().extrudeOrientation == CurveExtrudeOrientation::X);
    CHECK(controller3D.handleMouseScroll(makeScrollInput(0.0f, 3.0f, ModifierKeys::Shift)));
    CHECK(tool.parameters().extrudeOrientation == CurveExtrudeOrientation::Y);
    CHECK(controller3D.handleMouseScroll(makeScrollInput(0.0f, 3.0f, ModifierKeys::Shift)));
    CHECK(tool.parameters().extrudeOrientation == CurveExtrudeOrientation::Z);
    CHECK(controller3D.handleMouseScroll(makeScrollInput(0.0f, 3.0f, ModifierKeys::Shift)));
    CHECK(tool.parameters().extrudeOrientation == CurveExtrudeOrientation::Orthogonal);

    // Negative Shift+Scroll cycles backwards Orthogonal -> Z
    CHECK(controller3D.handleMouseScroll(makeScrollInput(0.0f, -3.0f, ModifierKeys::Shift)));
    CHECK(tool.parameters().extrudeOrientation == CurveExtrudeOrientation::Z);

    // Qt/Windows Shift+Wheel horizontal axis swap fallback (scrollY == 0, scrollX != 0)
    CHECK(controller3D.handleMouseScroll(makeScrollInput(3.0f, 0.0f, ModifierKeys::Shift)));
    CHECK(tool.parameters().extrudeOrientation == CurveExtrudeOrientation::Orthogonal);

    // With live points, plain Wheel adjusts width by grid step (16) and accumulates fractions
    const auto xyPlane = vm::horizontal_plane(vm::vec3d{0.0, 0.0, 0.0});
    REQUIRE(tool.addPoint({0.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 0.0, 0.0}, xyPlane));

    CHECK(controller3D.handleMouseScroll(makeScrollInput(0.0f, 1.5f, ModifierKeys::None)));
    CHECK(tool.parameters().width == Catch::Approx(32.0));
    CHECK(controller3D.handleMouseScroll(makeScrollInput(0.0f, 1.5f, ModifierKeys::None)));
    CHECK(tool.parameters().width == Catch::Approx(48.0));

    CHECK(controller3D.handleMouseScroll(makeScrollInput(0.0f, -3.0f, ModifierKeys::None)));
    CHECK(tool.parameters().width == Catch::Approx(32.0));

    // Wheel also works during an active Shift+Drag extrusion, and switching axis
    // mid-drag re-anchors and projects subsequent drag movement onto the new axis
    const auto bandSp = worldToScreen(cam3D, viewport, {64.0, 0.0, 0.0});
    auto dragStart = makeInputStateAt(cam3D, map, bandSp);
    dragStart.mouseDown(MouseButtons::Left);
    dragStart.setModifierKeys(ModifierKeys::Shift);
    auto tracker = controller3D.acceptMouseDrag(dragStart);
    REQUIRE(tracker != nullptr);

    tracker->mouseScroll(makeScrollInput(0.0f, 3.0f, ModifierKeys::Shift));
    CHECK(tool.parameters().extrudeOrientation == CurveExtrudeOrientation::X);
    const auto draggedXSp = worldToScreen(cam3D, viewport, {112.0, 0.0, 0.0});
    auto dragMoveX = makeInputStateAt(cam3D, map, draggedXSp);
    dragMoveX.mouseDown(MouseButtons::Left);
    dragMoveX.setModifierKeys(ModifierKeys::Shift);
    REQUIRE(tracker->update(dragMoveX));
    CHECK(tool.extrudeHeight() > 16.0);

    tracker->mouseScroll(makeScrollInput(0.0f, 3.0f, ModifierKeys::None));
    CHECK(tool.parameters().width == Catch::Approx(48.0));
    tracker->cancel();
  }

  SECTION("warped 3D surface ribbon splits cleanly and opposing-normal transitions stay untwisted")
  {
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    // Twisted segment: normal rotates 90 deg sideways perpendicular to tangent +X
    auto warpedParams = CurveShapeParameters{};
    warpedParams.width = 32.0;
    warpedParams.cornerStyle = CurveCornerStyle::Square;
    warpedParams.extrudeOrientation = CurveExtrudeOrientation::Orthogonal;

    const auto warpedBuild = buildSurfaceTrackedCurveBrushes(
      {{0.0, 0.0, 0.0}, {128.0, 0.0, 0.0}},
      {{0.0, 0.0, 1.0}, {0.0, -1.0, 0.0}},
      false,
      warpedParams,
      32.0,
      builder,
      "stone");
    CHECK(warpedBuild.skippedCount == 0u);
    CHECK(warpedBuild.brushes.size() > 1u);
    for (const auto& brush : warpedBuild.brushes)
    {
      CHECK(brush.faceCount() >= 4u);
    }

    // Opposing-normal transition (+Z -> -Z) followed by a 90 deg turn keeps both miter
    // and rounded joints untwisted
    for (const auto style : {CurveCornerStyle::Square, CurveCornerStyle::Rounded})
    {
      auto flipParams = CurveShapeParameters{};
      flipParams.width = 32.0;
      flipParams.cornerStyle = style;
      flipParams.facesPer90 = 3u;
      const auto pieces = buildSurfaceTrackedCurveRibbon(
        {{0.0, 0.0, 0.0}, {128.0, 0.0, 0.0}, {128.0, 128.0, 0.0}},
        {{0.0, 0.0, 1.0}, {0.0, 0.0, -1.0}, {0.0, 0.0, -1.0}},
        false,
        flipParams);
      REQUIRE(pieces.size() >= 2u);
      // Verify the segment after the flip does not cross over itself
      for (const auto& piece : pieces)
      {
        CHECK(piece.baseVertices.size() >= 3u);
      }
      if (style == CurveCornerStyle::Rounded)
      {
        REQUIRE(pieces.size() == 3u);
        const auto& fan = pieces.back();
        REQUIRE(fan.baseVertices.size() >= 4u);
        const double r0 = vm::distance(fan.baseVertices[1], fan.baseVertices[0]);
        const double rLast = vm::distance(fan.baseVertices.back(), fan.baseVertices[0]);
        CHECK(r0 == Catch::Approx(32.0).margin(1e-3));
        CHECK(rLast == Catch::Approx(32.0).margin(1e-3));
      }
    }
  }

  SECTION("Esc unwinding after committing grouped curve leaves canUndo false so single Ctrl+Z deletes Curve group")
  {
    setPref(Preferences::GroupBrushesCreatedByShapeTool, true);
    REQUIRE(tool.activate());
    tool.setWidth(32.0);
    tool.setCornerStyle(CurveCornerStyle::Square);

    const auto xyPlane = vm::horizontal_plane(vm::vec3d{0.0, 0.0, 0.0});
    REQUIRE(tool.addPoint({0.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 128.0, 0.0}, xyPlane));
    tool.commitExtrudeHeight(0.0, 64.0);
    REQUIRE(tool.hasBrushes());
    REQUIRE(tool.builtBrushCount() == 3u);
    REQUIRE(tool.commitBrushes());

    REQUIRE(map.worldNode().defaultLayer()->childCount() == 1u);
    REQUIRE(map.selection().groups.size() == 1u);
    CHECK(map.selection().groups.front()->name() == "Curve");
    CHECK(map.selection().groups.front()->childCount() == 3u);
    CHECK_FALSE(tool.canUndo());

    // Start a second curve (3 points + extrude), then press Esc repeatedly until empty
    REQUIRE(tool.addPoint({0.0, 256.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 256.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 384.0, 0.0}, xyPlane));
    tool.commitExtrudeHeight(0.0, 48.0);
    REQUIRE(tool.hasBrushes());

    CHECK(controller3D.cancel()); // cancels entire in-progress curve & extrusion in 1 step
    CHECK_FALSE(tool.isExtruded());
    CHECK(tool.points().empty());
    CHECK_FALSE(controller3D.cancel());
    CHECK(tool.canUndo()); // Clear Curve undoable until deactivated
    CHECK_FALSE(tool.canRedo());

    // Single map.undoCommand() removes the entire committed Curve group and all its brushes
    map.undoCommand();
    CHECK(map.worldNode().defaultLayer()->childCount() == 0u);
    CHECK(map.selection().groups.empty());
    CHECK(map.selection().brushes.empty());
  }

  SECTION("moving placed vertices before extrusion supports preview, commit, undo/redo, cancel, and locks after extrusion")
  {
    REQUIRE(tool.activate());
    tool.setWidth(32.0);
    tool.setCornerStyle(CurveCornerStyle::Square);

    auto camXY = gl::OrthographicCamera{
      1.0f,
      8000.0f,
      viewport,
      vm::vec3f{64.0f, 64.0f, 512.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};

    const auto xyPlane = vm::horizontal_plane(vm::vec3d{0.0, 0.0, 0.0});
    REQUIRE(tool.addPoint({0.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 128.0, 0.0}, xyPlane));

    // Hover over vertex 1 -> hoveredPointIndex tracks index 1
    const auto v1Sp = worldToScreen(camXY, viewport, {128.0, 0.0, 0.0});
    auto hoverSt = makeInputStateAt(camXY, map, v1Sp);
    controller2D.mouseMove(hoverSt);
    REQUIRE(controller2D.hoveredPointIndex().has_value());
    CHECK(*controller2D.hoveredPointIndex() == 1u);

    // Drag vertex 1 to (160, 32, 0) and cancel -> restores exact original position, no undo entry
    auto dragStart = makeInputStateAt(camXY, map, v1Sp);
    dragStart.mouseDown(MouseButtons::Left);
    auto cancelTracker = controller2D.acceptMouseDrag(dragStart);
    REQUIRE(cancelTracker != nullptr);
    CHECK_FALSE(cancelTracker->needsPickResult());

    const auto movedSp = worldToScreen(camXY, viewport, {160.0, 32.0, 0.0});
    auto dragMove = makeInputStateAt(camXY, map, movedSp);
    dragMove.mouseDown(MouseButtons::Left);
    REQUIRE(cancelTracker->update(dragMove));
    CHECK(tool.points()[1].x() == Catch::Approx(160.0));
    CHECK(tool.points()[1].y() == Catch::Approx(32.0));

    cancelTracker->cancel();
    CHECK(tool.points()[1].x() == Catch::Approx(128.0));
    CHECK(tool.points()[1].y() == Catch::Approx(0.0));
    REQUIRE(tool.undoName() != nullptr);
    CHECK(*tool.undoName() == "Add Curve Point");

    // Drag vertex 1 again and end -> commits single "Move Curve Point" undo entry
    auto commitTracker = controller2D.acceptMouseDrag(dragStart);
    REQUIRE(commitTracker != nullptr);
    REQUIRE(commitTracker->update(dragMove));
    commitTracker->end(dragMove);
    CHECK(tool.points()[1].x() == Catch::Approx(160.0));
    CHECK(tool.points()[1].y() == Catch::Approx(32.0));
    REQUIRE(tool.undoName() != nullptr);
    CHECK(*tool.undoName() == "Move Curve Point");

    // Undo and redo "Move Curve Point"
    REQUIRE(tool.undo());
    CHECK(tool.points()[1].x() == Catch::Approx(128.0));
    CHECK(tool.points()[1].y() == Catch::Approx(0.0));
    REQUIRE(tool.redo());
    CHECK(tool.points()[1].x() == Catch::Approx(160.0));
    CHECK(tool.points()[1].y() == Catch::Approx(32.0));

    // Once extruded, moving placed vertices is disabled
    tool.commitExtrudeHeight(0.0, 64.0);
    REQUIRE(tool.isExtruded());
    CHECK_FALSE(tool.movePointPreview(1u, {192.0, 64.0, 0.0}, xyPlane));
    auto postExtrudeDrag = makeInputStateAt(camXY, map, movedSp);
    postExtrudeDrag.mouseDown(MouseButtons::Left);
    CHECK(controller2D.acceptMouseDrag(postExtrudeDrag) == nullptr);
  }

  SECTION("tracing along flat square brush face touching edges and corners stays coplanar and orthogonal")
  {
    setPref(Preferences::GroupBrushesCreatedByShapeTool, false);
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* cube = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0.0, 0.0, 0.0}, {256.0, 256.0, 128.0}}, "stone")
      | kdl::value()};
    REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), {cube}}}).empty());
    mdl::selectNodes(map, {cube});

    auto cam3D = gl::PerspectiveCamera{
      90.0f,
      1.0f,
      8000.0f,
      viewport,
      vm::vec3f{128.0f, -192.0f, 384.0f},
      vm::normalize(vm::vec3f{0.0f, 320.0f, -256.0f}),
      vm::normalize(vm::vec3f{0.0f, 256.0f, 320.0f})};

    const auto click3D = [&](const vm::vec3d& target) {
      const auto sp = worldToScreen(cam3D, viewport, target);
      auto st = makeInputStateAt(cam3D, map, sp);
      REQUIRE(!st.pickResult().empty());
      st.mouseDown(MouseButtons::Left);
      const bool ok = controller3D.mouseClick(st);
      st.mouseUp(MouseButtons::Left);
      return ok;
    };

    REQUIRE(tool.activate());
    tool.setWidth(32.0);
    tool.setCornerStyle(CurveCornerStyle::Square);

    // Trace from top-face interior -> front edge -> corner vertex -> left edge
    REQUIRE(click3D({128.0, 128.0, 128.0}));
    REQUIRE(click3D({128.0, 0.5, 128.0}));
    REQUIRE(click3D({0.5, 0.5, 128.0}));
    REQUIRE(click3D({0.5, 128.0, 128.0}));

    REQUIRE(tool.points().size() == 4u);
    CHECK(tool.isCoplanar());
    for (size_t i = 0u; i < tool.points().size(); ++i)
    {
      CHECK(tool.points()[i].z() == Catch::Approx(128.0).margin(1e-4));
      CHECK(tool.pointNormalAt(i).z() == Catch::Approx(1.0).margin(1e-4));
    }

    tool.commitExtrudeHeight(0.0, 32.0);
    REQUIRE(tool.hasBrushes());
    CHECK(tool.skippedBrushCount() == 0u);
    REQUIRE(tool.commitBrushes());

    // Every emitted brush must be strictly orthogonal to +Z: z in [128, 160]
    REQUIRE(map.selection().brushes.size() >= 3u);
    for (const auto* brushNode : map.selection().brushes)
    {
      const auto b = brushNode->logicalBounds();
      CHECK(b.min.z() == Catch::Approx(128.0).margin(1e-3));
      CHECK(b.max.z() == Catch::Approx(160.0).margin(1e-3));
    }
  }

  SECTION("irregular slightly twisted surface avoids sliver soup and micro-creased hulls")
  {
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    auto params = CurveShapeParameters{};
    params.width = 32.0;
    params.cornerStyle = CurveCornerStyle::Square;
    params.extrudeOrientation = CurveExtrudeOrientation::Orthogonal;

    // 1. Sub-epsilon numerical jitter + micro-segment + collinear jitter midpoint collapse
    //    into a single clean 6-face hull
    {
      const auto pts = std::vector<vm::vec3d>{
        {0.0, 0.0, 0.0},
        {0.2, 0.0, 0.0}, // micro-segment (< MinSegmentLen) should collapse
        {64.0, 0.0, 0.0},
        {128.0, 0.0, 0.2},
      };
      const auto n0 = vm::vec3d{0.0, 0.0, 1.0};
      const auto n1 = vm::normalize(vm::vec3d{0.0, 1e-5, 1.0});
      const auto norms = std::vector<vm::vec3d>{n0, n0, n0, n1};

      const auto built =
        buildSurfaceTrackedCurveBrushes(pts, norms, false, params, 32.0, builder, "stone");
      CHECK(built.skippedCount == 0u);
      REQUIRE(built.brushes.size() == 1u);
      for (const auto& brush : built.brushes)
      {
        CHECK(brush.faceCount() == 6u);
      }
    }

    // 2. Genuinely twisted surface (> Polyhedron3 plane epsilon) splits cleanly without
    //    slivers or micro-creased 8-vertex saddle hulls
    {
      const auto pts = std::vector<vm::vec3d>{
        {0.0, 0.0, 0.0},
        {0.2, 0.0, 0.0},
        {64.0, 0.0, 0.0},
        {128.0, 0.0, 0.2},
      };
      const auto n0 = vm::vec3d{0.0, 0.0, 1.0};
      const auto n1 = vm::normalize(vm::vec3d{0.0, 0.002, 1.0});
      const auto norms = std::vector<vm::vec3d>{n0, n0, n0, n1};

      const auto built =
        buildSurfaceTrackedCurveBrushes(pts, norms, false, params, 32.0, builder, "stone");
      CHECK(built.skippedCount == 0u);
      REQUIRE(!built.brushes.empty());
      for (const auto& brush : built.brushes)
      {
        CHECK(brush.faceCount() >= 4u);
        CHECK(brush.faceCount() <= 6u);
        const auto sz = brush.bounds().size();
        CHECK(sz.x() >= 0.5);
        CHECK(sz.y() >= 0.5);
        CHECK(sz.z() >= 0.5);
      }
    }
  }

  SECTION("Esc undo history sanitization after Move, multi-Extrude, and Clear Curve")
  {
    REQUIRE(tool.activate());
    const auto xyPlane = vm::horizontal_plane(vm::vec3d{0.0, 0.0, 0.0});

    // 1. Move Curve Point -> Esc -> Ctrl+Z must not resurrect the cancelled point
    REQUIRE(tool.addPoint({0.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 0.0, 0.0}, xyPlane));
    auto snapBeforeMove = tool.captureSnapshot();
    REQUIRE(tool.movePointPreview(1u, {160.0, 32.0, 0.0}, xyPlane));
    tool.commitSnapshotChange(std::move(snapBeforeMove), "Move Curve Point");
    REQUIRE(tool.points().size() == 2u);

    REQUIRE(tool.cancelStep()); // cancels point 1
    REQUIRE(tool.points().size() == 1u);
    REQUIRE(tool.canUndo());
    REQUIRE(tool.undo()); // must undo to empty, NOT resurrect point 1
    CHECK(tool.points().empty());
    CHECK_FALSE(tool.canUndo());

    // 2. Multi-step Extrude -> Esc -> Ctrl+Z must not resurrect earlier extrusion
    REQUIRE(tool.addPoint({0.0, 0.0, 0.0}, xyPlane));
    REQUIRE(tool.addPoint({128.0, 0.0, 0.0}, xyPlane));
    tool.commitExtrudeHeight(0.0, 16.0);
    tool.commitExtrudeHeight(16.0, 32.0);
    REQUIRE(tool.extrudeHeight() == Catch::Approx(32.0));

    REQUIRE(tool.cancelStep()); // drops extrusion to 0
    CHECK(tool.extrudeHeight() == Catch::Approx(0.0));
    REQUIRE(tool.canUndo());
    REQUIRE(tool.undo()); // must undo point 1, NOT resurrect h=16
    CHECK(tool.points().size() == 1u);
    CHECK(tool.extrudeHeight() == Catch::Approx(0.0));

    // 3. Clear Curve -> new point -> Esc must preserve "Clear Curve" entry
    tool.clearCurve();
    REQUIRE(tool.points().empty());
    REQUIRE(tool.addPoint({64.0, 64.0, 0.0}, xyPlane));
    REQUIRE(tool.cancelStep()); // cancels new point
    CHECK(tool.points().empty());
    REQUIRE(tool.canUndo());
    REQUIRE(tool.undoName() != nullptr);
    CHECK(*tool.undoName() == "Clear Curve");
    REQUIRE(tool.undo()); // restores prior 1-point curve
    REQUIRE(tool.points().size() == 1u);
    CHECK(tool.points().front() == vm::vec3d{0.0, 0.0, 0.0});
  }

  SECTION("findCoplanarCurvePlane does not classify 3-point multi-face corner curves as coplanar")
  {
    // Three seam points lying on three orthogonal faces of a cube define a diagonal triangle
    // whose normal does not match any face normal; findCoplanarCurvePlane must return nullopt.
    const auto pts = std::vector<vm::vec3d>{
      {64.0, 0.0, 64.0},
      {64.0, 64.0, 0.0},
      {0.0, 64.0, 64.0},
    };
    const auto norms = std::vector<vm::vec3d>{
      {0.0, 0.0, 1.0},
      {1.0, 0.0, 0.0},
      {0.0, 1.0, 0.0},
    };
    const auto seams = std::vector<std::optional<vm::vec3d>>{
      vm::normalize(vm::vec3d{1.0, 0.0, 1.0}),
      vm::normalize(vm::vec3d{1.0, 1.0, 0.0}),
      vm::normalize(vm::vec3d{0.0, 1.0, 1.0}),
    };
    const auto refPlane = vm::plane3d{pts[0], norms[0]};
    CHECK_FALSE(findCoplanarCurvePlane(pts, norms, seams, refPlane).has_value());
  }

  SECTION("clicking an existing interior vertex does not add a duplicate overlapping point")
  {
    REQUIRE(tool.activate());
    auto camXY = gl::OrthographicCamera{
      1.0f,
      8000.0f,
      viewport,
      vm::vec3f{64.0f, 64.0f, 512.0f},
      vm::vec3f{0.0f, 0.0f, -1.0f},
      vm::vec3f{0.0f, 1.0f, 0.0f}};

    const auto click2D = [&](const vm::vec3d& pt) {
      const auto sp = worldToScreen(camXY, viewport, pt);
      auto st = makeInputStateAt(camXY, map, sp);
      st.mouseDown(MouseButtons::Left);
      const bool handled = controller2D.mouseClick(st);
      st.mouseUp(MouseButtons::Left);
      return handled;
    };

    REQUIRE(click2D({0.0, 0.0, 0.0}));
    REQUIRE(click2D({64.0, 0.0, 0.0}));
    REQUIRE(click2D({128.0, 0.0, 0.0}));
    REQUIRE(tool.points().size() == 3u);

    // Click directly on interior vertex 1 -> handled as no-op, no duplicate appended
    CHECK(click2D({64.0, 0.0, 0.0}));
    CHECK(tool.points().size() == 3u);
  }

  SECTION("valid narrow and thin surface-tracked curve builds brushes without false sliver rejection")
  {
    const auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    auto params = CurveShapeParameters{};
    params.width = 2.0;
    params.cornerStyle = CurveCornerStyle::Square;
    params.extrudeOrientation = CurveExtrudeOrientation::Orthogonal;

    const auto pts = std::vector<vm::vec3d>{
      {0.0, 0.0, 0.0},
      {32.0, 0.0, 0.0},
      {64.0, 0.0, 4.0},
    };
    const auto norms = std::vector<vm::vec3d>{
      {0.0, 0.0, 1.0},
      vm::normalize(vm::vec3d{0.0, 0.1, 1.0}),
      vm::normalize(vm::vec3d{0.0, 0.25, 1.0}),
    };

    const auto built =
      buildSurfaceTrackedCurveBrushes(pts, norms, false, params, 0.5, builder, "stone");
    CHECK(built.skippedCount == 0u);
    CHECK(built.brushes.size() >= 2u);
  }
}

} // namespace tb::ui
