/*
 Copyright (C) 2026 NecroGame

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

#include "ui/ToolController.h"

#include <memory>

namespace tb::ui
{
class TerrainSculptTool;

/**
 * The 3D controller of the terrain sculpt tool: a left drag on a terrain cap is one
 * stroke. In the path mode (LF3) a click on the terrain adds a point (Shift+click inserts
 * it into the nearest segment), a drag on a point moves it, any other left drag on the
 * terrain is taken and does nothing (no selected tile moves), Escape clears the path.
 */
class TerrainSculptToolController : public ToolController
{
private:
  TerrainSculptTool& m_tool;

public:
  explicit TerrainSculptToolController(TerrainSculptTool& tool);
  ~TerrainSculptToolController() override;

private:
  Tool& tool() override;
  const Tool& tool() const override;

  /** LF3: the path's points as handles. */
  void pick(const InputState& inputState, mdl::PickResult& pickResult) override;
  bool mouseClick(const InputState& inputState) override;
  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override;
  /**
   * The cursor: the dab's circle on the picked point and the mode, radius and amount; in
   * the path mode the path, its band, its points and the readout.
   */
  void render(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) override;
  bool cancel() override;
};

} // namespace tb::ui
