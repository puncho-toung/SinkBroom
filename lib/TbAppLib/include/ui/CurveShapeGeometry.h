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

#pragma once

#include "mdl/Brush.h"

#include "vm/plane.h"
#include "vm/vec.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace tb::mdl
{
class BrushBuilder;
class Grid;
} // namespace tb::mdl

namespace tb::ui
{

enum class CurveCornerStyle
{
  Square,
  Rounded,
};

enum class CurveExtrudeOrientation
{
  Orthogonal,
  X,
  Y,
  Z,
};

struct CurveShapeParameters
{
  double width = 32.0;
  CurveCornerStyle cornerStyle = CurveCornerStyle::Rounded;
  size_t facesPer90 = 4u;
  CurveExtrudeOrientation extrudeOrientation = CurveExtrudeOrientation::Orthogonal;
};

struct CurvePlaneFrame
{
  vm::plane3d plane;
  vm::vec3d origin;
  vm::vec3d uAxis;
  vm::vec3d vAxis;
  vm::vec3d normal;

  vm::vec2d to2D(const vm::vec3d& point3d) const;
  vm::vec3d to3D(const vm::vec2d& point2d, double height = 0.0) const;
};

struct CurveBandGeometry
{
  CurvePlaneFrame frame;
  std::vector<std::vector<vm::vec2d>> polygons2D;
  std::vector<std::vector<vm::vec3d>> polygons3D;
};

struct CurveSurfacePiece
{
  std::vector<vm::vec3d> baseVertices;
  std::vector<vm::vec3d> vertexNormals;
};

struct CurveSurfaceBrushBuildResult
{
  std::vector<mdl::Brush> brushes;
  size_t skippedCount = 0u;
};

vm::vec3d curveExtrudeDirection(
  CurveExtrudeOrientation orientation, const vm::vec3d& orthogonalNormal);

const char* curveExtrudeOrientationName(CurveExtrudeOrientation orientation);

CurvePlaneFrame makeCurvePlaneFrame(const vm::plane3d& plane, const vm::vec3d& origin);

double effectiveCurveSnapGrid(const mdl::Grid& grid, double width);

bool isConvexCcwPolygon(const std::vector<vm::vec2d>& polygon);

bool isCoplanarCurve(
  const std::vector<vm::vec3d>& points,
  const std::vector<vm::vec3d>& pointNormals,
  const vm::plane3d& plane);

std::optional<vm::plane3d> findCoplanarCurvePlane(
  const std::vector<vm::vec3d>& points,
  const std::vector<vm::vec3d>& pointNormals,
  const std::vector<std::optional<vm::vec3d>>& pointSeamNormals,
  const vm::plane3d& referencePlane);

CurveBandGeometry buildCurveBandGeometry(
  const std::vector<vm::vec3d>& points,
  bool closed,
  const vm::plane3d& plane,
  const CurveShapeParameters& params,
  const mdl::Grid& grid);

std::vector<CurveSurfacePiece> buildSurfaceTrackedCurveRibbon(
  const std::vector<vm::vec3d>& points,
  const std::vector<vm::vec3d>& pointNormals,
  bool closed,
  const CurveShapeParameters& params);

CurveSurfaceBrushBuildResult buildSurfaceTrackedCurveBrushes(
  const std::vector<CurveSurfacePiece>& pieces,
  const CurveShapeParameters& params,
  double extrudeHeight,
  const mdl::BrushBuilder& builder,
  const std::string& materialName);

CurveSurfaceBrushBuildResult buildSurfaceTrackedCurveBrushes(
  const std::vector<vm::vec3d>& points,
  const std::vector<vm::vec3d>& pointNormals,
  bool closed,
  const CurveShapeParameters& params,
  double extrudeHeight,
  const mdl::BrushBuilder& builder,
  const std::string& materialName);

} // namespace tb::ui
