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

#pragma once

#include "mdl/CircleShape.h"
#include "mdl/Grid.h"
#include "ui/DrawShapeToolExtensionKind.h"
#include "ui/DrawShapeToolParameters.h"
#include "ui/InputState.h"

#include "kd/overload.h"

#include "vm/util.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <variant>

namespace tb::ui
{

inline bool hasScrollInput(const InputState& inputState)
{
  if (inputState.scrollY() != 0.0f)
  {
    return true;
  }
  if (
    inputState.scrollX() != 0.0f
    && (inputState.modifierKeysDown(ModifierKeys::Shift)
        || inputState.modifierKeysDown(ModifierKeys::Alt)))
  {
    return true;
  }
  return false;
}

class ScrollNotchAccumulator
{
private:
  float m_accumulator = 0.0f;

public:
  int consume(const InputState& inputState)
  {
    float raw = inputState.scrollY();
    if (
      raw == 0.0f
      && (inputState.modifierKeysDown(ModifierKeys::Shift)
          || inputState.modifierKeysDown(ModifierKeys::Alt)))
    {
      raw = inputState.scrollX();
    }
    if (raw == 0.0f)
    {
      return 0;
    }

    const float linesPerNotch = std::max(1.0f, inputState.scrollLinesPerStep());
    const float notches = raw / linesPerNotch;
    if (
      (m_accumulator > 0.0f && notches < 0.0f)
      || (m_accumulator < 0.0f && notches > 0.0f))
    {
      m_accumulator = 0.0f;
    }
    m_accumulator += notches;

    constexpr float Eps = 1e-4f;
    int notchDelta = 0;
    if (m_accumulator >= 1.0f - Eps)
    {
      notchDelta = static_cast<int>(std::floor(m_accumulator + Eps));
      m_accumulator -= static_cast<float>(notchDelta);
    }
    else if (m_accumulator <= -1.0f + Eps)
    {
      notchDelta = -static_cast<int>(std::floor(-m_accumulator + Eps));
      m_accumulator -= static_cast<float>(notchDelta);
    }
    return notchDelta;
  }

  void reset() { m_accumulator = 0.0f; }
};

inline vm::axis::type cycleAxis(const vm::axis::type axis, const int delta)
{
  constexpr auto axes = std::array{vm::axis::x, vm::axis::y, vm::axis::z};
  int idx = 0;
  if (axis == vm::axis::y)
  {
    idx = 1;
  }
  else if (axis == vm::axis::z)
  {
    idx = 2;
  }
  const int next = ((idx + delta) % 3 + 3) % 3;
  return axes[static_cast<size_t>(next)];
}

inline DrawShapeToolParameters::StairDirection cycleStairDirection(
  const DrawShapeToolParameters::StairDirection dir, const int delta)
{
  using Dir = DrawShapeToolParameters::StairDirection;
  constexpr auto dirs = std::array{Dir::PosX, Dir::NegX, Dir::PosY, Dir::NegY};
  int idx = 0;
  for (int i = 0; i < 4; ++i)
  {
    if (dirs[static_cast<size_t>(i)] == dir)
    {
      idx = i;
      break;
    }
  }
  const int next = ((idx + delta) % 4 + 4) % 4;
  return dirs[static_cast<size_t>(next)];
}

inline mdl::CircleShape stepCircleShape(const mdl::CircleShape& current, const int delta)
{
  return std::visit(
    kdl::overload(
      [&](const mdl::EdgeAlignedCircle& c) -> mdl::CircleShape {
        const int next = std::clamp(static_cast<int>(c.numSides) + delta, 3, 96);
        return mdl::EdgeAlignedCircle{static_cast<size_t>(next)};
      },
      [&](const mdl::VertexAlignedCircle& c) -> mdl::CircleShape {
        const int next = std::clamp(static_cast<int>(c.numSides) + delta, 3, 96);
        return mdl::VertexAlignedCircle{static_cast<size_t>(next)};
      },
      [&](const mdl::ScalableCircle& c) -> mdl::CircleShape {
        const int next = std::clamp(static_cast<int>(c.precision) + delta, 0, 3);
        return mdl::ScalableCircle{static_cast<size_t>(next)};
      }),
    current);
}

inline bool drawShapeAcceptsScroll(
  const DrawShapeToolExtensionKind kind, const bool shiftDown)
{
  switch (kind)
  {
  case DrawShapeToolExtensionKind::Cylinder:
  case DrawShapeToolExtensionKind::Cone:
  case DrawShapeToolExtensionKind::Arch:
  case DrawShapeToolExtensionKind::UvSphere:
  case DrawShapeToolExtensionKind::Stairs:
    return true;
  case DrawShapeToolExtensionKind::IcoSphere:
  case DrawShapeToolExtensionKind::QuadSphere:
    return !shiftDown;
  case DrawShapeToolExtensionKind::Cuboid:
    return false;
  }
  return false;
}

inline bool applyDrawShapeScroll(
  DrawShapeToolParameters& params,
  const DrawShapeToolExtensionKind kind,
  const mdl::Grid& grid,
  const int delta,
  const bool shiftDown)
{
  if (delta == 0 || !drawShapeAcceptsScroll(kind, shiftDown))
  {
    return false;
  }

  const double gridStep = std::max(1.0, grid.actualSize());

  switch (kind)
  {
  case DrawShapeToolExtensionKind::Cylinder:
  case DrawShapeToolExtensionKind::Cone:
    if (shiftDown)
    {
      params.setAxis(cycleAxis(params.axis(), delta));
    }
    else
    {
      params.setCircleShape(stepCircleShape(params.circleShape(), delta));
    }
    return true;

  case DrawShapeToolExtensionKind::Arch:
    if (shiftDown)
    {
      params.setThickness(
        std::clamp(params.thickness() + static_cast<double>(delta) * gridStep, 1.0, 1024.0));
    }
    else
    {
      params.setCircleShape(stepCircleShape(params.circleShape(), delta));
    }
    return true;

  case DrawShapeToolExtensionKind::UvSphere:
    if (shiftDown)
    {
      const int nextRings =
        std::clamp(static_cast<int>(params.numRings()) + delta, 1, 256);
      params.setNumRings(static_cast<size_t>(nextRings));
    }
    else
    {
      params.setCircleShape(stepCircleShape(params.circleShape(), delta));
    }
    return true;

  case DrawShapeToolExtensionKind::IcoSphere: {
    const int nextAcc = std::clamp(static_cast<int>(params.accuracy()) + delta, 1, 4);
    params.setAccuracy(static_cast<size_t>(nextAcc));
    return true;
  }

  case DrawShapeToolExtensionKind::QuadSphere: {
    const int nextSubdiv =
      std::clamp(static_cast<int>(params.quadSphereSubdivisions()) + delta, 1, 6);
    params.setQuadSphereSubdivisions(static_cast<size_t>(nextSubdiv));
    return true;
  }

  case DrawShapeToolExtensionKind::Stairs:
    if (shiftDown)
    {
      params.setStairDirection(cycleStairDirection(params.stairDirection(), delta));
    }
    else
    {
      params.setStepHeight(std::clamp(
        params.stepHeight() + static_cast<double>(delta) * gridStep, 1.0, 1024.0));
    }
    return true;

  case DrawShapeToolExtensionKind::Cuboid:
    return false;
  }

  return false;
}

} // namespace tb::ui
