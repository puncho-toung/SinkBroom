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

#pragma once

#include "base/Notifier.h"
#include "base/NotifierConnection.h"
#include "mdl/BrushBooleanOps.h"
#include "ui/Tool.h"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace tb
{
namespace mdl
{
class BrushNode;
class Node;
class PickResult;
struct SelectionChange;
} // namespace mdl

namespace render
{
class BrushRenderer;
class RenderBatch;
class RenderContext;
} // namespace render

namespace ui
{
class MapDocument;

class BooleanTool : public Tool
{
private:
  MapDocument& m_document;
  mdl::BrushBooleanOp m_operation;
  bool m_keepSource = false;
  bool m_convexHullUnion = false;
  std::string m_statusMessage;

  mdl::BrushNode* m_hoveredTarget = nullptr;
  const mdl::BrushNode* m_lastPickBrush = nullptr;
  std::vector<std::unique_ptr<mdl::BrushNode>> m_overlapPreviewNodes;
  std::unique_ptr<render::BrushRenderer> m_overlapRenderer;
  size_t m_previewRebuildCount = 0u;
  size_t m_overlapEvalCount = 0u;

  NotifierConnection m_notifierConnection;

public:
  Notifier<> parametersDidChangeNotifier;

public:
  BooleanTool(MapDocument& document, mdl::BrushBooleanOp operation);
  ~BooleanTool() override;

  bool doActivate() override;
  bool doDeactivate() override;
  ToolInteractionPolicy interactionPolicy() const override;

  MapDocument& document() const;
  mdl::BrushBooleanOp operation() const;

  bool keepSource() const;
  void setKeepSource(bool keepSource);

  bool convexHullUnion() const;
  void setConvexHullUnion(bool convexHullUnion);

  const std::string& statusMessage() const;
  void clearStatusMessage();

  bool hasSelectedBrushes() const;
  size_t selectedBrushCount() const;
  bool canApplyToSelection() const;

  mdl::BrushNode* hoveredTarget() const;
  size_t overlapPreviewBrushCount() const;
  size_t previewRebuildCount() const;
  size_t overlapEvalCount() const;

  bool isEligibleTarget(const mdl::BrushNode* target) const;
  mdl::BrushNode* pickOverlappingTarget(const mdl::PickResult& pickResult) const;

  void updateHoveredTarget(const mdl::PickResult& pickResult);
  void clearHoverPreview();

  bool applyToTarget(mdl::BrushNode& target);
  bool applyToSelectionOrOverlapping();

  void render(render::RenderContext& renderContext, render::RenderBatch& renderBatch);

private:
  std::vector<mdl::BrushNode*> selectedEligibleBrushes() const;
  mdl::BrushNode* pickFrontmostEligibleBrushNoCsg(
    const mdl::PickResult& pickResult) const;
  bool isTargetBrushValid(const mdl::BrushNode* target) const;
  bool resetHoverPreviewState();
  std::string buildHeadsUpText(bool hoverValid) const;

  void connectObservers();
  void documentWasLoaded();
  void selectionDidChange(const mdl::SelectionChange& selectionChange);
  void nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes);
  void nodesWereRemoved(const std::vector<mdl::Node*>& nodes);
  void nodesDidChange(const std::vector<mdl::Node*>& nodes);
  void nodeStateDidChange(const std::vector<mdl::Node*>& nodes);
  void editorContextDidChange();
};

} // namespace ui
} // namespace tb
