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

#include <QMouseEvent>
#include <QWheelEvent>

#include "ui/EntityPreviewWidget.h"

#include "base/PreferenceManager.h"
#include "gl/ActiveShader.h"
#include "gl/GlInterface.h"
#include "gl/MaterialIndexRangeRenderer.h"
#include "gl/MaterialRenderFunc.h"
#include "gl/PrimType.h"
#include "gl/Shaders.h"
#include "gl/VertexArray.h"
#include "gl/VertexType.h"
#include "mdl/EntityModel.h"
#include "mdl/EntityModelManager.h"
#include "mdl/Map.h"
#include "prefs/Preferences.h"
#include "render/Transformation.h"
#include "ui/MapDocument.h"

#include "vm/mat.h"
#include "vm/mat_ext.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace tb::ui
{

EntityPreviewWidget::EntityPreviewWidget(
  AppController& appController, MapDocument& document, QWidget* parent)
  : RenderView{appController, parent}
  , m_document{document}
  , m_camera{
      50.0f,
      1.0f,
      16384.0f,
      gl::Camera::Viewport{0, 0, 256, 256},
      vm::vec3f{96.0f, -96.0f, 64.0f},
      vm::normalize(vm::vec3f{-1.0f, 1.0f, -0.4f}),
      vm::vec3f{0.0f, 0.0f, 1.0f}}
{
  setMinimumSize(160, 160);

  m_notifierConnection += m_document.entityDefinitionsWillChangeNotifier.connect([this]() {
    m_definitionsReloading = true;
  });
  m_notifierConnection += m_document.entityDefinitionsDidChangeNotifier.connect([this]() {
    m_definitionsReloading = false;
    m_cameraFittedForModel = false;
    update();
  });
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([this]() {
    m_definitionsReloading = false;
    m_cameraFittedForModel = false;
    update();
  });

  resetCamera();
}

EntityPreviewWidget::~EntityPreviewWidget()
{
  m_floorGridArray = gl::VertexArray{};
  m_boundsArray = gl::VertexArray{};
}

void EntityPreviewWidget::setPreviewState(const EntityPreviewState& state)
{
  const auto modelChanged = m_state.model != state.model;
  const auto boundsChanged = m_state.bounds != state.bounds || modelChanged;
  m_state = state;
  if (modelChanged)
  {
    m_cameraFittedForModel = false;
    m_userAdjustedCamera = false;
  }
  if (boundsChanged)
  {
    resetCamera();
  }
  else
  {
    update();
  }
}

const EntityPreviewState& EntityPreviewWidget::previewState() const
{
  return m_state;
}

void EntityPreviewWidget::resetCamera()
{
  m_userAdjustedCamera = false;
  m_cameraFittedForModel = hasLoadedModelFrame();
  fitCameraToBounds(effectiveBounds(), true);
  update();
}

void EntityPreviewWidget::mousePressEvent(QMouseEvent* event)
{
  if (event && event->button() == Qt::LeftButton)
  {
    m_dragging = true;
    m_lastMousePos = event->pos();
    event->accept();
    return;
  }
  QOpenGLWidget::mousePressEvent(event);
}

void EntityPreviewWidget::mouseMoveEvent(QMouseEvent* event)
{
  if (event && m_dragging)
  {
    const auto delta = event->pos() - m_lastMousePos;
    m_lastMousePos = event->pos();
    m_userAdjustedCamera = true;
    m_yawRad -= static_cast<float>(delta.x()) * 0.01f;
    m_pitchRad =
      std::clamp(m_pitchRad + static_cast<float>(delta.y()) * 0.01f, -1.45f, 1.45f);
    updateCameraTransform();
    update();
    event->accept();
    return;
  }
  QOpenGLWidget::mouseMoveEvent(event);
}

void EntityPreviewWidget::mouseReleaseEvent(QMouseEvent* event)
{
  if (event && event->button() == Qt::LeftButton && m_dragging)
  {
    m_dragging = false;
    event->accept();
    return;
  }
  QOpenGLWidget::mouseReleaseEvent(event);
}

void EntityPreviewWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
  if (event && event->button() == Qt::LeftButton)
  {
    resetCamera();
    event->accept();
    return;
  }
  QOpenGLWidget::mouseDoubleClickEvent(event);
}

void EntityPreviewWidget::wheelEvent(QWheelEvent* event)
{
  if (event)
  {
    const auto delta = event->angleDelta().y();
    if (delta != 0)
    {
      m_userAdjustedCamera = true;
      const auto factor = delta > 0 ? 0.88f : 1.14f;
      m_distance = std::clamp(m_distance * factor, 8.0f, 8192.0f);
      updateCameraTransform();
      update();
      event->accept();
      return;
    }
  }
  QOpenGLWidget::wheelEvent(event);
}

bool EntityPreviewWidget::hasLoadedModelFrame() const
{
  if (m_definitionsReloading || !m_state.model || m_state.model->path.empty())
  {
    return false;
  }
  const auto& modelManager = m_document.map().entityModelManager();
  if (const auto* model = modelManager.model(m_state.model->path))
  {
    if (const auto* modelData = model->data())
    {
      return modelData->frame(m_state.model->frameIndex) != nullptr;
    }
  }
  return false;
}

void EntityPreviewWidget::fitCameraToBounds(
  const vm::bbox3f& bounds, const bool resetAngles)
{
  m_focusPoint = bounds.center();
  const auto radius = std::max(16.0f, vm::length(bounds.size()) * 0.5f);
  m_distance = std::clamp(radius * 2.6f, 48.0f, 4096.0f);
  if (resetAngles)
  {
    m_yawRad = -0.65f;
    m_pitchRad = 0.35f;
  }
  updateCameraTransform();
}

void EntityPreviewWidget::updateCameraTransform()
{
  const auto cosPitch = std::cos(m_pitchRad);
  const auto offset = vm::vec3f{
    std::cos(m_yawRad) * cosPitch,
    std::sin(m_yawRad) * cosPitch,
    std::sin(m_pitchRad),
  };
  const auto camPos = m_focusPoint + offset * m_distance;
  const auto dir = vm::normalize(m_focusPoint - camPos);
  m_camera.moveTo(camPos);
  m_camera.setDirection(dir, vm::vec3f{0.0f, 0.0f, 1.0f});
}

vm::bbox3f EntityPreviewWidget::effectiveBounds() const
{
  auto bounds = m_state.bounds;
  if (!m_definitionsReloading && m_state.model && !m_state.model->path.empty())
  {
    const auto& modelManager = m_document.map().entityModelManager();
    if (const auto* model = modelManager.model(m_state.model->path))
    {
      if (const auto* modelData = model->data())
      {
        if (const auto* frame = modelData->frame(m_state.model->frameIndex))
        {
          bounds = frame->bounds().transform(vm::scaling_matrix(m_state.scale));
        }
      }
    }
  }
  return bounds;
}

const Color& EntityPreviewWidget::getBackgroundColor()
{
  return pref(Preferences::BrowserBackgroundColor);
}

void EntityPreviewWidget::updateViewport(
  const int x, const int y, const int width, const int height)
{
  if (width <= 0 || height <= 0)
  {
    return;
  }
  m_camera.setViewport(gl::Camera::Viewport{x, y, width, height});
}

bool EntityPreviewWidget::shouldRenderFocusIndicator() const
{
  return false;
}

void EntityPreviewWidget::renderContents(gl::Gl& gl)
{
  if (width() <= 0 || height() <= 0)
  {
    return;
  }

  // Once an async-loaded model frame becomes available, refit the camera once unless the
  // user has manually orbited or zoomed.
  if (!m_cameraFittedForModel && !m_userAdjustedCamera && hasLoadedModelFrame())
  {
    m_cameraFittedForModel = true;
    fitCameraToBounds(effectiveBounds(), false);
  }

  const auto dpr = devicePixelRatioF();
  const auto pixelW = std::max(1, static_cast<int>(std::lround(width() * dpr)));
  const auto pixelH = std::max(1, static_cast<int>(std::lround(height() * dpr)));
  m_camera.setViewport(gl::Camera::Viewport{0, 0, pixelW, pixelH});

  gl.viewport(0, 0, pixelW, pixelH);
  gl.enable(GL_DEPTH_TEST);
  gl.depthFunc(GL_LEQUAL);
  gl.enable(GL_BLEND);
  gl.blendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

  auto transformation =
    render::Transformation{gl, m_camera.projectionMatrix(), m_camera.viewMatrix()};

  renderFloorGrid(gl);
  renderBoundsBox(gl);
  if (!m_definitionsReloading)
  {
    renderEntityModel(gl, transformation);
  }
}

void EntityPreviewWidget::renderFloorGrid(gl::Gl& gl)
{
  if (m_floorGridArray.empty())
  {
    using GridVertex = gl::VertexTypes::P3C4::Vertex;
    auto vertices = std::vector<GridVertex>{};

    constexpr int halfLines = 6;
    constexpr float step = 16.0f;
    const float extent = static_cast<float>(halfLines) * step;
    const auto minorColor = vm::vec4f{0.55f, 0.58f, 0.62f, 0.20f};
    const auto majorColor = vm::vec4f{0.65f, 0.70f, 0.75f, 0.38f};

    for (int i = -halfLines; i <= halfLines; ++i)
    {
      const auto c = (i == 0) ? majorColor : minorColor;
      const auto p = static_cast<float>(i) * step;
      vertices.emplace_back(vm::vec3f{-extent, p, 0.0f}, c);
      vertices.emplace_back(vm::vec3f{extent, p, 0.0f}, c);
      vertices.emplace_back(vm::vec3f{p, -extent, 0.0f}, c);
      vertices.emplace_back(vm::vec3f{p, extent, 0.0f}, c);
    }

    m_floorGridArray = gl::VertexArray::move(std::move(vertices));
  }

  auto shader = gl::ActiveShader{gl, shaderManager(), gl::Shaders::VaryingPCShader};
  m_floorGridArray.prepare(gl, vboManager());
  if (m_floorGridArray.setup(gl, shader.program()))
  {
    m_floorGridArray.render(gl, gl::PrimType::Lines);
    m_floorGridArray.cleanup(gl, shader.program());
  }
}

void EntityPreviewWidget::renderBoundsBox(gl::Gl& gl)
{
  if (
    !m_hasCachedBounds || m_cachedBounds != m_state.bounds
    || m_cachedBoundsColor != m_state.color)
  {
    using BoundsVertex = gl::VertexTypes::P3C4::Vertex;
    auto vertices = std::vector<BoundsVertex>{};
    const auto colorVec = m_state.color.to<RgbaF>().toVec();

    m_state.bounds.for_each_edge([&](const vm::vec3f& v1, const vm::vec3f& v2) {
      vertices.emplace_back(v1, colorVec);
      vertices.emplace_back(v2, colorVec);
    });

    m_boundsArray = gl::VertexArray::move(std::move(vertices));
    m_cachedBounds = m_state.bounds;
    m_cachedBoundsColor = m_state.color;
    m_hasCachedBounds = true;
  }

  auto shader = gl::ActiveShader{gl, shaderManager(), gl::Shaders::VaryingPCShader};
  m_boundsArray.prepare(gl, vboManager());
  if (m_boundsArray.setup(gl, shader.program()))
  {
    m_boundsArray.render(gl, gl::PrimType::Lines);
    m_boundsArray.cleanup(gl, shader.program());
  }
}

void EntityPreviewWidget::renderEntityModel(
  gl::Gl& gl, render::Transformation& transformation)
{
  if (!m_state.model || m_state.model->path.empty())
  {
    return;
  }

  auto& modelManager = m_document.map().entityModelManager();
  const auto* model = modelManager.model(m_state.model->path);
  const auto* modelData = model ? model->data() : nullptr;
  const auto* modelFrame = modelData ? modelData->frame(m_state.model->frameIndex) : nullptr;
  if (!modelData || !modelFrame)
  {
    return;
  }

  // Request the renderer BEFORE prepare() so newly built renderers are uploaded to GPU
  auto* modelRenderer = modelManager.renderer(*m_state.model);
  if (!modelRenderer)
  {
    return;
  }

  modelManager.prepare(gl, vboManager());

  gl.frontFace(GL_CW);

  auto shader = gl::ActiveShader{gl, shaderManager(), gl::Shaders::EntityModelShader};
  shader.set("ApplyTinting", false);
  shader.set("Brightness", pref(Preferences::Brightness));
  shader.set("GrayScale", false);
  shader.set("CameraPosition", m_camera.position());
  shader.set("CameraDirection", m_camera.direction());
  shader.set("CameraRight", m_camera.right());
  shader.set("CameraUp", m_camera.up());
  shader.set("ViewMatrix", transformation.viewMatrix());
  shader.set("Orientation", static_cast<int>(modelData->orientation()));

  const auto modelMatrix = vm::scaling_matrix(m_state.scale);
  shader.set("ModelMatrix", modelMatrix);

  const auto multMatrix = render::MultiplyModelMatrix{transformation, modelMatrix};
  auto renderFunc = gl::AlphaTestedMaterialRenderFunc{
    shader,
    pref(Preferences::TextureMinFilter),
    pref(Preferences::TextureMagFilter)};
  modelRenderer->render(gl, shader.program(), renderFunc);

  gl.frontFace(GL_CCW);
}

} // namespace tb::ui
