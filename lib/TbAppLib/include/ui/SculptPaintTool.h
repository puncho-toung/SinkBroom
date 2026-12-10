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
#include "mdl/BrushSculpt.h"
#include "ui/Tool.h"

#include "vm/ray.h"
#include "vm/vec.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace tb
{
namespace mdl
{
class BrushNode;
class Node;
struct SelectionChange;
} // namespace mdl

namespace ui
{
class MapDocument;

/**
 * Unified Sculpt & Paint tool (TW2 / TW §2.3).
 *
 * Operates incrementally via NodeTree spatial queries without building per-brush handle
 * objects (O(1) activation regardless of selection count).
 */
class SculptPaintTool : public Tool
{
public:
  static constexpr double MinSize = 8.0;
  static constexpr double MaxSize = 16384.0;
  static constexpr double MinIntensity = 1.0;
  static constexpr double MaxIntensity = 512.0;

private:
  MapDocument& m_document;
  mdl::SculptParams m_params;
  uint64_t m_nextStrokeId = 1u;

  std::optional<mdl::SculptFrame> m_hoverFrame;
  std::unique_ptr<mdl::BrushSculptSession> m_session;
  mdl::BrushSculptSession::PrePaintMaterialMap m_prePaintMaterials;
  mdl::BrushSculptSession::PrePaintPatchMaterialMap m_prePaintPatchMaterials;
  std::optional<mdl::BrushSculptSession::PrePaintMaterialMap> m_rollbackPrePaintMaterials;
  std::optional<mdl::BrushSculptSession::PrePaintPatchMaterialMap>
    m_rollbackPrePaintPatchMaterials;

  NotifierConnection m_notifierConnection;

public:
  Notifier<> parametersDidChangeNotifier;
  Notifier<> hoverDidChangeNotifier;

public:
  explicit SculptPaintTool(MapDocument& document);
  ~SculptPaintTool() override;

  const mdl::SculptParams& params() const;
  mdl::SculptOperation operation() const;
  mdl::SculptShape shape() const;
  double size() const;
  double intensity() const;
  bool snapToGrid() const;
  bool alsoPaint() const;
  double gridStep() const;

  void setOperation(mdl::SculptOperation op);
  void setShape(mdl::SculptShape shape);
  void setSize(double size);
  void setIntensity(double intensity);
  void setSnapToGrid(bool snapToGrid);
  void setAlsoPaint(bool alsoPaint);

  void decreaseSize();
  void increaseSize();
  void cycleShape();

  const std::optional<mdl::SculptFrame>& hoverFrame() const;
  void setHoverFrame(std::optional<mdl::SculptFrame> frame);

  std::optional<mdl::SculptFrame> pickSelectedBrushSurface(
    const vm::ray3d& pickRay) const;
  bool snapSelectionToGrid();

  bool dragging() const;
  bool beginStroke(const mdl::SculptFrame& startFrame);
  void applyStrokeStep(const vm::vec3d& cursorPos);
  bool endStroke();
  void cancelStroke();

  std::vector<vm::vec3f> previewEdgeLines() const;

  const mdl::BrushSculptSession::PrePaintMaterialMap& prePaintMaterials() const;

private:
  void connectObservers();
  void documentWasLoaded();
  void nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes);

  bool doActivate() override;
  bool doDeactivate() override;
};

} // namespace ui
} // namespace tb
