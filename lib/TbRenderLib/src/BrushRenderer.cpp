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

#include "render/BrushRenderer.h"

#include "base/PreferenceManager.h"
#include "gl/ActiveShader.h"
#include "gl/Camera.h"
#include "gl/Material.h"
#include "gl/MaterialRenderFunc.h"
#include "gl/PrimType.h"
#include "gl/Shaders.h"
#include "gl/Texture.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/BrushRendererBrushCache.h"
#include "mdl/EditorContext.h"
#include "mdl/TagAttribute.h"
#include "prefs/Preferences.h"
#include "render/BrushRendererArrays.h"
#include "render/FrustumCuller.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/Renderable.h"

#include "kd/contracts.h"
#include "kd/task_manager.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <vector>

namespace tb::render
{

namespace
{

class FilterWrapper : public BrushRenderer::Filter
{
private:
  const Filter& m_filter;
  bool m_showHiddenBrushes;
  BrushRenderer::NoFilter m_noFilter;

  const Filter& resolve() const { return m_showHiddenBrushes ? m_noFilter : m_filter; }

public:
  FilterWrapper(const Filter& filter, const bool showHiddenBrushes)
    : m_filter{filter}
    , m_showHiddenBrushes{showHiddenBrushes}
  {
  }

  RenderSettings markFaces(const mdl::BrushNode& brush) const override
  {
    return resolve().markFaces(brush);
  }
};

// A material with real per-pixel blending (water, glass: BlendFunc UseFactors) must be
// drawn sorted back to front with its own factors. Everything else that ends up in the
// transparent pass is see-through only by the whole-batch X-ray/tag fade (caulk, clip,
// trigger, visportal), which composites the same at any order, so it can be batched.
bool isRealBlendMaterial(const gl::Material* material)
{
  return material
         && material->effectiveBlendFunc().enable
              == gl::MaterialBlendFunc::Enable::UseFactors;
}

bool shouldRenderEdge(
  const mdl::BrushRendererBrushCache::CachedEdge& edge,
  const BrushRenderer::Filter::EdgeRenderPolicy policy)
{
  using EdgeRenderPolicy = BrushRenderer::Filter::EdgeRenderPolicy;

  switch (policy)
  {
  case EdgeRenderPolicy::RenderAll:
    return true;
  case EdgeRenderPolicy::RenderIfEitherFaceMarked:
    return (edge.face1 && edge.face1->isMarked())
           || (edge.face2 && edge.face2->isMarked());
  case EdgeRenderPolicy::RenderIfBothFacesMarked:
    return (edge.face1 && edge.face1->isMarked())
           && (edge.face2 && edge.face2->isMarked());
  case EdgeRenderPolicy::RenderNone:
    return false;
    switchDefault();
  }
}

size_t countMarkedEdgeIndices(
  const mdl::BrushNode& brushNode, const BrushRenderer::Filter::EdgeRenderPolicy policy)
{
  using EdgeRenderPolicy = BrushRenderer::Filter::EdgeRenderPolicy;

  if (policy == EdgeRenderPolicy::RenderNone)
  {
    return 0;
  }

  size_t indexCount = 0;
  for (const auto& edge : brushNode.brushRendererBrushCache().cachedEdges())
  {
    if (shouldRenderEdge(edge, policy))
    {
      indexCount += 2;
    }
  }
  return indexCount;
}

void getMarkedEdgeIndices(
  const mdl::BrushNode& brushNode,
  const BrushRenderer::Filter::EdgeRenderPolicy policy,
  const GLuint brushVerticesStartIndex,
  GLuint* dest)
{
  using EdgeRenderPolicy = BrushRenderer::Filter::EdgeRenderPolicy;

  if (policy == EdgeRenderPolicy::RenderNone)
  {
    return;
  }

  size_t i = 0;
  for (const auto& edge : brushNode.brushRendererBrushCache().cachedEdges())
  {
    if (shouldRenderEdge(edge, policy))
    {
      dest[i++] =
        static_cast<GLuint>(brushVerticesStartIndex + edge.vertexIndex1RelativeToBrush);
      dest[i++] =
        static_cast<GLuint>(brushVerticesStartIndex + edge.vertexIndex2RelativeToBrush);
    }
  }
}

class RealBlendRenderFunc : public gl::MaterialRenderFunc
{
private:
  gl::ActiveShader& m_shader;
  bool m_applyMaterial;
  Color m_defaultColor;
  int m_minFilter;
  int m_magFilter;

public:
  RealBlendRenderFunc(
    gl::ActiveShader& shader,
    const bool applyMaterial,
    Color defaultColor,
    const int minFilter,
    const int magFilter)
    : m_shader{shader}
    , m_applyMaterial{applyMaterial}
    , m_defaultColor{std::move(defaultColor)}
    , m_minFilter{minFilter}
    , m_magFilter{magFilter}
  {
  }

  void before(gl::Gl& gl, const gl::Material* material) override
  {
    if (const auto* texture = gl::getTexture(material))
    {
      material->activate(gl, m_minFilter, m_magFilter);
      m_shader.set("ApplyMaterial", m_applyMaterial);
      m_shader.set("Color", texture->averageColor());
    }
    else
    {
      m_shader.set("ApplyMaterial", false);
      m_shader.set("Color", m_defaultColor);
    }
  }

  void after(gl::Gl& gl, const gl::Material* material) override
  {
    if (material)
    {
      material->deactivate(gl);
    }
  }
};

struct CellTransparentEntry
{
  std::shared_ptr<BrushVertexArray> vertexArray;
  std::shared_ptr<BrushIndexArray> indexArray;
  TransparentDrawItem item;
};

/**
 * Draws all visible real-blend transparent brush face groups across cells sorted
 * strictly back-to-front by distance to the camera.
 */
class MultiCellRealBlendRenderable : public IndexedRenderable
{
private:
  std::vector<CellTransparentEntry> m_entries;
  Color m_faceColor;
  bool m_grayscale;
  bool m_tint;
  Color m_tintColor;
  float m_alpha;

public:
  MultiCellRealBlendRenderable(
    std::vector<CellTransparentEntry> entries,
    Color faceColor,
    const bool grayscale,
    const bool tint,
    Color tintColor,
    const float alpha)
    : m_entries{std::move(entries)}
    , m_faceColor{std::move(faceColor)}
    , m_grayscale{grayscale}
    , m_tint{tint}
    , m_tintColor{std::move(tintColor)}
    , m_alpha{alpha}
  {
  }

  void prepare(gl::Gl& gl, gl::VboManager& vboManager) override
  {
    for (const auto& entry : m_entries)
    {
      entry.vertexArray->prepare(gl, vboManager);
      entry.indexArray->prepare(gl, vboManager);
    }
  }

  void render(RenderContext& context) override
  {
    if (m_entries.empty())
    {
      return;
    }

    auto& gl = context.gl();
    auto& shaderManager = context.shaderManager();
    auto shader = gl::ActiveShader{gl, shaderManager, gl::Shaders::FaceShader};
    auto& prefs = PreferenceManager::instance();

    const auto applyMaterial = context.showMaterials();
    const auto shadeFaces = context.shadeFaces();
    const auto showFog = context.showFog();

    gl.enable(GL_TEXTURE_2D);
    gl.activeTexture(GL_TEXTURE0);
    shader.set("Brightness", prefs.get(Preferences::Brightness));
    shader.set("RenderGrid", context.showGrid());
    shader.set("GridSize", static_cast<float>(context.gridSize()));
    shader.set("GridAlpha", prefs.get(Preferences::GridAlpha));
    shader.set("ApplyMaterial", applyMaterial);
    shader.set("Material", 0);
    shader.set("ApplyTinting", m_tint);
    if (m_tint)
    {
      shader.set("TintColor", m_tintColor);
    }
    shader.set("GrayScale", m_grayscale);
    shader.set("CameraPosition", context.camera().position());
    shader.set("ShadeFaces", shadeFaces);
    shader.set("ShowFog", showFog);
    shader.set("Alpha", m_alpha);
    shader.set("EnableMasked", false);
    shader.set("AlphaFuncCompare", size_t{0});
    shader.set("AlphaFuncThreshold", 0.5f);
    shader.set("ShowSoftMapBounds", !context.softMapBounds().is_empty());
    shader.set("SoftMapBoundsMin", context.softMapBounds().min);
    shader.set("SoftMapBoundsMax", context.softMapBounds().max);
    shader.set(
      "SoftMapBoundsColor",
      RgbaF{prefs.get(Preferences::SoftMapBoundsColor).to<RgbF>(), 0.1f});

    auto renderFunc = RealBlendRenderFunc{
      shader,
      applyMaterial,
      m_faceColor,
      context.minFilterMode(),
      context.magFilterMode()};

    std::vector<const CellTransparentEntry*> sorted;
    sorted.reserve(m_entries.size());
    for (const auto& entry : m_entries)
    {
      sorted.push_back(&entry);
    }

    const auto& camPos = context.camera().position();
    std::ranges::sort(sorted, [&](const auto* lhs, const auto* rhs) {
      return vm::squared_distance(lhs->item.sortPosition, camPos)
             > vm::squared_distance(rhs->item.sortPosition, camPos);
    });

    gl.depthMask(GL_FALSE);

    BrushVertexArray* currentVertexArray = nullptr;
    for (const auto* entry : sorted)
    {
      if (entry->vertexArray.get() != currentVertexArray)
      {
        if (currentVertexArray != nullptr)
        {
          currentVertexArray->cleanup(gl, shader.program());
        }
        if (!entry->vertexArray->setup(gl, shader.program()))
        {
          currentVertexArray = nullptr;
          continue;
        }
        currentVertexArray = entry->vertexArray.get();
      }

      const auto* material = entry->item.material;
      const auto isRealBlend = isRealBlendMaterial(material);
      gl::setAlphaFuncUniforms(shader, material);
      shader.set("Alpha", isRealBlend ? 1.0f : m_alpha);

      renderFunc.before(gl, material);
      entry->indexArray->setup(gl);
      entry->indexArray->render(
        gl, gl::PrimType::Triangles, entry->item.indexPos, entry->item.indexCount);
      entry->indexArray->cleanup(gl);
      renderFunc.after(gl, material);
    }

    if (currentVertexArray != nullptr)
    {
      currentVertexArray->cleanup(gl, shader.program());
    }

    gl.depthMask(GL_TRUE);
  }
};

} // namespace

BrushRenderer::Cell::Cell(const BrushCellCoord c)
  : coord{c}
  , vertexArray{std::make_shared<BrushVertexArray>()}
  , edgeIndices{std::make_shared<BrushIndexArray>()}
  , transparentFaces{std::make_shared<MaterialToBrushIndicesMap>()}
  , fadeFaces{std::make_shared<MaterialToBrushIndicesMap>()}
  , opaqueFaces{std::make_shared<MaterialToBrushIndicesMap>()}
{
}

size_t triIndicesCountForPolygon(const size_t vertexCount)
{
  contract_pre(vertexCount >= 3);

  const size_t indexCount = 3 * (vertexCount - 2);
  return indexCount;
}

void addTriIndicesForPolygon(
  GLuint* dest, const GLuint baseIndex, const size_t vertexCount)
{
  contract_pre(vertexCount >= 3);

  for (size_t i = 0; i < vertexCount - 2; ++i)
  {
    *(dest++) = baseIndex;
    *(dest++) = baseIndex + static_cast<GLuint>(i + 1);
    *(dest++) = baseIndex + static_cast<GLuint>(i + 2);
  }
}

// Filter

BrushRenderer::Filter::Filter() = default;

BrushRenderer::Filter::~Filter() = default;

BrushRenderer::Filter::RenderSettings BrushRenderer::Filter::renderNothing()
{
  return std::tuple{FaceRenderPolicy::RenderNone, EdgeRenderPolicy::RenderNone};
}

// DefaultFilter

BrushRenderer::DefaultFilter::~DefaultFilter() = default;
BrushRenderer::DefaultFilter::DefaultFilter(const mdl::EditorContext& context)
  : m_context{context}
{
}

bool BrushRenderer::DefaultFilter::visible(const mdl::BrushNode& brushNode) const
{
  return m_context.visible(brushNode);
}

bool BrushRenderer::DefaultFilter::visible(
  const mdl::BrushNode& brushNode, const mdl::BrushFace& face) const
{
  return m_context.visible(brushNode, face);
}

bool BrushRenderer::DefaultFilter::visible(
  const mdl::BrushNode& brushNode, const mdl::BrushEdge& edge) const
{
  const auto& brush = brushNode.brush();
  const auto firstFaceIndex = edge.firstFace()->payload();
  const auto secondFaceIndex = edge.secondFace()->payload();
  contract_assert(firstFaceIndex && secondFaceIndex);

  const auto& firstFace = brush.face(*firstFaceIndex);
  const auto& secondFace = brush.face(*secondFaceIndex);

  return m_context.visible(brushNode, firstFace)
         || m_context.visible(brushNode, secondFace);
}

bool BrushRenderer::DefaultFilter::editable(const mdl::BrushNode& brush) const
{
  return m_context.editable(brush);
}

bool BrushRenderer::DefaultFilter::editable(
  const mdl::BrushNode& brush, const mdl::BrushFace& face) const
{
  return m_context.editable(brush, face);
}

bool BrushRenderer::DefaultFilter::selected(const mdl::BrushNode& brush) const
{
  return brush.selected() || brush.parentSelected();
}

bool BrushRenderer::DefaultFilter::selected(
  const mdl::BrushNode&, const mdl::BrushFace& face) const
{
  return face.selected();
}

bool BrushRenderer::DefaultFilter::selected(
  const mdl::BrushNode& brushNode, const mdl::BrushEdge& edge) const
{
  const auto& brush = brushNode.brush();
  const auto firstFaceIndex = edge.firstFace()->payload();
  const auto secondFaceIndex = edge.secondFace()->payload();
  contract_assert(firstFaceIndex && secondFaceIndex);

  const auto& firstFace = brush.face(*firstFaceIndex);
  const auto& secondFace = brush.face(*secondFaceIndex);

  return selected(brushNode) || selected(brushNode, firstFace)
         || selected(brushNode, secondFace);
}

bool BrushRenderer::DefaultFilter::hasSelectedFaces(const mdl::BrushNode& brush) const
{
  return brush.descendantSelected();
}

// NoFilter

BrushRenderer::Filter::RenderSettings BrushRenderer::NoFilter::markFaces(
  const mdl::BrushNode& brushNode) const
{
  const auto& brush = brushNode.brush();
  for (const auto& face : brush.faces())
  {
    face.setMarked(true);
  }
  return {FaceRenderPolicy::RenderMarked, EdgeRenderPolicy::RenderAll};
}

// BrushRenderer

BrushRenderer::BrushRenderer()
  : m_filter{std::make_unique<NoFilter>()}
{
  clear();
}

void BrushRenderer::setTaskManager(kdl::task_manager* taskManager)
{
  m_taskManager = taskManager;
}

void BrushRenderer::invalidate()
{
  for (auto& [coord, cell] : m_cells)
  {
    for (const auto* brushNode : cell->allBrushes)
    {
      removeBrushFromCellVbo(*cell, *brushNode);
    }
    cell->invalidBrushes = cell->allBrushes;
    cell->bounds.reset();
    cell->boundsDirty = true;
    cell->transparentItems.clear();
    cell->usedMaterials.clear();

    contract_post(cell->brushInfo.empty());
    contract_post(cell->transparentFaces->empty());
    contract_post(cell->fadeFaces->empty());
    contract_post(cell->opaqueFaces->empty());

    if (!cell->invalidBrushes.empty())
    {
      m_dirtyCells.insert(coord);
    }
  }
  m_materialToCells.clear();
}

void BrushRenderer::invalidateMaterials(const std::vector<const gl::Material*>& materials)
{
  const auto materialSet =
    std::unordered_set<const gl::Material*>{materials.begin(), materials.end()};

  std::vector<BrushCellCoord> candidateCells;
  std::unordered_set<BrushCellCoord, BrushCellCoordHash> seenCells;
  for (const auto* mat : materials)
  {
    if (const auto it = m_materialToCells.find(mat); it != m_materialToCells.end())
    {
      for (const auto& coord : it->second)
      {
        if (seenCells.insert(coord).second)
        {
          candidateCells.push_back(coord);
        }
      }
    }
  }

  for (const auto& coord : candidateCells)
  {
    const auto cellIt = m_cells.find(coord);
    if (cellIt == m_cells.end())
    {
      continue;
    }

    // Iterate over a snapshot of pointers because invalidateBrush might migrate a moved
    // brush across cells.
    const auto brushesSnapshot = std::vector<const mdl::BrushNode*>{
      cellIt->second->allBrushes.begin(), cellIt->second->allBrushes.end()};
    for (const auto* brushNode : brushesSnapshot)
    {
      for (const auto& face : brushNode->brush().faces())
      {
        if (materialSet.count(face.material()) > 0)
        {
          brushNode->brushRendererBrushCache().invalidateVertexCache();
          invalidateBrush(*brushNode);
          break;
        }
      }
    }
  }
}

void BrushRenderer::invalidateBrush(const mdl::BrushNode& brushNode)
{
  const auto brushCellIt = m_brushToCell.find(&brushNode);
  if (brushCellIt == m_brushToCell.end())
  {
    return;
  }

  const auto oldCoord = brushCellIt->second;
  const auto newCoord = cellCoordForBounds(brushNode.physicalBounds());

  if (oldCoord != newCoord)
  {
    auto oldCellIt = m_cells.find(oldCoord);
    contract_assert(oldCellIt != m_cells.end());
    auto& oldCell = *oldCellIt->second;
    oldCell.allBrushes.erase(&brushNode);
    if (oldCell.invalidBrushes.erase(&brushNode) == 0u)
    {
      removeBrushFromCellVbo(oldCell, brushNode);
    }
    oldCell.boundsDirty = true;
    m_dirtyCells.insert(oldCoord);
    eraseCellIfEmpty(oldCoord);

    auto& newCell = getOrCreateCell(newCoord);
    newCell.allBrushes.insert(&brushNode);
    newCell.invalidBrushes.insert(&brushNode);
    newCell.boundsDirty = true;
    brushCellIt->second = newCoord;
    m_dirtyCells.insert(newCoord);
    return;
  }

  auto& cell = *m_cells.at(oldCoord);
  if (cell.invalidBrushes.insert(&brushNode).second)
  {
    removeBrushFromCellVbo(cell, brushNode);
    cell.boundsDirty = true;
    m_dirtyCells.insert(oldCoord);
  }
}

bool BrushRenderer::valid() const
{
  return m_dirtyCells.empty();
}

size_t BrushRenderer::cellCount() const
{
  return m_cells.size();
}

size_t BrushRenderer::brushCount() const
{
  return m_brushToCell.size();
}

void BrushRenderer::clear()
{
  m_cells.clear();
  m_brushToCell.clear();
  m_dirtyCells.clear();
  m_materialToCells.clear();
}

void BrushRenderer::setFaceColor(const Color& faceColor)
{
  m_faceColor = faceColor;
}

void BrushRenderer::setShowEdges(const bool showEdges)
{
  m_showEdges = showEdges;
}

void BrushRenderer::setEdgeColor(const Color& edgeColor)
{
  m_edgeColor = edgeColor;
}

void BrushRenderer::setGrayscale(const bool grayscale)
{
  m_grayscale = grayscale;
}

void BrushRenderer::setTint(const bool tint)
{
  m_tint = tint;
}

void BrushRenderer::setTintColor(const Color& tintColor)
{
  m_tintColor = tintColor;
}

void BrushRenderer::setShowOccludedEdges(const bool showOccludedEdges)
{
  m_showOccludedEdges = showOccludedEdges;
}

void BrushRenderer::setOccludedEdgeColor(const Color& occludedEdgeColor)
{
  m_occludedEdgeColor = occludedEdgeColor;
}

void BrushRenderer::setForceTransparent(const bool transparent)
{
  if (transparent != m_forceTransparent)
  {
    m_forceTransparent = transparent;
    invalidate();
  }
}

void BrushRenderer::setTransparencyAlpha(const float transparencyAlpha)
{
  if (transparencyAlpha != m_transparencyAlpha)
  {
    m_transparencyAlpha = transparencyAlpha;
    invalidate();
  }
}

void BrushRenderer::setShowHiddenBrushes(const bool showHiddenBrushes)
{
  if (showHiddenBrushes != m_showHiddenBrushes)
  {
    m_showHiddenBrushes = showHiddenBrushes;
    invalidate();
  }
}

void BrushRenderer::render(RenderContext& renderContext, RenderBatch& renderBatch)
{
  renderOpaque(renderContext, renderBatch);
  renderTransparent(renderContext, renderBatch);
}

void BrushRenderer::renderOpaque(RenderContext& renderContext, RenderBatch& renderBatch)
{
  if (!m_brushToCell.empty())
  {
    if (!valid())
    {
      validate();
    }

    const auto showFaces = renderContext.showFaces();
    const auto showEdges = renderContext.showEdges() || m_showEdges;
    if (!showFaces && !showEdges)
    {
      return;
    }

    const auto culler = FrustumCuller::fromCamera(renderContext.camera());
    for (auto& [coord, cell] : m_cells)
    {
      if (!cell->bounds || !culler.intersects(*cell->bounds))
      {
        continue;
      }

      if (showFaces && !cell->opaqueFaces->empty())
      {
        renderOpaqueFaces(*cell, renderBatch);
      }
      if (showEdges && cell->edgeIndices->hasValidIndices())
      {
        renderEdges(*cell, renderBatch);
      }
    }
  }
}

void BrushRenderer::renderTransparent(
  RenderContext& renderContext, RenderBatch& renderBatch)
{
  if (!m_brushToCell.empty())
  {
    if (!valid())
    {
      validate();
    }
    if (!renderContext.showFaces())
    {
      return;
    }

    const auto culler = FrustumCuller::fromCamera(renderContext.camera());
    std::vector<Cell*> fadeCells;
    std::vector<CellTransparentEntry> realBlendEntries;

    for (auto& [coord, cell] : m_cells)
    {
      if (!cell->bounds || !culler.intersects(*cell->bounds))
      {
        continue;
      }

      if (!cell->fadeFaces->empty())
      {
        fadeCells.push_back(cell.get());
      }
      if (!cell->transparentItems.empty())
      {
        for (const auto& item : cell->transparentItems)
        {
          if (const auto it = cell->transparentFaces->find(item.material);
              it != cell->transparentFaces->end())
          {
            realBlendEntries.push_back(
              CellTransparentEntry{cell->vertexArray, it->second, item});
          }
        }
      }
    }

    // D1: draw see-through fade batches cell by cell from back to front.
    if (!fadeCells.empty())
    {
      const auto& camPos = renderContext.camera().position();
      std::ranges::sort(fadeCells, [&](const Cell* lhs, const Cell* rhs) {
        return vm::squared_distance(lhs->bounds->center(), camPos)
               > vm::squared_distance(rhs->bounds->center(), camPos);
      });
      for (auto* cell : fadeCells)
      {
        renderFadeFaces(*cell, renderBatch);
      }
    }

    if (!realBlendEntries.empty())
    {
      renderBatch.addOneShot(new MultiCellRealBlendRenderable{
        std::move(realBlendEntries),
        m_faceColor,
        m_grayscale,
        m_tint,
        m_tintColor,
        m_transparencyAlpha});
    }
  }
}

void BrushRenderer::renderOpaqueFaces(Cell& cell, RenderBatch& renderBatch)
{
  cell.opaqueFaceRenderer.setGrayscale(m_grayscale);
  cell.opaqueFaceRenderer.setTint(m_tint);
  cell.opaqueFaceRenderer.setTintColor(m_tintColor);
  cell.opaqueFaceRenderer.render(renderBatch);
}

void BrushRenderer::renderFadeFaces(Cell& cell, RenderBatch& renderBatch)
{
  cell.fadeFaceRenderer.setGrayscale(m_grayscale);
  cell.fadeFaceRenderer.setTint(m_tint);
  cell.fadeFaceRenderer.setTintColor(m_tintColor);
  cell.fadeFaceRenderer.setAlpha(m_transparencyAlpha);
  cell.fadeFaceRenderer.setDisableDepthWrite(true);
  cell.fadeFaceRenderer.render(renderBatch);
}

void BrushRenderer::renderEdges(Cell& cell, RenderBatch& renderBatch)
{
  if (m_showOccludedEdges)
  {
    cell.edgeRenderer.renderOnTop(renderBatch, m_occludedEdgeColor);
  }
  cell.edgeRenderer.render(renderBatch, m_edgeColor);
}

void BrushRenderer::validate()
{
  contract_pre(!valid());

  std::vector<Cell*> cellsToValidate;
  cellsToValidate.reserve(m_dirtyCells.size());
  for (const auto& coord : m_dirtyCells)
  {
    if (const auto it = m_cells.find(coord); it != m_cells.end())
    {
      removeCellMaterialLinks(*it->second);
      cellsToValidate.push_back(it->second.get());
    }
  }

  if (cellsToValidate.size() >= 4u && m_taskManager != nullptr)
  {
    std::vector<std::function<int()>> tasks;
    tasks.reserve(cellsToValidate.size());
    for (auto* cell : cellsToValidate)
    {
      tasks.emplace_back([this, cell]() {
        validateCell(*cell);
        return 0;
      });
    }
    m_taskManager->run_tasks_and_wait(std::move(tasks));
  }
  else
  {
    for (auto* cell : cellsToValidate)
    {
      validateCell(*cell);
    }
  }

  for (auto* cell : cellsToValidate)
  {
    rebuildCellRenderers(*cell);
    addCellMaterialLinks(*cell);
    eraseCellIfEmpty(cell->coord);
  }

  m_dirtyCells.clear();
  contract_assert(valid());
}

void BrushRenderer::validateCell(Cell& cell) const
{
  for (const auto* brushNode : cell.invalidBrushes)
  {
    validateBrushInCell(cell, *brushNode);
  }
  cell.invalidBrushes.clear();

  // Refresh cell bounds to cover all rendered geometry in this cell.
  if (cell.boundsDirty)
  {
    if (cell.brushInfo.empty())
    {
      cell.bounds.reset();
    }
    else
    {
      auto it = cell.brushInfo.begin();
      auto acc = vm::bbox3f{it->first->physicalBounds()};
      for (++it; it != cell.brushInfo.end(); ++it)
      {
        acc = vm::merge(acc, vm::bbox3f{it->first->physicalBounds()});
      }
      cell.bounds = acc;
    }
    cell.boundsDirty = false;
  }

  // Rebuild this cell's flat transparent draw items and material set.
  cell.transparentItems.clear();
  cell.usedMaterials.clear();
  for (const auto& [brushNode, info] : cell.brushInfo)
  {
    for (const auto& [mat, block] : info.opaqueFaceIndicesKeys)
    {
      cell.usedMaterials.insert(mat);
    }
    for (const auto& [mat, block] : info.fadeFaceIndicesKeys)
    {
      cell.usedMaterials.insert(mat);
    }
    for (const auto& key : info.transparentFaceIndicesKeys)
    {
      cell.usedMaterials.insert(key.material);
      cell.transparentItems.push_back(TransparentDrawItem{
        key.material, key.block->pos, key.block->size, key.sortPosition});
    }
  }
}

void BrushRenderer::rebuildCellRenderers(Cell& cell)
{
  cell.opaqueFaceRenderer =
    FaceRenderer{cell.vertexArray, cell.opaqueFaces, m_faceColor};
  cell.fadeFaceRenderer = FaceRenderer{cell.vertexArray, cell.fadeFaces, m_faceColor};
  cell.edgeRenderer = IndexedEdgeRenderer{cell.vertexArray, cell.edgeIndices};
}

void BrushRenderer::removeCellMaterialLinks(const Cell& cell)
{
  for (const auto* mat : cell.usedMaterials)
  {
    if (auto it = m_materialToCells.find(mat); it != m_materialToCells.end())
    {
      it->second.erase(cell.coord);
      if (it->second.empty())
      {
        m_materialToCells.erase(it);
      }
    }
  }
}

void BrushRenderer::addCellMaterialLinks(const Cell& cell)
{
  for (const auto* mat : cell.usedMaterials)
  {
    m_materialToCells[mat].insert(cell.coord);
  }
}

BrushRenderer::Cell& BrushRenderer::getOrCreateCell(const BrushCellCoord coord)
{
  auto it = m_cells.find(coord);
  if (it == m_cells.end())
  {
    it = m_cells.emplace(coord, std::make_unique<Cell>(coord)).first;
  }
  return *it->second;
}

void BrushRenderer::eraseCellIfEmpty(const BrushCellCoord& coord)
{
  if (const auto it = m_cells.find(coord); it != m_cells.end())
  {
    if (it->second->allBrushes.empty())
    {
      removeCellMaterialLinks(*it->second);
      m_dirtyCells.erase(coord);
      m_cells.erase(it);
    }
  }
}

bool BrushRenderer::shouldDrawFaceInTransparentPass(
  const mdl::BrushNode& brushNode,
  const mdl::BrushFace& face,
  const gl::Material* material) const
{
  if (isRealBlendMaterial(material))
  {
    return true;
  }

  if (m_transparencyAlpha >= 1.0f)
  {
    return false;
  }

  if (m_forceTransparent)
  {
    return true;
  }
  if (brushNode.hasAttribute(mdl::TagAttributes::Transparency))
  {
    return true;
  }
  if (face.hasAttribute(mdl::TagAttributes::Transparency))
  {
    return true;
  }
  return false;
}

void BrushRenderer::validateBrushInCell(Cell& cell, const mdl::BrushNode& brushNode) const
{
  contract_pre(cell.allBrushes.find(&brushNode) != std::end(cell.allBrushes));
  contract_pre(cell.invalidBrushes.find(&brushNode) != std::end(cell.invalidBrushes));
  contract_pre(cell.brushInfo.find(&brushNode) == std::end(cell.brushInfo));

  const auto wrapper = FilterWrapper{*m_filter, m_showHiddenBrushes};

  const auto settings = wrapper.markFaces(brushNode);
  const auto [facePolicy, edgePolicy] = settings;

  if (
    facePolicy == Filter::FaceRenderPolicy::RenderNone
    && edgePolicy == Filter::EdgeRenderPolicy::RenderNone)
  {
    return;
  }

  BrushInfo& info = cell.brushInfo[&brushNode];

  auto& brushCache = brushNode.brushRendererBrushCache();
  brushCache.validateVertexCache(brushNode);
  const auto& cachedVertices = brushCache.cachedVertices();
  contract_assert(!cachedVertices.empty());

  contract_assert(cell.vertexArray != nullptr);
  auto [vertBlock, dest] =
    cell.vertexArray->getPointerToInsertVerticesAt(cachedVertices.size());
  std::memcpy(dest, cachedVertices.data(), cachedVertices.size() * sizeof(*dest));
  info.vertexHolderKey = vertBlock;

  const auto brushVerticesStartIndex = static_cast<GLuint>(vertBlock->pos);

  // insert edge indices into VBO
  {
    const auto edgeIndexCount = countMarkedEdgeIndices(brushNode, edgePolicy);
    if (edgeIndexCount > 0)
    {
      auto [key, insertDest] =
        cell.edgeIndices->getPointerToInsertElementsAt(edgeIndexCount);
      info.edgeIndicesKey = key;
      getMarkedEdgeIndices(brushNode, edgePolicy, brushVerticesStartIndex, insertDest);
    }
    else
    {
      contract_assert(info.edgeIndicesKey == nullptr);
    }
  }

  // insert face indices
  auto& facesSortedByMaterial = brushCache.cachedFacesSortedByMaterial();
  const auto facesSortedByMaterialCount = facesSortedByMaterial.size();

  size_t nextI;
  for (size_t i = 0; i < facesSortedByMaterialCount; i = nextI)
  {
    const auto* material = facesSortedByMaterial[i].material;
    const auto realBlend = isRealBlendMaterial(material);

    size_t opaqueIndexCount = 0;
    size_t fadeIndexCount = 0;
    size_t sortedIndexCount = 0;

    for (nextI = i + 1; nextI < facesSortedByMaterialCount
                        && facesSortedByMaterial[nextI].material == material;
         ++nextI)
    {
    }

    for (size_t j = i; j < nextI; ++j)
    {
      const auto& cache = facesSortedByMaterial[j];
      if (cache.face->isMarked())
      {
        contract_assert(cache.material == material);
        if (shouldDrawFaceInTransparentPass(brushNode, *cache.face, material))
        {
          if (realBlend)
          {
            sortedIndexCount += triIndicesCountForPolygon(cache.vertexCount);
          }
          else
          {
            fadeIndexCount += triIndicesCountForPolygon(cache.vertexCount);
          }
        }
        else
        {
          opaqueIndexCount += triIndicesCountForPolygon(cache.vertexCount);
        }
      }
    }

    if (sortedIndexCount > 0)
    {
      auto& faceVboMap = *cell.transparentFaces;
      auto& holderPtr = faceVboMap[material];
      if (holderPtr == nullptr)
      {
        holderPtr = std::make_shared<BrushIndexArray>();
      }

      auto [key, insertDest] =
        holderPtr->getPointerToInsertElementsAt(sortedIndexCount);

      auto* currentDest = insertDest;
      auto sortPositionSum = vm::vec3f{};
      auto sortPositionCount = size_t{0};
      for (size_t j = i; j < nextI; ++j)
      {
        const auto& cache = facesSortedByMaterial[j];
        if (
          cache.face->isMarked()
          && shouldDrawFaceInTransparentPass(brushNode, *cache.face, material))
        {
          addTriIndicesForPolygon(
            currentDest,
            static_cast<GLuint>(
              brushVerticesStartIndex + cache.indexOfFirstVertexRelativeToBrush),
            cache.vertexCount);

          currentDest += triIndicesCountForPolygon(cache.vertexCount);

          sortPositionSum = sortPositionSum + vm::vec3f{cache.face->center()};
          ++sortPositionCount;
        }
      }

      contract_assert(currentDest == (insertDest + sortedIndexCount));
      contract_assert(sortPositionCount > 0);

      info.transparentFaceIndicesKeys.emplace_back(
        material, key, sortPositionSum / static_cast<float>(sortPositionCount));
    }

    if (fadeIndexCount > 0)
    {
      auto& faceVboMap = *cell.fadeFaces;
      auto& holderPtr = faceVboMap[material];
      if (holderPtr == nullptr)
      {
        holderPtr = std::make_shared<BrushIndexArray>();
      }

      auto [key, insertDest] = holderPtr->getPointerToInsertElementsAt(fadeIndexCount);
      info.fadeFaceIndicesKeys.emplace_back(material, key);

      auto* currentDest = insertDest;
      for (size_t j = i; j < nextI; ++j)
      {
        const auto& cache = facesSortedByMaterial[j];
        if (
          cache.face->isMarked()
          && shouldDrawFaceInTransparentPass(brushNode, *cache.face, material))
        {
          addTriIndicesForPolygon(
            currentDest,
            static_cast<GLuint>(
              brushVerticesStartIndex + cache.indexOfFirstVertexRelativeToBrush),
            cache.vertexCount);

          currentDest += triIndicesCountForPolygon(cache.vertexCount);
        }
      }

      contract_assert(currentDest == (insertDest + fadeIndexCount));
    }

    if (opaqueIndexCount > 0)
    {
      auto& faceVboMap = *cell.opaqueFaces;
      auto& holderPtr = faceVboMap[material];
      if (holderPtr == nullptr)
      {
        holderPtr = std::make_shared<BrushIndexArray>();
      }

      auto [key, insertDest] = holderPtr->getPointerToInsertElementsAt(opaqueIndexCount);
      info.opaqueFaceIndicesKeys.emplace_back(material, key);

      auto* currentDest = insertDest;
      for (size_t j = i; j < nextI; ++j)
      {
        const auto& cache = facesSortedByMaterial[j];
        if (
          cache.face->isMarked()
          && !shouldDrawFaceInTransparentPass(brushNode, *cache.face, material))
        {
          addTriIndicesForPolygon(
            currentDest,
            static_cast<GLuint>(
              brushVerticesStartIndex + cache.indexOfFirstVertexRelativeToBrush),
            cache.vertexCount);

          currentDest += triIndicesCountForPolygon(cache.vertexCount);
        }
      }

      contract_assert(currentDest == (insertDest + opaqueIndexCount));
    }
  }
}

void BrushRenderer::addBrush(const mdl::BrushNode& brushNode)
{
  if (m_brushToCell.find(&brushNode) != m_brushToCell.end())
  {
    return;
  }

  const auto coord = cellCoordForBounds(brushNode.physicalBounds());
  auto& cell = getOrCreateCell(coord);

  m_brushToCell.emplace(&brushNode, coord);
  assertResult(cell.allBrushes.insert(&brushNode).second);
  assertResult(cell.invalidBrushes.insert(&brushNode).second);
  cell.boundsDirty = true;
  m_dirtyCells.insert(coord);
}

void BrushRenderer::removeBrush(const mdl::BrushNode& brushNode)
{
  const auto mapIt = m_brushToCell.find(&brushNode);
  if (mapIt == m_brushToCell.end())
  {
    return;
  }

  const auto coord = mapIt->second;
  m_brushToCell.erase(mapIt);

  auto& cell = *m_cells.at(coord);
  cell.allBrushes.erase(&brushNode);
  cell.boundsDirty = true;

  if (cell.invalidBrushes.erase(&brushNode) == 0u)
  {
    removeBrushFromCellVbo(cell, brushNode);
    m_dirtyCells.insert(coord);
  }

  eraseCellIfEmpty(coord);
}

void BrushRenderer::removeBrushFromCellVbo(
  Cell& cell, const mdl::BrushNode& brushNode)
{
  auto it = cell.brushInfo.find(&brushNode);
  if (it == std::end(cell.brushInfo))
  {
    return;
  }

  const auto& info = it->second;

  cell.vertexArray->deleteVerticesWithKey(info.vertexHolderKey);
  if (info.edgeIndicesKey != nullptr)
  {
    cell.edgeIndices->zeroElementsWithKey(info.edgeIndicesKey);
  }

  for (const auto& [material, opaqueKey] : info.opaqueFaceIndicesKeys)
  {
    auto faceIndexHolder = cell.opaqueFaces->at(material);
    faceIndexHolder->zeroElementsWithKey(opaqueKey);

    if (!faceIndexHolder->hasValidIndices())
    {
      cell.opaqueFaces->erase(material);
    }
  }
  for (const auto& [material, fadeKey] : info.fadeFaceIndicesKeys)
  {
    auto faceIndexHolder = cell.fadeFaces->at(material);
    faceIndexHolder->zeroElementsWithKey(fadeKey);

    if (!faceIndexHolder->hasValidIndices())
    {
      cell.fadeFaces->erase(material);
    }
  }
  for (const auto& transparentKey : info.transparentFaceIndicesKeys)
  {
    auto faceIndexHolder = cell.transparentFaces->at(transparentKey.material);
    faceIndexHolder->zeroElementsWithKey(transparentKey.block);

    if (!faceIndexHolder->hasValidIndices())
    {
      cell.transparentFaces->erase(transparentKey.material);
    }
  }

  cell.brushInfo.erase(it);
}

} // namespace tb::render
