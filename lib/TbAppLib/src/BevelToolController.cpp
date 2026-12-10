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

#include "ui/BevelToolController.h"

#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/PickResult.h"
#include "prefs/Preferences.h"
#include "render/RenderContext.h"
#include "ui/BevelTool.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"

#include "vm/scalar.h"

#include <algorithm>
#include <cmath>

namespace tb::ui
{
namespace
{

class BevelGestureTracker : public GestureTracker
{
private:
  BevelTool& m_tool;
  float m_startMouseX = 0.0f;
  float m_startMouseY = 0.0f;
  int m_startSegments = 1;
  double m_startRadius = 16.0;

public:
  BevelGestureTracker(BevelTool& tool, const InputState& inputState)
    : m_tool{tool}
    , m_startMouseX{inputState.mouseX()}
    , m_startMouseY{inputState.mouseY()}
    , m_startSegments{m_tool.segments()}
    , m_startRadius{
        m_tool.radius() > 1e-4 ? m_tool.radius() : std::max(16.0, m_tool.gridStep() * 2.0)}
  {
    m_tool.beginDrag();
    m_tool.updateDrag(m_startSegments, m_startRadius);
  }

  bool update(const InputState& inputState) override
  {
    const float dx = inputState.mouseX() - m_startMouseX;
    // InputState mouseY increases downward from the top-left of the view.
    const float dy = m_startMouseY - inputState.mouseY();

    const int deltaSegs = static_cast<int>(std::round(static_cast<double>(dx) / 24.0));
    const int newSegments =
      std::clamp(m_startSegments + deltaSegs, BevelTool::MinSegments, BevelTool::MaxSegments);

    const double gridStep = std::max(0.125, m_tool.gridStep());
    const double stepPerPixel = std::max(0.0625, gridStep / 16.0);
    double rawRadius = m_startRadius + static_cast<double>(dy) * stepPerPixel;

    if (m_tool.snapToGrid())
    {
      rawRadius = std::round(rawRadius / gridStep) * gridStep;
      rawRadius = std::clamp(rawRadius, gridStep, 4096.0);
    }
    else
    {
      rawRadius = std::clamp(rawRadius, 0.125, 4096.0);
    }

    m_tool.updateDrag(newSegments, rawRadius);
    return true;
  }

  void end(const InputState&) override { m_tool.endDrag(); }

  void cancel() override { m_tool.cancelDrag(); }
};

} // namespace

BevelToolController::BevelToolController(BevelTool& tool)
  : m_tool{tool}
{
}

BevelToolController::~BevelToolController() = default;

Tool& BevelToolController::tool()
{
  return m_tool;
}

const Tool& BevelToolController::tool() const
{
  return m_tool;
}

void BevelToolController::pick(const InputState& inputState, mdl::PickResult& pickResult)
{
  if (const auto hit = m_tool.pickEdge(
        inputState.pickRay(),
        inputState.camera(),
        static_cast<double>(pref(Preferences::HandleRadius))))
  {
    pickResult.addHit(*hit);
  }
}

bool BevelToolController::mouseClick(const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return false;
  }

  const bool toggle = inputState.modifierKeysPressed(ModifierKeys::CtrlCmd);
  if (
    !toggle && !inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return false;
  }

  using namespace mdl::HitFilters;
  const auto& hit = inputState.pickResult().first(
    type(BevelTool::BrushEdgeHitType | BevelTool::PatchEdgeHitType));
  if (!hit.isMatch())
  {
    if (!toggle)
    {
      m_tool.clearSelection();
      return true;
    }
    return false;
  }

  if (hit.hasType(BevelTool::BrushEdgeHitType))
  {
    const auto& edge = hit.target<BevelBrushEdge>();
    m_tool.selectEdge(edge.brushNode, edge.segment, toggle);
    return true;
  }

  if (hit.hasType(BevelTool::PatchEdgeHitType))
  {
    const auto& patchEdge = hit.target<BevelPatchEdge>();
    m_tool.selectPatchEdge(patchEdge.patchNode, patchEdge.side, toggle);
    return true;
  }

  return false;
}

std::unique_ptr<GestureTracker> BevelToolController::acceptMouseDrag(
  const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }

  if (!inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return nullptr;
  }

  using namespace mdl::HitFilters;
  const auto& hit = inputState.pickResult().first(
    type(BevelTool::BrushEdgeHitType | BevelTool::PatchEdgeHitType));
  if (!hit.isMatch())
  {
    return nullptr;
  }

  if (hit.hasType(BevelTool::BrushEdgeHitType))
  {
    const auto& edge = hit.target<BevelBrushEdge>();
    if (!m_tool.isEdgeSelected(edge.brushNode, edge.segment))
    {
      m_tool.selectEdge(edge.brushNode, edge.segment, false);
    }
  }
  else if (hit.hasType(BevelTool::PatchEdgeHitType))
  {
    const auto& patchEdge = hit.target<BevelPatchEdge>();
    if (!m_tool.isPatchEdgeSelected(patchEdge.patchNode, patchEdge.side))
    {
      m_tool.selectPatchEdge(patchEdge.patchNode, patchEdge.side, false);
    }
  }

  if (!m_tool.hasSelectedEdges())
  {
    return nullptr;
  }

  return std::make_unique<BevelGestureTracker>(m_tool, inputState);
}

void BevelToolController::setRenderOptions(
  const InputState&, render::RenderContext& renderContext) const
{
  if (m_tool.hideOriginalSelectionForPreview())
  {
    renderContext.setHideSelection();
  }
}

void BevelToolController::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  m_tool.render(renderContext, renderBatch, inputState.pickResult());
}

bool BevelToolController::cancel()
{
  return m_tool.cancel();
}

} // namespace tb::ui
