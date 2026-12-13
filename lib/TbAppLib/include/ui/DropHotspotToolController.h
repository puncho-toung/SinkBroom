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

#include "mdl/BrushFaceHandle.h"
#include "ui/Tool.h"
#include "ui/ToolController.h"

#include <memory>
#include <string>
#include <vector>

namespace tb::mdl
{
class PatchNode;
}

namespace tb::ui
{
class MapDocument;

/**
 * 3D-viewport-only drop target for `"hotspot:..."` drags from `HotspotBrowser`.
 * Highlights target face(s) while hovering and fits them to the dropped hotspot sheet in
 * a single `"Fit to Hotspot Sheet"` transaction while leaving selection unchanged.
 */
class DropHotspotToolController : public ToolController
{
private:
  class PassiveTool : public Tool
  {
  public:
    PassiveTool()
      : Tool{true}
    {
    }
  };

  MapDocument& m_document;
  PassiveTool m_tool;
  std::vector<mdl::BrushFaceHandle> m_hoverTargetFaces;
  std::vector<mdl::PatchNode*> m_hoverTargetPatches;

public:
  explicit DropHotspotToolController(MapDocument& document);
  ~DropHotspotToolController() override;

  void setHoverTargets(
    std::vector<mdl::BrushFaceHandle> faces, std::vector<mdl::PatchNode*> patches);
  void setHoverTargetFaces(std::vector<mdl::BrushFaceHandle> faces);

private:
  Tool& tool() override;
  const Tool& tool() const override;

  bool shouldAcceptDrop(
    const InputState& inputState, const std::string& payload) const override;
  std::unique_ptr<DropTracker> acceptDrop(
    const InputState& inputState, const std::string& payload) override;

  void render(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) override;

  bool cancel() override;
};

} // namespace tb::ui
