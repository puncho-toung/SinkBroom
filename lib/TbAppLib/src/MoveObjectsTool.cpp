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

#include "ui/MoveObjectsTool.h"

#include "mdl/Grid.h"
#include "mdl/Map.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Nodes.h"
#include "mdl/NodeHandles.h"
#include "mdl/Selection.h"
#include "mdl/TransactionScope.h"

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "vm/bbox.h"
#include "vm/mat_ext.h"

#include <cassert>

namespace tb::ui
{

MoveObjectsTool::MoveObjectsTool(MapDocument& document)
  : Tool{true}
  , m_document{document}
{
}

const mdl::Grid& MoveObjectsTool::grid() const
{
  return m_document.map().grid();
}

bool MoveObjectsTool::startMove(const InputState& inputState)
{
  auto& map = m_document.map();

  if (!map.selection().brushFaces.empty())
  {
    return false;
  }

  map.startTransaction(
    duplicateObjects(inputState) ? "Duplicate Objects" : "Move Objects",
    mdl::TransactionScope::LongRunning);
  m_duplicateObjects = duplicateObjects(inputState);

  // ES S3: a large plain-brush move drags only the on-screen picture and commits the
  // real brushes once on release. Duplicate drags stay live for now (the originals and
  // the fresh copies both change here); so do selections under the threshold.
  m_previewDelta = vm::vec3d{0, 0, 0};
  // Stay live when vertex handles are selected: a release then moves only those vertices
  // (Map_Geometry transformSelection), so a whole-brush picture would misrepresent the drag
  // and snap back. Duplicate drags also stay live (originals and copies both change here).
  m_pictureMode =
    !m_duplicateObjects
    && mdl::canUsePictureDrag(
      map, static_cast<size_t>(pref(Preferences::PictureDragThreshold)));
  if (m_pictureMode)
  {
    map.beginDragPreview();
  }
  return true;
}

MoveObjectsTool::MoveResult MoveObjectsTool::move(
  const InputState&, const vm::vec3d& delta)
{
  auto& map = m_document.map();

  const auto& worldBounds = map.worldBounds();
  const auto bounds = map.selectionBounds();
  if (!bounds)
  {
    return MoveResult::Cancel;
  }

  if (!worldBounds.contains(bounds->translate(delta)))
  {
    return MoveResult::Deny;
  }

  if (m_duplicateObjects)
  {
    m_duplicateObjects = false;
    duplicateSelectedNodes(map);

    // D9: after duplicating a large brush selection, keep the originals in place and
    // drag the fresh copies as a picture preview so 524k duplicates run at 60 fps.
    if (
      !m_pictureMode
      && mdl::canUsePictureDrag(
        map, static_cast<size_t>(pref(Preferences::PictureDragThreshold))))
    {
      m_pictureMode = true;
      m_previewDelta = vm::vec3d{0, 0, 0};
      map.beginDragPreview();
    }
  }

  if (m_pictureMode)
  {
    // move only the picture; the real brushes are left where they are until release.
    m_previewDelta = m_previewDelta + delta;
    map.updateDragPreview(vm::translation_matrix(m_previewDelta));
    // the preview matrix is not a document change, so repaint every pane ourselves (the
    // active pane redraws from the drag event, the others would freeze until release).
    refreshViews();
    return MoveResult::Continue;
  }

  return translateSelection(map, delta) ? MoveResult::Continue : MoveResult::Deny;
}

void MoveObjectsTool::endMove(const InputState&)
{
  auto& map = m_document.map();
  if (m_pictureMode)
  {
    const auto busy = MapDocument::ScopedBusy{m_document};
    const auto delta = m_previewDelta;
    // drop the preview first so the selection snaps back to the real geometry, then make
    // the one real move inside the still-open transaction (no frame is drawn in between).
    map.endDragPreview();
    m_pictureMode = false;
    // a large release: let eligible brushes use the compact swap undo instead of a full copy.
    if (delta != vm::vec3d{0, 0, 0} && !translateSelection(map, delta, true))
    {
      // the move could not be applied (a brush would become invalid): drop the drag
      // instead of silently committing nothing.
      map.logger().warn()
        << "Could not move selection cleanly at release (a brush would become invalid or "
           "leave the world); drag reverted.";
      map.cancelTransaction();
      refreshViews();
      return;
    }
    map.commitTransaction();
    refreshViews();
    return;
  }
  map.commitTransaction();
  refreshViews();
}

void MoveObjectsTool::cancelMove()
{
  auto& map = m_document.map();
  if (m_pictureMode)
  {
    map.endDragPreview();
    m_pictureMode = false;
  }
  map.cancelTransaction();
  refreshViews();
}

bool MoveObjectsTool::duplicateObjects(const InputState& inputState) const
{
  return inputState.modifierKeysDown(ModifierKeys::CtrlCmd);
}

} // namespace tb::ui
