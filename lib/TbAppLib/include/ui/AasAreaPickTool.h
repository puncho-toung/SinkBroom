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

#include "vm/vec.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace tb
{
namespace gl
{
class Camera;
}

namespace ui
{
class GestureTracker;
class MapDocument;

/**
 * Phase 2C H4: what a click or a drag in the AAS panel's area pick mode picked, and how
 * the selection takes it. The areas are the loaded overlay's numbers at the time of the
 * pick (the panel turns them into its selection at once).
 */
struct AasPickedAreas
{
  enum class Op
  {
    Replace, // a click or a drag: these areas only
    Toggle,  // Ctrl + click: the area in or out
    Add,     // Ctrl + drag: these areas too
    Remove,  // Ctrl + Shift + click or drag: these areas out
  };
  Op op = Op::Replace;
  std::vector<uint32_t> areas; // ascending; empty: no area under the click or in the drag
  bool rectangle = false;      // a drag's rectangle (else a click)
  size_t hidden = 0; // a drag in the 3D view: areas in it behind a brush, left out
  double milliseconds = 0.0; // the query's time
};

/**
 * Phase 2C H4: the AAS panel's area pick mode in a map view, beside H3's edge pick (one
 * of the two is on at a time; MapDocument sees to it). While the mode is on, a left click
 * picks the shown AAS floor area under the mouse (in the 3D view not one behind the first
 * opaque brush the click hits; where the ray meets no floor, as in a side view, the area
 * of the floor edge nearest the mouse); a left drag draws a rectangle and picks the shown
 * areas whose floor centre lies in it (in the 3D view only those whose centre no opaque
 * brush hides); Ctrl adds a dragged rectangle or turns a clicked area in or out, Ctrl +
 * Shift removes; the area a click would pick is outlined under the mouse; Escape ends the
 * mode. A click or a drag that finds no area leaves the selection as it is. While the
 * mode is off, every event passes on.
 */
class AasAreaPickTool : public ToolController, public Tool
{
private:
  MapDocument& m_document;

public:
  explicit AasAreaPickTool(MapDocument& document);
  ~AasAreaPickTool() override;

  /** How the selection takes a pick with the modifiers held now. */
  static AasPickedAreas::Op pickOp(const InputState& inputState, bool rectangle);

  /** The shown area under the pick ray of the input state, or 0. */
  uint32_t pickArea(const InputState& inputState) const;

  /**
   * The shown areas whose floor centre lies in the rectangle between the two points (the
   * input state's mouse coordinates); in a 3D view without those an opaque brush hides.
   */
  AasPickedAreas pickRectangle(
    const InputState& inputState, const vm::vec2f& from, const vm::vec2f& to) const;

  /** Hands a pick to the panel through the document. */
  void picked(AasPickedAreas pick);

private:
  Tool& tool() override;
  const Tool& tool() const override;

  void mouseMove(const InputState& inputState) override;
  bool mouseClick(const InputState& inputState) override;
  bool mouseDoubleClick(const InputState& inputState) override;
  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override;
  bool cancel() override;

  bool picking() const;
};

} // namespace ui
} // namespace tb
