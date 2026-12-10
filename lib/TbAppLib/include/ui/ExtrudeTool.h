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

#pragma once

#include "base/Notifier.h"
#include "base/NotifierConnection.h"
#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/HitType.h"
#include "mdl/PatchGeometryOps.h"
#include "ui/Tool.h"

#include "kd/reflection_decl.h"

#include "vm/line.h"
#include "vm/plane.h"
#include "vm/ray.h"
#include "vm/vec.h"

#include <optional>
#include <variant>
#include <vector>

namespace tb
{
namespace gl
{
class Camera;
}

namespace mdl
{
class BrushFace;
class Grid;
class Hit;
class PatchNode;
class PickResult;
} // namespace mdl

namespace ui
{
class MapDocument;

/**
 * Similar to mdl::BrushFaceHandle but caches the Brush state at the beginning of the
 * drag. We need this to be able to make decisions about the drag before reverting the
 * transaction.
 */
struct ExtrudeDragHandle
{
  mdl::BrushFaceHandle faceHandle;
  mdl::Brush brushAtDragStart;

  explicit ExtrudeDragHandle(mdl::BrushFaceHandle faceHandle);

  const mdl::BrushFace& faceAtDragStart() const;
  vm::vec3d faceNormal() const;

  kdl_reflect_decl(ExtrudeDragHandle, faceHandle);
};

struct ExtrudeDragState
{
  /** The drag handles when the drag started. */
  std::vector<ExtrudeDragHandle> initialDragHandles;
  /** The faces being dragged. */
  std::vector<mdl::BrushFaceHandle> currentDragFaces;

  /** Whether or not to create new brushes by splitting the selected brushes. */
  bool splitBrushes = false;
  /** The total drag distance so far. */
  vm::vec3d totalDelta = {0, 0, 0};

  kdl_reflect_decl(
    ExtrudeDragState, initialDragHandles, currentDragFaces, splitBrushes, totalDelta);
};

struct ExtrudeHitData
{
  mdl::BrushFaceHandle face;
  std::variant<vm::plane3d, vm::line3d> dragReference;
  vm::vec3d initialHandlePosition;

  kdl_reflect_decl(ExtrudeHitData, face, dragReference, initialHandlePosition);
};

struct PatchExtrudeHitData
{
  mdl::PatchNode* patchNode = nullptr;
  mdl::PatchEdgeSide side = mdl::PatchEdgeSide::Top;
  mdl::BezierPatch patchAtDragStart;
  vm::vec3d avgOutwardTangent;
  std::vector<vm::vec3d> polyline;
  vm::vec3d initialHandlePosition;

  PatchExtrudeHitData(
    mdl::PatchNode* i_patchNode,
    mdl::PatchEdgeSide i_side,
    mdl::BezierPatch i_patchAtDragStart,
    vm::vec3d i_avgOutwardTangent,
    std::vector<vm::vec3d> i_polyline,
    vm::vec3d i_initialHandlePosition);
};

/**
 * Tool for extruding faces along their normals (Shift+LMB Drag) and patch outer edges
 * along their boundary curve tangents.
 *
 * Also:
 *  - split brushes outward/inward (Ctrl+Shift+LMB Drag)
 *  - move faces along their normals, preserving face shape
 *    (Alt+Shift+LMB Drag, 3D views; movement is constrained to the face normal
 *    by the controller)
 *  - move faces freely (Alt+Shift+LMB Drag, 2D views only)
 *  - stamp a new brush from the dragged face (Ctrl+Alt+Shift+LMB Drag, or plain LMB when
 *    modal disconnected face extrude mode is active via Shift+Space)
 */
class ExtrudeTool : public Tool
{
public:
  static const mdl::HitType::Type ExtrudeHitType;
  static const mdl::HitType::Type PatchExtrudeHitType;

  Notifier<> modalModeDidChangeNotifier;

private:
  MapDocument& m_document;

  /**
   * Propsed drag handles for the next drag. Should only be accessed when m_dragging is
   * false. This needs to be cached here so that it is shared between multiple views.
   * Otherwise, we cannot show the proposed drag handles in all views.
   */
  std::vector<ExtrudeDragHandle> m_proposedDragHandles;
  std::optional<PatchExtrudeHitData> m_proposedPatchEdge;
  bool m_dragging;
  bool m_requireProximityForHorizonPick = false;
  bool m_modalDisconnectedMode = false;

  NotifierConnection m_notifierConnection;

public:
  explicit ExtrudeTool(MapDocument& document);

  bool applies() const;

  void setRequireProximityForHorizonPick(bool require);

  bool modalDisconnectedMode() const;
  void setModalDisconnectedMode(bool enabled);

  const mdl::Grid& grid() const;

  mdl::Hit pick2D(
    const vm::ray3d& pickRay,
    const gl::Camera& camera,
    const mdl::PickResult& pickResult) const;
  mdl::Hit pick3D(
    const vm::ray3d& pickRay,
    const gl::Camera& camera,
    const mdl::PickResult& pickResult) const;

  /**
   * Returns the current proposed drag handles as per the last call to
   * updateProposedDragHandles.
   */
  const std::vector<ExtrudeDragHandle>& proposedDragHandles() const;
  const std::optional<PatchExtrudeHitData>& proposedPatchEdge() const;

  /**
   * Updates the proposed drag handles according to the given picking result.
   */
  void updateProposedDragHandles(const mdl::PickResult& pickResult);

  static std::vector<mdl::BrushFaceHandle> getDragFaces(
    const std::vector<ExtrudeDragHandle>& dragHandles);

  void beginExtrude();
  bool extrude(const vm::vec3d& faceDelta, ExtrudeDragState& dragState);

  void beginSlide();
  bool slide(const vm::vec3d& delta, ExtrudeDragState& dragState);

  void beginStamp();
  bool stamp(const vm::vec3d& handleDelta, ExtrudeDragState& dragState);

  void beginPatchExtrude();
  bool patchExtrude(const PatchExtrudeHitData& hitData, double distance);
  void commitPatchExtrude(bool moved);

  void commit(const ExtrudeDragState& dragState);
  void cancel();

private:
  void connectObservers();
  void clearDragHandlesIfNotDragging();
};
} // namespace ui
} // namespace tb
