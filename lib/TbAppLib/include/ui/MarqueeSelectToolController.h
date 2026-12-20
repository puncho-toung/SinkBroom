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

#include "ui/Tool.h"
#include "ui/ToolController.h"

#include <memory>

namespace tb::ui
{
class GestureTracker;
class InputState;
class MapDocument;
class MarqueeSelectTool;

/**
 * Accepts left-drags in empty space or over unselected objects when MarqueeSelectTool is
 * active, providing budgeted live BVH marquee highlighting and commit on release.
 * Holding Ctrl/Cmd bypasses marquee drag-selection and falls through to SelectionTool.
 */
class MarqueeSelectToolController : public ToolController
{
private:
  MarqueeSelectTool& m_tool;
  MapDocument& m_document;
  ToolInteractionPolicyQuery m_policyQuery;

public:
  MarqueeSelectToolController(
    MarqueeSelectTool& tool,
    MapDocument& document,
    ToolInteractionPolicyQuery policyQuery = {});

  Tool& tool() override;
  const Tool& tool() const override;

  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override;
  bool cancel() override;
};

} // namespace ui
