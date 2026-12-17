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

#include "ui/UvView.h"

#include <QShowEvent>

#include "base/PreferenceManager.h"
#include "gl/ActiveShader.h"
#include "gl/Camera.h"
#include "gl/GlInterface.h"
#include "gl/Material.h"
#include "gl/MaterialRenderFunc.h"
#include "gl/PrimType.h"
#include "gl/Shaders.h"
#include "gl/Texture.h"
#include "gl/VboManager.h"
#include "gl/VertexArray.h"
#include "gl/VertexType.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/Grid.h"
#include "mdl/Map.h"
#include "mdl/PatchNode.h"
#include "mdl/PatchUv.h"
#include "prefs/Preferences.h"
#include "render/EdgeRenderer.h"
#include "render/FaceRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/Renderable.h"
#include "ui/MapDocument.h"
#include "ui/SignalDelayer.h"
#include "ui/UvCameraTool.h"

#include <cmath>
#include "ui/UvOffsetTool.h"
#include "ui/UvOriginTool.h"
#include "ui/UvPatchOffsetTool.h"
#include "ui/UvRotateTool.h"
#include "ui/UvScaleTool.h"
#include "ui/UvShearTool.h"

#include "kd/contracts.h"
#include "kd/ranges/to.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <ranges>
#include <vector>

namespace tb::ui
{

namespace
{

class RenderMaterial : public render::DirectRenderable
{
private:
  using Vertex = gl::VertexTypes::P3NT2::Vertex;

  const UvViewHelper& m_helper;
  gl::VertexArray m_vertexArray;

public:
  explicit RenderMaterial(const UvViewHelper& helper)
    : m_helper{helper}
    , m_vertexArray{gl::VertexArray::move(getVertices())}
  {
  }

private:
  std::vector<Vertex> getVertices() const
  {
    const auto normal = vm::vec3f{m_helper.face()->boundary().normal};

    const auto& camera = m_helper.camera();
    const auto& v = camera.zoomedViewport();
    const auto w2 = float(v.width) / 2.0f;
    const auto h2 = float(v.height) / 2.0f;

    const auto& p = camera.position();
    const auto& r = camera.right();
    const auto& u = camera.up();

    const auto pos1 = -w2 * r + h2 * u + p;
    const auto pos2 = +w2 * r + h2 * u + p;
    const auto pos3 = +w2 * r - h2 * u + p;
    const auto pos4 = -w2 * r - h2 * u + p;

    return {
      Vertex{pos1, normal, m_helper.face()->uvCoords(vm::vec3d(pos1))},
      Vertex{pos2, normal, m_helper.face()->uvCoords(vm::vec3d(pos2))},
      Vertex{pos3, normal, m_helper.face()->uvCoords(vm::vec3d(pos3))},
      Vertex{pos4, normal, m_helper.face()->uvCoords(vm::vec3d(pos4))},
    };
  }

  void prepare(gl::Gl& gl, gl::VboManager& vboManager) override
  {
    m_vertexArray.prepare(gl, vboManager);
  }

  void render(render::RenderContext& renderContext) override
  {
    auto& gl = renderContext.gl();

    const auto uvAttributes = m_helper.face()->uvAttributes();
    const auto toTex =
      m_helper.face()->toUvCoordSystemMatrix(uvAttributes.offset, uvAttributes.scale);

    const auto* material = m_helper.face()->material();
    contract_assert(material != nullptr);

    const auto* texture = material->texture();
    contract_assert(texture != nullptr);

    auto shader =
      gl::ActiveShader{gl, renderContext.shaderManager(), gl::Shaders::UvViewShader};
    shader.set("ApplyMaterial", true);
    shader.set("Color", texture->averageColor());
    shader.set("Brightness", pref(Preferences::Brightness));
    shader.set("RenderGrid", true);
    shader.set("GridSizes", texture->sizef());
    shader.set("GridAlpha", pref(Preferences::GridAlpha));
    shader.set("DpiScale", renderContext.dpiScale());
    shader.set("GridScales", uvAttributes.scale);
    shader.set("GridMatrix", vm::mat4x4f{toTex});
    shader.set("GridDivider", vm::vec2f{m_helper.subDivisions()});
    shader.set("CameraZoom", m_helper.camera().zoom());
    shader.set("Material", 0);

    gl::setAlphaFuncUniforms(shader, material);

    if (m_vertexArray.setup(gl, shader.program()))
    {
      material->activate(
        gl, renderContext.minFilterMode(), renderContext.magFilterMode());

      m_vertexArray.render(gl, gl::PrimType::Quads);
      m_vertexArray.cleanup(gl, shader.program());

      material->deactivate(gl);
      gl.disable(GL_CULL_FACE);
    }
  }
};

class RenderPatchMaterial : public render::DirectRenderable
{
private:
  using Vertex = gl::VertexTypes::P3NT2::Vertex;

  const gl::OrthographicCamera& m_camera;
  const gl::Material* m_material;
  vm::vec2f m_texSize;
  vm::vec2i m_subDivisions;
  gl::VertexArray m_vertexArray;

public:
  RenderPatchMaterial(
    const gl::OrthographicCamera& camera,
    const gl::Material* material,
    const vm::vec2f& texSize,
    const vm::vec2i& subDivisions)
    : m_camera{camera}
    , m_material{material}
    , m_texSize{texSize}
    , m_subDivisions{subDivisions}
    , m_vertexArray{gl::VertexArray::move(getVertices())}
  {
  }

private:
  std::vector<Vertex> getVertices() const
  {
    const auto normal = vm::vec3f{0.0f, 0.0f, 1.0f};
    const auto& v = m_camera.zoomedViewport();
    const auto w2 = float(v.width) / 2.0f;
    const auto h2 = float(v.height) / 2.0f;

    const auto& p = m_camera.position();
    const auto& r = m_camera.right();
    const auto& u = m_camera.up();

    const auto pos1 = -w2 * r + h2 * u + p;
    const auto pos2 = +w2 * r + h2 * u + p;
    const auto pos3 = +w2 * r - h2 * u + p;
    const auto pos4 = -w2 * r - h2 * u + p;

    const auto toUv = [&](const vm::vec3f& pos) {
      return vm::vec2f{pos.x() / m_texSize.x(), -pos.y() / m_texSize.y()};
    };

    return {
      Vertex{pos1, normal, toUv(pos1)},
      Vertex{pos2, normal, toUv(pos2)},
      Vertex{pos3, normal, toUv(pos3)},
      Vertex{pos4, normal, toUv(pos4)},
    };
  }

  void prepare(gl::Gl& gl, gl::VboManager& vboManager) override
  {
    m_vertexArray.prepare(gl, vboManager);
  }

  void render(render::RenderContext& renderContext) override
  {
    auto& gl = renderContext.gl();
    const auto* texture = getTexture(m_material);
    if (!texture)
    {
      return;
    }

    auto shader =
      gl::ActiveShader{gl, renderContext.shaderManager(), gl::Shaders::UvViewShader};
    shader.set("ApplyMaterial", true);
    shader.set("Color", texture->averageColor());
    shader.set("Brightness", pref(Preferences::Brightness));
    shader.set("RenderGrid", true);
    shader.set("GridSizes", m_texSize);
    shader.set("GridAlpha", pref(Preferences::GridAlpha));
    shader.set("DpiScale", renderContext.dpiScale());
    shader.set("GridScales", vm::vec2f{1.0f, 1.0f});
    shader.set("GridMatrix", vm::mat4x4f::identity());
    shader.set("GridDivider", vm::vec2f{m_subDivisions});
    shader.set("CameraZoom", m_camera.zoom());
    shader.set("Material", 0);

    gl::setAlphaFuncUniforms(shader, m_material);

    if (m_vertexArray.setup(gl, shader.program()))
    {
      gl.disable(GL_DEPTH_TEST);
      m_material->activate(
        gl, renderContext.minFilterMode(), renderContext.magFilterMode());

      m_vertexArray.render(gl, gl::PrimType::Quads);
      m_vertexArray.cleanup(gl, shader.program());

      m_material->deactivate(gl);
      gl.disable(GL_CULL_FACE);
    }
  }
};

// Chooses a light overlay color on dark textures and a dark one on bright textures, so UV
// view overlays stay visible on any texture (mirrors the adaptive grid). The UV view
// shows a single face, so a per-texture decision from its average color is stable.
RgbaF adaptiveOverlayColor(const gl::Texture* texture, const float alpha)
{
  auto luma = 0.0f;
  if (texture)
  {
    const auto avg = texture->averageColor().to<RgbF>();
    luma = pref(Preferences::Brightness)
           * (0.299f * avg.get<ColorChannel::r>() + 0.587f * avg.get<ColorChannel::g>()
              + 0.114f * avg.get<ColorChannel::b>());
  }
  const auto shade = luma < 0.5f ? 0.9f : 0.1f;
  return RgbaF{shade, shade, shade, alpha};
}

} // namespace

const mdl::HitType::Type UvView::FaceHitType = mdl::HitType::freeType();

UvView::UvView(AppController& appController, MapDocument& document)
  : RenderView{appController}
  , m_document{document}
  , m_helper{m_camera}
  , m_reloadSignalDelayer{new SignalDelayer{std::chrono::milliseconds{33}, this}}
{
  setToolBox(m_toolBox);
  createTools();
  m_toolBox.disable();
  connect(
    m_reloadSignalDelayer, &SignalDelayer::processSignal, this, &UvView::reload);
  connectObservers();
}

void UvView::setSubDivisions(const vm::vec2i& subDivisions)
{
  m_helper.setSubDivisions(subDivisions);
  update();
}

bool UvView::event(QEvent* event)
{
  if (event->type() == QEvent::WindowDeactivate)
  {
    cancelDrag();
  }

  return RenderView::event(event);
}

void UvView::showEvent(QShowEvent* event)
{
  RenderView::showEvent(event);
  if (m_reloadDirty)
  {
    m_reloadDirty = false;
    reload();
  }
}

void UvView::createTools()
{
  addToolController(std::make_unique<UvRotateTool>(m_document, m_helper));
  addToolController(std::make_unique<UvOriginTool>(m_helper));
  addToolController(std::make_unique<UvScaleTool>(m_document, m_helper));
  addToolController(std::make_unique<UvShearTool>(m_document, m_helper));
  addToolController(std::make_unique<UvOffsetTool>(m_document, m_helper));
  addToolController(std::make_unique<UvPatchOffsetTool>(
    m_document,
    m_camera,
    [this]() { return m_previewPatch; },
    [this]() { return m_helper.subDivisions(); }));
  addToolController(std::make_unique<UvCameraTool>(m_camera));
}

void UvView::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([&] {
    m_previewPatch = nullptr;
    m_previewPatches.clear();
    m_lastFramedPatch = nullptr;
    m_patchZoomValid = false;
    reload();
  });
  auto isHiddenInVisibleWindow = [&]() {
    const auto* topLevel = window();
    return topLevel != nullptr && topLevel->isVisible() && !isVisible();
  };
  m_notifierConnection +=
    m_document.documentDidChangeNotifier.connect([&] { reloadDelayed(); });
  m_notifierConnection +=
    m_document.nodesWillBeRemovedNotifier.connect([&, isHiddenInVisibleWindow](const auto& nodes) {
      const auto isRemoved = [&](const mdl::PatchNode* patch) {
        return patch != nullptr
               && (std::ranges::find(nodes, static_cast<const mdl::Node*>(patch))
                     != nodes.end()
                   || patch->isDescendantOf(nodes));
      };

      bool changed = false;
      if (isRemoved(m_previewPatch))
      {
        m_previewPatch = nullptr;
        changed = true;
      }
      if (isRemoved(m_lastFramedPatch))
      {
        m_lastFramedPatch = nullptr;
        m_patchZoomValid = false;
      }
      if (std::erase_if(m_previewPatches, isRemoved) > 0u)
      {
        changed = true;
      }
      if (changed)
      {
        if (!m_previewPatch && !m_previewPatches.empty())
        {
          m_previewPatch = m_previewPatches.back();
        }
        if (!m_previewPatch && !m_helper.valid())
        {
          cancelDrag();
        }
        if (!isHiddenInVisibleWindow())
        {
          update();
        }
        else
        {
          m_reloadDirty = true;
        }
      }
    });
  m_notifierConnection +=
    m_document.selectionDidChangeNotifier.connect([&](const auto&) { reload(); });
  m_notifierConnection += m_document.gridDidChangeNotifier.connect([&, isHiddenInVisibleWindow] {
    if (!isHiddenInVisibleWindow())
    {
      update();
    }
  });
  m_notifierConnection += m_document.resourcesWereProcessedNotifier.connect(
    [&](const auto&) { reloadDelayed(); });
  m_notifierConnection +=
    m_document.materialCollectionsDidChangeNotifier.connect([&] { reloadDelayed(); });

  auto& prefs = PreferenceManager::instance();
  m_notifierConnection +=
    prefs.preferenceDidChangeNotifier.connect([&, isHiddenInVisibleWindow](const auto&) {
      if (!isHiddenInVisibleWindow())
      {
        update();
      }
    });

  m_notifierConnection +=
    m_camera.cameraDidChangeNotifier.connect([&, isHiddenInVisibleWindow](const auto&) {
      if (!isHiddenInVisibleWindow())
      {
        update();
      }
    });
}

void UvView::reloadDelayed()
{
  if (const auto* topLevel = window(); topLevel && topLevel->isVisible() && !isVisible())
  {
    m_reloadDirty = true;
    return;
  }
  m_reloadSignalDelayer->queueSignal();
}

void UvView::reload()
{
  if (const auto* topLevel = window(); topLevel && topLevel->isVisible() && !isVisible())
  {
    m_reloadDirty = true;
    return;
  }
  m_reloadDirty = false;

  const bool wasActive = m_helper.valid() || m_previewPatch != nullptr;

  const auto& selection = m_document.map().selection();
  const auto& faces = selection.brushFaces;
  m_previewPatch = nullptr;
  m_previewPatches.clear();

  if (faces.size() == 1u && selection.patchFaces.empty())
  {
    m_lastFramedPatch = nullptr;
    m_patchZoomValid = false;
    m_helper.setFaceHandle(faces.back());
  }
  else
  {
    m_helper.setFaceHandle(std::nullopt);
    const auto& patches = selection.allPatches();
    if (!patches.empty())
    {
      m_previewPatches.assign(patches.begin(), patches.end());
      m_previewPatch = m_previewPatches.back();

      const auto texSize = mdl::patchTextureSize(m_previewPatch->patch());
      if (
        m_previewPatch != m_lastFramedPatch || texSize != m_lastFramedPatchTexSize
        || !m_patchZoomValid)
      {
        framePatchPreviewCamera();
      }
    }
    else
    {
      m_lastFramedPatch = nullptr;
      m_patchZoomValid = false;
    }
  }

  const bool isActive = m_helper.valid() || m_previewPatch != nullptr;
  if (isActive)
  {
    m_toolBox.enable();
  }
  else
  {
    m_toolBox.disable();
  }

  if (wasActive || isActive)
  {
    update();
  }
}

void UvView::updateViewport(int x, int y, int width, int height)
{
  if (m_camera.setViewport({x, y, width, height}))
  {
    if (m_helper.valid())
    {
      m_helper.cameraViewportChanged();
    }
    else if (m_previewPatch && !m_patchZoomValid)
    {
      framePatchPreviewCamera();
    }
  }
}

void UvView::renderContents(gl::Gl& gl)
{
  if (m_helper.valid())
  {
    auto renderContext = render::RenderContext{
      gl, render::RenderMode::Render2D, m_camera, fontManager(), shaderManager()};
    renderContext.setFilterMode(
      pref(Preferences::TextureMinFilter), pref(Preferences::TextureMagFilter));

    auto renderBatch = render::RenderBatch{vboManager()};
    renderContext.setDpiScale(float(window()->devicePixelRatioF()));

    setupGL(renderContext);
    renderMaterial(renderContext, renderBatch);
    renderFace(renderContext, renderBatch);
    renderToolBox(renderContext, renderBatch);
    renderUvAxes(renderContext, renderBatch);

    renderBatch.render(renderContext);
  }
  else if (m_previewPatch)
  {
    auto renderContext = render::RenderContext{
      gl, render::RenderMode::Render2D, m_camera, fontManager(), shaderManager()};
    renderContext.setFilterMode(
      pref(Preferences::TextureMinFilter), pref(Preferences::TextureMagFilter));

    auto renderBatch = render::RenderBatch{vboManager()};
    renderContext.setDpiScale(float(window()->devicePixelRatioF()));

    setupGL(renderContext);
    renderPatchPreview(renderContext, renderBatch);

    renderBatch.render(renderContext);
  }
}

bool UvView::shouldRenderFocusIndicator() const
{
  return false;
}

const Color& UvView::getBackgroundColor()
{
  return pref(Preferences::BrowserBackgroundColor);
}

void UvView::setupGL(render::RenderContext& renderContext)
{
  auto& gl = renderContext.gl();

  const auto& viewport = renderContext.camera().viewport();
  const auto r = devicePixelRatioF();
  const auto x = static_cast<int>(std::lround(viewport.x * r));
  const auto y = static_cast<int>(std::lround(viewport.y * r));
  const auto width = static_cast<int>(std::lround(viewport.width * r));
  const auto height = static_cast<int>(std::lround(viewport.height * r));

  gl.viewport(x, y, width, height);

  if (pref(Preferences::EnableMSAA))
  {
    gl.enable(GL_MULTISAMPLE);
  }
  else
  {
    gl.disable(GL_MULTISAMPLE);
  }

  gl.enable(GL_BLEND);
  gl.blendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  gl.shadeModel(GL_SMOOTH);
  gl.disable(GL_DEPTH_TEST);
  gl.disable(GL_CULL_FACE);
}

void UvView::renderMaterial(render::RenderContext&, render::RenderBatch& renderBatch)
{
  if (getTexture(m_helper.face()->material()))
  {
    renderBatch.addOneShot(new RenderMaterial{m_helper});
  }
}

void UvView::renderFace(render::RenderContext&, render::RenderBatch& renderBatch)
{
  using Vertex = gl::VertexTypes::P3::Vertex;

  contract_pre(m_helper.valid());

  auto edgeVertices = m_helper.face()->vertices()
                      | std::views::transform([](const auto* vertex) {
                          return Vertex{vm::vec3f{vertex->position()}};
                        })
                      | kdl::ranges::to<std::vector>();

  auto edgeRenderer = render::DirectEdgeRenderer{
    gl::VertexArray::move(std::move(edgeVertices)), gl::PrimType::LineLoop};

  const auto edgeColor =
    adaptiveOverlayColor(getTexture(m_helper.face()->material()), 1.0f);
  edgeRenderer.renderOnTop(renderBatch, edgeColor, 2.5f);
}

void UvView::renderUvAxes(render::RenderContext&, render::RenderBatch& renderBatch)
{
  using Vertex = gl::VertexTypes::P3C4::Vertex;

  contract_pre(m_helper.valid());

  const auto& normal = m_helper.face()->boundary().normal;
  const auto uAxis = vm::vec3f{
    m_helper.face()->uAxis() - vm::dot(m_helper.face()->uAxis(), normal) * normal};
  const auto vAxis = vm::vec3f{
    m_helper.face()->vAxis() - vm::dot(m_helper.face()->vAxis(), normal) * normal};
  const auto center = vm::vec3f{m_helper.face()->boundsCenter()};

  const auto length = 32.0f / m_helper.camera().zoom();

  auto edgeRenderer = render::DirectEdgeRenderer{
    gl::VertexArray::move(std::vector{
      Vertex{center, pref(Preferences::XAxisColor).to<RgbaF>().toVec()},
      Vertex{center + length * uAxis, pref(Preferences::XAxisColor).to<RgbaF>().toVec()},
      Vertex{center, pref(Preferences::YAxisColor).to<RgbaF>().toVec()},
      Vertex{center + length * vAxis, pref(Preferences::YAxisColor).to<RgbaF>().toVec()},
    }),
    gl::PrimType::Lines};
  edgeRenderer.renderOnTop(renderBatch, 2.0f);
}

void UvView::renderToolBox(
  render::RenderContext& renderContext, render::RenderBatch& renderBatch)
{
  renderTools(renderContext, renderBatch);
}

void UvView::framePatchPreviewCamera()
{
  if (!m_previewPatch)
  {
    return;
  }

  const auto& patch = m_previewPatch->patch();
  const auto& grid = m_previewPatch->grid();
  const auto texSize = mdl::patchTextureSize(patch);

  auto minX = std::numeric_limits<float>::max();
  auto maxX = std::numeric_limits<float>::lowest();
  auto minY = std::numeric_limits<float>::max();
  auto maxY = std::numeric_limits<float>::lowest();
  for (const auto& pt : grid.points)
  {
    const float x = static_cast<float>(pt.uvCoords.x()) * texSize.x();
    const float y = -static_cast<float>(pt.uvCoords.y()) * texSize.y();
    minX = std::min(minX, x);
    maxX = std::max(maxX, x);
    minY = std::min(minY, y);
    maxY = std::max(maxY, y);
  }
  if (minX > maxX || minY > maxY)
  {
    minX = 0.0f;
    maxX = texSize.x();
    minY = -texSize.y();
    maxY = 0.0f;
  }

  const float spanX = std::max(maxX - minX, texSize.x());
  const float spanY = std::max(maxY - minY, texSize.y());
  const float centerX = 0.5f * (minX + maxX);
  const float centerY = 0.5f * (minY + maxY);

  m_camera.setNearPlane(-2.0f);
  m_camera.setFarPlane(+2.0f);
  m_camera.moveTo(vm::vec3f{centerX, centerY, 0.0f});
  m_camera.setDirection(vm::vec3f{0.0f, 0.0f, -1.0f}, vm::vec3f{0.0f, 1.0f, 0.0f});

  m_lastFramedPatch = m_previewPatch;
  m_lastFramedPatchTexSize = texSize;

  const auto& viewport = m_camera.viewport();
  if (viewport.width > 0 && viewport.height > 0)
  {
    const float zoomX = float(viewport.width) / (spanX * 1.25f);
    const float zoomY = float(viewport.height) / (spanY * 1.25f);
    const float zoom = std::clamp(std::min(zoomX, zoomY), 0.01f, 32.0f);
    m_camera.setZoom(zoom);
    m_patchZoomValid = true;
  }
  else
  {
    m_patchZoomValid = false;
  }
}

void UvView::renderPatchPreview(
  render::RenderContext&, render::RenderBatch& renderBatch)
{
  if (!m_previewPatch)
  {
    return;
  }

  const auto& patch = m_previewPatch->patch();
  const auto& grid = m_previewPatch->grid();
  const auto* material = patch.material();
  const auto texSize = mdl::patchTextureSize(patch);

  if (getTexture(material))
  {
    renderBatch.addOneShot(
      new RenderPatchMaterial{m_camera, material, texSize, m_helper.subDivisions()});
  }

  using Vertex = gl::VertexTypes::P3::Vertex;
  const auto uvToPos = [&](const vm::vec2d& uv) {
    return vm::vec3f{
      static_cast<float>(uv.x()) * texSize.x(),
      -static_cast<float>(uv.y()) * texSize.y(),
      0.0f};
  };

  const auto* texture = getTexture(material);

  // When multiple patches are selected, draw secondary patches' outer UV perimeters faintly
  if (m_previewPatches.size() > 1u)
  {
    auto secondaryLines = std::vector<Vertex>{};
    for (const auto* otherNode : m_previewPatches)
    {
      if (!otherNode || otherNode == m_previewPatch)
      {
        continue;
      }
      const auto& oGrid = otherNode->grid();
      if (oGrid.pointRowCount < 2u || oGrid.pointColumnCount < 2u)
      {
        continue;
      }
      const size_t ot = 0u;
      const size_t ob = oGrid.pointRowCount - 1u;
      const size_t ol = 0u;
      const size_t orCol = oGrid.pointColumnCount - 1u;
      for (size_t col = ol; col < orCol; ++col)
      {
        secondaryLines.emplace_back(uvToPos(oGrid.point(ot, col).uvCoords));
        secondaryLines.emplace_back(uvToPos(oGrid.point(ot, col + 1u).uvCoords));
        secondaryLines.emplace_back(uvToPos(oGrid.point(ob, col).uvCoords));
        secondaryLines.emplace_back(uvToPos(oGrid.point(ob, col + 1u).uvCoords));
      }
      for (size_t row = ot; row < ob; ++row)
      {
        secondaryLines.emplace_back(uvToPos(oGrid.point(row, ol).uvCoords));
        secondaryLines.emplace_back(uvToPos(oGrid.point(row + 1u, ol).uvCoords));
        secondaryLines.emplace_back(uvToPos(oGrid.point(row, orCol).uvCoords));
        secondaryLines.emplace_back(uvToPos(oGrid.point(row + 1u, orCol).uvCoords));
      }
    }
    if (!secondaryLines.empty())
    {
      auto secondaryRenderer = render::DirectEdgeRenderer{
        gl::VertexArray::move(std::move(secondaryLines)), gl::PrimType::Lines};
      secondaryRenderer.renderOnTop(renderBatch, adaptiveOverlayColor(texture, 0.35f), 1.25f);
    }
  }

  // Draw evaluated UV mesh interior wireframe
  if (grid.pointRowCount < 2u || grid.pointColumnCount < 2u)
  {
    return;
  }
  auto interiorLines = std::vector<Vertex>{};
  interiorLines.reserve(
    (grid.pointRowCount * (grid.pointColumnCount - 1u)
     + (grid.pointRowCount - 1u) * grid.pointColumnCount)
    * 2u);
  for (size_t r = 0u; r < grid.pointRowCount; ++r)
  {
    for (size_t c = 0u; c < grid.pointColumnCount; ++c)
    {
      const auto p = uvToPos(grid.point(r, c).uvCoords);
      if (c + 1u < grid.pointColumnCount)
      {
        interiorLines.emplace_back(p);
        interiorLines.emplace_back(uvToPos(grid.point(r, c + 1u).uvCoords));
      }
      if (r + 1u < grid.pointRowCount)
      {
        interiorLines.emplace_back(p);
        interiorLines.emplace_back(uvToPos(grid.point(r + 1u, c).uvCoords));
      }
    }
  }

  if (!interiorLines.empty())
  {
    auto meshRenderer = render::DirectEdgeRenderer{
      gl::VertexArray::move(std::move(interiorLines)), gl::PrimType::Lines};
    meshRenderer.renderOnTop(renderBatch, adaptiveOverlayColor(texture, 0.45f), 1.0f);
  }

  // Highlight outer UV perimeter
  auto borderVerts = std::vector<Vertex>{};
  const size_t t = 0u;
  const size_t b = grid.pointRowCount - 1u;
  const size_t l = 0u;
  const size_t r = grid.pointColumnCount - 1u;
  for (size_t col = l; col < r; ++col)
  {
    borderVerts.emplace_back(uvToPos(grid.point(t, col).uvCoords));
  }
  for (size_t row = t; row < b; ++row)
  {
    borderVerts.emplace_back(uvToPos(grid.point(row, r).uvCoords));
  }
  for (size_t col = r; col > l; --col)
  {
    borderVerts.emplace_back(uvToPos(grid.point(b, col).uvCoords));
  }
  for (size_t row = b; row > t; --row)
  {
    borderVerts.emplace_back(uvToPos(grid.point(row, l).uvCoords));
  }
  if (!borderVerts.empty())
  {
    auto borderRenderer = render::DirectEdgeRenderer{
      gl::VertexArray::move(std::move(borderVerts)), gl::PrimType::LineLoop};
    borderRenderer.renderOnTop(renderBatch, adaptiveOverlayColor(texture, 1.0f), 2.5f);
  }
}

void UvView::processEvent(const KeyEvent& event)
{
  ToolBoxConnector::processEvent(event);
}

void UvView::processEvent(const MouseEvent& event)
{
  ToolBoxConnector::processEvent(event);
}

void UvView::processEvent(const ScrollEvent& event)
{
  ToolBoxConnector::processEvent(event);
}

void UvView::processEvent(const GestureEvent& event)
{
  ToolBoxConnector::processEvent(event);
}

void UvView::processEvent(const CancelEvent& event)
{
  ToolBoxConnector::processEvent(event);
}

PickRequest UvView::pickRequest(const float x, const float y) const
{
  return PickRequest{vm::ray3d{m_camera.pickRay(x, y)}, m_camera};
}

mdl::PickResult UvView::pick(const vm::ray3d& pickRay) const
{
  auto pickResult = mdl::PickResult::byDistance();
  if (m_helper.valid())
  {
    if (const auto distance = m_helper.face()->intersectWithRay(pickRay))
    {
      const auto hitPoint = vm::point_at_distance(pickRay, *distance);
      pickResult.addHit({UvView::FaceHitType, *distance, hitPoint, m_helper.face()});
    }
  }
  return pickResult;
}

} // namespace tb::ui
