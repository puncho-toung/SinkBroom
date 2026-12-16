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

#include "ui/ScrollUtils.h"
#include "ui/ToolController.h"

#include <memory>

namespace tb::ui
{
class AssemblePatchTool;

class AssemblePatchToolController2D : public ToolController
{
private:
  AssemblePatchTool& m_tool;
  ScrollNotchAccumulator m_scrollAccumulator;

public:
  explicit AssemblePatchToolController2D(AssemblePatchTool& tool);

  bool consumeMouseScroll(const InputState& inputState) override;

private:
  Tool& tool() override;
  const Tool& tool() const override;

  void modifierKeyChange(const InputState& inputState) override;
  void mouseDown(const InputState& inputState) override;
  void mouseUp(const InputState& inputState) override;
  void mouseMove(const InputState& inputState) override;
  bool mouseClick(const InputState& inputState) override;
  bool mouseDoubleClick(const InputState& inputState) override;
  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override;

  void render(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) override;

  bool cancel() override;
};

class AssemblePatchToolController3D : public ToolController
{
private:
  AssemblePatchTool& m_tool;
  ScrollNotchAccumulator m_scrollAccumulator;

public:
  explicit AssemblePatchToolController3D(AssemblePatchTool& tool);

  bool consumeMouseScroll(const InputState& inputState) override;

private:
  Tool& tool() override;
  const Tool& tool() const override;

  void modifierKeyChange(const InputState& inputState) override;
  void mouseDown(const InputState& inputState) override;
  void mouseUp(const InputState& inputState) override;
  void mouseMove(const InputState& inputState) override;
  bool mouseClick(const InputState& inputState) override;
  bool mouseDoubleClick(const InputState& inputState) override;
  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override;

  void render(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) override;

  bool cancel() override;
};

} // namespace tb::ui
