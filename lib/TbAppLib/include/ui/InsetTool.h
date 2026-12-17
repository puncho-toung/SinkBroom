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
#include "mdl/Brush.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/Hit.h"
#include "mdl/HitType.h"
#include "mdl/Polyhedron3.h"
#include "ui/Tool.h"

#include "vm/bbox.h"
#include "vm/ray.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tb
{
namespace gl
{
class Camera;
}

namespace mdl
{
class BrushNode;
class Grid;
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

struct InsetVolumeFaceHit
{
  size_t faceIndex = 0u;
  vm::vec3d normal;
  vm::vec3d center;
};

/**
 * Interactive CSG Subtraction Volume ("Inset") tool for brushes and Bezier patches.
 *
 * Starts like the Brush Tool: click/double-click/drag to draw a 2D shape, then Shift+drag
 * to extrude it into an adjustable 3D subtraction volume. Once extruded, the volume keeps
 * tool attention for face extrusion, edge, vertex, or Alt+drag translation on grid.
 * Supports local tool Undo/Redo while drawing and editing the volume. Nothing mutates the
 * map until Enter (`performInset()`), while Esc or exiting the tool clears the volume.
 */
class InsetTool : public Tool
{
public:
  static const mdl::HitType::Type VolumeVertexHitType;
  static const mdl::HitType::Type VolumeEdgeHitType;
  static const mdl::HitType::Type VolumeFaceHitType;

private:
  struct StateSnapshot
  {
    mdl::Polyhedron3 polyhedron;
    std::optional<mdl::Brush> volumeBrush;
  };

  struct HistoryEntry
  {
    std::string name;
    StateSnapshot state;
  };

  MapDocument& m_document;
  bool m_snapToGrid = true;
  bool m_dragging = false;

  std::unique_ptr<mdl::Polyhedron3> m_polyhedron;
  std::optional<mdl::Brush> m_volumeBrush;
  std::unique_ptr<mdl::BrushNode> m_volumePreviewNode;
  std::unique_ptr<render::BrushRenderer> m_brushRenderer;

  std::vector<HistoryEntry> m_undoStack;
  std::vector<HistoryEntry> m_redoStack;

  std::optional<mdl::BrushFaceHandle> m_trimFaceHandle;
  double m_trimWidth = 16.0;
  bool m_trimFullDepth = true;
  double m_trimDepth = 16.0;

  NotifierConnection m_notifierConnection;

public:
  Notifier<> volumeDidChangeNotifier;
  Notifier<> parametersDidChangeNotifier;
  Notifier<> undoStateDidChangeNotifier;

public:
  explicit InsetTool(MapDocument& document);
  ~InsetTool() override;

  bool doActivate() override;
  bool doDeactivate() override;

  const mdl::Grid& grid() const;
  double gridStep() const;
  const vm::bbox3d& worldBounds() const;

  bool snapToGrid() const;
  void setSnapToGrid(bool snapToGrid);

  bool dragging() const;
  void setDragging(bool dragging);

  const mdl::Polyhedron3& polyhedron() const;
  bool hasDrawingShape() const;
  void updatePolyhedron(const mdl::Polyhedron3& polyhedron);
  void commitPolyhedronChange(
    const mdl::Polyhedron3& previousPolyhedron,
    const mdl::Polyhedron3& newPolyhedron,
    std::string actionName);
  bool promotePolyhedronToVolume(
    const mdl::Polyhedron3& previousPolyhedron, std::string actionName);
  void recordVolumeEdit(const mdl::Brush& previousBrush, std::string actionName);

  bool canUndo() const;
  bool canRedo() const;
  const std::string* undoName() const;
  const std::string* redoName() const;
  bool undo();
  bool redo();
  void clearHistory();
  void clearRedoHistory();

  bool hasVolume() const;
  const std::optional<mdl::Brush>& volumeBrush() const;
  void setVolumeBrush(mdl::Brush brush);
  bool setVolumeFromBounds(const vm::bbox3d& bounds);
  void clearVolume();

  bool moveVolumeVertex(const vm::vec3d& oldPos, const vm::vec3d& delta, mdl::Brush& base);
  bool moveVolumeEdge(const vm::segment3d& oldSeg, const vm::vec3d& delta, mdl::Brush& base);
  bool extrudeVolumeFace(size_t faceIndex, const vm::vec3d& normalDelta, mdl::Brush& base);
  bool moveVolume(const vm::vec3d& delta);

  std::optional<mdl::Hit> pickVolume(
    const vm::ray3d& pickRay, const gl::Camera& camera, double handleRadius) const;

  bool canPerformInset() const;
  bool performInset();
  bool cancel();

  bool hasTrimFace() const;
  const std::optional<mdl::BrushFaceHandle>& trimFaceHandle() const;
  void setTrimFace(std::optional<mdl::BrushFaceHandle> faceHandle);
  double trimWidth() const;
  void setTrimWidth(double width);
  bool trimFullDepth() const;
  void setTrimFullDepth(bool fullDepth);
  double trimDepth() const;
  void setTrimDepth(double depth);
  bool canPerformAutoTrim() const;
  bool performAutoTrim();

  void render(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const mdl::PickResult& pickResult,
    const std::optional<vm::ray3d>& pickRay = std::nullopt,
    bool shiftDown = false) const;

private:
  std::optional<mdl::Brush> buildBrushFromPolyhedron(
    const mdl::Polyhedron3& polyhedron) const;
  void rebuildPreviewNode();
  bool isTrimFaceValid() const;
  void connectObservers();
  void documentWasLoaded();
  void selectionDidChange(const mdl::SelectionChange& selectionChange);
  void nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes);
  void nodesWereRemoved(const std::vector<mdl::Node*>& nodes);
  void nodesDidChange(const std::vector<mdl::Node*>& nodes);
  void nodeStateDidChange(const std::vector<mdl::Node*>& nodes);
};

} // namespace ui
} // namespace tb
