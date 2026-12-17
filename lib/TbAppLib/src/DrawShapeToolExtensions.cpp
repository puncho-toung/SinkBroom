/*
 Copyright (C) 2023 Kristian Duske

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

#include "ui/DrawShapeToolExtensions.h"

#include "mdl/ArchShapes.h"
#include "mdl/BrushBuilder.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "mdl/StairShapes.h"
#include "mdl/WorldNode.h"
#include "ui/DrawShapeToolExtensionKind.h"
#include "ui/DrawShapeToolParameters.h"
#include "ui/MapDocument.h"

#include "kd/ranges/concat_view.h"
#include "kd/ranges/to.h"
#include "kd/result_fold.h"

#include <algorithm>
#include <cmath>
#include <ranges>
#include <string>
#include <utility>

namespace tb::ui
{

namespace
{

using StairDirection = DrawShapeToolParameters::StairDirection;

vm::axis::type stairDirectionToAxis(const StairDirection direction)
{
  return direction == StairDirection::PosY || direction == StairDirection::NegY
           ? vm::axis::y
           : vm::axis::x;
}

bool isPositiveStairDirection(const StairDirection direction)
{
  return direction == StairDirection::PosX || direction == StairDirection::PosY;
}

mdl::StairPlanDirection toStairPlanDirection(const StairDirection direction)
{
  switch (direction)
  {
  case StairDirection::PosX:
    return mdl::StairPlanDirection::PosX;
  case StairDirection::NegX:
    return mdl::StairPlanDirection::NegX;
  case StairDirection::PosY:
    return mdl::StairPlanDirection::PosY;
  case StairDirection::NegY:
    return mdl::StairPlanDirection::NegY;
  }
  return mdl::StairPlanDirection::PosX;
}

mdl::SpiralStepShape toSpiralStepShape(
  const DrawShapeToolParameters::SpiralStepShape shape)
{
  switch (shape)
  {
  case DrawShapeToolParameters::SpiralStepShape::BoxWedges:
    return mdl::SpiralStepShape::BoxWedges;
  case DrawShapeToolParameters::SpiralStepShape::CircleWedges:
    return mdl::SpiralStepShape::CircleWedges;
  case DrawShapeToolParameters::SpiralStepShape::RotatedBlocks:
    return mdl::SpiralStepShape::RotatedBlocks;
  }
  return mdl::SpiralStepShape::BoxWedges;
}

std::string formatMissingStepsWarning(
  const vm::bbox3d& bounds,
  const DrawShapeToolParameters& parameters,
  const size_t stepCount,
  const size_t missingSteps)
{
  if (missingSteps == 0u || stepCount == 0u)
  {
    return {};
  }

  const auto size = bounds.size();
  const auto reason = [&]() -> std::string {
    if (
      size.x() < mdl::StairMinFeature - 1e-9 || size.y() < mdl::StairMinFeature - 1e-9
      || size.z() < mdl::StairMinFeature - 1e-9)
    {
      return "the box is smaller than 0.5 units";
    }
    switch (parameters.stairStyle())
    {
    case DrawShapeToolParameters::StairStyle::Square:
      return size[stairDirectionToAxis(parameters.stairDirection())] / double(stepCount)
                 < mdl::StairMinFeature - 1e-9
               ? "the step treads would be narrower than 0.5 units"
               : "the step brushes could not be built cleanly";
    case DrawShapeToolParameters::StairStyle::Spiral:
      if (
        parameters.spiralStepShape()
          == DrawShapeToolParameters::SpiralStepShape::RotatedBlocks
        && parameters.spiralInnerRadius() > 0.0)
      {
        return "the steps would be shorter than 0.5 units or inside the inner radius";
      }
      return "the step pieces would be narrower than 0.5 units";
    case DrawShapeToolParameters::StairStyle::Alien:
      return size[stairDirectionToAxis(parameters.stairDirection())] / double(stepCount)
                 < mdl::StairMinFeature - 1e-9
               ? "the step treads would be narrower than 0.5 units"
               : "the step pieces would be narrower than 0.5 units";
    }
    return "the steps would be smaller than 0.5 units";
  }();

  if (missingSteps >= stepCount)
  {
    return stepCount == 1u
             ? "Stairs: 1 step was left out because " + reason + "."
             : "Stairs: all " + std::to_string(stepCount)
                 + " steps were left out because " + reason + ".";
  }
  return missingSteps == 1u
           ? "Stairs: 1 of " + std::to_string(stepCount)
               + " steps was left out because " + reason + "."
           : "Stairs: " + std::to_string(missingSteps) + " of "
               + std::to_string(stepCount) + " steps were left out because " + reason
               + ".";
}

std::string formatDroppedArchPiecesWarning(
  const vm::bbox3d& bounds,
  const vm::axis::type axis,
  const size_t builtCount,
  const size_t droppedCount)
{
  if (builtCount > 0u && droppedCount == 0u)
  {
    return {};
  }

  const auto size = bounds.size();
  const auto depth = size[axis];
  const auto span = size[axis == vm::axis::x ? vm::axis::y : vm::axis::x];
  const auto height = size[axis == vm::axis::z ? vm::axis::y : vm::axis::z];

  if (builtCount == 0u)
  {
    if (depth < 0.5 || span < 1.0 || height < 1.0)
    {
      return "Arch: no brushes were built because the box is too small.";
    }
    return "Arch: no brushes were built because all pieces were thinner than 0.5 units "
           "or could not be built cleanly.";
  }

  return droppedCount == 1u
           ? "Arch: 1 piece was left out because it was thinner than 0.5 units or could "
             "not be built cleanly."
           : "Arch: " + std::to_string(droppedCount)
               + " pieces were left out because they were thinner than 0.5 units or "
                 "could not be built cleanly.";
}

/**
 * Builds the floating square, spiral, and alien stair shapes. A piece that cannot become
 * a valid brush is left out instead of failing the whole shape.
 */
std::vector<mdl::Brush> createStairShapeBrushes(
  const mdl::BrushBuilder& builder,
  const vm::bbox3d& bounds,
  const DrawShapeToolParameters& parameters,
  const std::string& materialName,
  std::string& warning)
{
  const auto direction = toStairPlanDirection(parameters.stairDirection());
  const auto buildMode =
    parameters.stairFloating()
      ? mdl::StairBuildMode::Floating
      : (parameters.stairStepLayout()
             == DrawShapeToolParameters::StairStepLayout::HorizontalLayers
           ? mdl::StairBuildMode::HorizontalLayers
           : mdl::StairBuildMode::VerticalColumns);
  const auto shape = [&]() {
    switch (parameters.stairStyle())
    {
    case DrawShapeToolParameters::StairStyle::Square:
      return mdl::makeSquareStairs(
        bounds,
        mdl::SquareStairParams{
          parameters.stepHeight(),
          direction,
          buildMode,
          parameters.stairThickness(),
          parameters.stairEnclosed()});
    case DrawShapeToolParameters::StairStyle::Spiral:
      return mdl::makeSpiralStairs(
        bounds,
        mdl::SpiralStairParams{
          parameters.stepHeight(),
          direction,
          parameters.spiralTurn(),
          parameters.spiralClockwise(),
          toSpiralStepShape(parameters.spiralStepShape()),
          parameters.spiralInnerRadius(),
          buildMode,
          parameters.stairThickness(),
          parameters.stairEnclosed()});
    case DrawShapeToolParameters::StairStyle::Alien: {
      const auto axis = stairDirectionToAxis(parameters.stairDirection());
      return mdl::makeAlienStairs(
        bounds,
        mdl::AlienStairParams{
          parameters.stepHeight(),
          direction,
          parameters.alienDepth(),
          parameters.alienSegments(),
          parameters.stairDragDirection()[axis] > 0.5,
          buildMode,
          parameters.stairThickness(),
          parameters.stairEnclosed()});
    }
    }
    return mdl::StairShapeResult{};
  }();

  auto brushes = std::vector<mdl::Brush>{};
  brushes.reserve(shape.brushes.size());
  auto stepBuilt = std::vector<bool>(shape.stepCount, false);
  for (size_t i = 0; i < shape.brushes.size(); ++i)
  {
    if (auto brush = builder.createBrush(shape.brushes[i], materialName);
        brush.is_success())
    {
      brushes.push_back(std::move(brush).value());
      if (i < shape.stepOfBrush.size() && shape.stepOfBrush[i] < shape.stepCount)
      {
        stepBuilt[shape.stepOfBrush[i]] = true;
      }
    }
  }
  const auto builtSteps = static_cast<size_t>(std::ranges::count(stepBuilt, true));
  const auto missingSteps =
    shape.stepCount > builtSteps ? shape.stepCount - builtSteps : size_t{0};
  warning = formatMissingStepsWarning(bounds, parameters, shape.stepCount, missingSteps);
  return brushes;
}

std::unique_ptr<DrawShapeToolExtension> createExtension(
  const DrawShapeToolExtensionKind kind, MapDocument& document)
{
  switch (kind)
  {
  case DrawShapeToolExtensionKind::Cuboid:
    return std::make_unique<DrawShapeToolCuboidExtension>(document);
  case DrawShapeToolExtensionKind::Stairs:
    return std::make_unique<DrawShapeToolStairsExtension>(document);
  case DrawShapeToolExtensionKind::Arch:
    return std::make_unique<DrawShapeToolArchExtension>(document);
  case DrawShapeToolExtensionKind::Cylinder:
    return std::make_unique<DrawShapeToolCylinderExtension>(document);
  case DrawShapeToolExtensionKind::Cone:
    return std::make_unique<DrawShapeToolConeExtension>(document);
  case DrawShapeToolExtensionKind::UvSphere:
    return std::make_unique<DrawShapeToolUvSphereExtension>(document);
  case DrawShapeToolExtensionKind::IcoSphere:
    return std::make_unique<DrawShapeToolIcoSphereExtension>(document);
  case DrawShapeToolExtensionKind::QuadSphere:
    return std::make_unique<DrawShapeToolQuadSphereExtension>(document);
  }

  return nullptr;
}

} // namespace

DrawShapeToolCuboidExtension::DrawShapeToolCuboidExtension(MapDocument& document)
  : DrawShapeToolExtension{document}
{
}

const std::string& DrawShapeToolCuboidExtension::name() const
{
  static const auto name = std::string{"Cuboid"};
  return name;
}

const std::filesystem::path& DrawShapeToolCuboidExtension::iconPath() const
{
  static const auto path = std::filesystem::path{"ShapeTool_Cuboid.svg"};
  return path;
}

Result<std::vector<mdl::Brush>> DrawShapeToolCuboidExtension::createBrushes(
  const vm::bbox3d& bounds, const DrawShapeToolParameters&) const
{
  auto& map = m_document.map();

  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

  return builder.createCuboid(bounds, map.currentMaterialName())
    .transform([](auto brush) { return std::vector{std::move(brush)}; });
}

DrawShapeToolCylinderExtension::DrawShapeToolCylinderExtension(MapDocument& document)
  : DrawShapeToolExtension{document}
{
}

const std::string& DrawShapeToolCylinderExtension::name() const
{
  static const auto name = std::string{"Cylinder"};
  return name;
}

const std::filesystem::path& DrawShapeToolCylinderExtension::iconPath() const
{
  static const auto path = std::filesystem::path{"ShapeTool_Cylinder.svg"};
  return path;
}

Result<std::vector<mdl::Brush>> DrawShapeToolCylinderExtension::createBrushes(
  const vm::bbox3d& bounds, const DrawShapeToolParameters& parameters) const
{
  auto& map = m_document.map();

  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};
  return parameters.hollow()
           ? builder.createHollowCylinder(
               bounds,
               parameters.thickness(),
               parameters.circleShape(),
               parameters.axis(),
               map.currentMaterialName())
           : builder
               .createCylinder(
                 bounds,
                 parameters.circleShape(),
                 parameters.axis(),
                 map.currentMaterialName())
               .transform([](auto brush) { return std::vector{std::move(brush)}; });
}

DrawShapeToolConeExtension::DrawShapeToolConeExtension(MapDocument& document)
  : DrawShapeToolExtension{document}
{
}

const std::string& DrawShapeToolConeExtension::name() const
{
  static const auto name = std::string{"Cone"};
  return name;
}

const std::filesystem::path& DrawShapeToolConeExtension::iconPath() const
{
  static const auto path = std::filesystem::path{"ShapeTool_Cone.svg"};
  return path;
}

Result<std::vector<mdl::Brush>> DrawShapeToolConeExtension::createBrushes(
  const vm::bbox3d& bounds, const DrawShapeToolParameters& parameters) const
{
  auto& map = m_document.map();

  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};
  return builder
    .createCone(
      bounds, parameters.circleShape(), parameters.axis(), map.currentMaterialName())
    .transform([](auto brush) { return std::vector{std::move(brush)}; });
}

DrawShapeToolIcoSphereExtension::DrawShapeToolIcoSphereExtension(MapDocument& document)
  : DrawShapeToolExtension{document}
{
}

const std::string& DrawShapeToolIcoSphereExtension::name() const
{
  static const auto name = std::string{"Spheroid (Icosahedron)"};
  return name;
}

const std::filesystem::path& DrawShapeToolIcoSphereExtension::iconPath() const
{
  static const auto path = std::filesystem::path{"ShapeTool_IcoSphere.svg"};
  return path;
}

Result<std::vector<mdl::Brush>> DrawShapeToolIcoSphereExtension::createBrushes(
  const vm::bbox3d& bounds, const DrawShapeToolParameters& parameters) const
{
  auto& map = m_document.map();

  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

  return builder.createIcoSphere(bounds, parameters.accuracy(), map.currentMaterialName())
    .transform([](auto brush) { return std::vector{std::move(brush)}; });
}

DrawShapeToolUvSphereExtension::DrawShapeToolUvSphereExtension(MapDocument& document)
  : DrawShapeToolExtension{document}
{
}

const std::string& DrawShapeToolUvSphereExtension::name() const
{
  static const auto name = std::string{"Spheroid (UV)"};
  return name;
}

const std::filesystem::path& DrawShapeToolUvSphereExtension::iconPath() const
{
  static const auto path = std::filesystem::path{"ShapeTool_UVSphere.svg"};
  return path;
}

Result<std::vector<mdl::Brush>> DrawShapeToolUvSphereExtension::createBrushes(
  const vm::bbox3d& bounds, const DrawShapeToolParameters& parameters) const
{
  auto& map = m_document.map();

  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};
  return builder
    .createUvSphere(
      bounds,
      parameters.circleShape(),
      parameters.numRings(),
      parameters.axis(),
      map.currentMaterialName())
    .transform([](auto brush) { return std::vector{std::move(brush)}; });
}

DrawShapeToolQuadSphereExtension::DrawShapeToolQuadSphereExtension(MapDocument& document)
  : DrawShapeToolExtension{document}
{
}

const std::string& DrawShapeToolQuadSphereExtension::name() const
{
  static const auto name = std::string{"Spheroid (Quad)"};
  return name;
}

const std::filesystem::path& DrawShapeToolQuadSphereExtension::iconPath() const
{
  static const auto path = std::filesystem::path{"ShapeTool_QuadSphere.svg"};
  return path;
}

Result<std::vector<mdl::Brush>> DrawShapeToolQuadSphereExtension::createBrushes(
  const vm::bbox3d& bounds, const DrawShapeToolParameters& parameters) const
{
  auto& map = m_document.map();

  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};
  return builder
    .createQuadSphere(
      bounds, parameters.quadSphereSubdivisions(), map.currentMaterialName())
    .transform([](auto brush) { return std::vector{std::move(brush)}; });
}

DrawShapeToolStairsExtension::DrawShapeToolStairsExtension(MapDocument& document)
  : DrawShapeToolExtension{document}
{
}

const std::string& DrawShapeToolStairsExtension::name() const
{
  static const auto name = std::string{"Stairs"};
  return name;
}

const std::filesystem::path& DrawShapeToolStairsExtension::iconPath() const
{
  static const auto path = std::filesystem::path{"ShapeTool_Stairs.svg"};
  return path;
}

Result<std::vector<mdl::Brush>> DrawShapeToolStairsExtension::createBrushes(
  const vm::bbox3d& bounds, const DrawShapeToolParameters& parameters) const
{
  m_lastWarning.clear();
  auto& map = m_document.map();

  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

  const auto materialName = map.currentMaterialName();
  const auto stepHeight = std::max(1.0, std::abs(parameters.stepHeight()));
  const auto stairDirection = parameters.stairDirection();
  const auto axis = stairDirectionToAxis(stairDirection);
  const auto positiveDirection = isPositiveStairDirection(stairDirection);
  const auto size = bounds.size();

  const auto numSteps = mdl::stairStepCount(bounds, stepHeight);
  const auto treadDepth = size[axis] / double(numSteps);
  const auto stairStyle = parameters.stairStyle();
  const auto stairStepLayout = parameters.stairStepLayout();

  if (
    stairStyle != DrawShapeToolParameters::StairStyle::Square
    || parameters.stairFloating() || parameters.stairEnclosed())
  {
    return createStairShapeBrushes(
      builder, bounds, parameters, materialName, m_lastWarning);
  }

  // An iota over two 64-bit values has a difference type wider than any built-in integer,
  // which kdl::fold's iterator_traits cannot use: count in 32 bits.
  return std::views::iota(0u, static_cast<unsigned int>(numSteps))
         | std::views::transform([&](const auto i) {
           const auto stepBottom =
             i == 0u ? bounds.min.z() : mdl::stairStepTop(bounds, stepHeight, i - 1u);
           const auto stepTop = mdl::stairStepTop(bounds, stepHeight, i);
           if (stairStepLayout == DrawShapeToolParameters::StairStepLayout::HorizontalLayers)
           {
             auto stepBounds = bounds;
             stepBounds.min[vm::axis::z] = stepBottom;
             stepBounds.max[vm::axis::z] = stepTop;
             if (positiveDirection)
             {
               stepBounds.min[axis] = bounds.min[axis] + treadDepth * double(i);
               stepBounds.max[axis] = bounds.max[axis];
             }
             else
             {
               stepBounds.min[axis] = bounds.min[axis];
               stepBounds.max[axis] = bounds.max[axis] - treadDepth * double(i);
             }
             return builder.createCuboid(stepBounds, materialName);
           }

           auto stepBounds = vm::bbox3d{
             bounds.min,
             {bounds.max.xy(), stepTop},
           };

           const auto treadMin = positiveDirection
                                   ? bounds.min[axis] + treadDepth * double(i)
                                   : bounds.max[axis] - treadDepth * double(i + 1);
           const auto treadMax = positiveDirection
                                   ? bounds.min[axis] + treadDepth * double(i + 1)
                                   : bounds.max[axis] - treadDepth * double(i);

           stepBounds.min[axis] = treadMin;
           stepBounds.max[axis] = treadMax;

           return builder.createCuboid(stepBounds, materialName);
         })
         | kdl::fold;
}

std::string DrawShapeToolStairsExtension::takeLastWarning() const
{
  return std::exchange(m_lastWarning, {});
}

DrawShapeToolArchExtension::DrawShapeToolArchExtension(MapDocument& document)
  : DrawShapeToolExtension{document}
{
}

const std::string& DrawShapeToolArchExtension::name() const
{
  static const auto name = std::string{"Arch"};
  return name;
}

const std::filesystem::path& DrawShapeToolArchExtension::iconPath() const
{
  static const auto path = std::filesystem::path{"ShapeTool_Arch.svg"};
  return path;
}

Result<std::vector<mdl::Brush>> DrawShapeToolArchExtension::createBrushes(
  const vm::bbox3d& bounds, const DrawShapeToolParameters& parameters) const
{
  m_lastWarning.clear();
  auto& map = m_document.map();

  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

  const auto materialName = map.currentMaterialName();
  const auto thickness = parameters.thickness();
  const auto& circleShape = parameters.circleShape();
  const auto axis = parameters.axis();

  // The styled/modified arches have their own builder; unmodified Round Semicircular
  // keeps the legacy BrushBuilder::createArch fast path.
  if (const auto& profile = parameters.archProfile();
      !mdl::archProfileUsesLegacyRoundFastPath(profile))
  {
    auto dropped = size_t{0};
    auto result = mdl::createArchShapeBrushes(
      builder,
      bounds,
      thickness,
      circleShape,
      axis,
      parameters.createSpandrel(),
      profile,
      materialName,
      &dropped);
    if (result.is_success())
    {
      m_lastWarning =
        formatDroppedArchPiecesWarning(bounds, axis, result.value().size(), dropped);
    }
    return result;
  }

  return builder.createArch(bounds, thickness, circleShape, axis, materialName)
         | kdl::and_then([&](auto archBrushes) -> Result<std::vector<mdl::Brush>> {
             if (!parameters.createSpandrel())
             {
               return archBrushes;
             }

             return builder.createSpandrelForArch(
                      bounds, thickness, circleShape, axis, materialName)
                    | kdl::transform([&](const auto& spandrelBrushes) {
                        return kdl::views::concat(archBrushes, spandrelBrushes)
                               | kdl::ranges::to<std::vector>();
                      });
           });
}

std::string DrawShapeToolArchExtension::takeLastWarning() const
{
  return std::exchange(m_lastWarning, {});
}

std::vector<std::unique_ptr<DrawShapeToolExtension>> createDrawShapeToolExtensions(
  MapDocument& document)
{
  return DrawShapeToolExtensionKinds | std::views::transform([&](const auto kind) {
           return createExtension(kind, document);
         })
         | kdl::ranges::to<std::vector>();
}

} // namespace tb::ui
