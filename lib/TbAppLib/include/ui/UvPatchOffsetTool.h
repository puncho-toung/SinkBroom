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

#include <functional>
#include <memory>

namespace tb::gl
{
class OrthographicCamera;
} // namespace tb::gl

namespace tb::mdl
{
class PatchNode;
} // namespace tb::mdl

namespace tb::ui
{
class GestureTracker;
class MapDocument;

/**
 * Interactive UV offset drag tool for selected Bezier patches in UvView.
 * Translates patch UVs in texel space when left-dragging (hold Ctrl to disable grid snap).
 */
class UvPatchOffsetTool : public ToolController, public Tool
{
private:
  MapDocument& m_document;
  const gl::OrthographicCamera& m_camera;
  std::function<const mdl::PatchNode*()> m_activePatchGetter;
  std::function<vm::vec2i()> m_subDivisionsGetter;

public:
  UvPatchOffsetTool(
    MapDocument& document,
    const gl::OrthographicCamera& camera,
    std::function<const mdl::PatchNode*()> activePatchGetter,
    std::function<vm::vec2i()> subDivisionsGetter);

private:
  Tool& tool() override;
  const Tool& tool() const override;

  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override;

  bool cancel() override;
};

} // namespace tb::ui
