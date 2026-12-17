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

#include "ui/DrawShapeToolParameters.h"

namespace tb::ui
{

vm::axis::type DrawShapeToolParameters::axis() const
{
  return m_axis;
}

void DrawShapeToolParameters::setAxis(const vm::axis::type axis)
{
  if (axis != m_axis)
  {
    m_axis = axis;
    parametersDidChangeNotifier();
  }
}

const mdl::CircleShape& DrawShapeToolParameters::circleShape() const
{
  return m_circleShape;
}

void DrawShapeToolParameters::setCircleShape(mdl::CircleShape circleShape)
{
  if (circleShape != m_circleShape)
  {
    m_circleShape = std::move(circleShape);
    parametersDidChangeNotifier();
  }
}

bool DrawShapeToolParameters::hollow() const
{
  return m_hollow;
}

void DrawShapeToolParameters::setHollow(const bool hollow)
{
  if (hollow != m_hollow)
  {
    m_hollow = hollow;
    parametersDidChangeNotifier();
  }
}

double DrawShapeToolParameters::thickness() const
{
  return m_thickness;
}

void DrawShapeToolParameters::setThickness(const double thickness)
{
  if (thickness != m_thickness)
  {
    m_thickness = thickness;
    parametersDidChangeNotifier();
  }
}

bool DrawShapeToolParameters::createSpandrel() const
{
  return m_createSpandrel;
}

void DrawShapeToolParameters::setCreateSpandrel(const bool createSpandrel)
{
  if (createSpandrel != m_createSpandrel)
  {
    m_createSpandrel = createSpandrel;
    parametersDidChangeNotifier();
  }
}

const mdl::ArchProfile& DrawShapeToolParameters::archProfile() const
{
  return m_archProfile;
}

void DrawShapeToolParameters::setArchProfile(mdl::ArchProfile archProfile)
{
  if (archProfile != m_archProfile)
  {
    m_archProfile = std::move(archProfile);
    parametersDidChangeNotifier();
  }
}

void DrawShapeToolParameters::setArchPreset(const mdl::ArchPreset preset)
{
  setArchProfile(mdl::makeArchPresetProfile(preset));
}

size_t DrawShapeToolParameters::numRings() const
{
  return m_numRings;
}

void DrawShapeToolParameters::setNumRings(const size_t numRings)
{
  if (numRings != m_numRings)
  {
    m_numRings = numRings;
    parametersDidChangeNotifier();
  }
}

size_t DrawShapeToolParameters::accuracy() const
{
  return m_accuracy;
}

void DrawShapeToolParameters::setAccuracy(const size_t accuracy)
{
  if (accuracy != m_accuracy)
  {
    m_accuracy = accuracy;
    parametersDidChangeNotifier();
  }
}

size_t DrawShapeToolParameters::quadSphereSubdivisions() const
{
  return m_quadSphereSubdivisions;
}

void DrawShapeToolParameters::setQuadSphereSubdivisions(const size_t subdivisions)
{
  if (subdivisions != m_quadSphereSubdivisions)
  {
    m_quadSphereSubdivisions = subdivisions;
    parametersDidChangeNotifier();
  }
}

double DrawShapeToolParameters::stepHeight() const
{
  return m_stepHeight;
}

void DrawShapeToolParameters::setStepHeight(const double stepHeight)
{
  if (stepHeight != m_stepHeight)
  {
    m_stepHeight = stepHeight;
    parametersDidChangeNotifier();
  }
}

DrawShapeToolParameters::StairDirection DrawShapeToolParameters::stairDirection() const
{
  return m_stairDirection;
}

void DrawShapeToolParameters::setStairDirection(const StairDirection stairDirection)
{
  if (stairDirection != m_stairDirection)
  {
    m_stairDirection = stairDirection;
    parametersDidChangeNotifier();
  }
}

DrawShapeToolParameters::StairStyle DrawShapeToolParameters::stairStyle() const
{
  return m_stairStyle;
}

void DrawShapeToolParameters::setStairStyle(const StairStyle stairStyle)
{
  if (stairStyle != m_stairStyle)
  {
    m_stairStyle = stairStyle;
    parametersDidChangeNotifier();
  }
}

DrawShapeToolParameters::StairStepLayout DrawShapeToolParameters::stairStepLayout() const
{
  return m_stairStepLayout;
}

void DrawShapeToolParameters::setStairStepLayout(const StairStepLayout stairStepLayout)
{
  if (stairStepLayout != m_stairStepLayout)
  {
    m_stairStepLayout = stairStepLayout;
    parametersDidChangeNotifier();
  }
}

bool DrawShapeToolParameters::stairFloating() const
{
  return m_stairFloating;
}

void DrawShapeToolParameters::setStairFloating(const bool stairFloating)
{
  if (stairFloating != m_stairFloating)
  {
    m_stairFloating = stairFloating;
    parametersDidChangeNotifier();
  }
}

bool DrawShapeToolParameters::stairEnclosed() const
{
  return m_stairEnclosed;
}

void DrawShapeToolParameters::setStairEnclosed(const bool stairEnclosed)
{
  if (stairEnclosed != m_stairEnclosed)
  {
    m_stairEnclosed = stairEnclosed;
    parametersDidChangeNotifier();
  }
}

double DrawShapeToolParameters::stairThickness() const
{
  return m_stairThickness;
}

void DrawShapeToolParameters::setStairThickness(const double stairThickness)
{
  if (stairThickness != m_stairThickness)
  {
    m_stairThickness = stairThickness;
    parametersDidChangeNotifier();
  }
}

double DrawShapeToolParameters::spiralTurn() const
{
  return m_spiralTurn;
}

void DrawShapeToolParameters::setSpiralTurn(const double spiralTurn)
{
  if (spiralTurn != m_spiralTurn)
  {
    m_spiralTurn = spiralTurn;
    parametersDidChangeNotifier();
  }
}

bool DrawShapeToolParameters::spiralClockwise() const
{
  return m_spiralClockwise;
}

void DrawShapeToolParameters::setSpiralClockwise(const bool spiralClockwise)
{
  if (spiralClockwise != m_spiralClockwise)
  {
    m_spiralClockwise = spiralClockwise;
    parametersDidChangeNotifier();
  }
}

DrawShapeToolParameters::SpiralStepShape DrawShapeToolParameters::spiralStepShape() const
{
  return m_spiralStepShape;
}

void DrawShapeToolParameters::setSpiralStepShape(const SpiralStepShape spiralStepShape)
{
  if (spiralStepShape != m_spiralStepShape)
  {
    m_spiralStepShape = spiralStepShape;
    parametersDidChangeNotifier();
  }
}

double DrawShapeToolParameters::spiralInnerRadius() const
{
  return m_spiralInnerRadius;
}

void DrawShapeToolParameters::setSpiralInnerRadius(const double spiralInnerRadius)
{
  if (spiralInnerRadius != m_spiralInnerRadius)
  {
    m_spiralInnerRadius = spiralInnerRadius;
    parametersDidChangeNotifier();
  }
}

double DrawShapeToolParameters::alienDepth() const
{
  return m_alienDepth;
}

void DrawShapeToolParameters::setAlienDepth(const double alienDepth)
{
  if (alienDepth != m_alienDepth)
  {
    m_alienDepth = alienDepth;
    parametersDidChangeNotifier();
  }
}

size_t DrawShapeToolParameters::alienSegments() const
{
  return m_alienSegments;
}

void DrawShapeToolParameters::setAlienSegments(const size_t alienSegments)
{
  if (alienSegments != m_alienSegments)
  {
    m_alienSegments = alienSegments;
    parametersDidChangeNotifier();
  }
}

const vm::vec3d& DrawShapeToolParameters::stairDragDirection() const
{
  return m_stairDragDirection;
}

void DrawShapeToolParameters::setStairDragDirection(const vm::vec3d& stairDragDirection)
{
  m_stairDragDirection = stairDragDirection;
}

} // namespace tb::ui
