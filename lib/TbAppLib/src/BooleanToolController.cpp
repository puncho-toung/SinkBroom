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

#include "ui/BooleanToolController.h"

#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/PickResult.h"
#include "ui/BooleanTool.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

namespace tb::ui
{
namespace
{

const mdl::Hit& frontmostSelectableNodeHit(
  const InputState& inputState, const mdl::EditorContext& editorContext)
{
  using namespace mdl::HitFilters;
  const mdl::HitFilter isSelectable = [&](const mdl::Hit& hit) {
    if (const auto faceHandle = mdl::hitToFaceHandle(hit))
    {
      if (!editorContext.selectable(*faceHandle->node(), faceHandle->face()))
      {
        return false;
      }
    }
    if (const auto* node = mdl::hitToNode(hit))
    {
      return editorContext.selectable(*mdl::findOutermostClosedGroupOrNode(node));
    }
    return false;
  };
  return inputState.pickResult().first(type(mdl::nodeHitType()) && isSelectable);
}

} // namespace

BooleanToolController::BooleanToolController(BooleanTool& tool)
  : m_tool{tool}
{
}

BooleanToolController::~BooleanToolController() = default;

Tool& BooleanToolController::tool()
{
  return m_tool;
}

const Tool& BooleanToolController::tool() const
{
  return m_tool;
}

void BooleanToolController::modifierKeyChange(const InputState& inputState)
{
  updateHover(inputState);
}

void BooleanToolController::mouseMove(const InputState& inputState)
{
  updateHover(inputState);
}

bool BooleanToolController::mouseClick(const InputState& inputState)
{
  if (
    !inputState.mouseButtonsPressed(MouseButtons::Left)
    || inputState.modifierKeys() != ModifierKeys::None)
  {
    return false;
  }

  if (!m_tool.hasSelectedBrushes())
  {
    return false;
  }

  const auto& editorContext = m_tool.document().map().editorContext();
  const auto& hit = frontmostSelectableNodeHit(inputState, editorContext);
  if (!hit.isMatch())
  {
    // Empty space click while selection exists: no-op, keep tool armed & selection intact
    return true;
  }

  auto* hitNode = mdl::hitToNode(hit);
  auto* outermost = hitNode ? mdl::findOutermostClosedGroupOrNode(hitNode) : nullptr;
  if (auto* brushNode = dynamic_cast<mdl::BrushNode*>(outermost))
  {
    if (m_tool.isEligibleTarget(brushNode))
    {
      m_tool.applyToTarget(*brushNode);
      return true;
    }
  }

  // Non-overlapping brush or other node: let SelectionTool swap selection
  return false;
}

bool BooleanToolController::mouseDoubleClick(const InputState& inputState)
{
  return mouseClick(inputState);
}

void BooleanToolController::render(
  const InputState&,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  m_tool.render(renderContext, renderBatch);
}

bool BooleanToolController::cancel()
{
  m_tool.clearHoverPreview();
  return false;
}

void BooleanToolController::updateHover(const InputState& inputState)
{
  if (
    !inputState.anyToolDragging() && inputState.modifierKeys() == ModifierKeys::None
    && m_tool.hasSelectedBrushes())
  {
    m_tool.updateHoveredTarget(inputState.pickResult());
  }
  else
  {
    m_tool.clearHoverPreview();
  }
}

} // namespace tb::ui
