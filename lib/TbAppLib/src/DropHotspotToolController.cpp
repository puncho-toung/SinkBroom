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

#include "ui/DropHotspotToolController.h"

#include "base/Color.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/Map.h"
#include "mdl/Map_Hotspots.h"
#include "mdl/ModelUtils.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/Transaction.h"
#include "render/PrimitiveRenderer.h"
#include "render/RenderBatch.h"
#include "ui/DropTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "kd/string_compare.h"

#include <algorithm>
#include <string_view>

namespace tb::ui
{
namespace
{

constexpr auto HotspotPayloadPrefix = std::string_view{"hotspot:"};

struct DropTargets
{
  std::vector<mdl::BrushFaceHandle> faces;
  std::vector<mdl::PatchNode*> patches;

  bool empty() const { return faces.empty() && patches.empty(); }
};

DropTargets resolveDropTargets(const mdl::Map& map, const InputState& inputState)
{
  using namespace mdl::HitFilters;

  const auto& editorContext = map.editorContext();
  const auto isEditableTargetHit = [&](const mdl::Hit& hit) {
    if (const auto fh = mdl::hitToFaceHandle(hit))
    {
      return editorContext.selectable(*fh->node(), fh->face())
             && editorContext.selectable(*mdl::findOutermostClosedGroupOrNode(fh->node()));
    }
    if (hit.hasType(mdl::PatchNode::PatchHitType))
    {
      const auto* patchNode = hit.target<mdl::PatchNode*>();
      return patchNode != nullptr && editorContext.selectablePatchFace(*patchNode)
             && editorContext.selectable(*mdl::findOutermostClosedGroupOrNode(patchNode));
    }
    return false;
  };

  const auto& hit = inputState.pickResult().first(
    (type(mdl::BrushNode::BrushHitType) || type(mdl::PatchNode::PatchHitType))
    && isEditableTargetHit);
  if (!hit.isMatch())
  {
    return {};
  }

  const auto collectEditableSelection = [&]() -> DropTargets {
    auto out = DropTargets{};
    for (const auto& fh : map.selection().allBrushFaces())
    {
      if (
        fh.node() && editorContext.selectable(*fh.node(), fh.face())
        && editorContext.selectable(*mdl::findOutermostClosedGroupOrNode(fh.node())))
      {
        out.faces.push_back(fh);
      }
    }
    for (auto* patchNode : map.selection().allPatches())
    {
      if (
        patchNode && editorContext.selectablePatchFace(*patchNode)
        && editorContext.selectable(*mdl::findOutermostClosedGroupOrNode(patchNode)))
      {
        out.patches.push_back(patchNode);
      }
    }
    return out;
  };

  if (const auto faceHandle = mdl::hitToFaceHandle(hit))
  {
    const bool inSelection =
      faceHandle->face().selected() || faceHandle->node()->selected()
      || faceHandle->node()->parentSelected();
    if (inSelection)
    {
      return collectEditableSelection();
    }

    auto out = DropTargets{};
    if (inputState.modifierKeysDown(ModifierKeys::Shift))
    {
      for (const auto& fh : mdl::toHandles(faceHandle->node()))
      {
        if (editorContext.selectable(*fh.node(), fh.face()))
        {
          out.faces.push_back(fh);
        }
      }
    }
    else
    {
      out.faces.push_back(*faceHandle);
    }
    return out;
  }

  if (hit.hasType(mdl::PatchNode::PatchHitType))
  {
    auto* patchNode = hit.target<mdl::PatchNode*>();
    if (!patchNode)
    {
      return {};
    }
    const bool inSelection =
      patchNode->faceSelected() || patchNode->selected() || patchNode->parentSelected();
    if (inSelection)
    {
      return collectEditableSelection();
    }
    return DropTargets{{}, {patchNode}};
  }

  return {};
}

class HotspotDropTracker : public DropTracker
{
private:
  MapDocument& m_document;
  DropHotspotToolController& m_controller;
  std::string m_payload;

public:
  HotspotDropTracker(
    MapDocument& document,
    DropHotspotToolController& controller,
    const InputState& inputState,
    std::string payload)
    : m_document{document}
    , m_controller{controller}
    , m_payload{std::move(payload)}
  {
    auto targets = resolveDropTargets(m_document.map(), inputState);
    m_controller.setHoverTargets(std::move(targets.faces), std::move(targets.patches));
  }

  ~HotspotDropTracker() override { m_controller.setHoverTargets({}, {}); }

  bool move(const InputState& inputState) override
  {
    auto targets = resolveDropTargets(m_document.map(), inputState);
    m_controller.setHoverTargets(std::move(targets.faces), std::move(targets.patches));
    return true;
  }

  bool drop(const InputState& inputState) override
  {
    auto& map = m_document.map();
    const auto* entry = map.hotspotLibrary().fromPayload(m_payload);
    m_controller.setHoverTargets({}, {});
    if (!entry || !entry->isValid())
    {
      return false;
    }

    const auto targets = resolveDropTargets(map, inputState);
    if (targets.empty())
    {
      return false;
    }

    map.setSelectedHotspotSheetKey(entry->pathKey);
    auto transaction = mdl::Transaction{map, "Fit to Hotspot Sheet"};
    bool anyApplied = false;
    if (!targets.faces.empty())
    {
      const auto rep = mdl::fitFacesToHotspotSheet(
        map, targets.faces, *entry, {}, "Fit to Hotspot Sheet");
      anyApplied = anyApplied || rep.anyApplied();
    }
    if (!targets.patches.empty())
    {
      const auto rep = mdl::fitPatchesToHotspotSheet(
        map, targets.patches, *entry, {}, "Fit to Hotspot Sheet");
      anyApplied = anyApplied || rep.anyApplied();
    }
    if (anyApplied)
    {
      transaction.commit();
      return true;
    }
    transaction.cancel();
    return false;
  }

  void leave(const InputState&) override { m_controller.setHoverTargets({}, {}); }
};

} // namespace

DropHotspotToolController::DropHotspotToolController(MapDocument& document)
  : m_document{document}
{
}

DropHotspotToolController::~DropHotspotToolController() = default;

void DropHotspotToolController::setHoverTargets(
  std::vector<mdl::BrushFaceHandle> faces, std::vector<mdl::PatchNode*> patches)
{
  m_hoverTargetFaces = std::move(faces);
  m_hoverTargetPatches = std::move(patches);
}

void DropHotspotToolController::setHoverTargetFaces(
  std::vector<mdl::BrushFaceHandle> faces)
{
  m_hoverTargetFaces = std::move(faces);
  m_hoverTargetPatches.clear();
}

Tool& DropHotspotToolController::tool()
{
  return m_tool;
}

const Tool& DropHotspotToolController::tool() const
{
  return m_tool;
}

bool DropHotspotToolController::shouldAcceptDrop(
  const InputState&, const std::string& payload) const
{
  if (!kdl::cs::str_is_prefix(payload, HotspotPayloadPrefix))
  {
    return false;
  }
  const auto* entry = m_document.map().hotspotLibrary().fromPayload(payload);
  return entry != nullptr && entry->isValid();
}

std::unique_ptr<DropTracker> DropHotspotToolController::acceptDrop(
  const InputState& inputState, const std::string& payload)
{
  if (!shouldAcceptDrop(inputState, payload))
  {
    return nullptr;
  }
  return std::make_unique<HotspotDropTracker>(m_document, *this, inputState, payload);
}

void DropHotspotToolController::render(
  const InputState&, render::RenderContext&, render::RenderBatch& renderBatch)
{
  if (m_hoverTargetFaces.empty() && m_hoverTargetPatches.empty())
  {
    return;
  }

  auto* prims = new render::PrimitiveRenderer{};
  for (const auto& fh : m_hoverTargetFaces)
  {
    if (!fh.node() || fh.faceIndex() >= fh.node()->brush().faceCount())
    {
      continue;
    }
    const auto& face = fh.face();
    auto verts = std::vector<vm::vec3f>{};
    verts.reserve(face.vertexCount());
    for (const auto* v : face.vertices())
    {
      verts.emplace_back(v->position());
    }
    if (verts.size() >= 3u)
    {
      prims->renderFilledPolygon(
        RgbaF{0.20f, 0.82f, 0.45f, 0.28f},
        render::PrimitiveRendererOcclusionPolicy::Show,
        render::PrimitiveRendererCullingPolicy::ShowBackfaces,
        verts);
      prims->renderPolygon(
        RgbaF{0.28f, 0.96f, 0.56f, 0.92f},
        2.0f,
        render::PrimitiveRendererOcclusionPolicy::Show,
        verts);
    }
  }
  auto quad = std::vector<vm::vec3f>(4u);
  for (const auto* patchNode : m_hoverTargetPatches)
  {
    if (!patchNode)
    {
      continue;
    }
    const auto& grid = patchNode->grid();
    const auto quadRows = grid.quadRowCount();
    const auto quadCols = grid.quadColumnCount();
    for (size_t r = 0u; r < quadRows; ++r)
    {
      for (size_t c = 0u; c < quadCols; ++c)
      {
        quad[0] = vm::vec3f{grid.point(r, c).position};
        quad[1] = vm::vec3f{grid.point(r, c + 1u).position};
        quad[2] = vm::vec3f{grid.point(r + 1u, c + 1u).position};
        quad[3] = vm::vec3f{grid.point(r + 1u, c).position};
        prims->renderFilledPolygon(
          RgbaF{0.20f, 0.82f, 0.45f, 0.28f},
          render::PrimitiveRendererOcclusionPolicy::Show,
          render::PrimitiveRendererCullingPolicy::ShowBackfaces,
          quad);
        prims->renderPolygon(
          RgbaF{0.28f, 0.96f, 0.56f, 0.92f},
          1.5f,
          render::PrimitiveRendererOcclusionPolicy::Show,
          quad);
      }
    }
  }
  renderBatch.addOneShot(prims);
}

bool DropHotspotToolController::cancel()
{
  m_hoverTargetFaces.clear();
  m_hoverTargetPatches.clear();
  return false;
}

} // namespace tb::ui
