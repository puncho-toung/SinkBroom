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

#include "ui/MapView3D.h"

#include <QHideEvent>
#include <QMetaObject>
#include <QOpenGLContext>
#include <QShowEvent>

#include "base/PreferenceManager.h"
#include "gl/PerspectiveCamera.h"
#include "mdl/BezierPatch.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EntityNode.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/LayerNode.h"
#include "mdl/Map_Picking.h"
#include "mdl/ModelUtils.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/PointTrace.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/BoundsGuideRenderer.h"
#include "render/Compass3D.h"
#include "render/Grid3DRenderer.h"
#include "render/MapRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/SelectionBoundsRenderer.h"
#include "ui/AasAreaPickTool.h"
#include "ui/AasEdgePickTool.h"
#include "ui/AnimationManager.h"
#include "ui/AssembleBrushToolController3D.h"
#include "ui/AssemblePatchToolController.h"
#include "ui/BendToolController.h"
#include "ui/BevelToolController.h"
#include "ui/BooleanToolController.h"
#include "ui/CameraAnimation.h"
#include "ui/CameraTool3D.h"
#include "ui/ClipToolController.h"
#include "ui/ControlPointTool.h"
#include "ui/ControlPointToolController.h"
#include "ui/CreateEntityToolController.h"
#include "ui/CreatePrefabToolController.h"
#include "ui/CurveShapeToolController.h"
#include "ui/DrawShapeToolController3D.h"
#include "ui/EdgeTool.h"
#include "ui/EdgeToolController.h"
#include "ui/ExtrudeToolController.h"
#include "ui/FaceTool.h" // IWYU pragma: keep
#include "ui/MarqueeSelectToolController.h"
#include "ui/SculptPaintToolController.h"
#include "ui/FaceToolController.h"
#include "ui/FlyModeHelper.h"
#include "ui/LightVolumeToolController.h"
#include "ui/MapDocument.h"
#include "ui/MapViewToolBox.h"
#include "ui/MoveObjectsToolController.h"
#include "ui/RotateToolController.h"
#include "ui/ScaleToolController.h"
#include "ui/SelectionTool.h"
#include "ui/SetBrushFaceAttributesTool.h"
#include "ui/ShearToolController.h"
#include "ui/SweepToolController.h"
#include "ui/TwistToolController.h"
#include "ui/VertexTool.h"
#include "ui/VertexToolController.h"

#ifdef TB_ENABLE_LIT_PREVIEW
#include "LitViewportRegistry.h"
#include "lit/LitBackend.h"
#include "ui/GlFunctions.h"
#include "ui/GlQt.h"
#include "ui/LitViewportOverlay.h"
#endif

#include "kd/contracts.h"
#include "kd/set_temp.h"

#include "vm/util.h"

namespace tb::ui
{

MapView3D::MapView3D(
  AppController& appController, MapDocument& document, MapViewToolBox& toolBox)
  : MapViewBase{appController, document, toolBox}
  , m_camera{std::make_unique<gl::PerspectiveCamera>()}
  , m_flyModeHelper{std::make_unique<FlyModeHelper>(*m_camera)}
  , m_grid3DRenderer{std::make_unique<render::Grid3DRenderer>()}
{
  bindEvents();
  connectObservers();
  initializeCamera();
  initializeToolChain(toolBox);

  m_camera->setFov(pref(Preferences::CameraFov));

#ifdef TB_ENABLE_LIT_PREVIEW
  m_litOverlay = std::make_unique<LitViewportOverlay>();
  attachLitBackendFromRegistry();
#endif

  mapViewBaseVirtualInit();
}

MapView3D::~MapView3D()
{
  makeCurrent();
#ifdef TB_ENABLE_LIT_PREVIEW
  releaseLitOverlayResources();
  m_litOverlay.reset();
  m_litBackend.reset();
#endif
  m_grid3DRenderer.reset();
}

const gl::PerspectiveCamera& MapView3D::perspectiveCamera() const
{
  return *m_camera;
}

void MapView3D::initializeCamera()
{
  m_camera->moveTo(vm::vec3f{-80.0f, -128.0f, 96.0f});
  m_camera->lookAt(vm::vec3f{0, 0, 0}, vm::vec3f{0, 0, 1});
}

void MapView3D::initializeToolChain(MapViewToolBox& toolBox)
{
  addToolController(std::make_unique<CameraTool3D>(*m_camera));
  // Phase 2C H3: the AAS panel's edge pick mode takes left clicks and drags first
  addToolController(std::make_unique<AasEdgePickTool>(m_document));
  // Phase 2C H4: and its area pick mode (one of the two is on at a time)
  addToolController(std::make_unique<AasAreaPickTool>(m_document));
  // before the move controller, which takes any drag that starts on a selected node
  addToolController(std::make_unique<LightVolumeToolController3D>(
    toolBox.lightVolumeTool(), toolBox.moveObjectsTool(), m_document));
  addToolController(
    std::make_unique<MoveObjectsToolController>(toolBox.moveObjectsTool()));
  addToolController(std::make_unique<RotateToolController3D>(toolBox.rotateTool()));
  addToolController(std::make_unique<SweepToolController>(toolBox.sweepTool()));
  addToolController(std::make_unique<ScaleToolController3D>(toolBox.scaleTool()));
  addToolController(std::make_unique<ShearToolController3D>(toolBox.shearTool()));
  addToolController(std::make_unique<BevelToolController>(toolBox.bevelTool()));
  addToolController(std::make_unique<TwistToolController3D>(toolBox.twistTool()));
  addToolController(std::make_unique<BendToolController>(toolBox.bendTool()));
  addToolController(std::make_unique<BooleanToolController>(toolBox.booleanSubtractTool()));
  addToolController(std::make_unique<BooleanToolController>(toolBox.booleanUnionTool()));
  addToolController(std::make_unique<BooleanToolController>(toolBox.booleanIntersectTool()));
  addToolController(std::make_unique<ExtrudeToolController3D>(toolBox.extrudeTool()));
  addToolController(
    std::make_unique<AssembleBrushToolController3D>(toolBox.assembleBrushTool()));
  addToolController(
    std::make_unique<AssemblePatchToolController3D>(toolBox.assemblePatchTool()));
  addToolController(
    std::make_unique<CurveShapeToolController3D>(toolBox.curveShapeTool()));
  addToolController(std::make_unique<ClipToolController3D>(toolBox.clipTool()));
  addToolController(std::make_unique<VertexToolController>(toolBox.vertexTool()));
  addToolController(std::make_unique<EdgeToolController>(toolBox.edgeTool()));
  addToolController(std::make_unique<FaceToolController>(toolBox.faceTool()));
  addToolController(
    std::make_unique<ControlPointToolController>(toolBox.controlPointTool()));
  addToolController(
    std::make_unique<SculptPaintToolController>(toolBox.sculptPaintTool()));
  addToolController(
    std::make_unique<CreateEntityToolController3D>(toolBox.createEntityTool()));
  addToolController(
    std::make_unique<CreatePrefabToolController3D>(toolBox.createPrefabTool()));
  addToolController(std::make_unique<SetBrushFaceAttributesTool>(m_document));
  const auto policyQuery = [&toolBox]() { return toolBox.activeInteractionPolicy(); };
  addToolController(std::make_unique<MarqueeSelectToolController>(
    toolBox.marqueeSelectTool(), m_document, policyQuery));
  addToolController(
    std::make_unique<DrawShapeToolController3D>(toolBox.drawShapeTool(), m_document));
  addToolController(std::make_unique<SelectionTool>(m_document, policyQuery));
}

void MapView3D::connectObservers()
{
  m_notifierConnection +=
    m_camera->cameraDidChangeNotifier.connect(this, &MapView3D::cameraDidChange);

  auto& prefs = PreferenceManager::instance();
  m_notifierConnection +=
    prefs.preferenceDidChangeNotifier.connect(this, &MapView3D::preferenceDidChange);

#ifdef TB_ENABLE_LIT_PREVIEW
  auto& reg = LitViewportRegistry::instance();
  m_notifierConnection += reg.backendChangedNotifier.connect([this](const MapDocument* doc) {
    if (doc == &m_document)
    {
      attachLitBackendFromRegistry();
      update();
    }
  });
  m_notifierConnection += reg.frameAvailableNotifier.connect([this](const MapDocument* doc) {
    if (doc == &m_document)
    {
      queueLitRepaint();
    }
  });
#endif
}

#ifdef TB_ENABLE_LIT_PREVIEW
void MapView3D::attachLitBackendFromRegistry()
{
  m_litBackend = LitViewportRegistry::instance().backendFor(&m_document);
  if (m_litBackend)
  {
    m_litBackend->setViewportVisible(isVisible());
    syncLitCameraAndViewport();
  }
}

void MapView3D::syncLitCameraAndViewport()
{
  if (!m_litBackend || !m_camera || !isVisible() || width() <= 0 || height() <= 0)
  {
    return;
  }

  const auto r = devicePixelRatioF();
  const auto physW = static_cast<std::uint32_t>(
    std::max(16L, std::lround(static_cast<double>(width()) * r)));
  const auto physH = static_cast<std::uint32_t>(
    std::max(16L, std::lround(static_cast<double>(height()) * r)));

  lit::LitCamera cam{};
  cam.position = m_camera->position();
  cam.direction = m_camera->direction();
  cam.right = m_camera->right();
  cam.up = m_camera->up();
  cam.zoomedFovDeg = m_camera->zoomedFov();
  cam.nearPlane = m_camera->nearPlane();
  cam.farPlane = m_camera->farPlane();
  cam.viewportWidthPx = physW;
  cam.viewportHeightPx = physH;

  m_litBackend->setViewportSize(physW, physH);
  m_litBackend->setCamera(cam);
}

void MapView3D::queueLitRepaint()
{
  if (!m_litRepaintQueued.exchange(true, std::memory_order_acq_rel))
  {
    QMetaObject::invokeMethod(
      this,
      [this]() {
        m_litRepaintQueued.store(false, std::memory_order_release);
        if (isVisible())
        {
          update();
        }
      },
      Qt::QueuedConnection);
  }
}

void MapView3D::releaseLitOverlayResources()
{
  if (!m_litOverlay)
  {
    return;
  }
  if (auto* ctx = context(); ctx && QOpenGLContext::currentContext() == ctx)
  {
    auto gl = GlQt{getGlFunctions("MapView3D::releaseLitOverlayResources", ctx)};
    m_litOverlay->releaseGlResources(gl);
  }
}
#endif

void MapView3D::cameraDidChange(const gl::Camera& /* camera */)
{
#ifdef TB_ENABLE_LIT_PREVIEW
  syncLitCameraAndViewport();
#endif
  if (!isRendering() && !m_ignoreCameraChangeEvents)
  {
    // Don't refresh if the camera was changed during input processing or preRender!
    update();
  }
}

void MapView3D::preferenceDidChange(const std::filesystem::path& path)
{
  if (path == Preferences::CameraFov.path)
  {
    m_camera->setFov(pref(Preferences::CameraFov));
    update();
  }
  else if (
    path == Preferences::GridAlpha.path || path == Preferences::Grid3DHighlightRadius.path
    || path == Preferences::GridColor2D.path || path == Preferences::XAxisColor.path
    || path == Preferences::YAxisColor.path || path == Preferences::ZAxisColor.path)
  {
    update();
  }
}

void MapView3D::keyPressEvent(QKeyEvent* event)
{
  m_flyModeHelper->keyDown(event);

  MapViewBase::keyPressEvent(event);
}

void MapView3D::keyReleaseEvent(QKeyEvent* event)
{
  m_flyModeHelper->keyUp(event);

  MapViewBase::keyReleaseEvent(event);
}

void MapView3D::focusInEvent(QFocusEvent* event)
{
  m_flyModeHelper->resetKeys();

  MapViewBase::focusInEvent(event);
}

void MapView3D::focusOutEvent(QFocusEvent* event)
{
  m_flyModeHelper->resetKeys();

  MapViewBase::focusOutEvent(event);
}

void MapView3D::showEvent(QShowEvent* event)
{
  MapViewBase::showEvent(event);
#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_litBackend)
  {
    m_litBackend->setViewportVisible(true);
    syncLitCameraAndViewport();
  }
#endif
}

void MapView3D::hideEvent(QHideEvent* event)
{
#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_litBackend)
  {
    m_litBackend->setViewportVisible(false);
  }
#endif
  MapViewBase::hideEvent(event);
}

void MapView3D::initializeGL()
{
  MapViewBase::initializeGL();
  setCompass(std::make_unique<render::Compass3D>());
#ifdef TB_ENABLE_LIT_PREVIEW
  disconnect(m_glContextDestroyedConn);
  if (auto* ctx = context())
  {
    m_glContextDestroyedConn =
      connect(ctx, &QOpenGLContext::aboutToBeDestroyed, this, [this]() {
        makeCurrent();
        releaseLitOverlayResources();
        doneCurrent();
      });
  }
#endif
}

void MapView3D::bindEvents()
{
  // Fly mode animation
  connect(this, &QOpenGLWidget::frameSwapped, this, &MapView3D::updateFlyMode);
}

void MapView3D::updateFlyMode()
{
  if (m_flyModeHelper->anyKeyDown())
  {
    update();
  }
}

void MapView3D::resetFlyModeKeys()
{
  m_flyModeHelper->resetKeys();
}

PickRequest MapView3D::pickRequest(const float x, const float y) const
{
  return {vm::ray3d{m_camera->pickRay(x, y)}, *m_camera};
}

mdl::PickResult MapView3D::pick(const vm::ray3d& pickRay) const
{
  auto& map = m_document.map();
  auto pickResult = mdl::PickResult::byDistance();

  mdl::pick(map, pickRay, pickResult);
  return pickResult;
}

void MapView3D::updateViewport(
  const int x, const int y, const int width, const int height)
{
  m_camera->setViewport({x, y, width, height});
#ifdef TB_ENABLE_LIT_PREVIEW
  syncLitCameraAndViewport();
#endif
}

vm::vec3d MapView3D::pasteObjectsDelta(
  const vm::bbox3d& bounds, const vm::bbox3d& /* referenceBounds */) const
{
  using namespace mdl::HitFilters;

  auto& map = m_document.map();
  const auto& grid = map.grid();

  const auto pos = QCursor::pos();
  const auto clientCoords = mapFromGlobal(pos);

  if (QRect{0, 0, width(), height()}.contains(clientCoords))
  {
    const auto pickRay =
      vm::ray3d{m_camera->pickRay(float(clientCoords.x()), float(clientCoords.y()))};
    auto pickResult = mdl::PickResult::byDistance();

    mdl::pick(map, pickRay, pickResult);

    const auto& hit = pickResult.first(type(mdl::BrushNode::BrushHitType));
    if (const auto faceHandle = mdl::hitToFaceHandle(hit))
    {
      const auto& face = faceHandle->face();
      return grid.moveDeltaForBounds(face.boundary(), bounds, map.worldBounds(), pickRay);
    }
    else
    {
      const auto point = vm::vec3d{grid.snap(m_camera->defaultPoint(pickRay))};
      const auto targetPlane = vm::plane3d{point, -vm::vec3d{m_camera->direction()}};
      return grid.moveDeltaForBounds(targetPlane, bounds, map.worldBounds(), pickRay);
    }
  }
  else
  {
    const auto oldMin = bounds.min;
    const auto oldCenter = bounds.center();
    const auto newCenter = vm::vec3d{m_camera->defaultPoint()};
    const auto newMin = oldMin + (newCenter - oldCenter);
    return grid.snap(newMin);
  }
}

bool MapView3D::canSelectTall()
{
  return false;
}

void MapView3D::selectTall() {}

void MapView3D::reset2dCameras(const gl::Camera&, const bool)
{
  // nothing to do
}

void MapView3D::focusCameraOnSelection(const bool animate)
{
  const auto& map = m_document.map();
  if (const auto& nodes = map.selection().nodes; !nodes.empty())
  {
    const auto newPosition = focusCameraOnObjectsPosition(nodes);
    moveCameraToPosition(newPosition, animate);
  }
}

namespace
{

vm::vec3f computeCameraTargetPosition(const std::vector<mdl::Node*>& nodes)
{
  auto center = vm::vec3f{};
  size_t count = 0u;

  const auto handlePoint = [&](const auto& point) {
    center = center + vm::vec3f{point};
    ++count;
  };

  mdl::Node::visitAll(
    nodes,
    kdl::overload(
      [](auto&& thisLambda, mdl::WorldNode& worldNode) {
        worldNode.visitChildren(thisLambda);
      },
      [](auto&& thisLambda, mdl::LayerNode& layerNode) {
        layerNode.visitChildren(thisLambda);
      },
      [](auto&& thisLambda, mdl::GroupNode& groupNode) {
        groupNode.visitChildren(thisLambda);
      },
      [&](auto&& thisLambda, mdl::EntityNode& entityNode) {
        if (!entityNode.hasChildren())
        {
          entityNode.logicalBounds().for_each_vertex(handlePoint);
        }
        else
        {
          entityNode.visitChildren(thisLambda);
        }
      },
      [&](mdl::BrushNode& brushNode) {
        for (const auto* vertex : brushNode.brush().vertices())
        {
          handlePoint(vertex->position());
        }
      },
      [&](mdl::PatchNode& patchNode) {
        for (const auto& controlPoint : patchNode.patch().controlPoints())
        {
          handlePoint(controlPoint.xyz());
        }
      }));

  return center / float(count);
}

float computeCameraOffset(const gl::Camera& camera, const std::vector<mdl::Node*>& nodes)
{
  vm::plane3f frustumPlanes[4];
  camera.frustumPlanes(
    frustumPlanes[0], frustumPlanes[1], frustumPlanes[2], frustumPlanes[3]);

  auto offset = std::numeric_limits<float>::min();
  const auto handlePoint = [&](const vm::vec3d& point, const vm::plane3f& plane) {
    const auto ray = vm::ray3f{camera.position(), -camera.direction()};
    const auto newPlane =
      vm::plane3f{vm::vec3f{point} + 64.0f * plane.normal, plane.normal};
    if (const auto dist = vm::intersect_ray_plane(ray, newPlane); dist && *dist > 0.0f)
    {
      offset = std::max(offset, *dist);
    }
  };

  mdl::Node::visitAll(
    nodes,
    kdl::overload(
      [](auto&& thisLambda, mdl::WorldNode& worldNode) {
        worldNode.visitChildren(thisLambda);
      },
      [](auto&& thisLambda, mdl::LayerNode& layerNode) {
        layerNode.visitChildren(thisLambda);
      },
      [](auto&& thisLambda, mdl::GroupNode& groupNode) {
        groupNode.visitChildren(thisLambda);
      },
      [&](auto&& thisLambda, mdl::EntityNode& entityNode) {
        if (!entityNode.hasChildren())
        {
          for (size_t i = 0u; i < 4u; ++i)
          {
            entityNode.logicalBounds().for_each_vertex(
              [&](const auto& point) { handlePoint(point, frustumPlanes[i]); });
          }
        }
        else
        {
          entityNode.visitChildren(thisLambda);
        }
      },
      [&](mdl::BrushNode& brushNode) {
        for (const auto* vertex : brushNode.brush().vertices())
        {
          for (size_t i = 0u; i < 4u; ++i)
          {
            handlePoint(vertex->position(), frustumPlanes[i]);
          }
        }
      },
      [&](mdl::PatchNode& patchNode) {
        for (const auto& controlPoint : patchNode.patch().controlPoints())
        {
          for (size_t i = 0u; i < 4u; ++i)
          {
            handlePoint(controlPoint.xyz(), frustumPlanes[i]);
          }
        }
      }));

  return offset;
}

} // namespace

vm::vec3f MapView3D::focusCameraOnObjectsPosition(const std::vector<mdl::Node*>& nodes)
{
  const auto newPosition = computeCameraTargetPosition(nodes);

  // act as if the camera were there already:
  const auto oldPosition = m_camera->position();
  m_camera->moveTo(vm::vec3f{newPosition});

  const auto offset = computeCameraOffset(*m_camera, nodes);

  // jump back
  m_camera->moveTo(oldPosition);
  return newPosition - m_camera->direction() * offset;
}

void MapView3D::moveCameraToPosition(const vm::vec3f& position, const bool animate)
{
  if (animate)
  {
    animateCamera(position, m_camera->direction(), m_camera->up(), m_camera->zoom());
  }
  else
  {
    m_camera->moveTo(position);
  }
}

void MapView3D::animateCamera(
  const vm::vec3f& position,
  const vm::vec3f& direction,
  const vm::vec3f& up,
  const float zoom,
  const int duration)
{
  auto animation =
    std::make_unique<CameraAnimation>(*m_camera, position, direction, up, zoom, duration);
  m_animationManager->runAnimation(std::move(animation), true);
}

void MapView3D::moveCameraToCurrentTracePoint()
{
  contract_pre(m_document.isPointFileLoaded());

  if (const auto* pointTrace = m_document.pointTrace())
  {
    const auto position = pointTrace->currentPoint() + vm::vec3f{0.0f, 0.0f, 16.0f};
    const auto direction = pointTrace->currentDirection();
    animateCamera(position, direction, vm::vec3f{0, 0, 1}, m_camera->zoom());
  }
}

void MapView3D::moveCameraToShowPlace(const vm::vec3f& place, const float distance)
{
  // Phase 2C K5: look down at the place at 45 degrees from above it, keeping the camera's
  // heading; K5 fix2: from the distance the panel gives (the core's rule, 128 u for a
  // small problem, a component's size for a large one)
  auto heading = vm::vec3f{m_camera->direction().x(), m_camera->direction().y(), 0.0f};
  heading = vm::squared_length(heading) > 0.0001f ? vm::normalize(heading)
                                                  : vm::vec3f{1.0f, 0.0f, 0.0f};
  const auto position = place - heading * distance + vm::vec3f{0.0f, 0.0f, distance};
  const auto direction = vm::normalize(place - position);
  const auto right = vm::normalize(vm::cross(direction, vm::vec3f{0.0f, 0.0f, 1.0f}));
  animateCamera(position, direction, vm::cross(right, direction), m_camera->zoom());
}

gl::Camera& MapView3D::camera()
{
  return *m_camera;
}

vm::vec3d MapView3D::moveDirection(const vm::direction direction) const
{
  switch (direction)
  {
  case vm::direction::forward: {
    const auto plane = vm::plane3d{vm::vec3d{m_camera->position()}, vm::vec3d{0, 0, 1}};
    const auto projectedDirection =
      plane.project_vector(vm::vec3d{m_camera->direction()});
    if (vm::is_zero(projectedDirection, vm::Cd::almost_zero()))
    {
      // camera is looking straight down or up
      if (m_camera->direction().z() < 0.0f)
      {
        return vm::vec3d{vm::get_abs_max_component_axis(m_camera->up())};
      }
      else
      {
        return vm::vec3d{-vm::get_abs_max_component_axis(m_camera->up())};
      }
    }
    return vm::get_abs_max_component_axis(projectedDirection);
  }
  case vm::direction::backward:
    return -moveDirection(vm::direction::forward);
  case vm::direction::left:
    return -moveDirection(vm::direction::right);
  case vm::direction::right: {
    auto dir = vm::vec3d(vm::get_abs_max_component_axis(m_camera->right()));
    if (dir == moveDirection(vm::direction::forward))
    {
      dir = vm::cross(dir, vm::vec3d{0, 0, 1});
    }
    return dir;
  }
  case vm::direction::up:
    return vm::vec3d{0, 0, 1};
  case vm::direction::down:
    return vm::vec3d{0, 0, -1};
    switchDefault();
  }
}

size_t MapView3D::flipAxis(const vm::direction direction) const
{
  return vm::find_abs_max_component(moveDirection(direction));
}

vm::vec3d MapView3D::computePointEntityPosition(const vm::bbox3d& bounds) const
{
  using namespace mdl::HitFilters;

  const auto& map = m_document.map();

  const auto& grid = map.grid();
  const auto& worldBounds = map.worldBounds();

  const auto& hit = pickResult().first(type(mdl::BrushNode::BrushHitType));
  if (const auto faceHandle = mdl::hitToFaceHandle(hit))
  {
    const auto& face = faceHandle->face();
    return grid.moveDeltaForBounds(face.boundary(), bounds, worldBounds, pickRay());
  }
  else
  {
    const auto newPosition = gl::Camera::defaultPoint(pickRay());
    const auto defCenter = bounds.center();
    return grid.moveDeltaForPoint(defCenter, newPosition - defCenter);
  }
}

ActionContext::Type MapView3D::viewActionContext() const
{
  return ActionContext::View3D;
}
void MapView3D::preRender()
{
  const auto ignoreCameraUpdates = kdl::set_temp{m_ignoreCameraChangeEvents};
  const bool flyActive = m_flyModeHelper->anyKeyDown();
  m_flyModeHelper->pollAndUpdate();
#ifdef TB_ENABLE_LIT_PREVIEW
  // Camera and viewport changes are already pushed by cameraDidChange(), updateViewport(),
  // and showEvent(); only poll here during active fly-mode movement to avoid a paint->render feedback loop.
  if (flyActive)
  {
    syncLitCameraAndViewport();
  }
#endif
}

bool MapView3D::compositeLitBackdrop(render::RenderContext& renderContext)
{
#ifdef TB_ENABLE_LIT_PREVIEW
  if (!m_litBackend || !m_litOverlay || !m_litBackend->isRunning())
  {
    return false;
  }
  bool drew = false;
  m_litBackend->withLatestFrame([&](const lit::LitFrameView& frame) {
    drew = m_litOverlay->draw(renderContext, frame);
  });
  return drew;
#else
  unused(renderContext);
  return false;
#endif
}

render::RenderMode MapView3D::renderMode()
{
  return render::RenderMode::Render3D;
}

std::optional<vm::vec3d> MapView3D::computeGrid3DCursorPosition() const
{
  constexpr double EmptySpaceGridDistance = 128.0;

  if (const auto overridePos = m_toolBox.active3DCursorOverride())
  {
    return overridePos;
  }

  const bool flying = m_flyModeHelper->anyKeyDown();
  const bool ownsMouse = underMouse() || QWidget::mouseGrabber() == this;
  const bool dragging = m_toolBox.dragging() && ownsMouse;
  const bool dropping = m_toolBox.dropping() && underMouse();

  if (!underMouse() && !dragging && !dropping && !flying)
  {
    return std::nullopt;
  }

  if (flying || (dragging && !m_toolBox.draggingNeedsPickResult()))
  {
    const auto ray = underMouse()
                       ? vm::ray3d{m_camera->pickRay(
                           inputState().mouseX(), inputState().mouseY())}
                       : vm::ray3d{m_camera->viewRay()};
    return vm::point_at_distance(ray, EmptySpaceGridDistance);
  }

  using namespace mdl::HitFilters;
  const auto& hit = pickResult().first(type(mdl::nodeHitType()));
  if (hit.isMatch())
  {
    return hit.hitPoint();
  }

  return vm::point_at_distance(pickRay(), EmptySpaceGridDistance);
}

void MapView3D::renderMap(
  render::MapRenderer& renderer,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  renderer.render(renderContext, renderBatch);
  if (m_grid3DRenderer && renderContext.showGrid())
  {
    m_grid3DRenderer->update(
      *m_camera,
      computeGrid3DCursorPosition(),
      renderContext.gridSize(),
      m_document.map().worldBounds());
    m_grid3DRenderer->enqueue(renderBatch);
  }
  renderLightVolumeFills(renderContext, renderBatch);
  renderLightVolumeLines(renderContext, renderBatch);

  const auto& map = m_document.map();
  if (const auto& bounds = map.selectionBounds();
      bounds && renderContext.showSelectionGuide())
  {
    auto boundsRenderer = render::SelectionBoundsRenderer{*bounds};
    boundsRenderer.render(renderContext, renderBatch);

    auto* guideRenderer = new render::BoundsGuideRenderer{};
    guideRenderer->setColor(pref(Preferences::SelectionBoundsColor));
    guideRenderer->setBounds(*bounds);
    renderBatch.addOneShot(guideRenderer);
  }
}

void MapView3D::renderTools(
  MapViewToolBox& /* toolBox */,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  ToolBoxConnector::renderTools(renderContext, renderBatch);
}

void MapView3D::beforePopupMenu()
{
  m_flyModeHelper->resetKeys();
}

void MapView3D::linkCamera(CameraLinkHelper& /* helper */) {}

} // namespace tb::ui
