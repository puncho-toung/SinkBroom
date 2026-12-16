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

#include "ui/RotateTool.h"

#include "mdl/BrushNode.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Node.h"
#include "mdl/NodeHandleManager.h"
#include "mdl/NodeHandles.h"
#include "mdl/PatchNode.h"
#include "mdl/Selection.h"
#include "mdl/TransactionScope.h"
#include "mdl/WorldNode.h"

#include "base/Logger.h"
#include "base/Macros.h"
#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"

#include "kd/overload.h"

#include "vm/bbox.h"
#include "vm/constants.h"
#include "vm/mat_ext.h"
#include "ui/MapDocument.h"
#include "ui/RotateHandle.h"

#include <string>

namespace tb::ui
{
namespace
{

class RotateRingDragTracker : public RingDragTracker
{
private:
  RotateTool& m_tool;

public:
  explicit RotateRingDragTracker(RotateTool& tool)
    : m_tool{tool}
  {
    m_tool.beginRotation();
  }

  void apply(const vm::vec3d& center, const vm::vec3d& axis, const double angle) override
  {
    m_tool.applyRotation(center, axis, angle);
  }

  bool tryApply(
    const vm::vec3d& center, const vm::vec3d& axis, const double angle) override
  {
    return m_tool.applyRotation(center, axis, angle);
  }

  void end() override { m_tool.commitRotation(); }

  void cancel() override { m_tool.cancelRotation(); }
};

class RotateTranslateDragTracker : public TranslateDragTracker
{
private:
  RotateTool& m_tool;

public:
  explicit RotateTranslateDragTracker(RotateTool& tool)
    : m_tool{tool}
  {
    m_tool.beginTranslate();
  }

  DragStatus apply(const vm::vec3d& delta) override
  {
    return m_tool.applyTranslate(delta);
  }

  void end() override { m_tool.commitTranslate(); }

  void cancel() override { m_tool.cancelTranslate(); }
};

std::string rotateTransactionName(const RotateTool::ComponentMode mode)
{
  switch (mode)
  {
  case RotateTool::ComponentMode::Vertex:
    return "Rotate Vertices";
  case RotateTool::ComponentMode::Edge:
    return "Rotate Edges";
  case RotateTool::ComponentMode::Face:
    return "Rotate Faces";
  case RotateTool::ComponentMode::None:
    return "Rotate Objects";
    switchDefault();
  }
}

std::string translateTransactionName(const RotateTool::ComponentMode mode)
{
  switch (mode)
  {
  case RotateTool::ComponentMode::Vertex:
    return "Move Vertices";
  case RotateTool::ComponentMode::Edge:
    return "Move Edges";
  case RotateTool::ComponentMode::Face:
    return "Move Faces";
  case RotateTool::ComponentMode::None:
    return "Move Objects";
    switchDefault();
  }
}

bool containsOnlyBrushes(const mdl::Selection& selection)
{
  if (selection.hasOnlyBrushes())
  {
    return true;
  }
  if (!selection.hasNodes() || selection.hasEntities() || selection.hasPatches())
  {
    return false;
  }

  auto foundBrush = false;
  auto foundNonBrush = false;
  for (const auto* node : selection.nodes)
  {
    node->accept(kdl::overload(
      [](const mdl::WorldNode&) {},
      [](const mdl::LayerNode&) {},
      [&](auto&& self, const mdl::GroupNode& groupNode) {
        if (!foundNonBrush)
        {
          groupNode.visitChildren(self);
        }
      },
      [&](const mdl::EntityNode&) { foundNonBrush = true; },
      [&](const mdl::BrushNode&) { foundBrush = true; },
      [&](const mdl::PatchNode&) { foundNonBrush = true; }));
    if (foundNonBrush)
    {
      return false;
    }
  }
  return foundBrush;
}

} // namespace

RotateTool::RotateTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
  , m_handle{true}
{
}

bool RotateTool::doActivate()
{
  m_notifierConnection.disconnect();
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    [this](const auto&) { onSelectionDidChange(); });
  m_notifierConnection += m_document.nodesDidChangeNotifier.connect(
    [this](const auto&) { onNodesDidChange(); });
  m_notifierConnection += m_document.transactionDoneNotifier.connect(
    [this](const auto&, const auto, const bool isModification) {
      onTransactionDone(isModification);
    });
  m_notifierConnection += m_document.transactionUndoneNotifier.connect(
    [this](const auto&, const auto, const bool isModification) {
      onTransactionUndone(isModification);
    });

  m_pivotMovedManually = false;
  m_pivotShiftedByTranslate = false;
  m_rotationCenterDirty = true;
  m_rotationCenterNotificationPending = false;
  targetDidChangeNotifier();
  refreshViews();
  return true;
}

bool RotateTool::doDeactivate()
{
  m_notifierConnection.disconnect();
  m_pivotShiftedByTranslate = false;
  m_rotationCenterDirty = false;
  m_rotationCenterNotificationPending = false;
  return true;
}

RotateTool::ComponentMode RotateTool::componentMode() const
{
  return m_componentMode;
}

void RotateTool::setComponentMode(const ComponentMode mode)
{
  if (m_componentMode == mode)
  {
    return;
  }

  m_componentMode = mode;
  m_pivotMovedManually = false;
  m_pivotShiftedByTranslate = false;
  if (active())
  {
    m_rotationCenterDirty = true;
    targetDidChangeNotifier();
    refreshViews();
  }
}

void RotateTool::onComponentSelectionChanged(const bool resetManualPivot)
{
  if (!active() || m_dragging)
  {
    return;
  }

  if (resetManualPivot || !hasTransformTarget())
  {
    m_pivotMovedManually = false;
    m_pivotShiftedByTranslate = false;
    m_rotationCenterDirty = true;
  }
  else if (!m_pivotMovedManually)
  {
    m_rotationCenterDirty = true;
  }
  targetDidChangeNotifier();
  refreshViews();
}

RotateTool::ComponentMode RotateTool::activeTargetKind() const
{
  return effectiveComponentMode();
}

bool RotateTool::hasVisibleHandle() const
{
  return hasTransformTarget();
}

bool RotateTool::hasTransformTarget() const
{
  const auto& map = m_document.map();
  const auto& nodeHandles = map.nodeHandles();

  switch (effectiveComponentMode())
  {
  case ComponentMode::Vertex:
    return nodeHandles.anyHandleSelected<mdl::VertexHandle>();
  case ComponentMode::Edge:
    return nodeHandles.anyHandleSelected<mdl::EdgeHandle>();
  case ComponentMode::Face:
    return nodeHandles.anyHandleSelected<mdl::FaceHandle>();
  case ComponentMode::None:
    return map.selection().hasNodes();
    switchDefault();
  }
}

bool RotateTool::dragging() const
{
  return m_dragging;
}

bool RotateTool::hasPendingCenterUpdate() const
{
  return m_rotationCenterDirty;
}

bool RotateTool::isExternalTransactionActive() const
{
  return !m_dragging && m_document.map().isTransactionActive();
}

void RotateTool::updateToolPageAxis(const RotateHandle::HitArea area)
{
  handleHitAreaDidChangeNotifier(area);
}

double RotateTool::angle() const
{
  return m_angle;
}

void RotateTool::setAngle(const double angle)
{
  m_angle = angle;
}

vm::vec3d RotateTool::rotationCenter() const
{
  if (active() && m_rotationCenterDirty && !m_dragging)
  {
    resolveRotationCenterIfDirty();
  }
  return m_handle.position();
}

void RotateTool::setRotationCenter(const vm::vec3d& position)
{
  m_pivotMovedManually = true;
  m_pivotShiftedByTranslate = false;
  updateRotationCenter(position);
}

void RotateTool::resetRotationCenter()
{
  m_pivotMovedManually = false;
  m_pivotShiftedByTranslate = false;
  m_rotationCenterDirty = false;
  m_rotationCenterNotificationPending = false;

  if (const auto center = computeDefaultRotationCenter())
  {
    updateRotationCenter(*center);
  }
}

double RotateTool::minorHandleRadius(const gl::Camera& camera) const
{
  if (active() && m_rotationCenterDirty && !m_dragging)
  {
    resolveRotationCenterIfDirty();
  }
  return m_handle.minorHandleRadius(camera);
}

void RotateTool::beginRotation()
{
  ensureRotationCenterUpToDate();

  auto& map = m_document.map();
  map.startTransaction(
    rotateTransactionName(effectiveComponentMode()), mdl::TransactionScope::LongRunning);

  m_dragging = true;
  m_lastValidAngle = 0.0;
  m_lastValidCenter = rotationCenter();
  m_lastValidAxis = vm::vec3d{0, 0, 1};

  // stay live when vertex/edge/face handles are selected (a release rotates only those
  // handles, so a whole-brush picture would misrepresent the drag and snap back).
  m_pictureMode = mdl::canUsePictureDrag(
    map, static_cast<size_t>(pref(Preferences::PictureDragThreshold)));
  m_pictureAngle = 0.0;
  if (m_pictureMode)
  {
    map.beginDragPreview();
  }
}

void RotateTool::commitRotation()
{
  auto& map = m_document.map();
  const auto usedCenter = m_handle.position();
  if (m_pictureMode)
  {
    const auto busy = MapDocument::ScopedBusy{m_document};
    // drop the preview, then run the one real rotation with the final angle inside the
    // still-open transaction (compact undo via D16).
    map.endDragPreview();
    m_pictureMode = false;
    if (
      m_pictureAngle != 0.0
      && !rotateSelection(map, m_pictureCenter, m_pictureAxis, m_pictureAngle, true))
    {
      // the rotation could not be applied (a brush would leave the world or become
      // invalid): drop the drag instead of committing an empty transaction.
      map.logger().warn()
        << "Could not rotate selection cleanly at release (a brush would become invalid "
           "or leave the world); drag reverted.";
      map.cancelTransaction();
      m_dragging = false;
      refreshViews();
      rotationCenterWasUsedNotifier(usedCenter);
      return;
    }
  }
  map.commitTransaction();
  m_dragging = false;
  rotationCenterWasUsedNotifier(usedCenter);
  if (!hasTransformTarget())
  {
    m_pivotMovedManually = false;
    m_pivotShiftedByTranslate = false;
    m_rotationCenterDirty = true;
    targetDidChangeNotifier();
  }
  else if (!m_pivotMovedManually)
  {
    m_rotationCenterDirty = true;
  }
  refreshViews();
}

void RotateTool::cancelRotation()
{
  if (m_pictureMode)
  {
    m_document.map().endDragPreview();
    m_pictureMode = false;
  }
  m_document.map().cancelTransaction();
  m_dragging = false;
  refreshViews();
}

double RotateTool::snapRotationAngle(const double angle) const
{
  return m_document.map().grid().snapAngle(angle);
}

bool RotateTool::applyRotation(
  const vm::vec3d& center, const vm::vec3d& axis, const double angle)
{
  auto& map = m_document.map();
  if (m_pictureMode)
  {
    // rotate only the picture; each step is the absolute rotation, so no rollback.
    m_pictureCenter = center;
    m_pictureAxis = axis;
    m_pictureAngle = angle;
    map.updateDragPreview(
      vm::translation_matrix(center) * vm::rotation_matrix(axis, angle)
      * vm::translation_matrix(-center));
    // repaint every pane: the preview matrix is not a document change (the non-active panes
    // would otherwise freeze until release).
    refreshViews();
    return true;
  }

  const auto normalizedAngle =
    angle > vm::Cd::pi()    ? angle - vm::Cd::two_pi()
    : angle < -vm::Cd::pi() ? angle + vm::Cd::two_pi()
                            : angle;
  if (vm::is_zero(normalizedAngle, vm::Cd::almost_zero()))
  {
    map.rollbackTransaction();
    m_lastValidAngle = 0.0;
    return true;
  }

  map.rollbackTransaction();
  if (rotateSelection(map, center, axis, angle))
  {
    m_lastValidCenter = center;
    m_lastValidAxis = axis;
    m_lastValidAngle = angle;
    return true;
  }

  if (!vm::is_zero(m_lastValidAngle, vm::Cd::almost_zero()))
  {
    rotateSelection(map, m_lastValidCenter, m_lastValidAxis, m_lastValidAngle);
  }
  return false;
}

void RotateTool::applyFixedRotation(
  const vm::vec3d& center, const vm::vec3d& axis, const double angle)
{
  if (!hasTransformTarget())
  {
    return;
  }

  auto& map = m_document.map();
  const auto allowCompact =
    effectiveComponentMode() == ComponentMode::None
    && map.selection().allBrushes().size()
         > static_cast<size_t>(pref(Preferences::PictureDragThreshold));
  const auto busy = MapDocument::ScopedBusy{m_document, allowCompact};
  rotateSelection(map, center, axis, angle, allowCompact);
  rotationCenterWasUsedNotifier(center);
}

void RotateTool::beginTranslate()
{
  ensureRotationCenterUpToDate();

  auto& map = m_document.map();
  map.startTransaction(
    translateTransactionName(effectiveComponentMode()),
    mdl::TransactionScope::LongRunning);

  m_translateStartCenter = rotationCenter();
  m_translateAccumDelta = vm::vec3d{0, 0, 0};
  m_dragging = true;

  m_pictureMode = mdl::canUsePictureDrag(
    map, static_cast<size_t>(pref(Preferences::PictureDragThreshold)));
  if (m_pictureMode)
  {
    map.beginDragPreview();
  }
}

DragStatus RotateTool::applyTranslate(const vm::vec3d& delta)
{
  if (vm::is_zero(delta, vm::Cd::almost_zero()))
  {
    return DragStatus::Continue;
  }

  auto& map = m_document.map();
  if (m_pictureMode)
  {
    const auto bounds = map.selectionBounds();
    if (!bounds)
    {
      return DragStatus::End;
    }
    if (!map.worldBounds().contains(bounds->translate(delta)))
    {
      return DragStatus::Deny;
    }
    m_translateAccumDelta = m_translateAccumDelta + delta;
    map.updateDragPreview(vm::translation_matrix(m_translateAccumDelta));
    updateRotationCenter(m_translateStartCenter + m_translateAccumDelta);
    return DragStatus::Continue;
  }

  const auto& nodeHandles = map.nodeHandles();
  switch (effectiveComponentMode())
  {
  case ComponentMode::Vertex:
  {
    const auto vertexPositions =
      mdl::VertexHandle::getPositions(nodeHandles.selectedHandles<mdl::VertexHandle>());
    const auto result =
      mdl::transformVertices(map, vertexPositions, vm::translation_matrix(delta));
    if (!result.success)
    {
      return DragStatus::Deny;
    }
    m_translateAccumDelta = m_translateAccumDelta + delta;
    updateRotationCenter(m_translateStartCenter + m_translateAccumDelta);
    return result.hasRemainingVertices ? DragStatus::Continue : DragStatus::End;
  }
  case ComponentMode::Edge:
  {
    const auto edgePositions =
      mdl::EdgeHandle::getPositions(nodeHandles.selectedHandles<mdl::EdgeHandle>());
    if (!mdl::transformEdges(map, edgePositions, vm::translation_matrix(delta)))
    {
      return DragStatus::Deny;
    }
    m_translateAccumDelta = m_translateAccumDelta + delta;
    updateRotationCenter(m_translateStartCenter + m_translateAccumDelta);
    return DragStatus::Continue;
  }
  case ComponentMode::Face:
  {
    const auto facePositions =
      mdl::FaceHandle::getPositions(nodeHandles.selectedHandles<mdl::FaceHandle>());
    if (!mdl::transformFaces(map, facePositions, vm::translation_matrix(delta)))
    {
      return DragStatus::Deny;
    }
    m_translateAccumDelta = m_translateAccumDelta + delta;
    updateRotationCenter(m_translateStartCenter + m_translateAccumDelta);
    return DragStatus::Continue;
  }
  case ComponentMode::None:
  {
    const auto bounds = map.selectionBounds();
    if (!bounds)
    {
      return DragStatus::End;
    }
    if (!map.worldBounds().contains(bounds->translate(delta)))
    {
      return DragStatus::Deny;
    }
    if (!mdl::translateSelection(map, delta))
    {
      return DragStatus::Deny;
    }
    m_translateAccumDelta = m_translateAccumDelta + delta;
    updateRotationCenter(m_translateStartCenter + m_translateAccumDelta);
    return DragStatus::Continue;
  }
    switchDefault();
  }
}

void RotateTool::commitTranslate()
{
  auto& map = m_document.map();
  const auto delta = m_translateAccumDelta;
  if (m_pictureMode)
  {
    const auto busy = MapDocument::ScopedBusy{m_document};
    map.endDragPreview();
    m_pictureMode = false;
    if (
      !vm::is_zero(delta, vm::Cd::almost_zero())
      && !mdl::translateSelection(map, delta, true))
    {
      map.logger().warn()
        << "Could not move selection cleanly at release (a brush would become invalid or "
           "leave the world); drag reverted.";
      map.cancelTransaction();
      m_dragging = false;
      updateRotationCenter(m_translateStartCenter);
      return;
    }
  }
  map.commitTransaction();
  if (!vm::is_zero(delta, vm::Cd::almost_zero()) && m_pivotMovedManually)
  {
    m_pivotShiftedByTranslate = true;
  }
  m_dragging = false;
  if (!hasTransformTarget())
  {
    m_pivotMovedManually = false;
    m_pivotShiftedByTranslate = false;
    m_rotationCenterDirty = true;
    targetDidChangeNotifier();
  }
  else if (!m_pivotMovedManually)
  {
    m_rotationCenterDirty = true;
  }
  refreshViews();
}

void RotateTool::cancelTranslate()
{
  auto& map = m_document.map();
  if (m_pictureMode)
  {
    map.endDragPreview();
    m_pictureMode = false;
  }
  map.cancelTransaction();
  m_dragging = false;
  updateRotationCenter(m_translateStartCenter);
}

Tool& RotateTool::tool()
{
  return *this;
}

const Tool& RotateTool::tool() const
{
  return *this;
}

const mdl::Grid& RotateTool::grid() const
{
  return m_document.map().grid();
}

RotateHandle& RotateTool::handle()
{
  if (active() && !m_dragging)
  {
    ensureRotationCenterUpToDate();
  }
  return m_handle;
}

double RotateTool::handleSnapAngle() const
{
  return angle();
}

void RotateTool::handleClicked(const RotateHandle::HitArea area)
{
  updateToolPageAxis(area);
}

vm::vec3d RotateTool::handleCenter() const
{
  return rotationCenter();
}

void RotateTool::setHandleCenter(const vm::vec3d& position)
{
  setRotationCenter(position);
}

std::unique_ptr<RingDragTracker> RotateTool::beginRingDrag()
{
  return std::make_unique<RotateRingDragTracker>(*this);
}

std::unique_ptr<TranslateDragTracker> RotateTool::beginTranslateDrag(
  RotateHandle::HitArea)
{
  if (!hasTransformTarget())
  {
    return nullptr;
  }
  return std::make_unique<RotateTranslateDragTracker>(*this);
}

std::optional<vm::vec3d> RotateTool::computeDefaultRotationCenter() const
{
  const auto& map = m_document.map();
  const auto& nodeHandles = map.nodeHandles();

  switch (effectiveComponentMode())
  {
  case ComponentMode::Vertex:
    if (nodeHandles.anyHandleSelected<mdl::VertexHandle>())
    {
      const auto positions =
        mdl::VertexHandle::getPositions(nodeHandles.selectedHandles<mdl::VertexHandle>());
      auto sum = vm::vec3d{0, 0, 0};
      for (const auto& position : positions)
      {
        sum = sum + position;
      }
      return sum / static_cast<double>(positions.size());
    }
    return std::nullopt;
  case ComponentMode::Edge:
    if (nodeHandles.anyHandleSelected<mdl::EdgeHandle>())
    {
      const auto edges =
        mdl::EdgeHandle::getPositions(nodeHandles.selectedHandles<mdl::EdgeHandle>());
      auto sum = vm::vec3d{0, 0, 0};
      for (const auto& edge : edges)
      {
        sum = sum + edge.center();
      }
      return sum / static_cast<double>(edges.size());
    }
    return std::nullopt;
  case ComponentMode::Face:
    if (nodeHandles.anyHandleSelected<mdl::FaceHandle>())
    {
      const auto faces =
        mdl::FaceHandle::getPositions(nodeHandles.selectedHandles<mdl::FaceHandle>());
      auto sum = vm::vec3d{0, 0, 0};
      for (const auto& face : faces)
      {
        sum = sum + face.center();
      }
      return sum / static_cast<double>(faces.size());
    }
    return std::nullopt;
  case ComponentMode::None:
    break;
  }

  const auto& selection = map.selection();
  if (selection.hasOnlyEntities() && selection.entities.size() == 1)
  {
    const auto& entityNode = *selection.entities.front();
    return entityNode.entity().origin();
  }
  // The pivot of brushes is their centre of mass, snapped to the grid (the owner's ruling,
  // 2026-12-15): a quarter turn about the exact centre of mass of, say, a 16 x 32 brush
  // would leave every vertex half a grid cell off. With grid snapping off it is exact.
  if (selection.hasOnlyBrushes())
  {
    if (const auto com = mdl::brushesCenterOfMass(selection.brushes))
    {
      return map.grid().snap(*com);
    }
  }
  else if (containsOnlyBrushes(selection))
  {
    if (const auto com = mdl::brushesCenterOfMass(selection.allBrushes()))
    {
      return map.grid().snap(*com);
    }
  }
  if (const auto& bounds = map.selectionBounds())
  {
    return map.grid().snap(bounds->center());
  }

  return std::nullopt;
}

void RotateTool::resolveRotationCenterIfDirty() const
{
  if (!m_rotationCenterDirty)
  {
    return;
  }

  m_rotationCenterDirty = false;
  if (const auto center = computeDefaultRotationCenter())
  {
    m_handle.setPosition(*center);
    m_rotationCenterNotificationPending = true;
  }
}

void RotateTool::ensureRotationCenterUpToDate()
{
  resolveRotationCenterIfDirty();
  if (m_rotationCenterNotificationPending)
  {
    m_rotationCenterNotificationPending = false;
    rotationCenterDidChangeNotifier(m_handle.position());
  }
}

void RotateTool::updateRotationCenter(const vm::vec3d& position)
{
  m_rotationCenterDirty = false;
  m_rotationCenterNotificationPending = false;
  m_handle.setPosition(position);
  rotationCenterDidChangeNotifier(position);
  refreshViews();
}

void RotateTool::onSelectionDidChange()
{
  if (!active() || m_dragging)
  {
    return;
  }

  m_pivotMovedManually = false;
  m_pivotShiftedByTranslate = false;
  m_rotationCenterDirty = true;
  targetDidChangeNotifier();
  refreshViews();
}

void RotateTool::onNodesDidChange()
{
  if (!active() || m_dragging)
  {
    return;
  }

  if (!m_pivotMovedManually)
  {
    m_rotationCenterDirty = true;
  }
  if (!m_document.map().isTransactionActive())
  {
    targetDidChangeNotifier();
  }
  refreshViews();
}

void RotateTool::onTransactionDone(const bool)
{
  if (!active() || m_dragging)
  {
    return;
  }

  if (!m_document.map().isTransactionActive())
  {
    if (m_pivotMovedManually && !hasTransformTarget())
    {
      m_pivotMovedManually = false;
      m_pivotShiftedByTranslate = false;
      m_rotationCenterDirty = true;
      targetDidChangeNotifier();
    }
    refreshViews();
  }
}

void RotateTool::onTransactionUndone(const bool isModification)
{
  if (!active() || m_dragging)
  {
    return;
  }

  if (isModification && m_pivotMovedManually && m_pivotShiftedByTranslate)
  {
    m_pivotMovedManually = false;
    m_pivotShiftedByTranslate = false;
    m_rotationCenterDirty = true;
    refreshViews();
  }
  else if (!m_document.map().isTransactionActive())
  {
    refreshViews();
  }
}

RotateTool::ComponentMode RotateTool::effectiveComponentMode() const
{
  if (m_componentMode != ComponentMode::None)
  {
    return m_componentMode;
  }

  const auto& nodeHandles = m_document.map().nodeHandles();
  if (nodeHandles.anyHandleSelected<mdl::VertexHandle>())
  {
    return ComponentMode::Vertex;
  }
  if (nodeHandles.anyHandleSelected<mdl::EdgeHandle>())
  {
    return ComponentMode::Edge;
  }
  if (nodeHandles.anyHandleSelected<mdl::FaceHandle>())
  {
    return ComponentMode::Face;
  }
  return ComponentMode::None;
}

} // namespace tb::ui
