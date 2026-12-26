/*
 Copyright (C) 2026 Kristian Duske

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

#include "render/StateBrushRenderer.h"

#include "base/PreferenceManager.h"
#include "gl/ActiveShader.h"
#include "gl/Camera.h"
#include "gl/GlInterface.h"
#include "gl/GlUtils.h"
#include "gl/Material.h"
#include "gl/MaterialRenderFunc.h"
#include "gl/PrimType.h"
#include "gl/ShaderManager.h"
#include "gl/Shaders.h"
#include "gl/Texture.h"
#include "gl/VertexType.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/BrushRendererBrushCache.h"
#include "mdl/EditorContext.h"
#include "mdl/TagAttribute.h"
#include "prefs/Preferences.h"
#include "render/BrushRenderer.h"
#include "render/BrushRendererArrays.h"
#include "render/EdgeRenderer.h"
#include "render/FrustumCuller.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/Renderable.h"

#include "kd/contracts.h"
#include "kd/task_manager.h"

#include <algorithm>
#include <cmath>
#include <functional>

namespace tb::render
{
namespace
{

bool isRealBlendMaterial(const gl::Material* material)
{
  return material
         && material->effectiveBlendFunc().enable
              == gl::MaterialBlendFunc::Enable::UseFactors;
}

bool isTranslationMatrix(const vm::mat4x4f& mat)
{
  constexpr float eps = 1e-5f;
  for (size_t c = 0; c < 3; ++c)
  {
    for (size_t r = 0; r < 3; ++r)
    {
      const float expected = (c == r) ? 1.0f : 0.0f;
      if (std::abs(mat[c][r] - expected) > eps)
      {
        return false;
      }
    }
  }
  return true;
}

vm::mat3x3f computeNormalMatrix(const vm::mat4x4d& transform)
{
  auto m3 = vm::mat3x3d{};
  for (size_t c = 0; c < 3; ++c)
  {
    for (size_t r = 0; r < 3; ++r)
    {
      m3[c][r] = transform[c][r];
    }
  }
  const auto inv = vm::invert(m3);
  if (!inv)
  {
    return vm::mat3x3f::identity();
  }
  return vm::mat3x3f{vm::transpose(*inv)};
}

float compute3DEdgeFadeScale(const gl::Camera& camera)
{
  const float scaling =
    camera.perspectiveScalingFactor(camera.position() + camera.direction());
  return (std::isfinite(scaling) && scaling > 1e-6f) ? (1.0f / scaling) : 1.0f;
}

void appendBoxWireframeEdges(
  const vm::bbox3f& box, std::vector<gl::VertexTypes::P3::Vertex>& out)
{
  const auto& mn = box.min;
  const auto& mx = box.max;

  const auto p000 = vm::vec3f{mn.x(), mn.y(), mn.z()};
  const auto p100 = vm::vec3f{mx.x(), mn.y(), mn.z()};
  const auto p110 = vm::vec3f{mx.x(), mx.y(), mn.z()};
  const auto p010 = vm::vec3f{mn.x(), mx.y(), mn.z()};
  const auto p001 = vm::vec3f{mn.x(), mn.y(), mx.z()};
  const auto p101 = vm::vec3f{mx.x(), mn.y(), mx.z()};
  const auto p111 = vm::vec3f{mx.x(), mx.y(), mx.z()};
  const auto p011 = vm::vec3f{mn.x(), mx.y(), mx.z()};

  out.emplace_back(p000);
  out.emplace_back(p100);
  out.emplace_back(p100);
  out.emplace_back(p110);
  out.emplace_back(p110);
  out.emplace_back(p010);
  out.emplace_back(p010);
  out.emplace_back(p000);

  out.emplace_back(p001);
  out.emplace_back(p101);
  out.emplace_back(p101);
  out.emplace_back(p111);
  out.emplace_back(p111);
  out.emplace_back(p011);
  out.emplace_back(p011);
  out.emplace_back(p001);

  out.emplace_back(p000);
  out.emplace_back(p001);
  out.emplace_back(p100);
  out.emplace_back(p101);
  out.emplace_back(p110);
  out.emplace_back(p111);
  out.emplace_back(p010);
  out.emplace_back(p011);
}

class StateFaceRenderFunc : public gl::MaterialRenderFunc
{
private:
  gl::ActiveShader& m_shader;
  bool m_applyMaterial;
  Color m_defaultColor;
  int m_minFilter;
  int m_magFilter;

public:
  StateFaceRenderFunc(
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

struct CellFacePassDraw
{
  std::shared_ptr<StateBrushVertexArray> vertexArray;
  std::shared_ptr<StateBrushRenderer::MaterialToBrushIndicesMap> map;
  int passFilter = 0;
  bool overrideAlpha = false;
  float baseAlpha = 1.0f;
};

struct StateFaceUniformState
{
  Color faceColor;
  Color selectedTintColor;
  Color lockedTintColor;
  Color highlightTintColor;
  bool grayscale = false;
  bool dragActive = false;
  vm::mat4x4f dragMatrix = vm::mat4x4f::identity();
  vm::mat3x3f dragNormalMatrix = vm::mat3x3f::identity();
  bool shiftDragUv = false;
  vm::vec3f dragTranslation{0.0f, 0.0f, 0.0f};
};

void setupCommonBrushFaceUniforms(
  gl::ActiveShader& shader,
  RenderContext& context,
  const BrushStateTexture& stateTexture,
  const StateFaceUniformState& style)
{
  auto& prefs = PreferenceManager::instance();
  shader.set("Brightness", prefs.get(Preferences::Brightness));
  shader.set("RenderGrid", context.showGrid());
  shader.set("GridSize", static_cast<float>(context.gridSize()));
  shader.set("GridAlpha", prefs.get(Preferences::GridAlpha));
  shader.set("ApplyMaterial", context.showMaterials());
  shader.set("Material", 0);
  shader.set("GrayScale", style.grayscale);
  shader.set("CameraPosition", context.camera().position());
  shader.set("ShadeFaces", context.shadeFaces());
  shader.set("ShowFog", context.showFog());

  shader.set("EnableMasked", false);
  shader.set("AlphaFuncCompare", size_t{0});
  shader.set("AlphaFuncThreshold", 0.5f);

  shader.set("ShowSoftMapBounds", !context.softMapBounds().is_empty());
  shader.set("SoftMapBoundsMin", context.softMapBounds().min);
  shader.set("SoftMapBoundsMax", context.softMapBounds().max);
  shader.set(
    "SoftMapBoundsColor",
    RgbaF{prefs.get(Preferences::SoftMapBoundsColor).to<RgbF>(), 0.1f});

  shader.set("StateTexture", 1);
  shader.set("StateTexWidth", static_cast<float>(stateTexture.width()));
  shader.set("StateTexHeight", static_cast<float>(stateTexture.height()));
  shader.set("HideSelection", context.hideSelection());

  shader.set("DragActive", style.dragActive);
  shader.set("DragMatrix", style.dragMatrix);
  shader.set("DragNormalMatrix", style.dragNormalMatrix);
  shader.set("ShiftDragUv", style.shiftDragUv);
  shader.set("DragTranslation", style.dragTranslation);

  shader.set("SelectedTintColor", style.selectedTintColor);
  shader.set("LockedTintColor", style.lockedTintColor);
  shader.set("HighlightTintColor", style.highlightTintColor);
  shader.set("Color", style.faceColor);
}

class StateFaceBatchRenderable : public IndexedRenderable
{
private:
  BrushStateTexture& m_stateTexture;
  std::vector<CellFacePassDraw> m_draws;
  StateFaceUniformState m_style;
  bool m_disableDepthWrite;

public:
  StateFaceBatchRenderable(
    BrushStateTexture& stateTexture,
    std::vector<CellFacePassDraw> draws,
    StateFaceUniformState style,
    const bool disableDepthWrite)
    : m_stateTexture{stateTexture}
    , m_draws{std::move(draws)}
    , m_style{std::move(style)}
    , m_disableDepthWrite{disableDepthWrite}
  {
  }

  void prepare(gl::Gl& gl, gl::VboManager& vboManager) override
  {
    m_stateTexture.prepare(gl, vboManager);
    for (const auto& draw : m_draws)
    {
      draw.vertexArray->prepare(gl, vboManager);
      for (const auto& [material, indexArray] : *draw.map)
      {
        indexArray->prepare(gl, vboManager);
      }
    }
  }

  void render(RenderContext& context) override
  {
    if (m_draws.empty())
    {
      return;
    }

    auto& gl = context.gl();
    auto shader =
      gl::ActiveShader{gl, context.shaderManager(), gl::Shaders::BrushFaceShader};

    gl.enable(GL_TEXTURE_2D);
    gl.activeTexture(GL_TEXTURE0);
    m_stateTexture.bind(gl, GL_TEXTURE1);

    setupCommonBrushFaceUniforms(shader, context, m_stateTexture, m_style);

    auto renderFunc = StateFaceRenderFunc{
      shader,
      context.showMaterials(),
      m_style.faceColor,
      context.minFilterMode(),
      context.magFilterMode()};

    if (m_disableDepthWrite)
    {
      gl.depthMask(GL_FALSE);
    }

    StateBrushVertexArray* currentVertexArray = nullptr;
    for (const auto& draw : m_draws)
    {
      if (draw.map->empty())
      {
        continue;
      }

      if (draw.vertexArray.get() != currentVertexArray)
      {
        if (currentVertexArray != nullptr)
        {
          currentVertexArray->cleanup(gl, shader.program());
        }
        if (!draw.vertexArray->setup(gl, shader.program()))
        {
          currentVertexArray = nullptr;
          continue;
        }
        currentVertexArray = draw.vertexArray.get();
      }

      shader.set("PassFilter", draw.passFilter);
      shader.set("OverrideAlpha", draw.overrideAlpha);
      shader.set("BaseAlpha", draw.baseAlpha);

      for (const auto& [material, indexArray] : *draw.map)
      {
        if (!indexArray->hasValidIndices())
        {
          continue;
        }

        gl::setAlphaFuncUniforms(shader, material);
        renderFunc.before(gl, material);
        indexArray->setup(gl);
        indexArray->render(gl, gl::PrimType::Triangles);
        indexArray->cleanup(gl);
        renderFunc.after(gl, material);
      }
    }

    if (currentVertexArray != nullptr)
    {
      currentVertexArray->cleanup(gl, shader.program());
    }

    if (m_disableDepthWrite)
    {
      gl.depthMask(GL_TRUE);
    }

    m_stateTexture.unbind(gl, GL_TEXTURE1);
  }
};

struct StateRealBlendEntry
{
  std::shared_ptr<StateBrushVertexArray> vertexArray;
  std::shared_ptr<BrushIndexArray> indexArray;
  StateBrushRenderer::StateTransparentDrawItem item;
  vm::vec3f effectiveSortPos;
};

class StateRealBlendRenderable : public IndexedRenderable
{
private:
  BrushStateTexture& m_stateTexture;
  std::vector<StateRealBlendEntry> m_entries;
  StateFaceUniformState m_style;

public:
  StateRealBlendRenderable(
    BrushStateTexture& stateTexture,
    std::vector<StateRealBlendEntry> entries,
    StateFaceUniformState style)
    : m_stateTexture{stateTexture}
    , m_entries{std::move(entries)}
    , m_style{std::move(style)}
  {
  }

  void prepare(gl::Gl& gl, gl::VboManager& vboManager) override
  {
    m_stateTexture.prepare(gl, vboManager);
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
    auto shader =
      gl::ActiveShader{gl, context.shaderManager(), gl::Shaders::BrushFaceShader};

    gl.enable(GL_TEXTURE_2D);
    gl.activeTexture(GL_TEXTURE0);
    m_stateTexture.bind(gl, GL_TEXTURE1);

    setupCommonBrushFaceUniforms(shader, context, m_stateTexture, m_style);
    shader.set("PassFilter", 0);
    shader.set("OverrideAlpha", false);
    shader.set("BaseAlpha", 1.0f);

    auto renderFunc = StateFaceRenderFunc{
      shader,
      context.showMaterials(),
      m_style.faceColor,
      context.minFilterMode(),
      context.magFilterMode()};

    std::vector<const StateRealBlendEntry*> sorted;
    sorted.reserve(m_entries.size());
    for (const auto& entry : m_entries)
    {
      sorted.push_back(&entry);
    }

    const auto& camPos = context.camera().position();
    std::ranges::sort(sorted, [&](const auto* lhs, const auto* rhs) {
      return vm::squared_distance(lhs->effectiveSortPos, camPos)
             > vm::squared_distance(rhs->effectiveSortPos, camPos);
    });

    gl.depthMask(GL_FALSE);

    StateBrushVertexArray* currentVertexArray = nullptr;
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
      gl::setAlphaFuncUniforms(shader, material);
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
    m_stateTexture.unbind(gl, GL_TEXTURE1);
  }
};

struct CellEdgeDraw
{
  std::shared_ptr<StateBrushVertexArray> vertexArray;
  std::shared_ptr<BrushIndexArray> edgeIndices;
};

struct StateEdgeStyle
{
  Color defaultColor;
  Color lockedColor;
  Color selectedColor;
  Color occludedSelectedColor;
  Color highlightColor;
  bool dragActive = false;
  vm::mat4x4f dragMatrix = vm::mat4x4f::identity();
  bool enableEdgeFade = false;
  bool fadeSelectedEdges = false;
  float edgeFadeScale = 1.0f;
};

class StateEdgeBatchRenderable : public IndexedRenderable
{
private:
  BrushStateTexture& m_stateTexture;
  std::vector<CellEdgeDraw> m_cells;
  int m_edgePass;
  bool m_onTop;
  double m_depthOffset;
  StateEdgeStyle m_style;

public:
  StateEdgeBatchRenderable(
    BrushStateTexture& stateTexture,
    std::vector<CellEdgeDraw> cells,
    const int edgePass,
    const bool onTop,
    const double depthOffset,
    StateEdgeStyle style)
    : m_stateTexture{stateTexture}
    , m_cells{std::move(cells)}
    , m_edgePass{edgePass}
    , m_onTop{onTop}
    , m_depthOffset{depthOffset}
    , m_style{std::move(style)}
  {
  }

  void prepare(gl::Gl& gl, gl::VboManager& vboManager) override
  {
    m_stateTexture.prepare(gl, vboManager);
    for (const auto& cell : m_cells)
    {
      cell.vertexArray->prepare(gl, vboManager);
      cell.edgeIndices->prepare(gl, vboManager);
    }
  }

  void render(RenderContext& context) override
  {
    if (m_cells.empty())
    {
      return;
    }

    auto& gl = context.gl();
    auto& prefs = PreferenceManager::instance();

    if (m_depthOffset != 0.0)
    {
      gl::glSetEdgeOffset(gl, m_depthOffset);
    }
    gl.lineWidth(context.dpiScale());
    if (m_onTop)
    {
      gl.disable(GL_DEPTH_TEST);
    }

    {
      auto shader =
        gl::ActiveShader{gl, context.shaderManager(), gl::Shaders::BrushEdgeShader};

      m_stateTexture.bind(gl, GL_TEXTURE1);

      shader.set("StateTexture", 1);
      shader.set("StateTexWidth", static_cast<float>(m_stateTexture.width()));
      shader.set("StateTexHeight", static_cast<float>(m_stateTexture.height()));
      shader.set("EdgePass", m_edgePass);
      shader.set("HideSelection", context.hideSelection());

      shader.set("DefaultEdgeColor", m_style.defaultColor);
      shader.set("LockedEdgeColor", m_style.lockedColor);
      shader.set("SelectedEdgeColor", m_style.selectedColor);
      shader.set("OccludedSelectedEdgeColor", m_style.occludedSelectedColor);
      shader.set("HighlightEdgeColor", m_style.highlightColor);

      shader.set("DragActive", m_style.dragActive);
      shader.set("DragMatrix", m_style.dragMatrix);

      shader.set("EnableEdgeFade", m_style.enableEdgeFade);
      shader.set("FadeSelectedEdges", m_style.fadeSelectedEdges);
      shader.set("CameraPosition", context.camera().position());
      shader.set("CameraDirection", context.camera().direction());
      shader.set("EdgeFadeScale", m_style.edgeFadeScale);

      shader.set("ShowSoftMapBounds", !context.softMapBounds().is_empty());
      shader.set("SoftMapBoundsMin", context.softMapBounds().min);
      shader.set("SoftMapBoundsMax", context.softMapBounds().max);
      shader.set(
        "SoftMapBoundsColor",
        RgbaF{prefs.get(Preferences::SoftMapBoundsColor).to<RgbF>(), 0.33f});

      for (const auto& cell : m_cells)
      {
        if (!cell.edgeIndices->hasValidIndices())
        {
          continue;
        }
        if (cell.vertexArray->setup(gl, shader.program()))
        {
          cell.edgeIndices->setup(gl);
          cell.edgeIndices->render(gl, gl::PrimType::Lines);
          cell.edgeIndices->cleanup(gl);
          cell.vertexArray->cleanup(gl, shader.program());
        }
      }

      m_stateTexture.unbind(gl, GL_TEXTURE1);
    }

    if (m_onTop)
    {
      gl.enable(GL_DEPTH_TEST);
    }
    if (m_depthOffset != 0.0)
    {
      gl::glResetEdgeOffset(gl);
    }
  }
};

} // namespace

StateBrushRenderer::Cell::Cell(const BrushCellCoord c)
  : coord{c}
  , vertexArray{std::make_shared<StateBrushVertexArray>()}
  , edgeIndices{std::make_shared<BrushIndexArray>()}
  , transparentFaces{std::make_shared<MaterialToBrushIndicesMap>()}
  , fadeFaces{std::make_shared<MaterialToBrushIndicesMap>()}
  , opaqueFaces{std::make_shared<MaterialToBrushIndicesMap>()}
{
}

StateBrushRenderer::StateBrushRenderer(
  const mdl::EditorContext& editorContext, kdl::task_manager* taskManager)
  : m_editorContext{editorContext}
  , m_taskManager{taskManager}
{
}

StateBrushRenderer::~StateBrushRenderer() = default;

void StateBrushRenderer::setTaskManager(kdl::task_manager* taskManager)
{
  m_taskManager = taskManager;
}

BrushStateTexture::Texel StateBrushRenderer::computeBrushTexel(
  const mdl::BrushNode& brushNode, const BrushRecord& record) const
{
  const bool visible =
    !record.overlayHidden && (m_showHiddenBrushes || m_editorContext.visible(brushNode));

  uint8_t stateClass = BrushStateTexture::StateHidden;
  if (visible)
  {
    if (brushNode.locked())
    {
      stateClass = BrushStateTexture::StateLocked;
    }
    else if (brushNode.selected() || brushNode.parentSelected())
    {
      stateClass = BrushStateTexture::StateSelected;
    }
    else if (record.highlighted)
    {
      stateClass = BrushStateTexture::StateHighlighted;
    }
    else
    {
      stateClass = BrushStateTexture::StateDefault;
    }
  }

  const bool renderFaces = visible && (m_showHiddenBrushes || m_editorContext.editable(brushNode) || brushNode.locked());
  return BrushStateTexture::Texel{
    stateClass,
    static_cast<uint8_t>(renderFaces ? 255 : 0),
    encodeBrushEdgeScale(record.edgeScaleWorld),
    255};
}

void StateBrushRenderer::applyCellCountDelta(
  Cell& cell,
  const BrushStateTexture::Texel& oldTexel,
  const BrushStateTexture::Texel& newTexel,
  size_t& totalSelected,
  size_t& totalHighlighted)
{
  if (oldTexel.stateClass == newTexel.stateClass)
  {
    return;
  }

  auto dec = [&](const uint8_t cls) {
    switch (cls)
    {
    case BrushStateTexture::StateHidden:
      break;
    case BrushStateTexture::StateDefault:
      contract_assert(cell.visibleBrushCount > 0 && cell.defaultBrushCount > 0);
      --cell.visibleBrushCount;
      --cell.defaultBrushCount;
      break;
    case BrushStateTexture::StateLocked:
      contract_assert(cell.visibleBrushCount > 0 && cell.lockedBrushCount > 0);
      --cell.visibleBrushCount;
      --cell.lockedBrushCount;
      break;
    case BrushStateTexture::StateSelected:
      contract_assert(
        cell.visibleBrushCount > 0 && cell.selectedBrushCount > 0 && totalSelected > 0);
      --cell.visibleBrushCount;
      --cell.selectedBrushCount;
      --totalSelected;
      break;
    case BrushStateTexture::StateHighlighted:
      contract_assert(
        cell.visibleBrushCount > 0 && cell.highlightedBrushCount > 0
        && totalHighlighted > 0);
      --cell.visibleBrushCount;
      --cell.highlightedBrushCount;
      --totalHighlighted;
      break;
    default:
      break;
    }
  };

  auto inc = [&](const uint8_t cls) {
    switch (cls)
    {
    case BrushStateTexture::StateHidden:
      break;
    case BrushStateTexture::StateDefault:
      ++cell.visibleBrushCount;
      ++cell.defaultBrushCount;
      break;
    case BrushStateTexture::StateLocked:
      ++cell.visibleBrushCount;
      ++cell.lockedBrushCount;
      break;
    case BrushStateTexture::StateSelected:
      ++cell.visibleBrushCount;
      ++cell.selectedBrushCount;
      ++totalSelected;
      break;
    case BrushStateTexture::StateHighlighted:
      ++cell.visibleBrushCount;
      ++cell.highlightedBrushCount;
      ++totalHighlighted;
      break;
    default:
      break;
    }
  };

  dec(oldTexel.stateClass);
  inc(newTexel.stateClass);
}

void StateBrushRenderer::refreshCellMaxEdgeScale(Cell& cell) const
{
  float maxScale = 1.0f;
  for (const auto* brushNode : cell.allBrushes)
  {
    if (const auto it = m_brushRecords.find(brushNode); it != m_brushRecords.end())
    {
      maxScale = std::max(maxScale, it->second.edgeScaleWorld);
    }
  }
  cell.maxBrushEdgeScale = maxScale;
  cell.edgeScaleDirty = false;
}

void StateBrushRenderer::reserve(const size_t brushCount)
{
  m_brushRecords.reserve(m_brushRecords.size() + brushCount);
}

void StateBrushRenderer::addBrush(const mdl::BrushNode& brushNode)
{
  if (m_brushRecords.find(&brushNode) != m_brushRecords.end())
  {
    return;
  }

  const auto coord = cellCoordForBounds(brushNode.physicalBounds());
  auto& cell = getOrCreateCell(coord);

  BrushRecord record;
  record.coord = coord;
  record.slot = m_stateTexture.allocateSlot();
  record.edgeScaleWorld = computeBrushEdgeScale(brushNode.physicalBounds());
  record.overlayHidden = m_overlayHiddenBrushes.contains(&brushNode);
  record.highlighted = m_highlightedBrushes.contains(&brushNode);
  record.texel = computeBrushTexel(brushNode, record);

  m_stateTexture.setSlot(record.slot, record.texel);
  applyCellCountDelta(
    cell,
    BrushStateTexture::Texel{},
    record.texel,
    m_totalSelectedBrushes,
    m_totalHighlightedBrushes);

  cell.maxBrushEdgeScale = std::max(cell.maxBrushEdgeScale, record.edgeScaleWorld);
  cell.allBrushes.insert(&brushNode);
  cell.invalidBrushes.insert(&brushNode);
  cell.boundsDirty = true;

  m_brushRecords.emplace(&brushNode, record);
  m_dirtyCells.insert(coord);
}

void StateBrushRenderer::removeBrush(const mdl::BrushNode& brushNode)
{
  const auto it = m_brushRecords.find(&brushNode);
  if (it == m_brushRecords.end())
  {
    return;
  }

  const auto coord = it->second.coord;
  auto& cell = *m_cells.at(coord);

  applyCellCountDelta(
    cell,
    it->second.texel,
    BrushStateTexture::Texel{},
    m_totalSelectedBrushes,
    m_totalHighlightedBrushes);
  m_stateTexture.freeSlot(it->second.slot);
  m_overlayHiddenBrushes.erase(&brushNode);
  m_highlightedBrushes.erase(&brushNode);
  m_brushRecords.erase(it);

  cell.allBrushes.erase(&brushNode);
  cell.boundsDirty = true;
  cell.edgeScaleDirty = true;

  if (cell.invalidBrushes.erase(&brushNode) == 0u)
  {
    removeBrushFromCellVbo(cell, brushNode);
    m_dirtyCells.insert(coord);
  }

  eraseCellIfEmpty(coord);
}

void StateBrushRenderer::invalidateBrush(const mdl::BrushNode& brushNode)
{
  const auto it = m_brushRecords.find(&brushNode);
  if (it == m_brushRecords.end())
  {
    return;
  }

  auto& record = it->second;
  const auto oldCoord = record.coord;
  const auto newCoord = cellCoordForBounds(brushNode.physicalBounds());

  record.edgeScaleWorld = computeBrushEdgeScale(brushNode.physicalBounds());
  const auto newTexel = computeBrushTexel(brushNode, record);

  if (oldCoord != newCoord)
  {
    auto& oldCell = *m_cells.at(oldCoord);
    applyCellCountDelta(
      oldCell,
      record.texel,
      BrushStateTexture::Texel{},
      m_totalSelectedBrushes,
      m_totalHighlightedBrushes);
    oldCell.allBrushes.erase(&brushNode);
    oldCell.boundsDirty = true;
    oldCell.edgeScaleDirty = true;
    if (oldCell.invalidBrushes.erase(&brushNode) == 0u)
    {
      removeBrushFromCellVbo(oldCell, brushNode);
      m_dirtyCells.insert(oldCoord);
    }
    eraseCellIfEmpty(oldCoord);

    auto& newCell = getOrCreateCell(newCoord);
    record.coord = newCoord;
    record.texel = newTexel;
    m_stateTexture.setSlot(record.slot, newTexel);
    applyCellCountDelta(
      newCell,
      BrushStateTexture::Texel{},
      newTexel,
      m_totalSelectedBrushes,
      m_totalHighlightedBrushes);
    newCell.allBrushes.insert(&brushNode);
    newCell.invalidBrushes.insert(&brushNode);
    newCell.boundsDirty = true;
    newCell.edgeScaleDirty = true;
    m_dirtyCells.insert(newCoord);
    return;
  }

  auto& cell = *m_cells.at(oldCoord);
  applyCellCountDelta(
    cell,
    record.texel,
    newTexel,
    m_totalSelectedBrushes,
    m_totalHighlightedBrushes);
  record.texel = newTexel;
  m_stateTexture.setSlot(record.slot, newTexel);
  cell.edgeScaleDirty = true;

  if (cell.invalidBrushes.insert(&brushNode).second)
  {
    removeBrushFromCellVbo(cell, brushNode);
    cell.boundsDirty = true;
    m_dirtyCells.insert(oldCoord);
  }
}

void StateBrushRenderer::invalidate()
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
    cell->edgeScaleDirty = true;
    cell->transparentItems.clear();
    cell->usedMaterials.clear();

    if (!cell->invalidBrushes.empty())
    {
      m_dirtyCells.insert(coord);
    }
  }
  m_materialToCells.clear();

  for (auto& [brushNode, record] : m_brushRecords)
  {
    auto& cell = *m_cells.at(record.coord);
    const auto newTexel = computeBrushTexel(*brushNode, record);
    applyCellCountDelta(
      cell,
      record.texel,
      newTexel,
      m_totalSelectedBrushes,
      m_totalHighlightedBrushes);
    record.texel = newTexel;
    m_stateTexture.setSlot(record.slot, newTexel);
  }
}

void StateBrushRenderer::invalidateMaterials(
  const std::vector<const gl::Material*>& materials)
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

void StateBrushRenderer::clear()
{
  m_cells.clear();
  m_brushRecords.clear();
  m_dirtyCells.clear();
  m_materialToCells.clear();
  m_overlayHiddenBrushes.clear();
  m_highlightedBrushes.clear();
  m_stateTexture.clear();
  m_totalSelectedBrushes = 0;
  m_totalHighlightedBrushes = 0;
}

bool StateBrushRenderer::valid() const
{
  return m_dirtyCells.empty();
}

void StateBrushRenderer::validate()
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

  m_vboValidationCount += cellsToValidate.size();

  for (auto* cell : cellsToValidate)
  {
    if (cell->edgeScaleDirty)
    {
      refreshCellMaxEdgeScale(*cell);
    }
    addCellMaterialLinks(*cell);
    eraseCellIfEmpty(cell->coord);
  }

  m_dirtyCells.clear();
  contract_assert(valid());
}

void StateBrushRenderer::updateBrushState(const mdl::BrushNode& brushNode)
{
  const auto it = m_brushRecords.find(&brushNode);
  if (it == m_brushRecords.end())
  {
    return;
  }

  auto& record = it->second;
  auto& cell = *m_cells.at(record.coord);

  const auto newTexel = computeBrushTexel(brushNode, record);
  if (newTexel == record.texel)
  {
    return;
  }

  applyCellCountDelta(
    cell,
    record.texel,
    newTexel,
    m_totalSelectedBrushes,
    m_totalHighlightedBrushes);
  record.texel = newTexel;
  m_stateTexture.setSlot(record.slot, newTexel);
}

void StateBrushRenderer::setBrushExcludeSelectedFaces(
  const mdl::BrushNode& brushNode, const bool exclude)
{
  const auto it = m_brushRecords.find(&brushNode);
  if (it == m_brushRecords.end())
  {
    return;
  }

  if (it->second.excludeSelectedFaces != exclude)
  {
    it->second.excludeSelectedFaces = exclude;
    invalidateBrush(brushNode);
  }
}

void StateBrushRenderer::setBrushOverlayHidden(
  const mdl::BrushNode& brushNode, const bool hidden)
{
  if (hidden)
  {
    m_overlayHiddenBrushes.insert(&brushNode);
  }
  else
  {
    m_overlayHiddenBrushes.erase(&brushNode);
  }

  if (const auto it = m_brushRecords.find(&brushNode); it != m_brushRecords.end())
  {
    if (it->second.overlayHidden != hidden)
    {
      it->second.overlayHidden = hidden;
      updateBrushState(brushNode);
    }
  }
}

void StateBrushRenderer::clearBrushOverlayHidden()
{
  if (m_overlayHiddenBrushes.empty())
  {
    return;
  }

  const auto copy = std::vector<const mdl::BrushNode*>{
    m_overlayHiddenBrushes.begin(), m_overlayHiddenBrushes.end()};
  m_overlayHiddenBrushes.clear();
  for (const auto* brushNode : copy)
  {
    if (const auto it = m_brushRecords.find(brushNode); it != m_brushRecords.end())
    {
      it->second.overlayHidden = false;
      updateBrushState(*brushNode);
    }
  }
}

void StateBrushRenderer::setBrushHighlighted(
  const mdl::BrushNode& brushNode, const bool highlighted)
{
  if (highlighted)
  {
    m_highlightedBrushes.insert(&brushNode);
  }
  else
  {
    m_highlightedBrushes.erase(&brushNode);
  }

  if (const auto it = m_brushRecords.find(&brushNode); it != m_brushRecords.end())
  {
    if (it->second.highlighted != highlighted)
    {
      it->second.highlighted = highlighted;
      updateBrushState(brushNode);
    }
  }
}

void StateBrushRenderer::clearBrushHighlights()
{
  if (m_highlightedBrushes.empty())
  {
    return;
  }

  const auto copy = std::vector<const mdl::BrushNode*>{
    m_highlightedBrushes.begin(), m_highlightedBrushes.end()};
  m_highlightedBrushes.clear();
  for (const auto* brushNode : copy)
  {
    if (const auto it = m_brushRecords.find(brushNode); it != m_brushRecords.end())
    {
      it->second.highlighted = false;
      updateBrushState(*brushNode);
    }
  }
}

void StateBrushRenderer::setFaceColor(const Color& faceColor)
{
  m_faceColor = faceColor;
}

void StateBrushRenderer::setDefaultEdgeColor(const Color& edgeColor)
{
  m_defaultEdgeColor = edgeColor;
}

void StateBrushRenderer::setLockedEdgeColor(const Color& edgeColor)
{
  m_lockedEdgeColor = edgeColor;
}

void StateBrushRenderer::setSelectedEdgeColor(const Color& edgeColor)
{
  m_selectedEdgeColor = edgeColor;
}

void StateBrushRenderer::setOccludedSelectedEdgeColor(const Color& occludedEdgeColor)
{
  m_occludedSelectedEdgeColor = occludedEdgeColor;
}

void StateBrushRenderer::setHighlightEdgeColor(const Color& highlightEdgeColor)
{
  m_highlightEdgeColor = highlightEdgeColor;
}

void StateBrushRenderer::setSelectedFaceTintColor(const Color& tintColor)
{
  m_selectedFaceTintColor = tintColor;
}

void StateBrushRenderer::setLockedFaceTintColor(const Color& tintColor)
{
  m_lockedFaceTintColor = tintColor;
}

void StateBrushRenderer::setHighlightFaceTintColor(const Color& tintColor)
{
  m_highlightFaceTintColor = tintColor;
}

void StateBrushRenderer::setGrayscale(const bool grayscale)
{
  m_grayscale = grayscale;
}

void StateBrushRenderer::setTransparencyAlpha(const float transparencyAlpha)
{
  const bool wasFade = m_transparencyAlpha < 1.0f;
  const bool nowFade = transparencyAlpha < 1.0f;
  m_transparencyAlpha = transparencyAlpha;
  if (wasFade != nowFade)
  {
    invalidate();
  }
}

void StateBrushRenderer::setShowHiddenBrushes(const bool showHiddenBrushes)
{
  if (showHiddenBrushes != m_showHiddenBrushes)
  {
    m_showHiddenBrushes = showHiddenBrushes;
    invalidate();
  }
}

void StateBrushRenderer::setDragPreview(
  const std::optional<vm::mat4x4d>& transform, const bool alignmentLock)
{
  if (!transform)
  {
    m_dragActive = false;
    m_dragMatrix = vm::mat4x4f::identity();
    m_dragNormalMatrix = vm::mat3x3f::identity();
    m_shiftDragUv = false;
    m_dragTranslation = vm::vec3f{0.0f, 0.0f, 0.0f};
    return;
  }

  m_dragActive = true;
  m_dragMatrix = vm::mat4x4f{*transform};
  m_dragNormalMatrix = computeNormalMatrix(*transform);
  m_dragTranslation = vm::vec3f{
    static_cast<float>((*transform)[3][0]),
    static_cast<float>((*transform)[3][1]),
    static_cast<float>((*transform)[3][2])};
  m_shiftDragUv =
    !alignmentLock && isTranslationMatrix(m_dragMatrix)
    && vm::squared_length(m_dragTranslation) > 1e-10f;
}

void StateBrushRenderer::renderOpaqueAndStaticEdges(
  RenderContext& renderContext, RenderBatch& renderBatch)
{
  if (m_brushRecords.empty())
  {
    return;
  }

  if (!valid())
  {
    validate();
  }

  const auto culler = FrustumCuller::fromCamera(renderContext.camera());
  const auto hideSelection = renderContext.hideSelection();

  std::vector<CellFacePassDraw> opaqueDraws;
  std::vector<CellFacePassDraw> selectedFadeOpaqueDraws;
  std::vector<CellEdgeDraw> static3DEdgeCells;
  std::vector<CellEdgeDraw> static2DEdgeCells;
  std::vector<gl::VertexTypes::P3::Vertex> static2DDefaultOutlines;
  std::vector<gl::VertexTypes::P3::Vertex> static2DLockedOutlines;

  const auto litComposite = renderContext.litCompositeMode();
  const auto showFaces = !litComposite && renderContext.showFaces();
  const auto showEdges = !litComposite && renderContext.showEdges();
  const auto render3D = renderContext.render3D();
  const auto edgeFadeScale = render3D ? compute3DEdgeFadeScale(renderContext.camera()) : 1.0f;
  const auto camZoom = renderContext.camera().zoom();
  const auto& camPos = renderContext.camera().position();
  const auto& camDir = renderContext.camera().direction();

  for (auto& [coord, cell] : m_cells)
  {
    if (cell->visibleBrushCount == 0 || !cell->bounds)
    {
      continue;
    }

    if (cell->edgeScaleDirty)
    {
      refreshCellMaxEdgeScale(*cell);
    }

    const bool staticVisible = culler.intersects(*cell->bounds);
    bool draggedVisible = false;
    if (m_dragActive && !hideSelection && cell->selectedBrushCount > 0)
    {
      draggedVisible =
        culler.intersects(FrustumCuller::transformBounds(*cell->bounds, m_dragMatrix));
    }

    if (!staticVisible && !draggedVisible)
    {
      continue;
    }

    const bool hasStaticVisibleBrushes =
      (cell->defaultBrushCount + cell->lockedBrushCount) > 0;
    const bool hasActiveSelectionInCell =
      (!hideSelection && cell->selectedBrushCount > 0) || cell->highlightedBrushCount > 0;
    if (!staticVisible && !hasActiveSelectionInCell)
    {
      continue;
    }

    if (showFaces)
    {
      if (!cell->opaqueFaces->empty())
      {
        const int passFilter = staticVisible ? 0 : 1;
        opaqueDraws.push_back(CellFacePassDraw{
          cell->vertexArray, cell->opaqueFaces, passFilter, false, 1.0f});
      }

      if (hasActiveSelectionInCell && !cell->fadeFaces->empty())
      {
        selectedFadeOpaqueDraws.push_back(CellFacePassDraw{
          cell->vertexArray, cell->fadeFaces, 1, true, 1.0f});
      }
    }

    if (showEdges && staticVisible && hasStaticVisibleBrushes)
    {
      if (render3D)
      {
        if (cell->edgeIndices->hasValidIndices())
        {
          const float minDist =
            FrustumCuller::minPerpDistanceToBounds(*cell->bounds, camPos, camDir);
          if (cell->maxBrushEdgeScale * (edgeFadeScale / minDist) >= 1.5f)
          {
            static3DEdgeCells.push_back(CellEdgeDraw{cell->vertexArray, cell->edgeIndices});
          }
        }
      }
      else
      {
        // D3: zoomed-out 2D cells whose brushes are under 2 px draw their cell outline.
        if (cell->maxBrushEdgeScale * camZoom >= 2.0f)
        {
          if (cell->edgeIndices->hasValidIndices())
          {
            static2DEdgeCells.push_back(
              CellEdgeDraw{cell->vertexArray, cell->edgeIndices});
          }
        }
        else
        {
          if (cell->defaultBrushCount > 0)
          {
            appendBoxWireframeEdges(*cell->bounds, static2DDefaultOutlines);
          }
          else
          {
            appendBoxWireframeEdges(*cell->bounds, static2DLockedOutlines);
          }
        }
      }
    }
  }

  if (!opaqueDraws.empty() || !selectedFadeOpaqueDraws.empty())
  {
    std::vector<CellFacePassDraw> allDraws;
    allDraws.reserve(opaqueDraws.size() + selectedFadeOpaqueDraws.size());
    allDraws.insert(allDraws.end(), opaqueDraws.begin(), opaqueDraws.end());
    allDraws.insert(
      allDraws.end(), selectedFadeOpaqueDraws.begin(), selectedFadeOpaqueDraws.end());

    const auto style = StateFaceUniformState{
      m_faceColor,
      m_selectedFaceTintColor,
      m_lockedFaceTintColor,
      m_highlightFaceTintColor,
      m_grayscale,
      m_dragActive,
      m_dragMatrix,
      m_dragNormalMatrix,
      m_shiftDragUv,
      m_dragTranslation};

    renderBatch.addOneShot(
      new StateFaceBatchRenderable{m_stateTexture, std::move(allDraws), style, false});
  }

  if (!static3DEdgeCells.empty() || !static2DEdgeCells.empty())
  {
    const auto style = StateEdgeStyle{
      m_defaultEdgeColor,
      m_lockedEdgeColor,
      m_selectedEdgeColor,
      m_occludedSelectedEdgeColor,
      m_highlightEdgeColor,
      m_dragActive,
      m_dragMatrix,
      render3D,
      false,
      edgeFadeScale};

    auto& cells = render3D ? static3DEdgeCells : static2DEdgeCells;
    renderBatch.addOneShot(new StateEdgeBatchRenderable{
      m_stateTexture, std::move(cells), 0, false, 0.0, style});
  }

  if (!static2DDefaultOutlines.empty())
  {
    auto edgeRenderer = DirectEdgeRenderer{
      gl::VertexArray::move(std::move(static2DDefaultOutlines)), gl::PrimType::Lines};
    edgeRenderer.render(renderBatch, m_defaultEdgeColor);
  }
  if (!static2DLockedOutlines.empty())
  {
    auto edgeRenderer = DirectEdgeRenderer{
      gl::VertexArray::move(std::move(static2DLockedOutlines)), gl::PrimType::Lines};
    edgeRenderer.render(renderBatch, m_lockedEdgeColor);
  }
}

void StateBrushRenderer::renderSelectedEdges(
  RenderContext& renderContext, RenderBatch& renderBatch)
{
  if (m_brushRecords.empty())
  {
    return;
  }

  const auto hideSelection = renderContext.hideSelection();
  const bool hasAnyActive =
    (!hideSelection && m_totalSelectedBrushes > 0) || m_totalHighlightedBrushes > 0;
  if (!hasAnyActive)
  {
    return;
  }

  if (!valid())
  {
    validate();
  }

  const auto threshold =
    static_cast<size_t>(std::max(0, pref(Preferences::EdgeFadeSelectedThreshold)));
  const bool fadeSelected = m_totalSelectedBrushes > threshold;

  const auto culler = FrustumCuller::fromCamera(renderContext.camera());
  const auto render3D = renderContext.render3D();
  const auto edgeFadeScale =
    render3D ? compute3DEdgeFadeScale(renderContext.camera()) : 1.0f;
  const auto camZoom = renderContext.camera().zoom();
  const auto& camPos = renderContext.camera().position();
  const auto& camDir = renderContext.camera().direction();

  std::vector<CellEdgeDraw> selectedEdgeCells;
  std::vector<gl::VertexTypes::P3::Vertex> selected2DOutlines;
  std::vector<gl::VertexTypes::P3::Vertex> highlight2DOutlines;

  for (auto& [coord, cell] : m_cells)
  {
    const bool hasSelected = !hideSelection && cell->selectedBrushCount > 0;
    const bool hasHighlight = cell->highlightedBrushCount > 0;
    if ((!hasSelected && !hasHighlight) || !cell->bounds)
    {
      continue;
    }

    if (cell->edgeScaleDirty)
    {
      refreshCellMaxEdgeScale(*cell);
    }

    const bool staticVisible = hasHighlight && culler.intersects(*cell->bounds);
    const auto draggedBox = (m_dragActive && hasSelected)
                              ? FrustumCuller::transformBounds(*cell->bounds, m_dragMatrix)
                              : *cell->bounds;
    const bool selectedVisible = hasSelected && culler.intersects(draggedBox);

    if (!staticVisible && !selectedVisible)
    {
      continue;
    }

    if (render3D)
    {
      if (!cell->edgeIndices->hasValidIndices())
      {
        continue;
      }
      if (fadeSelected && !hasHighlight)
      {
        const float minDist =
          FrustumCuller::minPerpDistanceToBounds(draggedBox, camPos, camDir);
        if (cell->maxBrushEdgeScale * (edgeFadeScale / minDist) < 1.5f)
        {
          continue;
        }
      }
      selectedEdgeCells.push_back(CellEdgeDraw{cell->vertexArray, cell->edgeIndices});
    }
    else
    {
      if (!fadeSelected || cell->maxBrushEdgeScale * camZoom >= 2.0f)
      {
        if (cell->edgeIndices->hasValidIndices())
        {
          selectedEdgeCells.push_back(CellEdgeDraw{cell->vertexArray, cell->edgeIndices});
        }
      }
      else
      {
        if (hasSelected)
        {
          appendBoxWireframeEdges(draggedBox, selected2DOutlines);
        }
        else if (hasHighlight)
        {
          appendBoxWireframeEdges(*cell->bounds, highlight2DOutlines);
        }
      }
    }
  }

  if (!selectedEdgeCells.empty())
  {
    const auto style = StateEdgeStyle{
      m_defaultEdgeColor,
      m_lockedEdgeColor,
      m_selectedEdgeColor,
      m_occludedSelectedEdgeColor,
      m_highlightEdgeColor,
      m_dragActive,
      m_dragMatrix,
      render3D,
      fadeSelected,
      edgeFadeScale};

    // Occluded on-top edges first (unless suppressed in 3D, e.g. Sculpt/Paint),
    // then depth-tested selected edges over them.
    if (!render3D || !renderContext.hideOccludedSelection())
    {
      renderBatch.addOneShot(new StateEdgeBatchRenderable{
        m_stateTexture, selectedEdgeCells, 2, true, 0.2, style});
    }
    renderBatch.addOneShot(new StateEdgeBatchRenderable{
      m_stateTexture, std::move(selectedEdgeCells), 1, false, 0.0, style});
  }

  if (!selected2DOutlines.empty())
  {
    auto edgeRenderer = DirectEdgeRenderer{
      gl::VertexArray::move(std::move(selected2DOutlines)), gl::PrimType::Lines};
    edgeRenderer.renderOnTop(renderBatch, m_occludedSelectedEdgeColor);
    edgeRenderer.render(renderBatch, m_selectedEdgeColor);
  }
  if (!highlight2DOutlines.empty())
  {
    auto edgeRenderer = DirectEdgeRenderer{
      gl::VertexArray::move(std::move(highlight2DOutlines)), gl::PrimType::Lines};
    edgeRenderer.renderOnTop(renderBatch, m_occludedSelectedEdgeColor);
    edgeRenderer.render(renderBatch, m_highlightEdgeColor);
  }
}

void StateBrushRenderer::renderTransparent(
  RenderContext& renderContext, RenderBatch& renderBatch)
{
  if (
    m_brushRecords.empty() || !renderContext.showFaces()
    || renderContext.litCompositeMode())
  {
    return;
  }

  if (!valid())
  {
    validate();
  }

  const auto culler = FrustumCuller::fromCamera(renderContext.camera());
  const auto hideSelection = renderContext.hideSelection();
  const auto& camPos = renderContext.camera().position();

  std::vector<Cell*> fadeCells;
  std::vector<StateRealBlendEntry> realBlendEntries;

  for (auto& [coord, cell] : m_cells)
  {
    if (cell->visibleBrushCount == 0 || !cell->bounds)
    {
      continue;
    }

    const bool staticVisible = culler.intersects(*cell->bounds);
    const bool draggedVisible =
      m_dragActive && !hideSelection && cell->selectedBrushCount > 0
      && culler.intersects(FrustumCuller::transformBounds(*cell->bounds, m_dragMatrix));

    if (!staticVisible && !draggedVisible)
    {
      continue;
    }

    if (
      staticVisible && (cell->defaultBrushCount + cell->lockedBrushCount) > 0
      && !cell->fadeFaces->empty())
    {
      fadeCells.push_back(cell.get());
    }

    if (!cell->transparentItems.empty())
    {
      for (const auto& item : cell->transparentItems)
      {
        const auto recIt = m_brushRecords.find(item.brushNode);
        if (recIt == m_brushRecords.end())
        {
          continue;
        }
        const auto cls = recIt->second.texel.stateClass;
        if (
          cls == BrushStateTexture::StateHidden
          || (hideSelection && cls == BrushStateTexture::StateSelected))
        {
          continue;
        }
        if (const auto matIt = cell->transparentFaces->find(item.material);
            matIt != cell->transparentFaces->end())
        {
          vm::vec3f sortPos = item.sortPosition;
          if (m_dragActive && cls == BrushStateTexture::StateSelected)
          {
            sortPos = m_dragMatrix * sortPos;
          }
          realBlendEntries.push_back(
            StateRealBlendEntry{cell->vertexArray, matIt->second, item, sortPos});
        }
      }
    }
  }

  const auto style = StateFaceUniformState{
    m_faceColor,
    m_selectedFaceTintColor,
    m_lockedFaceTintColor,
    m_highlightFaceTintColor,
    m_grayscale,
    m_dragActive,
    m_dragMatrix,
    m_dragNormalMatrix,
    m_shiftDragUv,
    m_dragTranslation};

  // D1: draw non-selected fade batches cell by cell back to front.
  if (!fadeCells.empty())
  {
    std::ranges::sort(fadeCells, [&](const Cell* lhs, const Cell* rhs) {
      return vm::squared_distance(lhs->bounds->center(), camPos)
             > vm::squared_distance(rhs->bounds->center(), camPos);
    });

    std::vector<CellFacePassDraw> fadeDraws;
    fadeDraws.reserve(fadeCells.size());
    for (auto* cell : fadeCells)
    {
      fadeDraws.push_back(CellFacePassDraw{
        cell->vertexArray, cell->fadeFaces, 2, false, m_transparencyAlpha});
    }

    renderBatch.addOneShot(
      new StateFaceBatchRenderable{m_stateTexture, std::move(fadeDraws), style, true});
  }

  if (!realBlendEntries.empty())
  {
    renderBatch.addOneShot(new StateRealBlendRenderable{
      m_stateTexture, std::move(realBlendEntries), style});
  }
}

size_t StateBrushRenderer::cellCount() const
{
  return m_cells.size();
}

size_t StateBrushRenderer::brushCount() const
{
  return m_brushRecords.size();
}

bool StateBrushRenderer::hasBrush(const mdl::BrushNode& brushNode) const
{
  return m_brushRecords.contains(&brushNode);
}

size_t StateBrushRenderer::selectedBrushCount() const
{
  return m_totalSelectedBrushes;
}

size_t StateBrushRenderer::highlightedBrushCount() const
{
  return m_totalHighlightedBrushes;
}

size_t StateBrushRenderer::vboValidationCount() const
{
  return m_vboValidationCount;
}

const BrushStateTexture& StateBrushRenderer::stateTexture() const
{
  return m_stateTexture;
}

bool StateBrushRenderer::shouldDrawFaceInTransparentPass(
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

void StateBrushRenderer::validateCell(Cell& cell) const
{
  for (const auto* brushNode : cell.invalidBrushes)
  {
    const auto recIt = m_brushRecords.find(brushNode);
    contract_assert(recIt != m_brushRecords.end());
    validateBrushInCell(cell, *brushNode, recIt->second);
  }
  cell.invalidBrushes.clear();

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
    for (const auto& [mat, block, sortPos] : info.transparentFaceIndicesKeys)
    {
      cell.usedMaterials.insert(mat);
      cell.transparentItems.push_back(
        StateTransparentDrawItem{mat, block->pos, block->size, sortPos, brushNode});
    }
  }
}

void StateBrushRenderer::validateBrushInCell(
  Cell& cell, const mdl::BrushNode& brushNode, const BrushRecord& record) const
{
  contract_pre(cell.allBrushes.find(&brushNode) != std::end(cell.allBrushes));
  contract_pre(cell.invalidBrushes.find(&brushNode) != std::end(cell.invalidBrushes));
  contract_pre(cell.brushInfo.find(&brushNode) == std::end(cell.brushInfo));

  const auto& brush = brushNode.brush();
  bool anyMarked = false;
  for (const auto& face : brush.faces())
  {
    const bool marked = !(record.excludeSelectedFaces && face.selected());
    face.setMarked(marked);
    anyMarked |= marked;
  }

  if (!anyMarked)
  {
    return;
  }

  BrushInfo& info = cell.brushInfo[&brushNode];

  auto& brushCache = brushNode.brushRendererBrushCache();
  brushCache.validateVertexCache(brushNode);
  const auto& cachedVertices = brushCache.cachedVertices();
  contract_assert(!cachedVertices.empty());

  auto& facesSortedByMaterial = brushCache.cachedFacesSortedByMaterial();
  const auto vertexCount = cachedVertices.size();

  auto [vertBlock, dest] = cell.vertexArray->getPointerToInsertVerticesAt(vertexCount);
  info.vertexHolderKey = vertBlock;

  const float slotFloat = static_cast<float>(record.slot);
  const auto hiddenTags = m_editorContext.hiddenTags();

  for (size_t i = 0; i < vertexCount; ++i)
  {
    const auto& src = cachedVertices[i];
    dest[i] = StateBrushVertexArray::Vertex{
      src.attr,
      src.rest.attr,
      src.rest.rest.attr,
      vm::vec4f{slotFloat, 0.0f, 0.0f, 0.0f}};
  }

  // Stamp per-face tag visibility flag (.z = 1.0f if hidden by EditorContext::hiddenTags).
  if (!m_showHiddenBrushes && hiddenTags != 0)
  {
    for (const auto& faceCache : facesSortedByMaterial)
    {
      if (faceCache.face->hasTag(hiddenTags))
      {
        const size_t first = faceCache.indexOfFirstVertexRelativeToBrush;
        const size_t end = first + faceCache.vertexCount;
        for (size_t v = first; v < end; ++v)
        {
          dest[v].rest.rest.rest.attr[2] = 1.0f;
        }
      }
    }
  }

  const auto brushVerticesStartIndex = static_cast<GLuint>(vertBlock->pos);

  // Edge indices (skipping edges between two hidden faces when hide-tags filter is active)
  const auto activeHiddenTags = m_showHiddenBrushes ? mdl::TagType::Type{0} : hiddenTags;
  const auto& cachedEdges = brushCache.cachedEdges();
  const auto isEdgeVisible = [&](const mdl::BrushRendererBrushCache::CachedEdge& edge) {
    return activeHiddenTags == 0u || !edge.face1 || !edge.face2
           || !edge.face1->hasTag(activeHiddenTags)
           || !edge.face2->hasTag(activeHiddenTags);
  };
  size_t visibleEdgeCount = 0u;
  if (activeHiddenTags == 0u)
  {
    visibleEdgeCount = cachedEdges.size();
  }
  else
  {
    for (const auto& edge : cachedEdges)
    {
      if (isEdgeVisible(edge))
      {
        ++visibleEdgeCount;
      }
    }
  }
  if (visibleEdgeCount > 0u)
  {
    const auto edgeIndexCount = visibleEdgeCount * 2u;
    auto [key, insertDest] =
      cell.edgeIndices->getPointerToInsertElementsAt(edgeIndexCount);
    info.edgeIndicesKey = key;

    size_t idx = 0;
    for (const auto& edge : cachedEdges)
    {
      if (isEdgeVisible(edge))
      {
        insertDest[idx++] =
          static_cast<GLuint>(brushVerticesStartIndex + edge.vertexIndex1RelativeToBrush);
        insertDest[idx++] =
          static_cast<GLuint>(brushVerticesStartIndex + edge.vertexIndex2RelativeToBrush);
      }
    }
  }

  // Face indices grouped by material and pass class (R E1)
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
      if (!cache.face->isMarked())
      {
        continue;
      }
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

    if (sortedIndexCount > 0)
    {
      auto& holderPtr = (*cell.transparentFaces)[material];
      if (holderPtr == nullptr)
      {
        holderPtr = std::make_shared<BrushIndexArray>();
      }
      auto [key, insertDest] =
        holderPtr->getPointerToInsertElementsAt(sortedIndexCount);

      auto* currentDest = insertDest;
      auto sortPositionSum = vm::vec3f{};
      size_t sortPositionCount = 0;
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
      auto& holderPtr = (*cell.fadeFaces)[material];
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
      auto& holderPtr = (*cell.opaqueFaces)[material];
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

void StateBrushRenderer::removeCellMaterialLinks(const Cell& cell)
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

void StateBrushRenderer::addCellMaterialLinks(const Cell& cell)
{
  for (const auto* mat : cell.usedMaterials)
  {
    m_materialToCells[mat].insert(cell.coord);
  }
}

StateBrushRenderer::Cell& StateBrushRenderer::getOrCreateCell(const BrushCellCoord coord)
{
  auto it = m_cells.find(coord);
  if (it == m_cells.end())
  {
    it = m_cells.emplace(coord, std::make_unique<Cell>(coord)).first;
  }
  return *it->second;
}

void StateBrushRenderer::eraseCellIfEmpty(const BrushCellCoord& coord)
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

void StateBrushRenderer::removeBrushFromCellVbo(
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
  for (const auto& [material, block, sortPos] : info.transparentFaceIndicesKeys)
  {
    auto faceIndexHolder = cell.transparentFaces->at(material);
    faceIndexHolder->zeroElementsWithKey(block);
    if (!faceIndexHolder->hasValidIndices())
    {
      cell.transparentFaces->erase(material);
    }
  }

  cell.brushInfo.erase(it);
}

} // namespace tb::render
