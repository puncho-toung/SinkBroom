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

#include "ui/ClipToolController.h"

#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/PatchGeometryOps.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/PolygonDecomposition.h"
#include "prefs/Preferences.h"
#include "render/RenderContext.h"
#include "ui/ClipTool.h"
#include "ui/HandleDragTracker.h"
#include "ui/MapDocument.h"

#include "kd/contracts.h"
#include "kd/optional_utils.h"
#include "kd/vector_utils.h"

#include "vm/distance.h"
#include "vm/intersection.h"
#include "vm/line.h"
#include "vm/plane.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <vector>

namespace tb::ui
{
namespace
{

const mdl::Hit& frontmostSelectableNodeHit(
  const InputState& inputState, const mdl::EditorContext& editorContext)
{
  using namespace mdl::HitFilters;
  const mdl::HitFilter isSelectable = [&](const mdl::Hit& hit) {
    if (const auto faceHandle = mdl::hitToFaceHandle(hit))
    {
      if (!editorContext.selectable(*faceHandle->node(), faceHandle->face()))
      {
        return false;
      }
    }
    if (const auto* node = mdl::hitToNode(hit))
    {
      return editorContext.selectable(*mdl::findOutermostClosedGroupOrNode(node));
    }
    return false;
  };
  return inputState.pickResult().first(type(mdl::nodeHitType()) && isSelectable);
}

bool isDrawableSelectedGeometryHit(
  const mdl::Hit& hit, const mdl::EditorContext& editorContext)
{
  if (!hit.isMatch())
  {
    return false;
  }

  if (const auto faceHandle = mdl::hitToFaceHandle(hit))
  {
    const auto* brushNode = faceHandle->node();
    return brushNode != nullptr && brushNode->selected() && !brushNode->locked()
           && editorContext.visible(*brushNode)
           && mdl::findOutermostClosedGroup(brushNode) == nullptr;
  }

  if (hit.hasType(mdl::PatchNode::PatchHitType))
  {
    const auto* patchNode = hit.target<mdl::PatchNode*>();
    return patchNode != nullptr && patchNode->selected() && !patchNode->locked()
           && editorContext.visible(*patchNode)
           && mdl::findOutermostClosedGroup(patchNode) == nullptr;
  }

  return false;
}

bool hasDrawableSelectedGeometryHit(
  const InputState& inputState, const mdl::EditorContext& editorContext)
{
  using namespace mdl::HitFilters;
  const mdl::HitFilter isSelectedDrawable = [&](const mdl::Hit& hit) {
    return isDrawableSelectedGeometryHit(hit, editorContext);
  };
  return inputState.pickResult().first(type(mdl::nodeHitType()) && isSelectedDrawable).isMatch();
}

bool hitsVolume(const InputState& inputState)
{
  using namespace mdl::HitFilters;
  return inputState.pickResult()
    .first(type(
      ClipTool::VolumeVertexHitType | ClipTool::VolumeEdgeHitType
      | ClipTool::VolumeFaceHitType))
    .isMatch();
}

class ExtrudePolygon2DDelegate : public HandleDragTrackerDelegate
{
private:
  ClipTool& m_tool;
  vm::vec3d m_normal;
  double m_lastSignedDelta = 0.0;

public:
  ExtrudePolygon2DDelegate(ClipTool& tool, const vm::vec3d& normal)
    : m_tool{tool}
    , m_normal{vm::normalize(normal)}
  {
  }

  HandlePositionProposer start(
    const InputState&,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    m_tool.setDragging(true);
    const auto line = vm::line3d{initialHandlePosition, m_normal};
    return makeHandlePositionProposer(
      makeLineHandlePicker(line, handleOffset),
      m_tool.snapToGrid()
        ? DragHandleSnapper{makeRelativeLineHandleSnapper(m_tool.grid(), line)}
        : DragHandleSnapper{makeIdentityHandleSnapper()});
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const auto delta = proposedHandlePosition - dragState.initialHandlePosition;
    m_lastSignedDelta = vm::dot(delta, m_normal);
    m_tool.updatePolygonExtrudePreview(m_lastSignedDelta);
    return DragStatus::Continue;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.setDragging(false);
    if (std::abs(m_lastSignedDelta) >= 1e-3)
    {
      m_tool.commitPolygonExtrude(m_lastSignedDelta, "Extrude Subtract Volume");
    }
    else
    {
      m_tool.cancelPolygonExtrudePreview();
    }
  }

  void cancel(const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.cancelPolygonExtrudePreview();
  }
};

class EditVolumeVertexDelegate : public HandleDragTrackerDelegate
{
private:
  ClipTool& m_tool;
  mdl::Brush m_baseBrush;
  vm::vec3d m_vertexPos;

public:
  EditVolumeVertexDelegate(ClipTool& tool, mdl::Brush baseBrush, const vm::vec3d& vPos)
    : m_tool{tool}
    , m_baseBrush{std::move(baseBrush)}
    , m_vertexPos{vPos}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    m_tool.setDragging(true);
    const vm::plane3d dragPlane{
      initialHandlePosition, vm::vec3d{inputState.camera().direction()}};
    return makeHandlePositionProposer(
      makePlaneHandlePicker(dragPlane, handleOffset),
      m_tool.snapToGrid()
        ? DragHandleSnapper{makeRelativeHandleSnapper(m_tool.grid())}
        : DragHandleSnapper{makeIdentityHandleSnapper()});
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const vm::vec3d delta = proposedHandlePosition - dragState.initialHandlePosition;
    return m_tool.moveVolumeVertex(m_vertexPos, delta, m_baseBrush) ? DragStatus::Continue
                                                                    : DragStatus::Deny;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.recordVolumeEdit(m_baseBrush, "Move Volume Vertex");
  }

  void cancel(const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.setVolumeBrush(m_baseBrush);
  }
};

class EditVolumeEdgeDelegate : public HandleDragTrackerDelegate
{
private:
  ClipTool& m_tool;
  mdl::Brush m_baseBrush;
  vm::segment3d m_edgeSeg;

public:
  EditVolumeEdgeDelegate(
    ClipTool& tool, mdl::Brush baseBrush, const vm::segment3d& seg)
    : m_tool{tool}
    , m_baseBrush{std::move(baseBrush)}
    , m_edgeSeg{seg}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    m_tool.setDragging(true);
    const vm::plane3d dragPlane{
      initialHandlePosition, vm::vec3d{inputState.camera().direction()}};
    return makeHandlePositionProposer(
      makePlaneHandlePicker(dragPlane, handleOffset),
      m_tool.snapToGrid()
        ? DragHandleSnapper{makeRelativeHandleSnapper(m_tool.grid())}
        : DragHandleSnapper{makeIdentityHandleSnapper()});
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const vm::vec3d delta = proposedHandlePosition - dragState.initialHandlePosition;
    return m_tool.moveVolumeEdge(m_edgeSeg, delta, m_baseBrush) ? DragStatus::Continue
                                                                : DragStatus::Deny;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.recordVolumeEdit(m_baseBrush, "Move Volume Edge");
  }

  void cancel(const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.setVolumeBrush(m_baseBrush);
  }
};

class ExtrudeVolumeFaceDelegate : public HandleDragTrackerDelegate
{
private:
  ClipTool& m_tool;
  mdl::Brush m_baseBrush;
  ClipVolumeFaceHit m_faceHit;

public:
  ExtrudeVolumeFaceDelegate(
    ClipTool& tool, mdl::Brush baseBrush, const ClipVolumeFaceHit& faceHit)
    : m_tool{tool}
    , m_baseBrush{std::move(baseBrush)}
    , m_faceHit{faceHit}
  {
  }

  HandlePositionProposer start(
    const InputState&,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    m_tool.setDragging(true);
    const vm::line3d line{initialHandlePosition, m_faceHit.normal};
    return makeHandlePositionProposer(
      makeLineHandlePicker(line, handleOffset),
      m_tool.snapToGrid()
        ? DragHandleSnapper{makeRelativeLineHandleSnapper(m_tool.grid(), line)}
        : DragHandleSnapper{makeIdentityHandleSnapper()});
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const vm::vec3d rawDelta = proposedHandlePosition - dragState.initialHandlePosition;
    const double proj = vm::dot(rawDelta, m_faceHit.normal);
    const vm::vec3d normalDelta = m_faceHit.normal * proj;
    return m_tool.extrudeVolumeFace(m_faceHit.faceIndex, normalDelta, m_baseBrush)
             ? DragStatus::Continue
             : DragStatus::Deny;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.recordVolumeEdit(m_baseBrush, "Extrude Volume Face");
  }

  void cancel(const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.setVolumeBrush(m_baseBrush);
  }
};

class ExtrudeCompoundCapDelegate : public HandleDragTrackerDelegate
{
private:
  ClipTool& m_tool;
  std::vector<mdl::Brush> m_baseBrushes;
  std::optional<mdl::CoplanarPolygonDecomposition> m_baseDecomp;
  double m_baseDepthMin = 0.0;
  double m_baseDepthMax = 0.0;
  ClipVolumeFaceHit m_faceHit;
  vm::vec3d m_frameNormal;

public:
  ExtrudeCompoundCapDelegate(ClipTool& tool, const ClipVolumeFaceHit& faceHit)
    : m_tool{tool}
    , m_baseBrushes{tool.volumeBrushes()}
    , m_baseDecomp{tool.volumeBaseDecomposition()}
    , m_baseDepthMin{tool.volumeDepthMin()}
    , m_baseDepthMax{tool.volumeDepthMax()}
    , m_faceHit{faceHit}
    , m_frameNormal{
        m_baseDecomp ? m_baseDecomp->frame.normal : vm::normalize(faceHit.normal)}
  {
  }

  HandlePositionProposer start(
    const InputState&,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    m_tool.setDragging(true);
    const vm::line3d line{initialHandlePosition, m_faceHit.normal};
    return makeHandlePositionProposer(
      makeLineHandlePicker(line, handleOffset),
      m_tool.snapToGrid()
        ? DragHandleSnapper{makeRelativeLineHandleSnapper(m_tool.grid(), line)}
        : DragHandleSnapper{makeIdentityHandleSnapper()});
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const vm::vec3d rawDelta = proposedHandlePosition - dragState.initialHandlePosition;
    const double signedAlongFrame = vm::dot(rawDelta, m_frameNormal);
    return m_tool.extrudeCompoundVolumeCap(
             m_faceHit.isMaxCap, signedAlongFrame, m_baseDepthMin, m_baseDepthMax)
             ? DragStatus::Continue
             : DragStatus::Deny;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.recordVolumeStateEdit(
      m_baseBrushes, m_baseDecomp, m_baseDepthMin, m_baseDepthMax, "Extrude Volume Cap");
  }

  void cancel(const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.setVolumeBrushes(m_baseBrushes, m_baseDecomp, m_baseDepthMin, m_baseDepthMax);
  }
};

class MoveVolumeDelegate : public HandleDragTrackerDelegate
{
private:
  ClipTool& m_tool;
  std::vector<mdl::Brush> m_baseBrushes;
  std::optional<mdl::CoplanarPolygonDecomposition> m_baseDecomp;
  double m_baseDepthMin = 0.0;
  double m_baseDepthMax = 0.0;

public:
  explicit MoveVolumeDelegate(ClipTool& tool)
    : m_tool{tool}
    , m_baseBrushes{tool.volumeBrushes()}
    , m_baseDecomp{tool.volumeBaseDecomposition()}
    , m_baseDepthMin{tool.volumeDepthMin()}
    , m_baseDepthMax{tool.volumeDepthMax()}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    m_tool.setDragging(true);
    const vm::plane3d dragPlane{
      initialHandlePosition, vm::vec3d{inputState.camera().direction()}};
    return makeHandlePositionProposer(
      makePlaneHandlePicker(dragPlane, handleOffset),
      m_tool.snapToGrid()
        ? DragHandleSnapper{makeRelativeHandleSnapper(m_tool.grid())}
        : DragHandleSnapper{makeIdentityHandleSnapper()});
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const vm::vec3d delta = proposedHandlePosition - dragState.initialHandlePosition;
    return m_tool.moveVolumeFromBase(
             m_baseBrushes, m_baseDecomp, m_baseDepthMin, m_baseDepthMax, delta)
             ? DragStatus::Continue
             : DragStatus::Deny;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.recordVolumeStateEdit(
      m_baseBrushes, m_baseDecomp, m_baseDepthMin, m_baseDepthMax, "Move Volume");
  }

  void cancel(const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.setVolumeBrushes(m_baseBrushes, m_baseDecomp, m_baseDepthMin, m_baseDepthMax);
  }
};

class PartDelegateBase
{
protected:
  ClipTool& m_tool;

public:
  explicit PartDelegateBase(ClipTool& tool)
    : m_tool{tool}
  {
  }

  virtual ~PartDelegateBase() = default;

  ClipTool& tool() const { return m_tool; }

  std::optional<std::tuple<vm::vec3d, vm::vec3d>> addClipPoint(
    const InputState& inputState)
  {
    const auto positionAndHitPoint = doGetNewClipPointPositionAndHitPoint(inputState);
    if (!positionAndHitPoint)
    {
      return std::nullopt;
    }

    const auto position = std::get<0>(*positionAndHitPoint);
    if (!m_tool.canAddPoint(position))
    {
      return std::nullopt;
    }

    m_tool.addPoint(position, getHelpVectors(inputState, position));
    return positionAndHitPoint;
  }

  bool setClipFace(const InputState& inputState)
  {
    if (!m_tool.hasGeometry())
    {
      return false;
    }
    using namespace mdl::HitFilters;
    const auto& hit = inputState.pickResult().first(type(mdl::BrushNode::BrushHitType));
    if (const auto faceHandle = mdl::hitToFaceHandle(hit))
    {
      if (mdl::findOutermostClosedGroup(faceHandle->node()) != nullptr)
      {
        return false;
      }
      m_tool.setFace(*faceHandle);
      return true;
    }
    return false;
  }

  virtual HandlePositionProposer makeHandlePositionProposer(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) const = 0;
  virtual std::vector<vm::vec3d> getHelpVectors(
    const InputState& inputState, const vm::vec3d& clipPoint) const = 0;

  void renderFeedback(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch)
  {
    if (
      inputState.anyToolDragging() || m_tool.hasVolume() || m_tool.hasTrimFace()
      || m_tool.isPolygonClosed()
      || inputState.modifierKeysDown(ModifierKeys::Shift))
    {
      return;
    }

    const auto positionAndHitPoint = doGetNewClipPointPositionAndHitPoint(inputState);
    if (!positionAndHitPoint)
    {
      return;
    }

    const auto position = std::get<0>(*positionAndHitPoint);
    if (m_tool.canAddPoint(position))
    {
      m_tool.renderFeedback(renderContext, renderBatch, position);
    }
  }

private:
  virtual std::optional<std::tuple<vm::vec3d, vm::vec3d>>
  doGetNewClipPointPositionAndHitPoint(const InputState& inputState) const = 0;
};

class PartDelegate2D : public PartDelegateBase
{
public:
  explicit PartDelegate2D(ClipTool& tool)
    : PartDelegateBase{tool}
  {
  }

  HandlePositionProposer makeHandlePositionProposer(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) const override
  {
    if (const auto polyPlane = m_tool.polygonPlane())
    {
      if (
        std::abs(vm::dot(polyPlane->normal, vm::vec3d{inputState.camera().direction()}))
        >= 0.05)
      {
        const auto& grid = m_tool.grid();
        const auto plane = *polyPlane;
        DragHandleSnapper snapper =
          m_tool.snapToGrid()
            ? DragHandleSnapper{[&grid, plane](
                                  const InputState&,
                                  const DragState&,
                                  const vm::vec3d& proposedHandlePosition)
                                  -> std::optional<vm::vec3d> {
                return grid.snap(proposedHandlePosition, plane);
              }}
            : makeIdentityHandleSnapper();
        return ui::makeHandlePositionProposer(
          makePlaneHandlePicker(plane, handleOffset), std::move(snapper));
      }
    }

    const auto plane =
      vm::plane3d{initialHandlePosition, vm::vec3d{inputState.camera().direction()}};
    return ui::makeHandlePositionProposer(
      makePlaneHandlePicker(plane, handleOffset),
      m_tool.snapToGrid()
        ? DragHandleSnapper{makeAbsoluteHandleSnapper(m_tool.grid())}
        : DragHandleSnapper{makeIdentityHandleSnapper()});
  }

  std::vector<vm::vec3d> getHelpVectors(
    const InputState& inputState, const vm::vec3d& /* clipPoint */) const override
  {
    return std::vector{vm::vec3d{inputState.camera().direction()}};
  }

  std::optional<std::tuple<vm::vec3d, vm::vec3d>> doGetNewClipPointPositionAndHitPoint(
    const InputState& inputState) const override
  {
    const auto& camera = inputState.camera();
    const auto& pickRay = inputState.pickRay();

    // If a polygon plane already exists, stay coplanar (and block edge-on Polygon2D placement)
    if (const auto polyPlane = m_tool.polygonPlane())
    {
      if (std::abs(vm::dot(polyPlane->normal, vm::vec3d{camera.direction()})) < 0.05)
      {
        if (m_tool.hasPolygon())
        {
          return std::nullopt;
        }
      }
      else
      {
        if (const auto distance = vm::intersect_ray_plane(pickRay, *polyPlane))
        {
          const auto hitPoint = vm::point_at_distance(pickRay, *distance);
          const auto position =
            m_tool.snapToGrid() ? m_tool.grid().snap(hitPoint, *polyPlane) : hitPoint;
          if (
            !m_tool.worldBounds().contains(hitPoint)
            || !m_tool.worldBounds().contains(position))
          {
            return std::nullopt;
          }
          return std::tuple{position, hitPoint};
        }
        return std::nullopt;
      }
    }

    // When idle (0 points), if the 2D ortho ray hits any selected geometry, let
    // point #1 land on it instead of letting a smaller unselected overlapping brush in
    // PickResult::bySize hijack it; otherwise unselected brush clicks defer selection swap.
    if (!m_tool.hasPoints() && !m_tool.hasPolygon())
    {
      const auto& editorContext = m_tool.document().map().editorContext();
      if (!hasDrawableSelectedGeometryHit(inputState, editorContext))
      {
        const auto& frontHit = frontmostSelectableNodeHit(inputState, editorContext);
        if (frontHit.isMatch() && !isDrawableSelectedGeometryHit(frontHit, editorContext))
        {
          return std::nullopt;
        }
      }
    }

    const auto viewDir = vm::get_abs_max_component_axis(vm::vec3d(camera.direction()));
    const auto result =
      m_tool.defaultClipPointPos()
      | kdl::optional_transform([&](const auto defaultPos) {
          return vm::intersect_ray_plane(pickRay, vm::plane3d{defaultPos, viewDir});
        })
      | kdl::optional_transform([&](const auto distance) {
          const auto hitPoint = vm::point_at_distance(pickRay, distance);
          const auto position =
            m_tool.snapToGrid() ? m_tool.grid().snap(hitPoint) : hitPoint;
          return std::tuple{position, hitPoint};
        });
    if (result && !m_tool.worldBounds().contains(std::get<0>(*result)))
    {
      return std::nullopt;
    }
    return result;
  }
};

std::vector<const mdl::BrushFace*> selectIncidentFaces(
  const mdl::BrushNode* brushNode, const mdl::BrushFace& face, const vm::vec3d& hitPoint)
{
  static const auto MaxDistance = vm::constants<double>::almost_zero();

  double closestVertexDistance = MaxDistance;
  const mdl::BrushVertex* closestVertex = nullptr;
  for (const auto* vertex : face.vertices())
  {
    const auto distance = vm::distance(vertex->position(), hitPoint);
    if (distance < closestVertexDistance)
    {
      closestVertex = vertex;
      closestVertexDistance = distance;
    }
  }

  if (closestVertex != nullptr)
  {
    const mdl::Brush& brush = brushNode->brush();
    return brush.incidentFaces(closestVertex);
  }

  double closestEdgeDistance = MaxDistance;
  const mdl::BrushEdge* closestEdge = nullptr;
  for (const auto* edge : face.edges())
  {
    const auto distance = vm::distance(edge->segment(), hitPoint).distance;
    if (distance < closestEdgeDistance)
    {
      closestEdge = edge;
      closestEdgeDistance = distance;
    }
  }

  if (closestEdge != nullptr)
  {
    const auto firstFaceIndex = closestEdge->firstFace()->payload();
    const auto secondFaceIndex = closestEdge->secondFace()->payload();

    if (firstFaceIndex && secondFaceIndex)
    {
      return {
        &brushNode->brush().face(*firstFaceIndex),
        &brushNode->brush().face(*secondFaceIndex)};
    }
  }

  return {&face};
}

std::vector<vm::vec3d> selectHelpVectors(
  const mdl::BrushNode* brushNode, const mdl::BrushFace& face, const vm::vec3d& hitPoint)
{
  auto result = std::vector<vm::vec3d>{};
  for (const mdl::BrushFace* incidentFace :
       selectIncidentFaces(brushNode, face, hitPoint))
  {
    const vm::vec3d& normal = incidentFace->boundary().normal;
    result.push_back(vm::get_abs_max_component_axis(normal));
  }

  return kdl::vec_sort_and_remove_duplicates(std::move(result));
}

vm::vec3d patchHitNormal(const mdl::PatchNode& patchNode, const vm::ray3d& pickRay)
{
  if (const auto surfaceHit = mdl::pickPatchSurfaceClosest(patchNode, pickRay))
  {
    if (!vm::is_zero(surfaceHit->normal, 1e-4))
    {
      return vm::normalize(surfaceHit->normal);
    }
  }
  const auto dom = mdl::patchDominantNormal(patchNode.patch());
  return !vm::is_zero(dom, 1e-4) ? vm::normalize(dom) : vm::vec3d{0, 0, 1};
}

class PartDelegate3D : public PartDelegateBase
{
public:
  explicit PartDelegate3D(ClipTool& tool)
    : PartDelegateBase{tool}
  {
  }

  HandlePositionProposer makeHandlePositionProposer(
    const InputState&,
    const vm::vec3d& /* initialHandlePosition */,
    const vm::vec3d& /* handleOffset */) const override
  {
    const auto& tool = m_tool;
    const auto& grid = m_tool.grid();
    return [&tool, &grid](
             const InputState& inputState,
             const DragState& dragState) -> std::optional<vm::vec3d> {
      if (tool.hasPolygon())
      {
        if (const auto polyPlane = tool.polygonPlane())
        {
          if (const auto dist = vm::intersect_ray_plane(inputState.pickRay(), *polyPlane))
          {
            const auto pt = vm::point_at_distance(inputState.pickRay(), *dist);
            return tool.snapToGrid() ? grid.snap(pt, *polyPlane) : pt;
          }
          return std::nullopt;
        }
      }

      using namespace mdl::HitFilters;
      const auto& hit = inputState.pickResult().first(
        type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType));
      if (const auto faceHandle = mdl::hitToFaceHandle(hit))
      {
        return tool.snapToGrid() ? grid.snap(hit.hitPoint(), faceHandle->face().boundary())
                                 : hit.hitPoint();
      }
      if (hit.hasType(mdl::PatchNode::PatchHitType))
      {
        if (const auto* patchNode = hit.target<mdl::PatchNode*>())
        {
          const auto normal = patchHitNormal(*patchNode, inputState.pickRay());
          return tool.snapToGrid()
                   ? grid.snap(hit.hitPoint(), vm::plane3d{hit.hitPoint(), normal})
                   : hit.hitPoint();
        }
        return tool.snapToGrid() ? grid.snap(hit.hitPoint()) : hit.hitPoint();
      }
      const auto fallbackPlane = vm::plane3d{
        dragState.initialHandlePosition, vm::vec3d{inputState.camera().direction()}};
      if (const auto dist = vm::intersect_ray_plane(inputState.pickRay(), fallbackPlane))
      {
        const auto pt = vm::point_at_distance(inputState.pickRay(), *dist);
        return tool.snapToGrid() ? grid.snap(pt) : pt;
      }
      return std::nullopt;
    };
  }

  std::vector<vm::vec3d> getHelpVectors(
    const InputState& inputState, const vm::vec3d& clipPoint) const override
  {
    using namespace mdl::HitFilters;

    const auto geomType =
      type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType);
    auto hit = inputState.pickResult().first(geomType && selected());
    if (!hit.isMatch())
    {
      hit = inputState.pickResult().first(geomType);
    }

    if (const auto faceHandle = mdl::hitToFaceHandle(hit))
    {
      return selectHelpVectors(faceHandle->node(), faceHandle->face(), clipPoint);
    }
    if (hit.hasType(mdl::PatchNode::PatchHitType))
    {
      if (const auto* patchNode = hit.target<mdl::PatchNode*>())
      {
        const auto normal = patchHitNormal(*patchNode, inputState.pickRay());
        return {vm::get_abs_max_component_axis(normal)};
      }
    }

    return {vm::get_abs_max_component_axis(vm::vec3d{inputState.camera().direction()})};
  }

  std::optional<std::tuple<vm::vec3d, vm::vec3d>> doGetNewClipPointPositionAndHitPoint(
    const InputState& inputState) const override
  {
    // Once already in Polygon2D mode (>= 4 pts or closed), intersect the pick ray with
    // the polygon plane so vertices stay strictly coplanar even across gaps or brush seams!
    if (m_tool.hasPolygon())
    {
      if (const auto polyPlane = m_tool.polygonPlane())
      {
        if (const auto dist = vm::intersect_ray_plane(inputState.pickRay(), *polyPlane))
        {
          const auto hitPoint = vm::point_at_distance(inputState.pickRay(), *dist);
          const auto position =
            m_tool.snapToGrid() ? m_tool.grid().snap(hitPoint, *polyPlane) : hitPoint;
          if (
            !m_tool.worldBounds().contains(hitPoint)
            || !m_tool.worldBounds().contains(position))
          {
            return std::nullopt;
          }
          return {{position, hitPoint}};
        }
      }
      return std::nullopt;
    }

    using namespace mdl::HitFilters;

    // When idle (0 points), require the frontmost selectable node to be selected geometry
    // so clicking an unselected brush lets SelectionTool select it cleanly.
    if (!m_tool.hasPoints())
    {
      const auto& editorContext = m_tool.document().map().editorContext();
      const auto& frontHit = frontmostSelectableNodeHit(inputState, editorContext);
      if (!isDrawableSelectedGeometryHit(frontHit, editorContext))
      {
        return std::nullopt;
      }
      if (const auto faceHandle = mdl::hitToFaceHandle(frontHit))
      {
        const auto& grid = m_tool.grid();
        const auto position =
          m_tool.snapToGrid()
            ? grid.snap(frontHit.hitPoint(), faceHandle->face().boundary())
            : frontHit.hitPoint();
        if (!m_tool.worldBounds().contains(position))
        {
          return std::nullopt;
        }
        return {{position, frontHit.hitPoint()}};
      }
      if (frontHit.hasType(mdl::PatchNode::PatchHitType))
      {
        const auto& grid = m_tool.grid();
        if (const auto* patchNode = frontHit.target<mdl::PatchNode*>())
        {
          const auto normal = patchHitNormal(*patchNode, inputState.pickRay());
          const auto position =
            m_tool.snapToGrid()
              ? grid.snap(frontHit.hitPoint(), vm::plane3d{frontHit.hitPoint(), normal})
              : frontHit.hitPoint();
          if (!m_tool.worldBounds().contains(position))
          {
            return std::nullopt;
          }
          return {{position, frontHit.hitPoint()}};
        }
        const auto position =
          m_tool.snapToGrid() ? grid.snap(frontHit.hitPoint()) : frontHit.hitPoint();
        if (!m_tool.worldBounds().contains(position))
        {
          return std::nullopt;
        }
        return {{position, frontHit.hitPoint()}};
      }
      return std::nullopt;
    }

    // Placing clip points 2, 3, or transitioning to point 4: REQUIRE an actual brush or
    // patch hit (never match empty sky on the infinite 3-point plane!).
    const auto& hit = inputState.pickResult().first(
      type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType));
    if (!hit.isMatch())
    {
      return std::nullopt;
    }

    if (const auto polyPlane = m_tool.polygonPlane())
    {
      const auto hitPoint = hit.hitPoint();
      const auto proj =
        hitPoint - polyPlane->normal * polyPlane->point_distance(hitPoint);
      const auto position =
        m_tool.snapToGrid() ? m_tool.grid().snap(proj, *polyPlane) : proj;
      if (!m_tool.worldBounds().contains(position))
      {
        return std::nullopt;
      }
      return {{position, hitPoint}};
    }

    if (const auto faceHandle = mdl::hitToFaceHandle(hit))
    {
      const auto& grid = m_tool.grid();
      const auto position =
        m_tool.snapToGrid() ? grid.snap(hit.hitPoint(), faceHandle->face().boundary())
                            : hit.hitPoint();
      if (!m_tool.worldBounds().contains(position))
      {
        return std::nullopt;
      }
      return {{position, hit.hitPoint()}};
    }
    if (hit.hasType(mdl::PatchNode::PatchHitType))
    {
      const auto& grid = m_tool.grid();
      if (const auto* patchNode = hit.target<mdl::PatchNode*>())
      {
        const auto normal = patchHitNormal(*patchNode, inputState.pickRay());
        const auto position =
          m_tool.snapToGrid()
            ? grid.snap(hit.hitPoint(), vm::plane3d{hit.hitPoint(), normal})
            : hit.hitPoint();
        if (!m_tool.worldBounds().contains(position))
        {
          return std::nullopt;
        }
        return {{position, hit.hitPoint()}};
      }
      const auto position =
        m_tool.snapToGrid() ? grid.snap(hit.hitPoint()) : hit.hitPoint();
      if (!m_tool.worldBounds().contains(position))
      {
        return std::nullopt;
      }
      return {{position, hit.hitPoint()}};
    }
    return std::nullopt;
  }
};

class PartBase
{
protected:
  std::unique_ptr<PartDelegateBase> m_delegate;

  explicit PartBase(std::unique_ptr<PartDelegateBase> delegate)
    : m_delegate{std::move(delegate)}
  {
    contract_pre(m_delegate != nullptr);
  }

public:
  virtual ~PartBase() = default;
};

class AddClipPointDragDelegate : public HandleDragTrackerDelegate
{
private:
  PartDelegateBase& m_delegate;
  bool m_startQuickTwoPointLine{false};
  bool m_secondPointSet{false};
  std::optional<mdl::BrushFaceHandle> m_oldTrimFace;

public:
  AddClipPointDragDelegate(
    PartDelegateBase& delegate,
    const bool startQuickTwoPointLine,
    std::optional<mdl::BrushFaceHandle> oldTrimFace)
    : m_delegate{delegate}
    , m_startQuickTwoPointLine{startQuickTwoPointLine}
    , m_secondPointSet{!startQuickTwoPointLine}
    , m_oldTrimFace{std::move(oldTrimFace)}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    if (!m_startQuickTwoPointLine)
    {
      m_delegate.tool().beginDragLastPoint();
    }
    return m_delegate.makeHandlePositionProposer(
      inputState, initialHandlePosition, handleOffset);
  }

  DragStatus update(
    const InputState& inputState,
    const DragState&,
    const vm::vec3d& proposedHandlePosition) override
  {
    if (!m_secondPointSet)
    {
      if (m_delegate.addClipPoint(inputState))
      {
        m_delegate.tool().beginDragLastPoint();
        m_secondPointSet = true;
        return DragStatus::Continue;
      }
    }
    else
    {
      if (m_delegate.tool().dragPoint(
            proposedHandlePosition,
            m_delegate.getHelpVectors(inputState, proposedHandlePosition)))
      {
        return DragStatus::Continue;
      }
    }
    return DragStatus::Deny;
  }

  void end(const InputState&, const DragState&) override
  {
    if (m_secondPointSet)
    {
      m_delegate.tool().endDragPoint();
    }
  }

  void cancel(const DragState&) override
  {
    if (m_secondPointSet)
    {
      m_delegate.tool().cancelDragPoint();
      if (m_startQuickTwoPointLine)
      {
        m_delegate.tool().undo();
      }
    }
    m_delegate.tool().undo();
    m_delegate.tool().clearRedoHistory();
    if (m_oldTrimFace)
    {
      m_delegate.tool().setTrimFace(m_oldTrimFace);
    }
  }
};

class AddClipPointPart : public ToolController, protected PartBase
{
public:
  explicit AddClipPointPart(std::unique_ptr<PartDelegateBase> delegate)
    : PartBase{std::move(delegate)}
  {
  }

private:
  Tool& tool() override { return m_delegate->tool(); }

  const Tool& tool() const override { return m_delegate->tool(); }

  bool mouseClick(const InputState& inputState) override
  {
    if (
      !inputState.mouseButtonsPressed(MouseButtons::Left)
      || !inputState.modifierKeysPressed(ModifierKeys::None))
    {
      return false;
    }

    if (m_delegate->addClipPoint(inputState) != std::nullopt)
    {
      return true;
    }

    // In 3D, clicking empty space must be a no-op (never deselect brushes).
    if (!inputState.camera().orthographicProjection())
    {
      using namespace mdl::HitFilters;
      if (!inputState.pickResult().first(type(mdl::nodeHitType())).isMatch())
      {
        return true;
      }
    }
    return false;
  }

  bool mouseDoubleClick(const InputState& inputState) override
  {
    if (
      !inputState.mouseButtonsPressed(MouseButtons::Left)
      || !inputState.modifierKeysPressed(ModifierKeys::None))
    {
      return false;
    }
    return m_delegate->setClipFace(inputState);
  }

  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override
  {
    if (
      inputState.mouseButtons() != MouseButtons::Left
      || inputState.modifierKeys() != ModifierKeys::None)
    {
      return nullptr;
    }

    const bool startQuickTwoPointLine = (m_delegate->tool().pointCount() == 0u);
    const auto oldTrimFace = m_delegate->tool().trimFaceHandle();
    const auto initialHandlePositionAndHitPoint = m_delegate->addClipPoint(inputState);
    if (!initialHandlePositionAndHitPoint)
    {
      return nullptr;
    }

    const auto [initialHandlePosition, hitPoint] = *initialHandlePositionAndHitPoint;
    return createHandleDragTracker(
      AddClipPointDragDelegate{*m_delegate, startQuickTwoPointLine, oldTrimFace},
      inputState,
      initialHandlePosition,
      hitPoint);
  }

  void render(
    const InputState& inputState,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) override
  {
    m_delegate->renderFeedback(inputState, renderContext, renderBatch);
  }

  bool cancel() override { return false; }
};

class MoveClipPointDragDelegate : public HandleDragTrackerDelegate
{
private:
  PartDelegateBase& m_delegate;

public:
  explicit MoveClipPointDragDelegate(PartDelegateBase& delegate)
    : m_delegate{delegate}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    return m_delegate.makeHandlePositionProposer(
      inputState, initialHandlePosition, handleOffset);
  }

  DragStatus update(
    const InputState& inputState,
    const DragState&,
    const vm::vec3d& proposedHandlePosition) override
  {
    if (m_delegate.tool().dragPoint(
          proposedHandlePosition,
          m_delegate.getHelpVectors(inputState, proposedHandlePosition)))
    {
      return DragStatus::Continue;
    }
    return DragStatus::Deny;
  }

  void end(const InputState&, const DragState&) override
  {
    m_delegate.tool().endDragPoint();
  }

  void cancel(const DragState&) override { m_delegate.tool().cancelDragPoint(); }
};

class MoveClipPointPart : public ToolController, protected PartBase
{
public:
  explicit MoveClipPointPart(std::unique_ptr<PartDelegateBase> delegate)
    : PartBase{std::move(delegate)}
  {
  }

private:
  Tool& tool() override { return m_delegate->tool(); }

  const Tool& tool() const override { return m_delegate->tool(); }

  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override
  {
    if (
      inputState.mouseButtons() != MouseButtons::Left
      || inputState.modifierKeys() != ModifierKeys::None)
    {
      return nullptr;
    }

    const auto initialHandlePositionAndHitPoint =
      m_delegate->tool().beginDragPoint(inputState.pickResult());
    if (!initialHandlePositionAndHitPoint)
    {
      return nullptr;
    }

    const auto [initialHandlePosition, handleOffset] = *initialHandlePositionAndHitPoint;
    return createHandleDragTracker(
      MoveClipPointDragDelegate{*m_delegate},
      inputState,
      initialHandlePosition,
      handleOffset);
  }

  bool cancel() override { return false; }
};

} // namespace

ClipToolControllerBase::ClipToolControllerBase(ClipTool& tool)
  : m_tool{tool}
{
}

ClipToolControllerBase::~ClipToolControllerBase() = default;

bool ClipToolControllerBase::hasPendingSelectionSwap() const
{
  return m_tool.hasPendingSelectionSwap();
}

void ClipToolControllerBase::cancelPendingSelectionSwap()
{
  m_tool.cancelPendingSelectionSwap();
}

bool ClipToolControllerBase::flushPendingSelectionSwap()
{
  return m_tool.flushPendingSelectionSwap();
}

Tool& ClipToolControllerBase::tool()
{
  return m_tool;
}

const Tool& ClipToolControllerBase::tool() const
{
  return m_tool;
}

void ClipToolControllerBase::pick(
  const InputState& inputState, mdl::PickResult& pickResult)
{
  m_tool.pick(inputState.pickRay(), inputState.camera(), pickResult);
}

void ClipToolControllerBase::modifierKeyChange(const InputState& inputState)
{
  updateHoverTrimHighlight(inputState);
  ToolControllerGroup::modifierKeyChange(inputState);
}

void ClipToolControllerBase::mouseMove(const InputState& inputState)
{
  updateHoverTrimHighlight(inputState);
  ToolControllerGroup::mouseMove(inputState);
}

void ClipToolControllerBase::updateHoverTrimHighlight(const InputState& inputState)
{
  if (
    !m_tool.active() || inputState.anyToolDragging()
    || !inputState.modifierKeysPressed(ModifierKeys::Shift) || m_tool.hasVolume()
    || m_tool.hasPolygon() || m_tool.hasPoints() || m_tool.canClip())
  {
    m_tool.updateHoveredTrimFace(std::nullopt);
    return;
  }

  m_tool.updateHoveredTrimFace(m_tool.pickAutoTrimFace(inputState.pickResult()));
}

bool ClipToolControllerBase::mouseClick(const InputState& inputState)
{
  if (inputState.mouseButtonsPressed(MouseButtons::Right))
  {
    m_tool.cancelPendingSelectionSwap();
    return false;
  }

  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return false;
  }

  // Protect active 3D volume from Shift/Alt/plain clicks piercing through;
  // off-volume clicks fall through to SelectionTool while preserving the volume.
  if (m_tool.hasVolume())
  {
    m_tool.cancelPendingSelectionSwap();
    if (
      hitsVolume(inputState)
      && !inputState.modifierKeysPressed(ModifierKeys::CtrlCmd))
    {
      return true;
    }
    if (inputState.modifierKeysPressed(ModifierKeys::Shift))
    {
      return true;
    }
    return false;
  }

  // Shift+Left click: Auto-Trim face selection (ONLY when idle or already in Auto-Trim)
  if (inputState.modifierKeysPressed(ModifierKeys::Shift))
  {
    m_tool.cancelPendingSelectionSwap();
    if (m_tool.hasPoints() || m_tool.hasPolygon() || m_tool.canClip())
    {
      return true;
    }

    if (const auto faceHandle = m_tool.pickAutoTrimFace(inputState.pickResult()))
    {
      if (m_tool.trimFaceHandle() == faceHandle)
      {
        m_tool.setTrimFace(std::nullopt);
      }
      else
      {
        m_tool.setTrimFace(*faceHandle);
      }
      return true;
    }

    if (m_tool.hasTrimFace())
    {
      m_tool.setTrimFace(std::nullopt);
    }
    // Always consume Shift+click so SelectionTool never switches selection to faces
    return true;
  }

  if (!inputState.modifierKeysPressed(ModifierKeys::None))
  {
    m_tool.cancelPendingSelectionSwap();
    return false;
  }

  // Clicking point #0 when >= 3 open points closes the loop into Polygon2D mode!
  if (m_tool.canClosePolygon())
  {
    m_tool.cancelPendingSelectionSwap();
    using namespace mdl::HitFilters;
    const auto& ptHit = inputState.pickResult().first(type(ClipTool::PointHitType));
    if (ptHit.isMatch() && ptHit.target<size_t>() == 0u)
    {
      return m_tool.closePolygon();
    }
  }

  // Armed Auto-Trim face: clicking ANY valid selectable brush face (even when nothing is
  // selected or clicking another face on the trimmed brush itself) defers click #1 so a
  // double-click / slow 2-click sets Auto-Trim depth without clearing Auto-Trim.
  // Clicking empty space (or non-brush space) still clears Auto-Trim immediately.
  if (m_tool.hasTrimFace())
  {
    const auto& editorContext = m_tool.document().map().editorContext();
    const auto& frontHit = frontmostSelectableNodeHit(inputState, editorContext);
    if (const auto faceHandle = mdl::hitToFaceHandle(frontHit))
    {
      auto* brushNode = faceHandle->node();
      if (
        brushNode != nullptr && !brushNode->locked()
        && editorContext.selectable(*brushNode)
        && editorContext.selectable(*brushNode, faceHandle->face())
        && mdl::findOutermostClosedGroup(brushNode) == nullptr)
      {
        if (m_tool.isSecondClickOnPendingSwap(
              *brushNode,
              inputState.mouseX(),
              inputState.mouseY(),
              GenerousDoubleClickWindowMs,
              12.0f))
        {
          m_tool.cancelPendingSelectionSwap();
          m_tool.setTrimDepthFromFace(*faceHandle, frontHit.hitPoint());
          return true;
        }

        const bool commitSelectionSwap = !brushNode->selected();
        m_tool.schedulePendingSelectionSwap(
          *brushNode,
          inputState.mouseX(),
          inputState.mouseY(),
          GenerousDoubleClickWindowMs,
          commitSelectionSwap);
        return true;
      }
    }

    m_tool.cancelPendingSelectionSwap();
    m_tool.setTrimFace(std::nullopt);
    return true;
  }

  // Plain LMB on an unselected selectable brush while geometry is selected:
  // defer selection swap by GenerousDoubleClickWindowMs so a double-click (or slow
  // 2-click within 450 ms) arms Face Clip while keeping the original brush selected!
  // In 2D wireframe, if the ortho ray hits currently selected geometry, prioritize
  // placing clip point #1 on the selected geometry instead of swapping to a smaller
  // overlapping unselected brush.
  if (
    m_tool.hasGeometry() && !m_tool.hasPoints() && !m_tool.hasPolygon()
    && !m_tool.hasVolume())
  {
    const auto& editorContext = m_tool.document().map().editorContext();
    const bool prefer2DSelectedGeometry =
      inputState.camera().orthographicProjection()
      && hasDrawableSelectedGeometryHit(inputState, editorContext);
    if (!prefer2DSelectedGeometry)
    {
      const auto& frontHit = frontmostSelectableNodeHit(inputState, editorContext);
      if (const auto faceHandle = mdl::hitToFaceHandle(frontHit))
      {
        auto* brushNode = faceHandle->node();
        if (
          brushNode != nullptr && !brushNode->selected() && !brushNode->locked()
          && editorContext.selectable(*brushNode)
          && editorContext.selectable(*brushNode, faceHandle->face())
          && mdl::findOutermostClosedGroup(brushNode) == nullptr)
        {
          if (m_tool.isSecondClickOnPendingSwap(
                *brushNode,
                inputState.mouseX(),
                inputState.mouseY(),
                GenerousDoubleClickWindowMs,
                12.0f))
          {
            m_tool.cancelPendingSelectionSwap();
            m_tool.setFace(*faceHandle);
            return true;
          }

          m_tool.schedulePendingSelectionSwap(
            *brushNode,
            inputState.mouseX(),
            inputState.mouseY(),
            GenerousDoubleClickWindowMs,
            true);
          return true;
        }
      }
    }
  }

  m_tool.cancelPendingSelectionSwap();

  // When FaceClipStrategy is active, clicking already-selected geometry must NOT fall
  // through to SelectionTool (which would collapse a multi-brush selection to 1 brush).
  if (m_tool.canClip() && !m_tool.hasPoints())
  {
    const auto& editorContext = m_tool.document().map().editorContext();
    const auto& frontHit = frontmostSelectableNodeHit(inputState, editorContext);
    if (isDrawableSelectedGeometryHit(frontHit, editorContext))
    {
      return true;
    }
  }

  if (m_tool.isPolygonClosed())
  {
    return true;
  }

  return ToolControllerGroup::mouseClick(inputState);
}

bool ClipToolControllerBase::mouseDoubleClick(const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return false;
  }

  m_tool.cancelPendingSelectionSwap();

  if (m_tool.hasVolume())
  {
    if (
      hitsVolume(inputState)
      && !inputState.modifierKeysPressed(ModifierKeys::CtrlCmd))
    {
      return true;
    }
    if (inputState.modifierKeysPressed(ModifierKeys::Shift))
    {
      return true;
    }
    return false;
  }

  // Consume Shift+DoubleClick without re-invoking mouseClick so double-clicking with
  // Shift never immediately toggles Auto-Trim back off.
  if (inputState.modifierKeysPressed(ModifierKeys::Shift))
  {
    return true;
  }

  if (!inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return false;
  }

  if (m_tool.hasPolygon())
  {
    // If click #1 of a double-click just promoted 3-pt Clip -> 4-pt Polygon2D, undo that
    // 4th point and arm Face Clip on the double-clicked brush face cleanly.
    if (m_tool.justEnteredPolygonFromThreePtsWithin(GenerousDoubleClickWindowMs))
    {
      const auto& editorContext = m_tool.document().map().editorContext();
      const auto& frontHit = frontmostSelectableNodeHit(inputState, editorContext);
      if (const auto faceHandle = mdl::hitToFaceHandle(frontHit))
      {
        const auto* node = faceHandle->node();
        if (
          node != nullptr && !node->locked() && editorContext.selectable(*node)
          && editorContext.selectable(*node, faceHandle->face())
          && mdl::findOutermostClosedGroup(node) == nullptr)
        {
          m_tool.undo();
          m_tool.clearRedoHistory();
          m_tool.setFace(*faceHandle);
          return true;
        }
      }
    }
    return true;
  }

  const auto& editorContext = m_tool.document().map().editorContext();
  const auto& frontHit = frontmostSelectableNodeHit(inputState, editorContext);
  if (frontHit.isMatch())
  {
    if (const auto* node = mdl::hitToNode(frontHit))
    {
      if (mdl::findOutermostClosedGroup(node) != nullptr)
      {
        return false;
      }
    }
    if (
      frontHit.hasType(mdl::PatchNode::PatchHitType)
      && isDrawableSelectedGeometryHit(frontHit, editorContext))
    {
      return true;
    }
    if (const auto faceHandle = mdl::hitToFaceHandle(frontHit))
    {
      if (m_tool.hasTrimFace())
      {
        m_tool.setTrimDepthFromFace(*faceHandle, frontHit.hitPoint());
        return true;
      }
      if (m_tool.hasGeometry())
      {
        m_tool.setFace(*faceHandle);
        return true;
      }
    }
  }

  return ToolControllerGroup::mouseDoubleClick(inputState);
}

bool ClipToolControllerBase::consumeMouseScroll(const InputState& inputState)
{
  if (
    !m_tool.active() || m_tool.dragging() || !m_tool.hasTrimFace()
    || !hasScrollInput(inputState))
  {
    return ToolControllerGroup::consumeMouseScroll(inputState);
  }

  if (inputState.modifierKeysPressed(ModifierKeys::None))
  {
    const int delta = m_scrollAccumulator.consume(inputState);
    if (delta != 0)
    {
      const double step = std::max(1.0, m_tool.grid().actualSize());
      m_tool.setTrimWidth(
        std::clamp(m_tool.trimWidth() + static_cast<double>(delta) * step, 1.0, 1024.0));
    }
    return true;
  }

  if (inputState.modifierKeysPressed(ModifierKeys::Shift))
  {
    if (m_tool.trimFullDepth())
    {
      return true;
    }

    const int delta = m_scrollAccumulator.consume(inputState);
    if (delta != 0)
    {
      const double step = std::max(1.0, m_tool.grid().actualSize());
      m_tool.setTrimDepth(
        std::clamp(m_tool.trimDepth() + static_cast<double>(delta) * step, 1.0, 1024.0));
    }
    return true;
  }

  return false;
}

std::unique_ptr<GestureTracker> ClipToolControllerBase::acceptMouseDrag(
  const InputState& inputState)
{
  cancelPendingSelectionSwap();

  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }

  // Active 3D volume retains tool attention for its vertices, edges, faces, and Alt+Move
  if (m_tool.hasVolume())
  {
    using namespace mdl::HitFilters;
    const auto& hit = inputState.pickResult().first(type(
      ClipTool::VolumeVertexHitType | ClipTool::VolumeEdgeHitType
      | ClipTool::VolumeFaceHitType));
    if (!hit.isMatch())
    {
      return nullptr;
    }

    if (inputState.modifierKeysPressed(ModifierKeys::Alt))
    {
      return createHandleDragTracker(
        MoveVolumeDelegate{m_tool}, inputState, hit.hitPoint(), hit.hitPoint());
    }

    if (
      hit.hasType(ClipTool::VolumeFaceHitType)
      && (inputState.modifierKeysPressed(ModifierKeys::None)
          || inputState.modifierKeysPressed(ModifierKeys::Shift)))
    {
      const auto faceHit = hit.target<ClipVolumeFaceHit>();
      if (m_tool.isSingleVolumeBrush() && m_tool.volumeBrush())
      {
        return createHandleDragTracker(
          ExtrudeVolumeFaceDelegate{m_tool, *m_tool.volumeBrush(), faceHit},
          inputState,
          faceHit.center,
          hit.hitPoint());
      }
      if (m_tool.isCompoundVolume() && faceHit.isCapFace)
      {
        return createHandleDragTracker(
          ExtrudeCompoundCapDelegate{m_tool, faceHit},
          inputState,
          faceHit.center,
          hit.hitPoint());
      }
      return nullptr;
    }

    if (
      inputState.modifierKeysPressed(ModifierKeys::None) && m_tool.isSingleVolumeBrush()
      && m_tool.volumeBrush())
    {
      if (hit.hasType(ClipTool::VolumeVertexHitType))
      {
        const auto vPos = hit.target<vm::vec3d>();
        return createHandleDragTracker(
          EditVolumeVertexDelegate{m_tool, *m_tool.volumeBrush(), vPos},
          inputState,
          vPos,
          hit.hitPoint());
      }
      if (hit.hasType(ClipTool::VolumeEdgeHitType))
      {
        const auto seg = hit.target<vm::segment3d>();
        return createHandleDragTracker(
          EditVolumeEdgeDelegate{m_tool, *m_tool.volumeBrush(), seg},
          inputState,
          seg.center(),
          hit.hitPoint());
      }
    }

    return nullptr;
  }

  // Shift+Drag on Polygon2D extrudes it into a 3D subtraction volume
  if (
    inputState.modifierKeysPressed(ModifierKeys::Shift) && m_tool.hasPolygon()
    && m_tool.polygonDecomposition().has_value())
  {
    return acceptExtrudePolygonDrag(inputState);
  }

  return ToolControllerGroup::acceptMouseDrag(inputState);
}

void ClipToolControllerBase::setRenderOptions(
  const InputState&, render::RenderContext& renderContext) const
{
  // CRITICAL: Hide selected original brushes ONLY during active clip-plane preview!
  // Never hide selected brushes in Idle, Polygon2D, Volume3D, or Auto-Trim.
  if (m_tool.canClip())
  {
    renderContext.setHideSelection();
    renderContext.setForceHideSelectionGuide();
  }
}

void ClipToolControllerBase::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  m_tool.render(
    renderContext,
    renderBatch,
    inputState.pickResult(),
    inputState.pickRay(),
    inputState.modifierKeysDown(ModifierKeys::Shift));
  ToolControllerGroup::render(inputState, renderContext, renderBatch);
}

bool ClipToolControllerBase::cancel()
{
  cancelPendingSelectionSwap();
  return m_tool.reset();
}

ClipToolController2D::ClipToolController2D(ClipTool& tool)
  : ClipToolControllerBase{tool}
{
  addController(
    std::make_unique<MoveClipPointPart>(std::make_unique<PartDelegate2D>(tool)));
  addController(
    std::make_unique<AddClipPointPart>(std::make_unique<PartDelegate2D>(tool)));
}

std::unique_ptr<GestureTracker> ClipToolController2D::acceptExtrudePolygonDrag(
  const InputState& inputState)
{
  const auto& decompOpt = m_tool.polygonDecomposition();
  if (!decompOpt || m_tool.polygonPoints().size() < 3u)
  {
    return nullptr;
  }

  const vm::vec3d normal = decompOpt->frame.normal;
  if (std::abs(vm::dot(normal, vm::vec3d{inputState.camera().direction()})) >= 0.05)
  {
    return nullptr;
  }

  const double handleRadius = static_cast<double>(pref(Preferences::HandleRadius));
  const auto& pts = m_tool.polygonPoints();
  const size_t n = pts.size();
  for (size_t i = 0u; i < n; ++i)
  {
    const vm::segment3d seg{pts[i], pts[(i + 1u) % n]};
    if (
      const auto dist = inputState.camera().pickLineSegmentHandle(
        inputState.pickRay(), seg, handleRadius * 1.5))
    {
      const vm::vec3d hitPt = vm::point_at_distance(inputState.pickRay(), *dist);
      return createHandleDragTracker(
        ExtrudePolygon2DDelegate{m_tool, normal}, inputState, hitPt, hitPt);
    }
  }

  return nullptr;
}

ClipToolController3D::ClipToolController3D(ClipTool& tool)
  : ClipToolControllerBase{tool}
{
  addController(
    std::make_unique<MoveClipPointPart>(std::make_unique<PartDelegate3D>(tool)));
  addController(
    std::make_unique<AddClipPointPart>(std::make_unique<PartDelegate3D>(tool)));
}

std::unique_ptr<GestureTracker> ClipToolController3D::acceptExtrudePolygonDrag(
  const InputState& inputState)
{
  const auto& decompOpt = m_tool.polygonDecomposition();
  const auto planeOpt = m_tool.polygonPlane();
  if (!decompOpt || !planeOpt || m_tool.polygonPoints().size() < 3u)
  {
    return nullptr;
  }

  const vm::vec3d normal = decompOpt->frame.normal;
  if (const auto dist = vm::intersect_ray_plane(inputState.pickRay(), *planeOpt))
  {
    const vm::vec3d hitPt = vm::point_at_distance(inputState.pickRay(), *dist);
    const vm::vec2d hit2D = decompOpt->frame.to2D(hitPt);
    if (mdl::pointInPolygon2D(hit2D, decompOpt->outer2D))
    {
      return createHandleDragTracker(
        ExtrudePolygon2DDelegate{m_tool, normal}, inputState, hitPt, hitPt);
    }
  }

  // Also allow Shift+Drag starting near any polygon edge or vertex
  const double handleRadius = static_cast<double>(pref(Preferences::HandleRadius));
  const auto& pts = m_tool.polygonPoints();
  const size_t n = pts.size();
  for (size_t i = 0u; i < n; ++i)
  {
    const vm::segment3d seg{pts[i], pts[(i + 1u) % n]};
    if (
      const auto dist = inputState.camera().pickLineSegmentHandle(
        inputState.pickRay(), seg, handleRadius * 1.5))
    {
      const vm::vec3d hitPt = vm::point_at_distance(inputState.pickRay(), *dist);
      return createHandleDragTracker(
        ExtrudePolygon2DDelegate{m_tool, normal}, inputState, hitPt, hitPt);
    }
  }

  return nullptr;
}

} // namespace tb::ui
