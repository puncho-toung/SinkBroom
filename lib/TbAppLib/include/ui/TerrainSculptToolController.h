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

/** The 3D controller of the terrain sculpt tool: a left drag on a terrain cap is one stroke. */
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

  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override;
  /** The cursor: the dab's circle on the picked point and the mode, radius and amount. */
  void render(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) override;
  bool cancel() override;
};

} // namespace tb::ui
