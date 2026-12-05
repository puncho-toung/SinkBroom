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
#include <optional>

namespace tb
{
namespace mdl
{
struct AasEdgePick;
class PickResult;
}

namespace ui
{
class GestureTracker;
class MapDocument;

/**
 * Phase 2C H3: the AAS panel's edge pick mode in a map view. While the mode is on, a left
 * click picks the drawn AAS floor edge nearest the mouse (within a few pixels and, in the
 * 3D view, not behind the first opaque brush the click hits) and hands it to the panel;
 * the edge a click would pick follows the mouse; a left drag does nothing (it would move
 * the selection); Escape ends the mode. While the mode is off, every event passes on.
 */
class AasEdgePickTool : public ToolController, public Tool
{
public:
  // how near the mouse an edge must lie on the screen
  static constexpr float PickPixels = 6.0f;

private:
  MapDocument& m_document;

public:
  explicit AasEdgePickTool(MapDocument& document);
  ~AasEdgePickTool() override;

  /**
   * Phase 2C H4: how far along the ray of the pick result the first opaque brush, patch
   * or terrain face lies (float max: none); a see-through brush (clip, trigger) hides
   * nothing. The edge pick and the area pick ignore the floors behind it in the 3D view.
   */
  static float firstOpaqueHit(const mdl::PickResult& pickResult);

private:
  Tool& tool() override;
  const Tool& tool() const override;

  void mouseMove(const InputState& inputState) override;
  bool mouseClick(const InputState& inputState) override;
  bool mouseDoubleClick(const InputState& inputState) override;
  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override;
  bool cancel() override;

  bool picking(const InputState& inputState) const;
  std::optional<mdl::AasEdgePick> pickEdge(const InputState& inputState) const;
};

} // namespace ui
} // namespace tb
