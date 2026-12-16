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

#include "base/NotifierConnection.h"
#include "ui/RotateHandle.h"
#include "ui/RotateHandleController.h"
#include "ui/Tool.h"

#include "vm/mat.h"
#include "vm/polygon.h"
#include "vm/scalar.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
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
class Command;
class Grid;
} // namespace mdl

namespace render
{
class RenderBatch;
class RenderContext;
} // namespace render

namespace ui
{
class MapDocument;

class RotateTool : public Tool, public RotateHandleDelegate
{
public:
  enum class ComponentMode
  {
    None,
    Vertex,
    Edge,
    Face
  };

private:
  MapDocument& m_document;
  mutable RotateHandle m_handle;
  double m_angle = vm::to_radians(15.0);
  ComponentMode m_componentMode = ComponentMode::None;
  bool m_dragging = false;
  bool m_pivotMovedManually = false;
  bool m_pivotShiftedByTranslate = false;
  mutable bool m_rotationCenterDirty = false;
  mutable bool m_rotationCenterNotificationPending = false;
  // ES S3: above the picture-drag threshold a rotation or translation moves only the
  // preview and commits one real transform on release.
  bool m_pictureMode = false;
  vm::vec3d m_pictureCenter;
  vm::vec3d m_pictureAxis;
  double m_pictureAngle = 0.0;
  double m_lastValidAngle = 0.0;
  vm::vec3d m_lastValidCenter;
  vm::vec3d m_lastValidAxis;
  vm::vec3d m_translateStartCenter;
  vm::vec3d m_translateAccumDelta;

  std::vector<vm::vec3d> m_dragInitialVertices;
  std::vector<vm::segment3d> m_dragInitialEdges;
  std::vector<vm::polygon3d> m_dragInitialFaces;
  std::vector<std::pair<mdl::BrushNode*, size_t>> m_dragInitialBrushFaces;

  struct RotationHandleRecord
  {
    std::vector<vm::vec3d> oldVertices;
    std::vector<vm::segment3d> oldEdges;
    std::vector<vm::polygon3d> oldFaces;
    std::vector<std::pair<mdl::BrushNode*, size_t>> oldBrushFaces;
    vm::mat4x4d transform = vm::mat4x4d::identity();
  };
  std::unordered_map<const mdl::Command*, RotationHandleRecord> m_rotationHandleRecords;
  const mdl::Command* m_pendingRotationCommand = nullptr;
  const mdl::Command* m_lastDragCommand = nullptr;
  const mdl::Command* m_undoingRecordedRotation = nullptr;
  const mdl::Command* m_redoingRecordedRotation = nullptr;
  bool m_restoringComponentSelection = false;

  NotifierConnection m_notifierConnection;

public:
  Notifier<vm::vec3d> rotationCenterDidChangeNotifier;
  Notifier<vm::vec3d> rotationCenterWasUsedNotifier;
  Notifier<RotateHandle::HitArea> handleHitAreaDidChangeNotifier;
  Notifier<> targetDidChangeNotifier;

  explicit RotateTool(MapDocument& document);

  bool doActivate() override;
  bool doDeactivate() override;

  ComponentMode componentMode() const;
  void setComponentMode(ComponentMode mode);
  void onComponentSelectionChanged(bool resetManualPivot = true);

  ComponentMode activeTargetKind() const;
  bool hasVisibleHandle() const;
  bool hasTransformTarget() const;
  bool dragging() const;
  bool hasPendingCenterUpdate() const;
  bool isExternalTransactionActive() const;

  void updateToolPageAxis(RotateHandle::HitArea area);

  double angle() const;
  void setAngle(double angle);

  vm::vec3d rotationCenter() const;
  void setRotationCenter(const vm::vec3d& position);
  void resetRotationCenter();

  double minorHandleRadius(const gl::Camera& camera) const;

  void beginRotation();
  void commitRotation();
  void cancelRotation();

  double snapRotationAngle(double angle) const;
  bool applyRotation(const vm::vec3d& center, const vm::vec3d& axis, double angle);
  void applyFixedRotation(const vm::vec3d& center, const vm::vec3d& axis, double angle);

  void beginTranslate();
  DragStatus applyTranslate(const vm::vec3d& delta);
  void commitTranslate();
  void cancelTranslate();

  // RotateHandleDelegate
  Tool& tool() override;
  const Tool& tool() const override;
  const mdl::Grid& grid() const override;
  RotateHandle& handle() override;
  double handleSnapAngle() const override;
  void handleClicked(RotateHandle::HitArea area) override;
  vm::vec3d handleCenter() const override;
  void setHandleCenter(const vm::vec3d& position) override;
  std::unique_ptr<RingDragTracker> beginRingDrag() override;
  std::unique_ptr<TranslateDragTracker> beginTranslateDrag(
    RotateHandle::HitArea area) override;

private:
  std::optional<vm::vec3d> computeDefaultRotationCenter() const;
  void resolveRotationCenterIfDirty() const;
  void ensureRotationCenterUpToDate();
  void updateRotationCenter(const vm::vec3d& position);
  void captureComponentSelection();
  void restoreTransformedComponentSelection(const vm::mat4x4d& transform);
  void restoreComponentHandlesFromSnapshot(
    const std::vector<vm::vec3d>& initialVertices,
    const std::vector<vm::segment3d>& initialEdges,
    const std::vector<vm::polygon3d>& initialFaces,
    const vm::mat4x4d& transform);
  void onSelectionDidChange();
  void onNodesDidChange();
  void onTransactionDone(bool isModification);
  void onTransactionUndone(bool isModification);
  void onCommandDo(mdl::Command& command);
  void onCommandDone(mdl::Command& command);
  void onCommandDoFailed(mdl::Command& command);
  void onCommandUndo(mdl::Command& command);
  void onCommandUndone(mdl::Command& command);
  void onCommandUndoFailed(mdl::Command& command);
  ComponentMode effectiveComponentMode() const;
};

} // namespace ui
} // namespace tb
