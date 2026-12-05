/*
 Copyright (C) 2026 TrenchBroom contributors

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

#include "ui/AasEdgePickTool.h"

#include "gl/Camera.h"
#include "mdl/AasOverlay.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/TagAttribute.h"
#include "mdl/TerrainNode.h"
#include "render/AasOverlayRenderer.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include <algorithm>
#include <limits>

namespace tb::ui
{
namespace
{

/** A left drag in the pick mode: it moves nothing. */
class NoDragTracker : public GestureTracker
{
public:
  bool update(const InputState&) override { return true; }
  void end(const InputState&) override {}
  void cancel() override {}
};

} // namespace

/**
 * How far along the pick ray the first opaque brush, patch or terrain face lies: the
 * edges behind it are hidden in the 3D view. A see-through brush (clip, trigger) hides
 * nothing. (Phase 2C H4: shared with the area pick, for any ray's pick result.)
 */
float AasEdgePickTool::firstOpaqueHit(const mdl::PickResult& pickResult)
{
  const auto types =
    mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType
    | mdl::TerrainNode::TerrainHitType;
  // the nearest, whatever order the view sorts its hits in
  auto nearest = std::numeric_limits<float>::max();
  for (const auto& hit : pickResult.all())
  {
    if ((hit.type() & types) == 0)
    {
      continue;
    }
    if (const auto handle = mdl::hitToFaceHandle(hit))
    {
      if (
        handle->node()->hasAttribute(mdl::TagAttributes::Transparency)
        || handle->face().hasAttribute(mdl::TagAttributes::Transparency))
      {
        continue;
      }
    }
    nearest = std::min(nearest, float(hit.distance()));
  }
  return nearest;
}

AasEdgePickTool::AasEdgePickTool(MapDocument& document)
  : ToolController{}
  , Tool{true}
  , m_document{document}
{
}

AasEdgePickTool::~AasEdgePickTool() = default;

Tool& AasEdgePickTool::tool()
{
  return *this;
}

const Tool& AasEdgePickTool::tool() const
{
  return *this;
}

bool AasEdgePickTool::picking(const InputState&) const
{
  return m_document.aasEdgePickMode() && m_document.aasOverlayRenderer() != nullptr;
}

std::optional<mdl::AasEdgePick> AasEdgePickTool::pickEdge(
  const InputState& inputState) const
{
  auto* renderer = m_document.aasOverlayRenderer();
  if (!picking(inputState) || !renderer)
  {
    return std::nullopt;
  }
  const auto& camera = inputState.camera();
  const auto& ray = inputState.pickRay();
  auto query = mdl::AasEdgePickQuery{};
  query.origin = vm::vec3f{ray.origin};
  query.direction = vm::vec3f{ray.direction};
  query.viewProjection = camera.projectionMatrix() * camera.viewMatrix();
  query.viewportWidth = float(camera.viewport().width);
  query.viewportHeight = float(camera.viewport().height);
  query.maxPixels = PickPixels;
  if (camera.perspectiveProjection())
  {
    // an edge at the hit face counts: a flat floor lies on the brush top it is drawn over
    // (a sloped one above it, nearer the camera)
    const auto hit = firstOpaqueHit(inputState.pickResult());
    if (hit < std::numeric_limits<float>::max())
    {
      query.maxDistance = hit + 8.0f + hit * 0.02f;
    }
  }
  query.shown = [renderer](const uint32_t floor) { return renderer->floorShown(floor); };
  return renderer->overlay().pickFloorEdge(query);
}

void AasEdgePickTool::mouseMove(const InputState& inputState)
{
  if (!picking(inputState))
  {
    return;
  }
  const auto pick = pickEdge(inputState);
  auto edge = std::optional<std::pair<vm::vec3f, vm::vec3f>>{};
  if (pick)
  {
    edge = std::pair{pick->start, pick->end};
  }
  if (m_document.aasOverlayRenderer()->setHoverEdge(std::move(edge)))
  {
    m_document.aasOverlayDidChangeNotifier();
  }
}

bool AasEdgePickTool::mouseClick(const InputState& inputState)
{
  if (!picking(inputState) || !inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return false;
  }
  const auto pick = pickEdge(inputState);
  m_document.aasEdgeWasPicked(pick ? &*pick : nullptr);
  return true;
}

bool AasEdgePickTool::mouseDoubleClick(const InputState& inputState)
{
  // a double click picks once more, and selects nothing
  return mouseClick(inputState);
}

std::unique_ptr<GestureTracker> AasEdgePickTool::acceptMouseDrag(
  const InputState& inputState)
{
  if (!picking(inputState) || !inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }
  return std::make_unique<NoDragTracker>();
}

bool AasEdgePickTool::cancel()
{
  if (!m_document.aasEdgePickMode())
  {
    return false;
  }
  m_document.setAasEdgePickMode(false);
  return true;
}

} // namespace tb::ui
