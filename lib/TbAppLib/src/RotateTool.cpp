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

#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/Grid.h"
#include "mdl/Map.h"
#include "mdl/Map_Geometry.h"
#include "mdl/NodeHandles.h"
#include "mdl/Selection.h"
#include "mdl/TransactionScope.h"

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"

#include "vm/mat_ext.h"
#include "ui/MapDocument.h"
#include "ui/RotateHandle.h"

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

  void end() override { m_tool.commitRotation(); }

  void cancel() override { m_tool.cancelRotation(); }
};

} // namespace

RotateTool::RotateTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
{
}

bool RotateTool::doActivate()
{
  resetRotationCenter();
  return true;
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
  return m_handle.position();
}

void RotateTool::setRotationCenter(const vm::vec3d& position)
{
  m_handle.setPosition(position);
  rotationCenterDidChangeNotifier(position);
  refreshViews();
}

void RotateTool::resetRotationCenter()
{
  auto& map = m_document.map();

  const auto& selection = map.selection();
  if (selection.hasOnlyEntities() && selection.entities.size() == 1)
  {
    const auto& entityNode = *selection.entities.front();
    setRotationCenter(entityNode.entity().origin());
  }
  else if (const auto& bounds = map.selectionBounds())
  {
    const auto position = map.grid().snap(bounds->center());
    setRotationCenter(position);
  }
}

double RotateTool::minorHandleRadius(const gl::Camera& camera) const
{
  return m_handle.minorHandleRadius(camera);
}

void RotateTool::beginRotation()
{
  auto& map = m_document.map();
  map.startTransaction("Rotate Objects", mdl::TransactionScope::LongRunning);

  // stay live when vertex handles are selected (a release rotates only those vertices, so a
  // whole-brush picture would misrepresent the drag and snap back).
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
      refreshViews();
      rotationCenterWasUsedNotifier(rotationCenter());
      return;
    }
    map.commitTransaction();
    refreshViews();
    rotationCenterWasUsedNotifier(rotationCenter());
    return;
  }
  map.commitTransaction();
  refreshViews();
  rotationCenterWasUsedNotifier(rotationCenter());
}

void RotateTool::cancelRotation()
{
  if (m_pictureMode)
  {
    m_document.map().endDragPreview();
    m_pictureMode = false;
  }
  m_document.map().cancelTransaction();
  refreshViews();
}

double RotateTool::snapRotationAngle(const double angle) const
{
  return m_document.map().grid().snapAngle(angle);
}

void RotateTool::applyRotation(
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
    return;
  }
  map.rollbackTransaction();
  rotateSelection(map, center, axis, angle);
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

} // namespace tb::ui
