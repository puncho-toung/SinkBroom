/*
 Copyright (C) 2010 Kristian Duske
 Copyright (C) 2018 Eric Wasylishen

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

#include "ui/ShearTool.h"

#include "gl/Camera.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/Map_Geometry.h"
#include "mdl/NodeHandles.h"
#include "mdl/PickResult.h"
#include "mdl/Selection.h"
#include "mdl/TransactionScope.h"

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"

#include "vm/mat_ext.h"
#include "ui/MapDocument.h"
#include "ui/ScaleTool.h"

#include "kd/contracts.h"

#include "vm/intersection.h"
#include "vm/segment.h"

namespace tb::ui
{
namespace
{

vm::bbox3d safeShearBox(const vm::bbox3d& box)
{
  vm::bbox3d safe = box;
  for (size_t i = 0u; i < 3u; ++i)
  {
    if (safe.max[i] - safe.min[i] < 1e-4)
    {
      const double mid = 0.5 * (safe.min[i] + safe.max[i]);
      safe.min[i] = mid - 0.5;
      safe.max[i] = mid + 0.5;
    }
  }
  return safe;
}

} // namespace

const mdl::HitType::Type ShearTool::ShearToolSideHitType = mdl::HitType::freeType();

ShearTool::ShearTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
{
}

ShearTool::~ShearTool() = default;

const mdl::Grid& ShearTool::grid() const
{
  return m_document.map().grid();
}

bool ShearTool::applies() const
{
  return m_document.map().selection().hasNodes();
}

void ShearTool::setRequireProximityForBackSidePick(const bool requireProximity)
{
  m_requireProximityForBackSidePick = requireProximity;
}

void ShearTool::pickBackSides(
  const vm::ray3d& pickRay, const gl::Camera& camera, mdl::PickResult& pickResult) const
{
  // select back sides. Used for both 2D and 3D.
  if (pickResult.empty())
  {
    const auto box = bounds();
    if (m_requireProximityForBackSidePick && !vm::intersect_ray_bbox(pickRay, box))
    {
      const double margin = static_cast<double>(pref(Preferences::HandleRadius)) * 4.0;
      bool nearAnyEdge = false;
      box.for_each_edge([&](const vm::vec3d& start, const vm::vec3d& end) {
        if (!nearAnyEdge && camera.pickLineSegmentHandle(pickRay, vm::segment3d{start, end}, margin))
        {
          nearAnyEdge = true;
        }
      });
      if (!nearAnyEdge)
      {
        return;
      }
    }

    const auto result = pickBackSideOfBox(pickRay, camera, box);
    const size_t shearAxis = vm::find_abs_max_component(result.pickedSideNormal);
    if (box.size()[shearAxis] < 1e-4)
    {
      return;
    }

    // The hit point is the closest point on the pick ray to one of the edges of the face.
    // For face dragging, we'll project the pick ray onto the line through this point and
    // having the face normal.
    contract_assert(result.pickedSideNormal != vm::vec3d(0, 0, 0));

    pickResult.addHit(mdl::Hit{
      ShearToolSideHitType,
      result.distAlongRay,
      vm::point_at_distance(pickRay, result.distAlongRay),
      BBoxSide{result.pickedSideNormal}});
  }
}

void ShearTool::pick2D(
  const vm::ray3d& pickRay, const gl::Camera& camera, mdl::PickResult& pickResult) const
{
  using namespace mdl::HitFilters;

  const auto& myBounds = bounds();

  // origin in bbox
  if (myBounds.contains(pickRay.origin))
  {
    return;
  }

  auto localPickResult = mdl::PickResult{};
  pickBackSides(pickRay, camera, localPickResult);

  if (!localPickResult.empty())
  {
    pickResult.addHit(localPickResult.all().front());
  }
}

void ShearTool::pick3D(
  const vm::ray3d& pickRay, const gl::Camera& camera, mdl::PickResult& pickResult) const
{
  using namespace mdl::HitFilters;

  const auto& myBounds = bounds();

  // origin in bbox
  if (myBounds.contains(pickRay.origin))
  {
    return;
  }

  auto localPickResult = mdl::PickResult{};

  // these handles only work in 3D.
  contract_assert(camera.perspectiveProjection());

  // sides
  for (const auto& side : allSides())
  {
    const size_t shearAxis = vm::find_abs_max_component(side.normal);
    if (myBounds.size()[shearAxis] < 1e-4)
    {
      continue;
    }
    const auto poly = polygonForBBoxSide(myBounds, side);

    if (
      const auto dist = vm::intersect_ray_polygon(
        pickRay, poly.vertices().begin(), poly.vertices().end()))
    {
      const auto hitPoint = vm::point_at_distance(pickRay, *dist);
      localPickResult.addHit(mdl::Hit{ShearToolSideHitType, *dist, hitPoint, side});
    }
  }

  pickBackSides(pickRay, camera, localPickResult);

  if (!localPickResult.empty())
  {
    pickResult.addHit(localPickResult.all().front());
  }
}

vm::bbox3d ShearTool::bounds() const
{
  const auto& bounds = m_document.map().selectionBounds();
  contract_assert(bounds != std::nullopt);

  return *bounds;
}

// for rendering sheared bbox
vm::bbox3d ShearTool::bboxAtDragStart() const
{
  return m_resizing ? m_bboxAtDragStart : bounds();
}

void ShearTool::startShearWithHit(const mdl::Hit& hit)
{
  contract_pre(hit.isMatch());
  contract_pre(hit.type() == ShearToolSideHitType);
  contract_pre(!m_resizing);

  m_bboxAtDragStart = bounds();
  m_dragStartHit = hit;
  m_dragCumulativeDelta = vm::vec3d{0, 0, 0};

  m_document.map().startTransaction("Shear Objects", mdl::TransactionScope::LongRunning);
  m_resizing = true;

  // stay live when vertex handles are selected (a release shears only those vertices, so a
  // whole-brush picture would misrepresent the drag and snap back).
  m_pictureMode = mdl::canUsePictureDrag(
    m_document.map(), static_cast<size_t>(pref(Preferences::PictureDragThreshold)));
  if (m_pictureMode)
  {
    m_document.map().beginDragPreview();
  }
}

void ShearTool::commitShear()
{
  contract_pre(m_resizing);

  auto& map = m_document.map();
  if (vm::is_zero(m_dragCumulativeDelta, vm::Cd::almost_zero()))
  {
    if (m_pictureMode)
    {
      map.endDragPreview();
    }
    map.cancelTransaction();
  }
  else
  {
    if (m_pictureMode)
    {
      const auto busy = MapDocument::ScopedBusy{m_document};
      // drop the preview, then run the one real shear of the accumulated delta inside
      // the still-open transaction (compact undo via D16).
      map.endDragPreview();
      const auto side = m_dragStartHit.target<BBoxSide>();
      if (!shearSelection(map, m_bboxAtDragStart, side.normal, m_dragCumulativeDelta, true))
      {
        // the shear could not be applied (a brush would become invalid): drop the drag
        // instead of committing an empty transaction.
        map.logger().warn()
          << "Could not shear selection cleanly at release (a brush would become invalid "
             "or leave the world); drag reverted.";
        map.cancelTransaction();
        m_resizing = false;
        m_pictureMode = false;
        refreshViews();
        return;
      }
      map.commitTransaction();
      m_resizing = false;
      m_pictureMode = false;
      refreshViews();
      return;
    }
    map.commitTransaction();
  }
  m_resizing = false;
  m_pictureMode = false;
  refreshViews();
}

void ShearTool::cancelShear()
{
  contract_pre(m_resizing);

  if (m_pictureMode)
  {
    m_document.map().endDragPreview();
  }
  m_document.map().cancelTransaction();
  m_resizing = false;
  m_pictureMode = false;
  refreshViews();
}

void ShearTool::shearByDelta(const vm::vec3d& delta)
{
  contract_pre(m_resizing);

  m_dragCumulativeDelta = m_dragCumulativeDelta + delta;

  const auto side = m_dragStartHit.target<BBoxSide>();
  const size_t shearAxis = vm::find_abs_max_component(side.normal);
  if (m_bboxAtDragStart.size()[shearAxis] < 1e-4)
  {
    return;
  }
  const auto shearMat =
    vm::shear_bbox_matrix(safeShearBox(m_bboxAtDragStart), side.normal, m_dragCumulativeDelta);
  if (m_pictureMode)
  {
    m_document.map().updateDragPreview(shearMat);
    // repaint every pane: the preview matrix is not a document change.
    refreshViews();
  }
  else if (!vm::is_zero(delta, vm::Cd::almost_zero()))
  {
    shearSelection(m_document.map(), bounds(), side.normal, delta);
  }
}

const mdl::Hit& ShearTool::dragStartHit() const
{
  return m_dragStartHit;
}

vm::mat4x4d ShearTool::bboxShearMatrix() const
{
  // happens if you cmd+drag on an edge or corner
  if (!m_resizing || m_dragStartHit.type() != ShearToolSideHitType)
  {
    return vm::mat4x4d::identity();
  }

  const auto side = m_dragStartHit.target<BBoxSide>();
  const size_t shearAxis = vm::find_abs_max_component(side.normal);
  if (m_bboxAtDragStart.size()[shearAxis] < 1e-4)
  {
    return vm::mat4x4d::identity();
  }
  return vm::shear_bbox_matrix(
    safeShearBox(m_bboxAtDragStart), side.normal, m_dragCumulativeDelta);
}

std::optional<vm::polygon3f> ShearTool::shearHandle() const
{
  // happens if you cmd+drag on an edge or corner
  if (m_dragStartHit.type() != ShearToolSideHitType)
  {
    return std::nullopt;
  }

  const auto side = m_dragStartHit.target<BBoxSide>();
  // use the bboxAtDragStart() function so we get bounds() if we're not currently inside a
  // drag.
  const auto polyAtDragStart = polygonForBBoxSide(bboxAtDragStart(), side);

  const auto handle = polyAtDragStart.transform(bboxShearMatrix());
  return vm::polygon3f{handle};
}

void ShearTool::updatePickedSide(const mdl::PickResult& pickResult)
{
  using namespace mdl::HitFilters;

  const auto& hit = pickResult.first(type(ShearToolSideHitType));

  // extract the highlighted handle from the hit here, and only refresh views if it
  // changed
  if (
    hit.type() == ShearToolSideHitType && m_dragStartHit.type() == ShearToolSideHitType
    && hit.target<BBoxSide>() == m_dragStartHit.target<BBoxSide>())
  {
    return;
  }

  // hack for highlighting on mouseover
  m_dragStartHit = hit;

  refreshViews();
}

bool ShearTool::constrainVertical() const
{
  return m_constrainVertical;
}

void ShearTool::setConstrainVertical(const bool constrainVertical)
{
  m_constrainVertical = constrainVertical;
}

bool ShearTool::doActivate()
{
  m_resizing = false;
  m_pictureMode = false;
  m_constrainVertical = false;
  m_dragStartHit = mdl::Hit::NoHit;
  return true;
}

bool ShearTool::doDeactivate()
{
  m_resizing = false;
  m_pictureMode = false;
  m_constrainVertical = false;
  m_dragStartHit = mdl::Hit::NoHit;
  refreshViews();
  return true;
}

} // namespace tb::ui
