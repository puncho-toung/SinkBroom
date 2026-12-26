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

#include "render/MapRenderer.h"

#include "base/PreferenceManager.h"
#include "gl/MaterialManager.h"
#include "gl/ResourceId.h"
#include "gl/ResourceManager.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/EntityModelManager.h"
#include "mdl/EntityNode.h"
#include "mdl/GameInfo.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Node.h"
#include "mdl/NodeQueries.h"
#include "mdl/PatchNode.h"
#include "mdl/SelectionChange.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/BrushRenderer.h"
#include "render/EntityDecalRenderer.h"
#include "render/EntityLinkRenderer.h"
#include "render/GroupLinkRenderer.h"
#include "render/ObjectRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/StateBrushRenderer.h"

#include "kd/overload.h"
#include "kd/path_utils.h"

#include <vector>

namespace tb::render
{
namespace
{

class SelectedBrushRendererFilter : public BrushRenderer::DefaultFilter
{
public:
  explicit SelectedBrushRendererFilter(const mdl::EditorContext& context)
    : DefaultFilter{context}
  {
  }

  RenderSettings markFaces(const mdl::BrushNode& brushNode) const override
  {
    if (!(visible(brushNode) && editable(brushNode)))
    {
      return renderNothing();
    }

    const auto brushSelected = selected(brushNode);
    const auto& brush = brushNode.brush();
    for (const auto& face : brush.faces())
    {
      face.setMarked(brushSelected || selected(brushNode, face));
    }
    return {FaceRenderPolicy::RenderMarked, EdgeRenderPolicy::RenderIfEitherFaceMarked};
  }
};

class LockedBrushRendererFilter : public BrushRenderer::DefaultFilter
{
public:
  explicit LockedBrushRendererFilter(const mdl::EditorContext& context)
    : DefaultFilter{context}
  {
  }

  RenderSettings markFaces(const mdl::BrushNode& brushNode) const override
  {
    if (!visible(brushNode))
    {
      return renderNothing();
    }

    const auto& brush = brushNode.brush();
    bool hasMarkedFaces = false;
    for (const auto& face : brush.faces())
    {
      const bool mark = visible(brushNode, face);
      face.setMarked(mark);
      hasMarkedFaces |= mark;
    }

    if (!hasMarkedFaces)
    {
      return renderNothing();
    }

    return {FaceRenderPolicy::RenderMarked, EdgeRenderPolicy::RenderAll};
  }
};

class UnselectedBrushRendererFilter : public BrushRenderer::DefaultFilter
{
public:
  explicit UnselectedBrushRendererFilter(const mdl::EditorContext& context)
    : DefaultFilter{context}
  {
  }

  RenderSettings markFaces(const mdl::BrushNode& brushNode) const override
  {
    const auto brushVisible = visible(brushNode);
    const auto brushEditable = editable(brushNode);

    const auto renderFaces = (brushVisible && brushEditable);
    auto renderEdges = (brushVisible && !selected(brushNode));

    if (!renderFaces && !renderEdges)
    {
      return renderNothing();
    }

    const auto& brush = brushNode.brush();

    auto anyFaceVisible = false;
    for (const auto& face : brush.faces())
    {
      const bool faceVisible = !selected(brushNode, face) && visible(brushNode, face);
      face.setMarked(faceVisible);
      anyFaceVisible |= faceVisible;
    }

    if (!anyFaceVisible)
    {
      return renderNothing();
    }

    // Render all edges if only one face is visible.
    renderEdges |= anyFaceVisible;

    return {
      renderFaces ? FaceRenderPolicy::RenderMarked : FaceRenderPolicy::RenderNone,
      renderEdges ? EdgeRenderPolicy::RenderAll : EdgeRenderPolicy::RenderNone};
  }
};

std::unique_ptr<ObjectRenderer> createDefaultRenderer(mdl::Map& map)
{
  return std::make_unique<ObjectRenderer>(
    map.logger(),
    map.entityModelManager(),
    map.editorContext(),
    UnselectedBrushRendererFilter{map.editorContext()});
}

std::unique_ptr<ObjectRenderer> createSelectionRenderer(mdl::Map& map)
{
  return std::make_unique<ObjectRenderer>(
    map.logger(),
    map.entityModelManager(),
    map.editorContext(),
    SelectedBrushRendererFilter{map.editorContext()});
}

std::unique_ptr<ObjectRenderer> createLockRenderer(mdl::Map& map)
{
  return std::make_unique<ObjectRenderer>(
    map.logger(),
    map.entityModelManager(),
    map.editorContext(),
    LockedBrushRendererFilter{map.editorContext()});
}

std::unique_ptr<BrushRenderer> createSelectedFacesBrushRenderer(mdl::Map& map)
{
  auto renderer =
    std::make_unique<BrushRenderer>(SelectedBrushRendererFilter{map.editorContext()});
  renderer->setTaskManager(&map.taskManager());
  return renderer;
}

std::unique_ptr<EntityDecalRenderer> createEntityDecalRenderer(mdl::Map& map)
{
  return std::make_unique<EntityDecalRenderer>(map);
}

} // namespace

MapRenderer::MapRenderer(mdl::Map& map)
  : m_map{map}
  , m_defaultRenderer{createDefaultRenderer(m_map)}
  , m_selectionRenderer{createSelectionRenderer(m_map)}
  , m_lockedRenderer{createLockRenderer(m_map)}
  , m_brushRenderer{
      std::make_unique<StateBrushRenderer>(m_map.editorContext(), &m_map.taskManager())}
  , m_selectedFacesBrushRenderer{createSelectedFacesBrushRenderer(m_map)}
  , m_entityDecalRenderer{createEntityDecalRenderer(m_map)}
  , m_entityLinkRenderer{std::make_unique<EntityLinkRenderer>(m_map)}
  , m_groupLinkRenderer{std::make_unique<GroupLinkRenderer>(m_map)}
{
  connectObservers();
  setupRenderers();
  updateAllNodes();
}

MapRenderer::~MapRenderer() = default;

void MapRenderer::overrideSelectionColors(const Color& color, const float mix)
{
  const auto edgeColor =
    mixColors(pref(Preferences::SelectedEdgeColor).to<RgbaF>(), color.to<RgbaF>(), mix);
  const auto occludedEdgeColor =
    mixColors(pref(Preferences::SelectedFaceColor).to<RgbaF>(), color.to<RgbaF>(), mix);
  const auto tintColor =
    mixColors(pref(Preferences::SelectedFaceColor).to<RgbaF>(), color.to<RgbaF>(), mix);

  m_selectionRenderer->setEntityBoundsColor(edgeColor);
  m_selectionRenderer->setBrushEdgeColor(edgeColor);
  m_selectionRenderer->setOccludedEdgeColor(occludedEdgeColor);
  m_selectionRenderer->setTintColor(tintColor);

  m_brushRenderer->setSelectedEdgeColor(edgeColor);
  m_brushRenderer->setOccludedSelectedEdgeColor(occludedEdgeColor);
  m_brushRenderer->setSelectedFaceTintColor(tintColor);

  m_selectedFacesBrushRenderer->setEdgeColor(edgeColor);
  m_selectedFacesBrushRenderer->setOccludedEdgeColor(occludedEdgeColor);
  m_selectedFacesBrushRenderer->setTintColor(tintColor);
}

void MapRenderer::restoreSelectionColors()
{
  setupSelectionRenderer(*m_selectionRenderer);
  setupBrushRenderers();
}

void MapRenderer::setBrushOverlayHidden(const mdl::BrushNode& brush, const bool hidden)
{
  m_brushRenderer->setBrushOverlayHidden(brush, hidden);
}

void MapRenderer::clearBrushOverlayHidden()
{
  m_brushRenderer->clearBrushOverlayHidden();
}

void MapRenderer::setBrushHighlighted(const mdl::BrushNode& brush, const bool highlighted)
{
  m_brushRenderer->setBrushHighlighted(brush, highlighted);
}

void MapRenderer::clearBrushHighlights()
{
  m_brushRenderer->clearBrushHighlights();
}

void MapRenderer::setBrushHighlightColors(
  const Color& edgeColor, const Color& faceTintColor)
{
  m_brushRenderer->setHighlightEdgeColor(edgeColor);
  m_brushRenderer->setHighlightFaceTintColor(faceTintColor);
}

const StateBrushRenderer& MapRenderer::stateBrushRenderer() const
{
  return *m_brushRenderer;
}

void MapRenderer::render(RenderContext& renderContext, RenderBatch& renderBatch)
{
  setupGL(renderBatch);
  m_brushRenderer->setDragPreview(
    m_map.dragPreviewTransform(), m_map.editorContext().alignmentLock());

  const bool litComposite = renderContext.litCompositeMode();

  if (!litComposite)
  {
    renderEntityDecals(renderContext, renderBatch);
  }
  renderEntityLinks(renderContext, renderBatch);
  renderGroupLinks(renderContext, renderBatch);

  if (!litComposite)
  {
    m_brushRenderer->renderOpaqueAndStaticEdges(renderContext, renderBatch);
    renderDefaultOpaque(renderContext, renderBatch);
    renderLockedOpaque(renderContext, renderBatch);
  }
  renderSelectionOpaque(renderContext, renderBatch);
  m_brushRenderer->renderSelectedEdges(renderContext, renderBatch);

  if (!litComposite)
  {
    m_brushRenderer->renderTransparent(renderContext, renderBatch);
    renderDefaultTransparent(renderContext, renderBatch);
    renderLockedTransparent(renderContext, renderBatch);
  }
  renderSelectionTransparent(renderContext, renderBatch);
}

// Picture-only drag (ES S3): a one-shot pair added to the batch around the selection's
// draws so the selected geometry is drawn through the drag's preview matrix without the
// real brushes changing. push/pop load the GL model-view immediately, so they must run
// at draw time (as batch renderables), not when the batch is built.
class PushModelMatrix : public Renderable
{
private:
  vm::mat4x4f m_matrix;

public:
  explicit PushModelMatrix(const vm::mat4x4f& matrix)
    : m_matrix{matrix}
  {
  }

  void render(RenderContext& renderContext) override
  {
    renderContext.transformation().pushModelMatrix(m_matrix);
  }
};

class PopModelMatrix : public Renderable
{
  void render(RenderContext& renderContext) override
  {
    renderContext.transformation().popModelMatrix();
  }
};

class SetupGL : public Renderable
{
  void render(RenderContext& renderContext) override
  {
    auto& gl = renderContext.gl();

    gl.frontFace(GL_CW);
    gl.enable(GL_CULL_FACE);
    gl.enable(GL_DEPTH_TEST);
    gl.depthFunc(GL_LEQUAL);
    gl::glResetEdgeOffset(gl);
  }
};

void MapRenderer::setupGL(RenderBatch& renderBatch)
{
  renderBatch.addOneShot(new SetupGL{});
}

void MapRenderer::renderDefaultOpaque(
  RenderContext& renderContext, RenderBatch& renderBatch)
{
  m_defaultRenderer->setShowOverlays(renderContext.render3D());
  m_defaultRenderer->renderOpaque(renderContext, renderBatch);
}

void MapRenderer::renderDefaultTransparent(
  RenderContext& renderContext, RenderBatch& renderBatch)
{
  m_defaultRenderer->setShowOverlays(renderContext.render3D());
  m_defaultRenderer->renderTransparent(renderContext, renderBatch);
}

void MapRenderer::renderSelectionOpaque(
  RenderContext& renderContext, RenderBatch& renderBatch)
{
  if (!renderContext.hideSelection())
  {
    const bool showOccluded =
      !renderContext.render3D() || !renderContext.hideOccludedSelection();
    m_selectedFacesBrushRenderer->setShowOccludedEdges(showOccluded);
    m_selectionRenderer->setShowOccludedObjects(showOccluded);

    const auto hasPartialFaces = !m_partialFaceBrushes.empty();
    if (hasPartialFaces)
    {
      m_selectedFacesBrushRenderer->renderOpaque(renderContext, renderBatch);
    }
    if (const auto& preview = m_map.dragPreviewTransform())
    {
      renderBatch.addOneShot(new PushModelMatrix{vm::mat4x4f{*preview}});
      m_selectionRenderer->renderOpaque(renderContext, renderBatch);
      renderBatch.addOneShot(new PopModelMatrix{});
    }
    else
    {
      m_selectionRenderer->renderOpaque(renderContext, renderBatch);
    }
  }
}

void MapRenderer::renderSelectionTransparent(
  RenderContext& renderContext, RenderBatch& renderBatch)
{
  if (!renderContext.hideSelection())
  {
    const auto hasPartialFaces = !m_partialFaceBrushes.empty();
    if (hasPartialFaces)
    {
      m_selectedFacesBrushRenderer->renderTransparent(renderContext, renderBatch);
    }
    if (const auto& preview = m_map.dragPreviewTransform())
    {
      renderBatch.addOneShot(new PushModelMatrix{vm::mat4x4f{*preview}});
      m_selectionRenderer->renderTransparent(renderContext, renderBatch);
      renderBatch.addOneShot(new PopModelMatrix{});
    }
    else
    {
      m_selectionRenderer->renderTransparent(renderContext, renderBatch);
    }
  }
}

void MapRenderer::renderLockedOpaque(
  RenderContext& renderContext, RenderBatch& renderBatch)
{
  m_lockedRenderer->setShowOverlays(renderContext.render3D());
  m_lockedRenderer->renderOpaque(renderContext, renderBatch);
}

void MapRenderer::renderLockedTransparent(
  RenderContext& renderContext, RenderBatch& renderBatch)
{
  m_lockedRenderer->setShowOverlays(renderContext.render3D());
  m_lockedRenderer->renderTransparent(renderContext, renderBatch);
}

void MapRenderer::renderEntityDecals(
  RenderContext& renderContext, RenderBatch& renderBatch)
{
  // only render decals in the 3D view
  if (renderContext.render3D())
  {
    m_entityDecalRenderer->render(renderContext, renderBatch);
  }
}

void MapRenderer::renderEntityLinks(
  RenderContext& renderContext, RenderBatch& renderBatch)
{
  m_entityLinkRenderer->render(renderContext, renderBatch);
}

void MapRenderer::renderGroupLinks(RenderContext& renderContext, RenderBatch& renderBatch)
{
  m_groupLinkRenderer->render(renderContext, renderBatch);
}

void MapRenderer::setupRenderers()
{
  setupDefaultRenderer(*m_defaultRenderer);
  setupSelectionRenderer(*m_selectionRenderer);
  setupLockedRenderer(*m_lockedRenderer);
  setupBrushRenderers();
}

void MapRenderer::setupDefaultRenderer(ObjectRenderer& renderer)
{
  renderer.setEntityOverlayTextColor(pref(Preferences::InfoOverlayTextColor));
  renderer.setGroupOverlayTextColor(pref(Preferences::GroupInfoOverlayTextColor));
  renderer.setOverlayBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
  renderer.setTint(false);
  renderer.setTransparencyAlpha(pref(Preferences::TransparentFaceAlpha));

  renderer.setGroupBoundsColor(pref(Preferences::DefaultGroupColor));
  renderer.setEntityBoundsColor(pref(Preferences::UndefinedEntityColor));

  renderer.setBrushFaceColor(pref(Preferences::FaceColor));
  renderer.setBrushEdgeColor(pref(Preferences::EdgeColor));
}

void MapRenderer::setupSelectionRenderer(ObjectRenderer& renderer)
{
  renderer.setEntityOverlayTextColor(pref(Preferences::SelectedInfoOverlayTextColor));
  renderer.setGroupOverlayTextColor(pref(Preferences::SelectedInfoOverlayTextColor));
  renderer.setOverlayBackgroundColor(
    pref(Preferences::SelectedInfoOverlayBackgroundColor));
  renderer.setShowBrushEdges(true);
  renderer.setShowOccludedObjects(true);
  renderer.setOccludedEdgeColor(RgbaF{
    pref(Preferences::SelectedEdgeColor).to<RgbF>(),
    pref(Preferences::OccludedSelectedEdgeAlpha)});
  renderer.setTint(true);
  renderer.setTintColor(pref(Preferences::SelectedFaceColor));

  renderer.setOverrideGroupColors(true);
  renderer.setGroupBoundsColor(pref(Preferences::SelectedEdgeColor));

  renderer.setOverrideEntityBoundsColor(true);
  renderer.setEntityBoundsColor(pref(Preferences::SelectedEdgeColor));
  renderer.setShowEntityAngles(true);
  renderer.setEntityAngleColor(pref(Preferences::AngleIndicatorColor));

  renderer.setBrushFaceColor(pref(Preferences::FaceColor));
  renderer.setBrushEdgeColor(pref(Preferences::SelectedEdgeColor));
}

void MapRenderer::setupLockedRenderer(ObjectRenderer& renderer)
{
  renderer.setEntityOverlayTextColor(pref(Preferences::LockedInfoOverlayTextColor));
  renderer.setGroupOverlayTextColor(pref(Preferences::LockedInfoOverlayTextColor));
  renderer.setOverlayBackgroundColor(pref(Preferences::LockedInfoOverlayBackgroundColor));
  renderer.setShowOccludedObjects(false);
  renderer.setTint(true);
  renderer.setTintColor(pref(Preferences::LockedFaceColor));
  renderer.setTransparencyAlpha(pref(Preferences::TransparentFaceAlpha));

  renderer.setOverrideGroupColors(true);
  renderer.setGroupBoundsColor(pref(Preferences::LockedEdgeColor));

  renderer.setOverrideEntityBoundsColor(true);
  renderer.setEntityBoundsColor(pref(Preferences::LockedEdgeColor));
  renderer.setShowEntityAngles(false);

  renderer.setBrushFaceColor(pref(Preferences::FaceColor));
  renderer.setBrushEdgeColor(pref(Preferences::LockedEdgeColor));
}

void MapRenderer::setupBrushRenderers()
{
  m_brushRenderer->setFaceColor(pref(Preferences::FaceColor));
  m_brushRenderer->setDefaultEdgeColor(pref(Preferences::EdgeColor));
  m_brushRenderer->setLockedEdgeColor(pref(Preferences::LockedEdgeColor));
  m_brushRenderer->setSelectedEdgeColor(pref(Preferences::SelectedEdgeColor));
  m_brushRenderer->setOccludedSelectedEdgeColor(RgbaF{
    pref(Preferences::SelectedEdgeColor).to<RgbF>(),
    pref(Preferences::OccludedSelectedEdgeAlpha)});
  m_brushRenderer->setSelectedFaceTintColor(pref(Preferences::SelectedFaceColor));
  m_brushRenderer->setLockedFaceTintColor(pref(Preferences::LockedFaceColor));
  m_brushRenderer->setTransparencyAlpha(pref(Preferences::TransparentFaceAlpha));

  m_selectedFacesBrushRenderer->setShowEdges(true);
  m_selectedFacesBrushRenderer->setShowOccludedEdges(true);
  m_selectedFacesBrushRenderer->setOccludedEdgeColor(RgbaF{
    pref(Preferences::SelectedEdgeColor).to<RgbF>(),
    pref(Preferences::OccludedSelectedEdgeAlpha)});
  m_selectedFacesBrushRenderer->setTint(true);
  m_selectedFacesBrushRenderer->setTintColor(pref(Preferences::SelectedFaceColor));
  m_selectedFacesBrushRenderer->setFaceColor(pref(Preferences::FaceColor));
  m_selectedFacesBrushRenderer->setEdgeColor(pref(Preferences::SelectedEdgeColor));
}

bool MapRenderer::isPartialFaceSelection(const mdl::BrushNode& brushNode)
{
  return !brushNode.locked() && !brushNode.selected() && !brushNode.parentSelected()
         && brushNode.hasSelectedFaces();
}

void MapRenderer::updatePartialFaceSelection(mdl::BrushNode& brushNode)
{
  const bool wasPartial = m_partialFaceBrushes.contains(&brushNode);
  const bool isPartial = isPartialFaceSelection(brushNode);

  if (wasPartial && !isPartial)
  {
    m_partialFaceBrushes.erase(&brushNode);
    m_selectedFacesBrushRenderer->removeBrush(brushNode);
    m_brushRenderer->setBrushExcludeSelectedFaces(brushNode, false);
  }
  else if (!wasPartial && isPartial)
  {
    m_partialFaceBrushes.insert(&brushNode);
    m_selectedFacesBrushRenderer->addBrush(brushNode);
    m_brushRenderer->setBrushExcludeSelectedFaces(brushNode, true);
  }
  else if (wasPartial && isPartial)
  {
    m_selectedFacesBrushRenderer->invalidateBrush(brushNode);
    m_brushRenderer->invalidateBrush(brushNode);
  }
}

void MapRenderer::addOrInvalidateBrushNode(mdl::BrushNode& brushNode)
{
  if (!m_brushRenderer->hasBrush(brushNode))
  {
    m_brushRenderer->addBrush(brushNode);
  }
  else
  {
    m_brushRenderer->invalidateBrush(brushNode);
  }
  updatePartialFaceSelection(brushNode);
  m_entityDecalRenderer->updateNode(brushNode);
}

void MapRenderer::updateBrushStateFast(mdl::BrushNode& brushNode)
{
  if (!m_brushRenderer->hasBrush(brushNode))
  {
    addOrInvalidateBrushNode(brushNode);
    return;
  }

  updatePartialFaceSelection(brushNode);
  m_brushRenderer->updateBrushState(brushNode);
  m_entityDecalRenderer->updateNode(brushNode);
}

static bool selected(const mdl::Node& node)
{
  return node.selected() || node.descendantSelected() || node.parentSelected();
}

int MapRenderer::determineDesiredRenderers(mdl::Node& node)
{
  int result = 0;

  node.accept(kdl::overload(
    [](mdl::WorldNode&) {},
    [](mdl::LayerNode&) {},
    [&](mdl::GroupNode& groupNode) {
      if (groupNode.locked())
      {
        result = int(Renderer::Locked);
      }
      else if (selected(groupNode) || groupNode.opened())
      {
        result = int(Renderer::Selection);
      }
      else
      {
        result = int(Renderer::Default);
      }
    },
    [&](mdl::EntityNode& entityNode) {
      if (entityNode.locked())
      {
        result = int(Renderer::Locked);
      }
      else if (selected(entityNode))
      {
        result = int(Renderer::Selection);
      }
      else
      {
        result = int(Renderer::Default);
      }
    },
    [](mdl::BrushNode&) {
      // Handled by StateBrushRenderer (and m_selectedFacesBrushRenderer for partial
      // face selection) instead of duplicating geometry across three ObjectRenderers.
    },
    [&](mdl::PatchNode& patchNode) {
      if (patchNode.locked())
      {
        result = int(Renderer::Locked);
      }
      else if (selected(patchNode) || patchNode.faceSelected())
      {
        result = int(Renderer::Selection);
      }
      if (
        !patchNode.selected() && !patchNode.parentSelected() && !patchNode.faceSelected()
        && !patchNode.locked())
      {
        result |= int(Renderer::Default);
      }
    }));
  return result;
}

/**
 * - Determine which renderers the given node should be in
 * - Remove from any renderers the node shouldn't be in
 * - Add to desired renderers, if not already present
 * - Invalidate, for any renderers it was already present in
 */
void MapRenderer::updateAndInvalidateNode(mdl::Node& node)
{
  if (auto* brushNode = dynamic_cast<mdl::BrushNode*>(&node))
  {
    addOrInvalidateBrushNode(*brushNode);
    return;
  }

  const auto desiredRenderers = determineDesiredRenderers(node);
  int currentRenderers = 0;

  if (auto it = m_trackedNodes.find(&node); it != m_trackedNodes.end())
  {
    currentRenderers = it->second;
  }

  auto updateForRenderer = [&](const Renderer r, ObjectRenderer* o) {
    const auto isRDesired = (desiredRenderers & int(r)) != 0;
    const auto isRCurrent = (currentRenderers & int(r)) != 0;

    if (isRCurrent && !isRDesired)
    {
      o->removeNode(node);
    }
    else if (!isRCurrent && isRDesired)
    {
      o->addNode(node);
    }
    else if (isRCurrent && isRDesired)
    {
      o->invalidateNode(node);
    }
  };

  updateForRenderer(Renderer::Default, m_defaultRenderer.get());
  updateForRenderer(Renderer::Selection, m_selectionRenderer.get());
  updateForRenderer(Renderer::Locked, m_lockedRenderer.get());

  // Update the metadata to reflect the changes that we made above
  m_trackedNodes[&node] = desiredRenderers;

  m_entityDecalRenderer->updateNode(node);
}

void MapRenderer::updateAndInvalidateNodeRecursive(mdl::Node& node)
{
  node.accept(kdl::overload(
    [](auto&& thisLambda, mdl::WorldNode& worldNode) {
      worldNode.visitChildren(thisLambda);
    },
    [](auto&& thisLambda, mdl::LayerNode& layerNode) {
      layerNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, mdl::GroupNode& groupNode) {
      updateAndInvalidateNode(groupNode);
      groupNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, mdl::EntityNode& entityNode) {
      updateAndInvalidateNode(entityNode);
      entityNode.visitChildren(thisLambda);
    },
    [&](mdl::BrushNode& brushNode) { updateAndInvalidateNode(brushNode); },
    [&](mdl::PatchNode& patchNode) { updateAndInvalidateNode(patchNode); }));

  // Due to the definition of `selected()` above, we also need to update the parent.
  // (not recursively, though, so this has little performance impact.)
  // This handles clicking on a brush in a brush entity -> the entity label needs to
  // render as selected.
  if (node.parent())
  {
    updateAndInvalidateNode(*node.parent());
  }
}

void MapRenderer::updateStateAfterChangeRecursive(
  mdl::Node& node, std::unordered_set<mdl::Node*>& dirtyParents)
{
  node.accept(kdl::overload(
    [](auto&& thisLambda, mdl::WorldNode& worldNode) {
      worldNode.visitChildren(thisLambda);
    },
    [](auto&& thisLambda, mdl::LayerNode& layerNode) {
      layerNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, mdl::GroupNode& groupNode) {
      updateAndInvalidateNode(groupNode);
      groupNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, mdl::EntityNode& entityNode) {
      updateAndInvalidateNode(entityNode);
      entityNode.visitChildren(thisLambda);
    },
    [&](mdl::BrushNode& brushNode) { updateBrushStateFast(brushNode); },
    [&](mdl::PatchNode& patchNode) { updateAndInvalidateNode(patchNode); }));

  for (auto* p = node.parent(); p != nullptr; p = p->parent())
  {
    const bool isContainerRoot =
      dynamic_cast<mdl::WorldNode*>(p) != nullptr
      || dynamic_cast<mdl::LayerNode*>(p) != nullptr;
    if (isContainerRoot)
    {
      break;
    }
    if (!dirtyParents.insert(p).second)
    {
      break;
    }
  }
}

void MapRenderer::removeNode(mdl::Node& node)
{
  if (auto* brushNode = dynamic_cast<mdl::BrushNode*>(&node))
  {
    m_brushRenderer->removeBrush(*brushNode);
    if (m_partialFaceBrushes.erase(brushNode) > 0u)
    {
      m_selectedFacesBrushRenderer->removeBrush(*brushNode);
    }
    m_entityDecalRenderer->removeNode(*brushNode);
    return;
  }

  if (auto it = m_trackedNodes.find(&node); it != m_trackedNodes.end())
  {
    const auto renderers = it->second;

    if (renderers & int(Renderer::Default))
    {
      m_defaultRenderer->removeNode(node);
    }
    if (renderers & int(Renderer::Selection))
    {
      m_selectionRenderer->removeNode(node);
    }
    if (renderers & int(Renderer::Locked))
    {
      m_lockedRenderer->removeNode(node);
    }

    m_trackedNodes.erase(it);

    // At this point, none of the default/selection/locked renderers,
    // or their underlying node-type specific renderers, have a reference
    // to `node` anymore, and they won't render it.

    m_entityDecalRenderer->removeNode(node);
  }
}

void MapRenderer::removeNodeRecursive(mdl::Node& node)
{
  node.accept(kdl::overload(
    [](auto&& thisLambda, mdl::WorldNode& worldNode) {
      worldNode.visitChildren(thisLambda);
    },
    [](auto&& thisLambda, mdl::LayerNode& layerNode) {
      layerNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, mdl::GroupNode& groupNode) {
      removeNode(groupNode);
      groupNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, mdl::EntityNode& entityNode) {
      removeNode(entityNode);
      entityNode.visitChildren(thisLambda);
    },
    [&](mdl::BrushNode& brushNode) { removeNode(brushNode); },
    [&](mdl::PatchNode& patchNode) { removeNode(patchNode); }));
}

/**
 * Calls updateAndInvalidateNode() on every node in the world.
 */
void MapRenderer::updateAllNodes()
{
  m_brushRenderer->reserve(m_map.worldNode().descendantCount());
  updateAndInvalidateNodeRecursive(m_map.worldNode());
}

/**
 * Marks the nodes that are already tracked in the given renderers as invalid, i.e.
 * needing to be re-rendered.
 */
void MapRenderer::invalidateRenderers(const Renderer renderers)
{
  if (int(renderers) & int(Renderer::Default))
  {
    m_defaultRenderer->invalidate();
  }
  if (int(renderers) & int(Renderer::Selection))
  {
    m_selectionRenderer->invalidate();
    m_selectedFacesBrushRenderer->invalidate();
  }
  if (int(renderers) & int(Renderer::Locked))
  {
    m_lockedRenderer->invalidate();
  }
  if (int(renderers) != 0)
  {
    m_brushRenderer->invalidate();
  }
}

void MapRenderer::invalidateEntityDecalRenderer()
{
  m_entityDecalRenderer->invalidate();
}

void MapRenderer::invalidateEntityLinkRenderer()
{
  m_entityLinkRenderer->invalidate();
}

void MapRenderer::invalidateGroupLinkRenderer()
{
  m_groupLinkRenderer->invalidate();
}

void MapRenderer::reloadEntityModels()
{
  m_defaultRenderer->reloadModels();
  m_selectionRenderer->reloadModels();
  m_lockedRenderer->reloadModels();
}

void MapRenderer::connectObservers()
{
  m_notifierConnection +=
    m_map.nodesWereAddedNotifier.connect(this, &MapRenderer::nodesWereAdded);
  m_notifierConnection +=
    m_map.nodesWereRemovedNotifier.connect(this, &MapRenderer::nodesWereRemoved);
  m_notifierConnection +=
    m_map.nodesDidChangeNotifier.connect(this, &MapRenderer::nodesDidChange);
  m_notifierConnection += m_map.nodeVisibilityDidChangeNotifier.connect(
    this, &MapRenderer::nodeVisibilityDidChange);
  m_notifierConnection +=
    m_map.nodeLockingDidChangeNotifier.connect(this, &MapRenderer::nodeLockingDidChange);
  m_notifierConnection +=
    m_map.groupWasOpenedNotifier.connect(this, &MapRenderer::groupWasOpened);
  m_notifierConnection +=
    m_map.groupWasClosedNotifier.connect(this, &MapRenderer::groupWasClosed);
  m_notifierConnection +=
    m_map.selectionDidChangeNotifier.connect(this, &MapRenderer::selectionDidChange);
  m_notifierConnection += m_map.materialCollectionsWillChangeNotifier.connect(
    this, &MapRenderer::materialCollectionsWillChange);
  m_notifierConnection += m_map.materialCollectionsDidChangeNotifier.connect(
    this, &MapRenderer::materialCollectionsDidChange);
  m_notifierConnection += m_map.entityDefinitionsDidChangeNotifier.connect(
    this, &MapRenderer::entityDefinitionsDidChange);
  m_notifierConnection +=
    m_map.modsDidChangeNotifier.connect(this, &MapRenderer::modsDidChange);
  m_notifierConnection += m_map.editorContextDidChangeNotifier.connect(
    this, &MapRenderer::editorContextDidChange);

  m_notifierConnection += m_map.resourceManager().resourcesWereProcessedNotifier.connect(
    this, &MapRenderer::resourcesWereProcessed);

  auto& prefs = PreferenceManager::instance();
  m_notifierConnection +=
    prefs.preferenceDidChangeNotifier.connect(this, &MapRenderer::preferenceDidChange);
}

void MapRenderer::nodesWereAdded(const std::vector<mdl::Node*>& nodes)
{
  size_t estimatedCount = nodes.size();
  for (const auto* node : nodes)
  {
    estimatedCount += node->descendantCount();
  }
  if (estimatedCount > 64u)
  {
    m_brushRenderer->reserve(estimatedCount);
  }
  for (auto* node : nodes)
  {
    // The nodes passed in don't include recursive children, so we need to visit them
    // ourselves.
    updateAndInvalidateNodeRecursive(*node);
  }
  invalidateGroupLinkRenderer();
  invalidateEntityLinkRenderer();
}

void MapRenderer::nodesWereRemoved(const std::vector<mdl::Node*>& nodes)
{
  for (auto* node : nodes)
  {
    // The nodes passed in don't include recursive children, so we need to visit them
    // ourselves. Otherwise deleting a group doesn't delete the brushes within.
    removeNodeRecursive(*node);
  }
  invalidateGroupLinkRenderer();
  invalidateEntityLinkRenderer();
}

void MapRenderer::nodesDidChange(const std::vector<mdl::Node*>& nodes)
{
  for (auto* node : mdl::collectNodesAndAncestors(nodes))
  {
    // We update the ancestors along with the nodes, i.e. the world node. So, don't update
    // recursively here as it would cause the entire map to be invalidated on every
    // change.
    updateAndInvalidateNode(*node);
  }
  invalidateEntityLinkRenderer();
  invalidateGroupLinkRenderer();
}

void MapRenderer::nodeVisibilityDidChange(const std::vector<mdl::Node*>& nodes)
{
  std::unordered_set<mdl::Node*> dirtyParents;
  for (auto* node : nodes)
  {
    updateStateAfterChangeRecursive(*node, dirtyParents);
  }
  for (auto* parent : dirtyParents)
  {
    updateAndInvalidateNode(*parent);
  }
  invalidateEntityLinkRenderer();
}

void MapRenderer::nodeLockingDidChange(const std::vector<mdl::Node*>& nodes)
{
  std::unordered_set<mdl::Node*> dirtyParents;
  for (auto* node : nodes)
  {
    updateStateAfterChangeRecursive(*node, dirtyParents);
  }
  for (auto* parent : dirtyParents)
  {
    updateAndInvalidateNode(*parent);
  }
  invalidateEntityLinkRenderer();
}

void MapRenderer::groupWasOpened()
{
  invalidateGroupLinkRenderer();
  invalidateEntityLinkRenderer();
}

void MapRenderer::groupWasClosed()
{
  invalidateGroupLinkRenderer();
  invalidateEntityLinkRenderer();
}

void MapRenderer::selectionDidChange(const mdl::SelectionChange& selectionChange)
{
  std::unordered_set<mdl::BrushNode*> faceNodes;
  for (const auto& face : selectionChange.deselectedBrushFaces)
  {
    faceNodes.insert(face.node());
  }
  for (const auto& face : selectionChange.selectedBrushFaces)
  {
    faceNodes.insert(face.node());
  }
  for (auto* brushNode : faceNodes)
  {
    updateBrushStateFast(*brushNode);
  }

  std::unordered_set<mdl::PatchNode*> patchFaceNodes;
  for (auto* patchNode : selectionChange.deselectedPatchFaces)
  {
    patchFaceNodes.insert(patchNode);
  }
  for (auto* patchNode : selectionChange.selectedPatchFaces)
  {
    patchFaceNodes.insert(patchNode);
  }
  for (auto* patchNode : patchFaceNodes)
  {
    updateAndInvalidateNode(*patchNode);
  }

  // Recursive for groups/entities, O(1) state-texel update for brushes.
  std::unordered_set<mdl::Node*> dirtyParents;
  for (auto* node : selectionChange.deselectedNodes)
  {
    updateStateAfterChangeRecursive(*node, dirtyParents);
  }
  for (auto* node : selectionChange.selectedNodes)
  {
    updateStateAfterChangeRecursive(*node, dirtyParents);
  }
  for (auto* parent : dirtyParents)
  {
    updateAndInvalidateNode(*parent);
  }

  invalidateEntityLinkRenderer();
  invalidateGroupLinkRenderer();
}

void MapRenderer::resourcesWereProcessed(const std::vector<gl::ResourceId>& resourceIds)
{
  const auto& materialManager = m_map.materialManager();
  const auto materials = materialManager.findMaterialsByTextureResourceId(resourceIds);

  m_defaultRenderer->invalidateMaterials(materials);
  m_selectionRenderer->invalidateMaterials(materials);
  m_lockedRenderer->invalidateMaterials(materials);
  m_brushRenderer->invalidateMaterials(materials);
  m_selectedFacesBrushRenderer->invalidateMaterials(materials);
  m_entityDecalRenderer->invalidateMaterials(materials);

  const auto& entityModelManager = m_map.entityModelManager();
  const auto entityModels =
    entityModelManager.findEntityModelsByTextureResourceId(resourceIds);
  m_defaultRenderer->invalidateEntityModels(entityModels);
  m_selectionRenderer->invalidateEntityModels(entityModels);
  m_lockedRenderer->invalidateEntityModels(entityModels);
}

void MapRenderer::materialCollectionsWillChange()
{
  invalidateRenderers(Renderer::All);
}

void MapRenderer::materialCollectionsDidChange()
{
  // the map has loaded the entity models again, which frees their old renderers
  reloadEntityModels();
  invalidateRenderers(Renderer::All);
}

void MapRenderer::entityDefinitionsDidChange()
{
  reloadEntityModels();
  invalidateRenderers(Renderer::All);
  invalidateEntityLinkRenderer();
}

void MapRenderer::modsDidChange()
{
  reloadEntityModels();
  invalidateRenderers(Renderer::All);
  invalidateEntityLinkRenderer();
}

void MapRenderer::editorContextDidChange()
{
  invalidateRenderers(Renderer::All);
  invalidateEntityLinkRenderer();
  invalidateGroupLinkRenderer();
}

void MapRenderer::preferenceDidChange(const std::filesystem::path& path)
{
  if (!kdl::path_has_prefix(path, "Controls"))
  {
    setupRenderers();
  }

  if (path == m_map.gameInfo().gamePathPreference.path)
  {
    reloadEntityModels();
    invalidateRenderers(Renderer::All);
    invalidateEntityLinkRenderer();
    invalidateGroupLinkRenderer();
  }

  if (kdl::path_has_prefix(path, "Map view"))
  {
    invalidateRenderers(Renderer::All);
    invalidateEntityLinkRenderer();
    invalidateGroupLinkRenderer();
  }
}

} // namespace tb::render
