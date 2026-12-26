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

#include <QImage>
#include <QPoint>
#include <QWidget>

#include "base/NotifierConnection.h"
#include "img/Image.h"
#include "mdl/MaterialAssembler.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>

class QLabel;
class QPushButton;
class QResizeEvent;
class QShowEvent;
class QThreadPool;
class QTimer;

namespace tb::ui
{
class FloatSliderSpinBox;

enum class MaterialPreviewShape
{
  Sphere,
  FlatQuad,
};

/**
 * Interactive lit preview widget for the Material Assembler (D-MA-5).
 * Displays a Sphere or Flat Quad lit by a fixed 3-point studio light rig with
 * LMB orbit and mouse-wheel zoom.
 *
 * When compiled with TB_ENABLE_LIT_PREVIEW and enabled by the user (or when shown
 * with a valid idTech 4 game path and free LitSession slot), renders via headless
 * TbLitLib (tracking linked RBDOOM-3-BFG shaders) using virtual decl reparse and
 * in-memory image overrides. Automatically falls back to a fast built-in CPU
 * GGX/PBR renderer whenever TbLitLib is unavailable, initializing, or held by
 * LitPreviewPanel.
 */
class MaterialAssemblerPreviewWidget : public QWidget
{
  Q_OBJECT
public:
  enum DirtyFlag : uint32_t
  {
    DirtyBaseColor = 1u << 0,
    DirtyNormal = 1u << 1,
    DirtyRmao = 1u << 2,
    DirtyEmissive = 1u << 3,
    DirtyLegacySpec = 1u << 4,
    DirtySpec = 1u << 5,
    DirtyAll = 0x3Fu,
  };

  explicit MaterialAssemblerPreviewWidget(
    std::filesystem::path gamePath, QWidget* parent = nullptr);
  ~MaterialAssemblerPreviewWidget() override;

  MaterialPreviewShape shape() const;
  void setShape(MaterialPreviewShape shape);

  float lightAngleDegrees() const;
  void setLightAngleDegrees(float degrees);

  float lightIntensity() const;
  void setLightIntensity(float intensity);

  bool isEngineLitActive() const;
  void setGamePath(std::filesystem::path gamePath);

  void setReparenting(bool reparenting);
  bool isReparenting() const;

  void setInteractiveDrag(bool dragging);
  int lastSoftwareSize() const { return m_lastSoftwareSize; }

  void updateMaterial(
    const mdl::MaterialAssemblerSpec& spec,
    const mdl::MaterialAssemblerImages& images,
    const std::optional<img::Image>& precomputedRmao = std::nullopt,
    uint32_t dirtyMask = DirtyAll);

  void startEngineLitPreview(bool allowTakeover = false);
  void stopEngineLitPreview();

protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;
  void hideEvent(QHideEvent* event) override;
  void showEvent(QShowEvent* event) override;

private:
  void createGui();
  void stopEngineLitInternal(bool clearWant, bool skipSoftwareFallback = false);
  int desiredSoftwarePreviewSize() const;
  void renderSoftwarePreview();
  void updateStatusBadge();

  std::filesystem::path m_gamePath;
  MaterialPreviewShape m_shape = MaterialPreviewShape::Sphere;

  mdl::MaterialAssemblerSpec m_spec;
  std::optional<img::Image> m_baseColor;
  std::optional<img::Image> m_normal;
  std::optional<img::Image> m_rmao;
  std::optional<img::Image> m_emissive;
  std::optional<img::Image> m_legacySpecular;
  mdl::MaterialAssemblerPresence m_presence;

  float m_yawDeg = -32.0f;
  float m_pitchDeg = 18.0f;
  float m_distance = 220.0f;
  float m_lightAngleDeg = 0.0f;
  float m_lightIntensity = 1.0f;
  bool m_dragging = false;
  bool m_lightDragging = false;
  bool m_interactiveDrag = false;
  bool m_wheelZooming = false;
  bool m_reparenting = false;
  QPoint m_lastMousePos;

  QImage m_displayImage;
  QWidget* m_canvasArea = nullptr;
  QPushButton* m_sphereBtn = nullptr;
  QPushButton* m_quadBtn = nullptr;
  QPushButton* m_engineLitBtn = nullptr;
  FloatSliderSpinBox* m_lightAngleControl = nullptr;
  FloatSliderSpinBox* m_lightIntensityControl = nullptr;
  QLabel* m_statusLabel = nullptr;
  QTimer* m_resizeDebounce = nullptr;
  QTimer* m_snapshotRetryTimer = nullptr;
  QTimer* m_wheelRenderDebounce = nullptr;
  QTimer* m_wheelSettleTimer = nullptr;
  int m_lastSoftwareSize = 240;
  bool m_wantEngineLit = false;
  std::unique_ptr<QThreadPool> m_softwareRenderPool;

  NotifierConnection m_notifierConnection;

#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)
  struct EngineLitBackend;
  std::unique_ptr<EngineLitBackend> m_engineBackend;
  void pushMaterialToEngineBackend(uint32_t dirtyMask = DirtyAll);
  void pushSceneAndCameraToEngineBackend(bool rebuildScene, bool rebuildLights = false);
  bool flushPendingStudioSnapshot();
#endif
};

} // namespace tb::ui
