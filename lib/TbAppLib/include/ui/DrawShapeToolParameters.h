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

#pragma once

#include "base/Notifier.h"
#include "mdl/ArchShapes.h"
#include "mdl/BrushBuilder.h"

namespace tb::ui
{

class DrawShapeToolParameters
{
public:
  enum class StairDirection
  {
    PosX,
    NegX,
    PosY,
    NegY,
  };

  enum class StairStyle
  {
    Square,
    Spiral,
    Alien,
  };

  enum class StairStepLayout
  {
    HorizontalLayers,
    VerticalColumns,
  };

  enum class SpiralStepShape
  {
    BoxWedges,
    CircleWedges,
    RotatedBlocks,
  };

private:
  // For axis aligned shapes
  vm::axis::type m_axis = vm::axis::z;

  // For circular shapes
  mdl::CircleShape m_circleShape = mdl::EdgeAlignedCircle{8};

  // For hollow shapes
  bool m_hollow = false;
  double m_thickness = 16.0;

  // For arch shapes
  bool m_createSpandrel = false;

  // For styled arch shapes (preset, base curve, modifiers, fine-tuning)
  mdl::ArchProfile m_archProfile =
    mdl::makeArchPresetProfile(mdl::ArchPreset::RoundSegmental);

  // For UV sphere
  size_t m_numRings = 8;

  // For ICO sphere
  size_t m_accuracy = 1;

  // For Quad sphere
  size_t m_quadSphereSubdivisions = 2;

  // For stair shapes
  double m_stepHeight = 16.0;
  StairDirection m_stairDirection = StairDirection::PosX;
  StairStyle m_stairStyle = StairStyle::Square;
  StairStepLayout m_stairStepLayout = StairStepLayout::HorizontalLayers;
  bool m_stairFloating = false;
  bool m_stairEnclosed = false;
  double m_stairThickness = 8.0;
  double m_spiralTurn = 360.0;
  bool m_spiralClockwise = false;
  SpiralStepShape m_spiralStepShape = SpiralStepShape::BoxWedges;
  double m_spiralInnerRadius = 0.0;
  double m_alienDepth = 25.0;
  size_t m_alienSegments = 4;
  vm::vec3d m_stairDragDirection = vm::vec3d{1, 1, 1};

public:
  Notifier<> parametersDidChangeNotifier;

  vm::axis::type axis() const;
  void setAxis(vm::axis::type axis);

  const mdl::CircleShape& circleShape() const;
  void setCircleShape(mdl::CircleShape circleShape);

  bool hollow() const;
  void setHollow(bool hollow);

  double thickness() const;
  void setThickness(double thickness);

  bool createSpandrel() const;
  void setCreateSpandrel(bool createSpandrel);

  const mdl::ArchProfile& archProfile() const;
  void setArchProfile(mdl::ArchProfile archProfile);
  void setArchPreset(mdl::ArchPreset preset);

  size_t numRings() const;
  void setNumRings(size_t numRings);

  size_t accuracy() const;
  void setAccuracy(size_t accuracy);

  size_t quadSphereSubdivisions() const;
  void setQuadSphereSubdivisions(size_t subdivisions);

  double stepHeight() const;
  void setStepHeight(double stepHeight);

  StairDirection stairDirection() const;
  void setStairDirection(StairDirection stairDirection);

  StairStyle stairStyle() const;
  void setStairStyle(StairStyle stairStyle);

  StairStepLayout stairStepLayout() const;
  void setStairStepLayout(StairStepLayout stairStepLayout);

  bool stairFloating() const;
  void setStairFloating(bool stairFloating);

  bool stairEnclosed() const;
  void setStairEnclosed(bool stairEnclosed);

  double stairThickness() const;
  void setStairThickness(double stairThickness);

  double spiralTurn() const;
  void setSpiralTurn(double spiralTurn);

  bool spiralClockwise() const;
  void setSpiralClockwise(bool spiralClockwise);

  SpiralStepShape spiralStepShape() const;
  void setSpiralStepShape(SpiralStepShape spiralStepShape);

  double spiralInnerRadius() const;
  void setSpiralInnerRadius(double spiralInnerRadius);

  double alienDepth() const;
  void setAlienDepth(double alienDepth);

  size_t alienSegments() const;
  void setAlienSegments(size_t alienSegments);

  // Which way the footprint was dragged, per axis: 1 toward +, 0 toward -. Set by the
  // draw shape controllers, not by a page control; does not notify.
  const vm::vec3d& stairDragDirection() const;
  void setStairDragDirection(const vm::vec3d& stairDragDirection);
};

} // namespace tb::ui
