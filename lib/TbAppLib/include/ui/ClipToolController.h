/*
 Copyright (C) 2010 Kristian Duske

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

namespace tb
{
namespace mdl
{
class BrushFace;
class BrushNode;
class PickResult;
} // namespace mdl

namespace render
{
class RenderBatch;
class RenderContext;
} // namespace render

namespace ui
{
class ClipTool;

class ClipToolControllerBase : public ToolControllerGroup
{
public:
  static constexpr int GenerousDoubleClickWindowMs = 450;

protected:
  ClipTool& m_tool;
  ScrollNotchAccumulator m_scrollAccumulator;

protected:
  explicit ClipToolControllerBase(ClipTool& tool);
  ~ClipToolControllerBase() override;

public:
  Tool& tool() override;
  const Tool& tool() const override;

  bool hasPendingSelectionSwap() const;
  bool flushPendingSelectionSwap();
  void cancelPendingSelectionSwap();

  void pick(const InputState& inputState, mdl::PickResult& pickResult) override;
  void modifierKeyChange(const InputState& inputState) override;
  void mouseMove(const InputState& inputState) override;
  bool mouseClick(const InputState& inputState) override;
  bool mouseDoubleClick(const InputState& inputState) override;
  bool consumeMouseScroll(const InputState& inputState) override;
  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override;

  void setRenderOptions(
    const InputState& inputState, render::RenderContext& renderContext) const override;
  void render(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) override;

  bool cancel() override;

protected:
  virtual std::unique_ptr<GestureTracker> acceptExtrudePolygonDrag(
    const InputState& inputState) = 0;

private:
  void updateHoverTrimHighlight(const InputState& inputState);
};

class ClipToolController2D : public ClipToolControllerBase
{
public:
  explicit ClipToolController2D(ClipTool& tool);

protected:
  std::unique_ptr<GestureTracker> acceptExtrudePolygonDrag(
    const InputState& inputState) override;
};

class ClipToolController3D : public ClipToolControllerBase
{
public:
  explicit ClipToolController3D(ClipTool& tool);

protected:
  std::unique_ptr<GestureTracker> acceptExtrudePolygonDrag(
    const InputState& inputState) override;
};

} // namespace ui
} // namespace tb
