/*
 Copyright (C) 2010 Kristian Duske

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

#include "ui/ToolBox.h"

#include <QDateTime>
#include <QDebug>

#include "ui/DropTracker.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/Tool.h"
#include "ui/ToolChain.h"
#include "ui/ToolController.h"

#include "kd/contracts.h"
#include "kd/invoke.h"
#include "kd/ranges/contains.h"
#include "kd/vector_utils.h"

#include <string>
#include <utility>

namespace tb::ui
{
ToolBox::ToolBox() = default;
ToolBox::~ToolBox() = default;

void ToolBox::addTool(Tool& tool)
{
  m_notifierConnection += tool.refreshViewsNotifier.connect(refreshViewsNotifier);
  m_notifierConnection +=
    tool.toolHandleSelectionChangedNotifier.connect(toolHandleSelectionChangedNotifier);
}

void ToolBox::pick(
  ToolChain& chain, const InputState& inputState, mdl::PickResult& pickResult)
{
  chain.pick(inputState, pickResult);
}

bool ToolBox::dragEnter(
  ToolChain& chain, const InputState& inputState, const std::string& text)
{
  if (!m_enabled || !chain.shouldAcceptDrop(inputState, text))
  {
    return false;
  }

  if (m_dropTracker)
  {
    dragLeave(chain, inputState);
  }

  deactivateAllTools();
  m_dropTracker = chain.dragEnter(inputState, text);
  return m_dropTracker != nullptr;
}

bool ToolBox::dragMove(
  ToolChain& /* chain */, const InputState& inputState, const std::string& /* text */)
{
  if (!m_enabled || !m_dropTracker)
  {
    return false;
  }

  m_dropTracker->move(inputState);
  return true;
}

void ToolBox::dragLeave(ToolChain& /* chain */, const InputState& inputState)
{
  if (!m_enabled || !m_dropTracker)
  {
    return;
  }

  m_dropTracker->leave(inputState);
  m_dropTracker = nullptr;
}

bool ToolBox::dragDrop(
  ToolChain& /* chain */, const InputState& inputState, const std::string& /* text */)
{
  if (!m_enabled || !m_dropTracker)
  {
    return false;
  }

  const auto result = m_dropTracker->drop(inputState);
  m_dropTracker = nullptr;
  return result;
}

void ToolBox::modifierKeyChange(ToolChain& chain, const InputState& inputState)
{
  if (m_enabled)
  {
    chain.modifierKeyChange(inputState);
    if (m_gestureTracker)
    {
      m_gestureTracker->modifierKeyChange(inputState);
    }
  }
}

void ToolBox::mouseDown(ToolChain& chain, const InputState& inputState) const
{
  if (m_enabled)
  {
    chain.mouseDown(inputState);
  }
}

void ToolBox::mouseUp(ToolChain& chain, const InputState& inputState) const
{
  if (m_enabled)
  {
    chain.mouseUp(inputState);
  }
}

bool ToolBox::mouseClick(ToolChain& chain, const InputState& inputState) const
{
  if (m_enabled)
  {
    return chain.mouseClick(inputState);
  }

  return false;
}

void ToolBox::mouseDoubleClick(ToolChain& chain, const InputState& inputState) const
{
  if (m_enabled)
  {
    chain.mouseDoubleClick(inputState);
  }
}

void ToolBox::mouseMove(ToolChain& chain, const InputState& inputState) const
{
  if (m_enabled)
  {
    chain.mouseMove(inputState);
  }
}

bool ToolBox::dragging() const
{
  return m_gestureTracker != nullptr;
}

bool ToolBox::draggingNeedsPickResult() const
{
  return !m_gestureTracker || m_gestureTracker->needsPickResult();
}

bool ToolBox::dropping() const
{
  return m_dropTracker != nullptr;
}

std::optional<vm::vec3d> ToolBox::activeDragPoint() const
{
  return m_gestureTracker ? m_gestureTracker->activeDragPoint() : std::nullopt;
}

std::optional<vm::vec3d> ToolBox::activeDropPoint() const
{
  return m_dropTracker ? m_dropTracker->activeDropPoint() : std::nullopt;
}

void ToolBox::startMouseDrag(ToolChain& chain, const InputState& inputState)
{
  if (m_enabled)
  {
    m_gestureTracker = chain.acceptMouseDrag(inputState);
  }
}

bool ToolBox::mouseDrag(const InputState& inputState)
{
  contract_pre(enabled() && dragging());

  return m_gestureTracker->update(inputState);
}

void ToolBox::endMouseDrag(const InputState& inputState)
{
  contract_pre(enabled() && dragging());

  const auto tracker = std::move(m_gestureTracker);
  const auto notifyDragEnded = kdl::invoke_later{[&]() { dragDidEndNotifier(); }};
  tracker->end(inputState);
}

void ToolBox::cancelMouseDrag()
{
  contract_pre(dragging());

  const auto tracker = std::move(m_gestureTracker);
  const auto notifyDragEnded = kdl::invoke_later{[&]() { dragDidEndNotifier(); }};
  tracker->cancel();
}

void ToolBox::mouseScroll(ToolChain& chain, const InputState& inputState)
{
  if (m_enabled)
  {
    if (m_gestureTracker)
    {
      m_gestureTracker->mouseScroll(inputState);
    }
    else
    {
      chain.mouseScroll(inputState);
    }
  }
}

void ToolBox::startGesture(ToolChain& chain, const InputState& inputState)
{
  contract_pre(!m_gestureTracker);

  if (m_enabled)
  {
    m_gestureTracker = chain.acceptGesture(inputState);
  }
}

void ToolBox::gesturePan(const InputState& inputState)
{
  contract_pre(enabled());

  if (m_gestureTracker)
  {
    m_gestureTracker->update(inputState);
  }
}

void ToolBox::gestureZoom(const InputState& inputState)
{
  contract_pre(enabled());

  if (m_gestureTracker)
  {
    m_gestureTracker->update(inputState);
  }
}

void ToolBox::gestureRotate(const InputState& inputState)
{
  contract_pre(enabled());

  if (m_gestureTracker)
  {
    m_gestureTracker->update(inputState);
  }
}

void ToolBox::endGesture(const InputState& inputState)
{
  contract_pre(enabled());

  if (const auto tracker = std::move(m_gestureTracker))
  {
    const auto notifyDragEnded = kdl::invoke_later{[&]() { dragDidEndNotifier(); }};
    tracker->end(inputState);
  }
}

bool ToolBox::cancel(ToolChain& chain)
{
  if (dragging())
  {
    cancelMouseDrag();
    return true;
  }

  if (chain.cancel())
  {
    return true;
  }

  return deactivateCurrentTool();
}

void ToolBox::toggleTool(Tool& tool)
{
  if (tool.active())
  {
    deactivateTool(tool);
  }
  else
  {
    activateTool(tool);
  }
}

bool ToolBox::deactivateCurrentTool()
{
  if (!m_modalToolStack.empty())
  {
    deactivateTool(*m_modalToolStack.back());
    return true;
  }
  return false;
}

void ToolBox::deactivateAllTools()
{
  if (dragging())
  {
    cancelMouseDrag();
  }

  while (!m_modalToolStack.empty())
  {
    deactivateTool(*m_modalToolStack.back());
  }
}

bool ToolBox::hasActiveModalTool() const
{
  return !m_modalToolStack.empty();
}

const Tool* ToolBox::activatingTool() const
{
  return m_activatingTool;
}

ToolInteractionPolicy ToolBox::activeInteractionPolicy() const
{
  if (m_modalToolStack.empty())
  {
    return ToolInteractionPolicy{
      EmptySpaceClickPolicy::DeselectAll,
      EmptySpaceDragPolicy::BrushMarquee,
      true,
      false};
  }
  return m_modalToolStack.back()->interactionPolicy();
}

bool ToolBox::enabled() const
{
  return m_enabled;
}

void ToolBox::enable()
{
  m_enabled = true;
}

void ToolBox::disable()
{
  contract_pre(!dragging());

  m_enabled = false;
}

bool ToolBox::selectionOwnedByTool() const
{
  return !m_modalToolStack.empty() && m_modalToolStack.back()->ownsSelection();
}

void ToolBox::setRenderOptions(
  ToolChain& chain, const InputState& inputState, render::RenderContext& renderContext)
{
  chain.setRenderOptions(inputState, renderContext);
  if (m_gestureTracker)
  {
    m_gestureTracker->setRenderOptions(inputState, renderContext);
  }
}

void ToolBox::renderTools(
  ToolChain& chain,
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  chain.render(inputState, renderContext, renderBatch);
  if (m_gestureTracker)
  {
    m_gestureTracker->render(inputState, renderContext, renderBatch);
  }
}

void ToolBox::activateTool(Tool& tool)
{
  if (tool.active())
  {
    return;
  }

  const auto* previousActivatingTool = m_activatingTool;
  const auto previousSwitching = m_switchingTools;
  m_activatingTool = &tool;
  m_switchingTools = true;
  const auto restoreState = kdl::invoke_later{[&]() {
    m_activatingTool = previousActivatingTool;
    m_switchingTools = previousSwitching;
  }};

  const auto previouslySuppressedTools = currentlySuppressedTools();

  for (auto* excludedTool : excludedTools(tool))
  {
    if (excludedTool->active())
    {
      deactivateToolInternal(*excludedTool, false);
    }
  }

  const bool activated = tool.activate();
  const auto nowSuppressedTools = currentlySuppressedTools();

  const auto toolsToSuppress =
    kdl::set_difference(nowSuppressedTools, previouslySuppressedTools);
  for (auto* toolToSuppress : toolsToSuppress)
  {
    if (toolToSuppress->active())
    {
      toolToSuppress->deactivate();
      toolDeactivatedNotifier(*toolToSuppress);
    }
  }

  const auto toolsToRelease =
    kdl::set_difference(previouslySuppressedTools, nowSuppressedTools);
  for (auto* toolToRelease : toolsToRelease)
  {
    if (!toolToRelease->active())
    {
      toolToRelease->activate();
      toolActivatedNotifier(*toolToRelease);
    }
  }

  if (activated)
  {
    m_modalToolStack.push_back(&tool);
    toolActivatedNotifier(tool);
  }
}

void ToolBox::deactivateTool(Tool& tool)
{
  deactivateToolInternal(tool, !m_switchingTools);
}

void ToolBox::deactivateToolInternal(Tool& tool, const bool releaseSuppressed)
{
  if (!tool.active())
  {
    std::erase(m_modalToolStack, &tool);
    return;
  }

  if (dragging())
  {
    cancelMouseDrag();
  }

  const auto previouslySuppressedTools =
    releaseSuppressed ? currentlySuppressedTools() : std::vector<Tool*>{};

  tool.deactivate();
  std::erase(m_modalToolStack, &tool);
  toolDeactivatedNotifier(tool);

  if (releaseSuppressed)
  {
    const auto toolsToRelease =
      kdl::set_difference(previouslySuppressedTools, currentlySuppressedTools());
    for (auto* toolToRelease : toolsToRelease)
    {
      if (!toolToRelease->active())
      {
        toolToRelease->activate();
        toolActivatedNotifier(*toolToRelease);
      }
    }
  }
}

std::vector<Tool*> ToolBox::excludedTools(const Tool& tool) const
{
  auto result = std::vector<Tool*>{};
  for (const auto& exclusiveToolGroup : m_exclusiveToolGroups)
  {
    if (kdl::ranges::contains(exclusiveToolGroup, &tool))
    {
      kdl::vec_append(result, exclusiveToolGroup);
    }
  }
  return kdl::vec_sort_and_remove_duplicates(std::move(result));
}

std::vector<Tool*> ToolBox::currentlySuppressedTools() const
{
  auto result = std::vector<Tool*>{};
  for (const auto& [primaryTool, suppressedTools] : m_suppressedTools)
  {
    if (primaryTool->active())
    {
      kdl::vec_append(result, suppressedTools);
    }
  }
  return kdl::vec_sort_and_remove_duplicates(std::move(result));
}

} // namespace tb::ui
