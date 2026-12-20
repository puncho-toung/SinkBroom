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
  bool m_lastShiftDown = false;
  bool m_lastAltDown = false;
  bool m_lastCtrlDown = false;

public:
  int consume(const InputState& inputState)
  {
    const bool shiftDown = inputState.modifierKeysDown(ModifierKeys::Shift);
    const bool altDown = inputState.modifierKeysDown(ModifierKeys::Alt);
    const bool ctrlDown = inputState.modifierKeysDown(ModifierKeys::CtrlCmd);
    if (
      shiftDown != m_lastShiftDown || altDown != m_lastAltDown
      || ctrlDown != m_lastCtrlDown)
    {
      m_accumulator = 0.0f;
      m_lastShiftDown = shiftDown;
      m_lastAltDown = altDown;
      m_lastCtrlDown = ctrlDown;
    }

    float raw = inputState.scrollY();
    if (raw == 0.0f && (shiftDown || altDown))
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
      const auto prev = params.axis();
      const auto next = cycleAxis(prev, delta);
      if (next == prev)
      {
        return false;
      }
      params.setAxis(next);
      return true;
    }
    else
    {
      const auto prev = params.circleShape();
      const auto next = stepCircleShape(prev, delta);
      if (next == prev)
      {
        return false;
      }
      params.setCircleShape(next);
      return true;
    }

  case DrawShapeToolExtensionKind::Arch:
    if (shiftDown)
    {
      const double prev = params.thickness();
      const double next =
        std::clamp(prev + static_cast<double>(delta) * gridStep, 1.0, 1024.0);
      if (std::abs(next - prev) <= 1e-6)
      {
        return false;
      }
      params.setThickness(next);
      return true;
    }
    else
    {
      const auto prev = params.circleShape();
      const auto next = stepCircleShape(prev, delta);
      if (next == prev)
      {
        return false;
      }
      params.setCircleShape(next);
      return true;
    }

  case DrawShapeToolExtensionKind::UvSphere:
    if (shiftDown)
    {
      const size_t prev = params.numRings();
      const size_t next =
        static_cast<size_t>(std::clamp(static_cast<int>(prev) + delta, 1, 256));
      if (next == prev)
      {
        return false;
      }
      params.setNumRings(next);
      return true;
    }
    else
    {
      const auto prev = params.circleShape();
      const auto next = stepCircleShape(prev, delta);
      if (next == prev)
      {
        return false;
      }
      params.setCircleShape(next);
      return true;
    }

  case DrawShapeToolExtensionKind::IcoSphere: {
    const size_t prev = params.accuracy();
    const size_t next =
      static_cast<size_t>(std::clamp(static_cast<int>(prev) + delta, 1, 4));
    if (next == prev)
    {
      return false;
    }
    params.setAccuracy(next);
    return true;
  }

  case DrawShapeToolExtensionKind::QuadSphere: {
    const size_t prev = params.quadSphereSubdivisions();
    const size_t next =
      static_cast<size_t>(std::clamp(static_cast<int>(prev) + delta, 1, 6));
    if (next == prev)
    {
      return false;
    }
    params.setQuadSphereSubdivisions(next);
    return true;
  }

  case DrawShapeToolExtensionKind::Stairs:
    if (shiftDown)
    {
      const auto prev = params.stairDirection();
      const auto next = cycleStairDirection(prev, delta);
      if (next == prev)
      {
        return false;
      }
      params.setStairDirection(next);
      return true;
    }
    else
    {
      const double prev = params.stepHeight();
      const double next =
        std::clamp(prev + static_cast<double>(delta) * gridStep, 1.0, 1024.0);
      if (std::abs(next - prev) <= 1e-6)
      {
        return false;
      }
      params.setStepHeight(next);
      return true;
    }

  case DrawShapeToolExtensionKind::Cuboid:
    return false;
  }

  return false;
}

} // namespace tb::ui
