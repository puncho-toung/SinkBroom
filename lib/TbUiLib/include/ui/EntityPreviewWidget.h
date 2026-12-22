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

#pragma once

#include <QPoint>

#include "base/Color.h"
#include "base/NotifierConnection.h"
#include "gl/PerspectiveCamera.h"
#include "gl/VertexArray.h"
#include "mdl/ModelSpecification.h"
#include "ui/RenderView.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <optional>

class QMouseEvent;
class QWheelEvent;

namespace tb::render
{
class Transformation;
} // namespace tb::render

namespace tb::ui
{
class AppController;
class MapDocument;

struct EntityPreviewState
{
  std::optional<mdl::ModelSpecification> model;
  vm::vec3f scale{1.0f, 1.0f, 1.0f};
  vm::bbox3f bounds{{-16.0f, -16.0f, 0.0f}, {16.0f, 16.0f, 64.0f}};
  Color color{RgbaF{1.0f, 0.5f, 0.0f, 1.0f}};
};

class EntityPreviewWidget : public RenderView
{
  Q_OBJECT
private:
  MapDocument& m_document;
  EntityPreviewState m_state;
  gl::PerspectiveCamera m_camera;

  vm::vec3f m_focusPoint{0.0f, 0.0f, 32.0f};
  float m_distance = 128.0f;
  float m_yawRad = -0.65f;
  float m_pitchRad = 0.35f;

  bool m_dragging = false;
  QPoint m_lastMousePos;
  bool m_definitionsReloading = false;
  bool m_cameraFittedForModel = false;
  bool m_userAdjustedCamera = false;

  gl::VertexArray m_floorGridArray;
  gl::VertexArray m_boundsArray;
  bool m_hasCachedBounds = false;
  vm::bbox3f m_cachedBounds;
  Color m_cachedBoundsColor;

  NotifierConnection m_notifierConnection;

public:
  EntityPreviewWidget(
    AppController& appController, MapDocument& document, QWidget* parent = nullptr);
  ~EntityPreviewWidget() override;

  void setPreviewState(const EntityPreviewState& state);
  const EntityPreviewState& previewState() const;
  void resetCamera();

  void processEvent(const KeyEvent&) override {}
  void processEvent(const MouseEvent&) override {}
  void processEvent(const GestureEvent&) override {}
  void processEvent(const ScrollEvent&) override {}
  void processEvent(const CancelEvent&) override {}

protected:
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;

private:
  bool hasLoadedModelFrame() const;
  void fitCameraToBounds(const vm::bbox3f& bounds, bool resetAngles);
  void updateCameraTransform();
  vm::bbox3f effectiveBounds() const;

  const Color& getBackgroundColor() override;
  void updateViewport(int x, int y, int width, int height) override;
  bool shouldRenderFocusIndicator() const override;
  void renderContents(gl::Gl& gl) override;

  void renderFloorGrid(gl::Gl& gl);
  void renderBoundsBox(gl::Gl& gl);
  void renderEntityModel(gl::Gl& gl, render::Transformation& transformation);
};

} // namespace tb::ui
