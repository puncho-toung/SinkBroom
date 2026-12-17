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

#include "base/NotifierConnection.h"
#include "ui/ScrollUtils.h"
#include "ui/ToolController.h"

#include "vm/vec.h"

#include <cstddef>
#include <memory>
#include <optional>

namespace tb::ui
{
class CurveShapeTool;

class CurveShapeToolController2D : public ToolController
{
private:
  CurveShapeTool& m_tool;
  std::optional<vm::vec3d> m_hoverPoint;
  std::optional<size_t> m_hoveredPointIndex;
  bool m_hoveringStartPoint = false;
  bool m_shiftHoverBand = false;
  ScrollNotchAccumulator m_scrollAccumulator;
  NotifierConnection m_notifierConnection;

public:
  explicit CurveShapeToolController2D(CurveShapeTool& tool);

  Tool& tool() override;
  const Tool& tool() const override;

  const std::optional<vm::vec3d>& hoverPoint() const;
  const std::optional<size_t>& hoveredPointIndex() const;
  bool hoveringStartPoint() const;
  bool shiftHoverBand() const;

  void modifierKeyChange(const InputState& inputState) override;
  void mouseMove(const InputState& inputState) override;
  bool consumeMouseScroll(const InputState& inputState) override;
  bool handleMouseScroll(const InputState& inputState);
  bool mouseClick(const InputState& inputState) override;
  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override;

  void render(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) override;

  bool cancel() override;

private:
  void resetHoverState();
  void syncHoverStateFromTool();
};

class CurveShapeToolController3D : public ToolController
{
private:
  CurveShapeTool& m_tool;
  std::optional<vm::vec3d> m_hoverPoint;
  std::optional<vm::vec3d> m_hoverNormal;
  std::optional<size_t> m_hoveredPointIndex;
  bool m_hoverOnBrush = false;
  bool m_hoveringStartPoint = false;
  bool m_shiftHoverBand = false;
  ScrollNotchAccumulator m_scrollAccumulator;
  NotifierConnection m_notifierConnection;

public:
  explicit CurveShapeToolController3D(CurveShapeTool& tool);

  Tool& tool() override;
  const Tool& tool() const override;

  const std::optional<vm::vec3d>& hoverPoint() const;
  const std::optional<vm::vec3d>& hoverNormal() const;
  const std::optional<size_t>& hoveredPointIndex() const;
  bool hoverOnBrush() const;
  bool hoveringStartPoint() const;
  bool shiftHoverBand() const;

  void modifierKeyChange(const InputState& inputState) override;
  void mouseMove(const InputState& inputState) override;
  bool consumeMouseScroll(const InputState& inputState) override;
  bool handleMouseScroll(const InputState& inputState);
  bool mouseClick(const InputState& inputState) override;
  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override;

  void render(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) override;

  bool cancel() override;

private:
  void resetHoverState();
  void syncHoverStateFromTool();
};

} // namespace tb::ui
