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

#include "vm/vec.h"

#include <memory>
#include <optional>

namespace tb::ui
{
class InsetTool;
class MapDocument;

class InsetToolController : public ToolController
{
protected:
  InsetTool& m_tool;
  MapDocument& m_document;
  ScrollNotchAccumulator m_scrollAccumulator;

protected:
  InsetToolController(InsetTool& tool, MapDocument& document);

public:
  ~InsetToolController() override;

  Tool& tool() override;
  const Tool& tool() const override;

  void pick(const InputState& inputState, mdl::PickResult& pickResult) override;
  bool mouseClick(const InputState& inputState) override;
  bool mouseDoubleClick(const InputState& inputState) override;
  bool consumeMouseScroll(const InputState& inputState) override;
  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override;

  void render(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) override;

  bool cancel() override;

protected:
  virtual std::optional<vm::vec3d> pickDrawPoint(const InputState& inputState) const = 0;
  virtual std::unique_ptr<GestureTracker> acceptDrawFaceDrag(
    const InputState& inputState) = 0;
  virtual std::unique_ptr<GestureTracker> acceptExtrudePolygonDrag(
    const InputState& inputState) = 0;
};

class InsetToolController2D : public InsetToolController
{
public:
  InsetToolController2D(InsetTool& tool, MapDocument& document);

protected:
  std::optional<vm::vec3d> pickDrawPoint(const InputState& inputState) const override;
  std::unique_ptr<GestureTracker> acceptDrawFaceDrag(
    const InputState& inputState) override;
  std::unique_ptr<GestureTracker> acceptExtrudePolygonDrag(
    const InputState& inputState) override;
};

class InsetToolController3D : public InsetToolController
{
public:
  InsetToolController3D(InsetTool& tool, MapDocument& document);

protected:
  std::optional<vm::vec3d> pickDrawPoint(const InputState& inputState) const override;
  std::unique_ptr<GestureTracker> acceptDrawFaceDrag(
    const InputState& inputState) override;
  std::unique_ptr<GestureTracker> acceptExtrudePolygonDrag(
    const InputState& inputState) override;
};

} // namespace tb::ui
