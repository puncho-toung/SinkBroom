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

namespace tb
{
namespace render
{
class RenderBatch;
class RenderContext;
} // namespace render

namespace ui
{
class TwistTool;

class TwistToolController : public ToolController
{
protected:
  TwistTool& m_tool;
  ScrollNotchAccumulator m_scrollAccumulator;

protected:
  explicit TwistToolController(TwistTool& tool);

public:
  ~TwistToolController() override;

  bool consumeMouseScroll(const InputState& inputState) override;

private:
  Tool& tool() override;
  const Tool& tool() const override;

  void pick(const InputState& inputState, mdl::PickResult& pickResult) override;

  bool mouseClick(const InputState& inputState) override;
  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override;

  void setRenderOptions(
    const InputState& inputState, render::RenderContext& renderContext) const override;
  void render(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) override;

  bool cancel() override;
};

class TwistToolController2D : public TwistToolController
{
public:
  explicit TwistToolController2D(TwistTool& tool);
};

class TwistToolController3D : public TwistToolController
{
public:
  explicit TwistToolController3D(TwistTool& tool);
};

} // namespace ui
} // namespace tb
