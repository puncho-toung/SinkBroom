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
#include <QRect>
#include <QSize>
#include <QString>
#include <QWidget>

#include "img/Image.h"
#include "mdl/MaterialAssembler.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class QComboBox;
class QEvent;
class QLabel;
class QPushButton;
class QResizeEvent;
class QShowEvent;
class QTimer;

#ifdef TB_ENABLE_LIT_PREVIEW
namespace tb::lit
{
class SinkBridgeBackend;
} // namespace tb::lit
#endif

namespace tb::ui
{
class FloatSliderSpinBox;
class MaterialAssemblerSoftwareRenderer;

enum class MaterialPreviewShape
{
  Sphere,
  RoundedCube,
  Cylinder,
  FlatQuad,
};

struct MaterialPreviewBridgeContext
{
  std::filesystem::path gamePath;
  std::string fsGame;
  std::vector<std::filesystem::path> engineCandidates;
};

enum class MaterialPreviewLightingPreset
{
  ThreePoint,
  Sunlight,
  Softbox,
  DarkEmissive,
};

/**
 * Interactive lit preview widget for the Material Assembler (D-MA-5).
 * Displays a Sphere, Rounded Cube, Cylinder, or Flat Quad lit by a configurable
 * studio light rig with LMB orbit, RMB light rotation, wheel zoom, and double-click reset.
 *
 * When compiled with TB_ENABLE_LIT_PREVIEW and a Sink Render Bridge-capable engine is
 * discovered for the active game folder, streams live virtual material declarations and
 * in-memory RGBA8 texture overrides to SinkBridgeBackend for full engine shader parity
 * at native HiDPI resolution with 4x MSAA. Automatically falls back to a built-in
 * anti-aliased CPU PBR renderer (trilinear mipmapping + 4x RGSS + studio IBL + ACES)
 * whenever the bridge is unavailable, connecting, or disabled.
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

  float lightElevationDegrees() const;
  void setLightElevationDegrees(float degrees);

  float lightIntensity() const;
  void setLightIntensity(float intensity);

  MaterialPreviewLightingPreset lightingPreset() const;
  void setLightingPreset(MaterialPreviewLightingPreset preset);

  float uvScale() const;
  void setUvScale(float scale);

  void resetCamera();

  bool isEngineLitActive() const;
  bool isUsingSinkBridge() const;

  void setGamePath(std::filesystem::path gamePath);
  void setBridgeContext(MaterialPreviewBridgeContext context);
  void setAutoStartBridge(bool enabled);

  void setReparenting(bool reparenting);
  bool isReparenting() const;

  void setInteractiveDrag(bool dragging);
  int lastSoftwareSize() const { return m_lastSoftwareSize; }
  QSize lastRenderedFrameSize() const;
  bool isSoftwareAntialiased() const;

  void updateMaterial(
    const mdl::MaterialAssemblerSpec& spec,
    const mdl::MaterialAssemblerImages& images,
    const std::optional<img::Image>& precomputedRmao = std::nullopt,
    uint32_t dirtyMask = DirtyAll);

  void startEngineLitPreview(bool allowTakeover = false);
  void stopEngineLitPreview();

protected:
  bool event(QEvent* event) override;
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;
  void hideEvent(QHideEvent* event) override;
  void showEvent(QShowEvent* event) override;

private:
  void createGui();
  void stopEngineLitInternal(bool clearWant, bool skipSoftwareFallback = false);
  QRect canvasLogicalRect() const;
  QSize desiredSoftwarePreviewDimensions() const;
  bool isInteracting() const;
  void onInteractionSettled();
  void syncSoftwareRendererMips();
  void renderSoftwarePreview();
  void updateStatusBadge();
  void updateShapeButtons();

  std::filesystem::path m_gamePath;
  MaterialPreviewBridgeContext m_bridgeContext;
  MaterialPreviewShape m_shape = MaterialPreviewShape::Sphere;
  MaterialPreviewLightingPreset m_lightingPreset = MaterialPreviewLightingPreset::ThreePoint;
  float m_uvScale = 1.0f;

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
  float m_lightElevationDeg = 0.0f;
  float m_lightIntensity = 1.0f;
  bool m_dragging = false;
  bool m_lightDragging = false;
  bool m_lightViewportDragging = false;
  bool m_interactiveDrag = false;
  bool m_wheelZooming = false;
  bool m_reparenting = false;
  QPoint m_lastMousePos;

  std::unique_ptr<MaterialAssemblerSoftwareRenderer> m_softwareRenderer;
  uint32_t m_softwareMipDirtyMask = DirtyAll;
  QImage m_displayImage;
  QSize m_lastSoftwareFrameSize;
  bool m_lastSoftwareAntialiased = false;
  int m_lastSoftwareSize = 256;

  QWidget* m_canvasArea = nullptr;
  QPushButton* m_sphereBtn = nullptr;
  QPushButton* m_cubeBtn = nullptr;
  QPushButton* m_cylinderBtn = nullptr;
  QPushButton* m_quadBtn = nullptr;
  QComboBox* m_uvScaleCombo = nullptr;
  QPushButton* m_resetCameraBtn = nullptr;
  QComboBox* m_lightPresetCombo = nullptr;
  FloatSliderSpinBox* m_lightAngleControl = nullptr;
  FloatSliderSpinBox* m_lightElevationControl = nullptr;
  FloatSliderSpinBox* m_lightIntensityControl = nullptr;
  QLabel* m_statusLabel = nullptr;
  QTimer* m_resizeDebounce = nullptr;
  QTimer* m_snapshotRetryTimer = nullptr;
  QTimer* m_wheelRenderDebounce = nullptr;
  QTimer* m_wheelSettleTimer = nullptr;
  bool m_wantEngineLit = false;
  bool m_autoStartBridge = true;
  bool m_userStoppedBridge = false;

#ifdef TB_ENABLE_LIT_PREVIEW
  void startEngineLitWithExecutable(const std::filesystem::path& exePath);
  QSize desiredBridgePhysicalSize() const;
  void applyBridgeStudioCvars();
  void pushMaterialToBridge(uint32_t dirtyMask = DirtyAll);
  void pushStudioSnapshotToBridge(bool initial);
  void pushPreviewMeshToBridge();
  void pushCameraToBridge();
  void syncBridgeViewportSize();

  QPushButton* m_animateBtn = nullptr;
  QPushButton* m_engineLitBtn = nullptr;
  QTimer* m_hiddenTeardownTimer = nullptr;
  std::shared_ptr<lit::SinkBridgeBackend> m_bridgeBackend;
  std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
  std::uint64_t m_bridgeGeneration = 0;
  std::uint64_t m_bridgeSnapshotSeq = 0;
  bool m_bridgeConnected = false;
  bool m_bridgeHasFrame = false;
  bool m_bridgeInitialSynced = false;
  bool m_bridgePendingSnapshot = false;
  bool m_bridgeAutoStartSuppressed = false;
  bool m_animateShaders = false;
  std::optional<bool> m_lastBridgeDispAlpha;
  QString m_bridgeStatusDetail;
  std::string m_lastBridgeMtrText;
  QSize m_lastBridgeFrameSize;
#endif
};

} // namespace tb::ui
