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

#include "ui/MaterialAssemblerPreviewWidget.h"

#include "MaterialAssemblerSoftwareRenderer.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include "ui/FloatSliderSpinBox.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

#ifdef TB_ENABLE_LIT_PREVIEW
#include <QApplication>

#include "img/ImageFilters.h"
#include "lit/MaterialPreviewScene.h"
#include "lit/SinkBridgeBackend.h"
#include "sink_render_bridge.h"
#include "ui/QPathUtils.h"
#include "ui/SystemPaths.h"

#include <cctype>
#include <fmt/format.h>
#endif

namespace tb::ui
{
namespace
{

constexpr float DefaultYawDeg = -32.0f;
constexpr float DefaultPitchDeg = 18.0f;
constexpr float DefaultDistance = 220.0f;

constexpr int SoftwareMinMaxDim = 256;
constexpr int SoftwareMaxDim = 1024;
constexpr int SoftwareMinAxisDim = 128;
constexpr int SoftwareInteractiveMaxDim = 192;

float wrapDegrees180(float deg)
{
  while (deg > 180.0f)
  {
    deg -= 360.0f;
  }
  while (deg < -180.0f)
  {
    deg += 360.0f;
  }
  return deg;
}

#ifdef TB_ENABLE_LIT_PREVIEW
// Equivalent 4:3 horizontal FOV for an exact 45 deg vertical FOV under computeSinkFov():
// 2 * atan((4/3) * tan(22.5 deg)) ~= 57.8224 deg, matching Software PBR's 45 deg vertical FOV.
constexpr float PreviewBridgeFov43Deg = 57.8224f;
constexpr int BridgeHiddenTeardownMs = 45000;
constexpr const char* VirtualPreviewDeclName = "textures/_tb_ma/preview";
constexpr std::uint64_t PreviewMeshHandle = 1u;
constexpr size_t MaxBridgeTextureDim = 2048u;
constexpr int BridgeMinDim = 128;
constexpr int BridgeMaxDim = 2048;

bool advancedRawTextDeclaresStage(const std::string& raw)
{
  if (raw.find('{') != std::string::npos)
  {
    return true;
  }
  std::string lower;
  lower.reserve(raw.size());
  for (const unsigned char ch : raw)
  {
    lower.push_back(static_cast<char>(std::tolower(ch)));
  }
  return lower.find("basecolormap") != std::string::npos
         || lower.find("diffusemap") != std::string::npos
         || lower.find("map ") != std::string::npos
         || lower.find("map\t") != std::string::npos
         || lower.find("blend ") != std::string::npos
         || lower.find("blend\t") != std::string::npos;
}

std::atomic<std::uint64_t> g_nextBridgeGeneration{1};

lit::MaterialPreviewGeometryKind toLitGeometryKind(const MaterialPreviewShape shape)
{
  switch (shape)
  {
  case MaterialPreviewShape::Sphere:
    return lit::MaterialPreviewGeometryKind::Sphere;
  case MaterialPreviewShape::RoundedCube:
    return lit::MaterialPreviewGeometryKind::RoundedCube;
  case MaterialPreviewShape::Cylinder:
    return lit::MaterialPreviewGeometryKind::Cylinder;
  case MaterialPreviewShape::FlatQuad:
    return lit::MaterialPreviewGeometryKind::FlatQuad;
  }
  return lit::MaterialPreviewGeometryKind::Sphere;
}

lit::StudioLightPreset toLitLightPreset(const MaterialPreviewLightingPreset preset)
{
  switch (preset)
  {
  case MaterialPreviewLightingPreset::ThreePoint:
    return lit::StudioLightPreset::ThreePoint;
  case MaterialPreviewLightingPreset::Sunlight:
    return lit::StudioLightPreset::Sunlight;
  case MaterialPreviewLightingPreset::Softbox:
    return lit::StudioLightPreset::Softbox;
  case MaterialPreviewLightingPreset::DarkEmissive:
    return lit::StudioLightPreset::DarkEmissive;
  }
  return lit::StudioLightPreset::ThreePoint;
}
#endif

} // namespace

MaterialAssemblerPreviewWidget::MaterialAssemblerPreviewWidget(
  std::filesystem::path gamePath, QWidget* parent)
  : QWidget{parent}
  , m_gamePath{std::move(gamePath)}
  , m_softwareRenderer{std::make_unique<MaterialAssemblerSoftwareRenderer>()}
{
  m_bridgeContext.gamePath = m_gamePath;
  setMinimumSize(260, 280);
  createGui();

  renderSoftwarePreview();
  updateStatusBadge();
}

MaterialAssemblerPreviewWidget::~MaterialAssemblerPreviewWidget()
{
#ifdef TB_ENABLE_LIT_PREVIEW
  m_alive->store(false, std::memory_order_release);
#endif
  if (m_resizeDebounce)
  {
    m_resizeDebounce->stop();
  }
  if (m_snapshotRetryTimer)
  {
    m_snapshotRetryTimer->stop();
  }
  if (m_wheelRenderDebounce)
  {
    m_wheelRenderDebounce->stop();
  }
  if (m_wheelSettleTimer)
  {
    m_wheelSettleTimer->stop();
  }
#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_hiddenTeardownTimer)
  {
    m_hiddenTeardownTimer->stop();
  }
#endif
  stopEngineLitInternal(true, true);
}

void MaterialAssemblerPreviewWidget::createGui()
{
  auto* topBarWidget = new QWidget{this};
  topBarWidget->setMinimumWidth(0);
  topBarWidget->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  auto* topBar = new QHBoxLayout{topBarWidget};
  topBar->setContentsMargins(4, 3, 4, 3);
  topBar->setSpacing(3);

  const auto makeShapeBtn = [&](const QString& label, const MaterialPreviewShape s) {
    auto* btn = new QPushButton{label, topBarWidget};
    btn->setCheckable(true);
    btn->setChecked(s == m_shape);
    btn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    btn->setStyleSheet(QStringLiteral("QPushButton { padding: 2px 6px; min-width: 0px; }"));
    connect(btn, &QPushButton::clicked, this, [this, s]() { setShape(s); });
    return btn;
  };

  m_sphereBtn = makeShapeBtn(tr("Sphere"), MaterialPreviewShape::Sphere);
  m_cubeBtn = makeShapeBtn(tr("Cube"), MaterialPreviewShape::RoundedCube);
  m_cylinderBtn = makeShapeBtn(tr("Cylinder"), MaterialPreviewShape::Cylinder);
  m_quadBtn = makeShapeBtn(tr("Flat Quad"), MaterialPreviewShape::FlatQuad);

  m_uvScaleCombo = new QComboBox{topBarWidget};
  m_uvScaleCombo->setObjectName(QStringLiteral("MaterialAssemblerPreview_UvScaleCombo"));
  m_uvScaleCombo->addItem(tr("1x"), 1.0);
  m_uvScaleCombo->addItem(tr("2x"), 2.0);
  m_uvScaleCombo->addItem(tr("4x"), 4.0);
  m_uvScaleCombo->setToolTip(tr("Texture UV tiling scale"));
  m_uvScaleCombo->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  connect(
    m_uvScaleCombo,
    qOverload<int>(&QComboBox::currentIndexChanged),
    this,
    [this](const int idx) {
      if (idx >= 0 && m_uvScaleCombo)
      {
        setUvScale(static_cast<float>(m_uvScaleCombo->itemData(idx).toDouble()));
      }
    });

  m_resetCameraBtn = new QPushButton{tr("Reset"), topBarWidget};
  m_resetCameraBtn->setObjectName(QStringLiteral("MaterialAssemblerPreview_ResetCameraButton"));
  m_resetCameraBtn->setToolTip(tr("Reset camera orbit and zoom (or double-click canvas)"));
  m_resetCameraBtn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
  m_resetCameraBtn->setStyleSheet(
    QStringLiteral("QPushButton { padding: 2px 6px; min-width: 0px; }"));
  connect(m_resetCameraBtn, &QPushButton::clicked, this, [this]() { resetCamera(); });

  topBar->addWidget(m_sphereBtn);
  topBar->addWidget(m_cubeBtn);
  topBar->addWidget(m_cylinderBtn);
  topBar->addWidget(m_quadBtn);
  topBar->addWidget(m_uvScaleCombo);
  topBar->addWidget(m_resetCameraBtn);
  topBar->addStretch(1);

#ifdef TB_ENABLE_LIT_PREVIEW
  m_animateBtn = new QPushButton{tr("Animate"), topBarWidget};
  m_animateBtn->setObjectName(QStringLiteral("MaterialAssemblerPreview_AnimateButton"));
  m_animateBtn->setCheckable(true);
  m_animateBtn->setChecked(false);
  m_animateBtn->setToolTip(tr("Advance engine time for animated material stages"));
  m_animateBtn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
  m_animateBtn->setStyleSheet(
    QStringLiteral("QPushButton { padding: 2px 6px; min-width: 0px; }"));
  connect(m_animateBtn, &QPushButton::clicked, this, [this](const bool checked) {
    m_animateShaders = checked;
    if (m_bridgeBackend)
    {
      m_bridgeBackend->setFxPlaying(m_animateShaders);
    }
  });
  topBar->addWidget(m_animateBtn);

  m_engineLitBtn = new QPushButton{tr("Sink Bridge"), topBarWidget};
  m_engineLitBtn->setObjectName(QStringLiteral("MaterialAssemblerPreview_SinkBridgeButton"));
  m_engineLitBtn->setCheckable(true);
  m_engineLitBtn->setToolTip(
    tr("Toggle live Sink Render Bridge engine-parity preview (4x MSAA, native HiDPI)"));
  m_engineLitBtn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
  m_engineLitBtn->setStyleSheet(
    QStringLiteral("QPushButton { padding: 2px 6px; min-width: 0px; }"));
  connect(m_engineLitBtn, &QPushButton::clicked, this, [this](const bool checked) {
    if (checked)
    {
      startEngineLitPreview(true);
    }
    else
    {
      stopEngineLitPreview();
    }
  });
  topBar->addWidget(m_engineLitBtn);
#endif

  m_canvasArea = new QWidget{this};
  m_canvasArea->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  m_canvasArea->setAttribute(Qt::WA_NoSystemBackground, true);
  m_canvasArea->setCursor(Qt::OpenHandCursor);

  // Compact 2-row studio lighting controls panel sitting over the dark viewport.
  // Scope dark background strictly to the container ID so descendant controls retain
  // readable theme styling across all palettes (including Ossuary).
  auto* lightPanel = new QWidget{this};
  lightPanel->setObjectName(QStringLiteral("MaterialAssemblerPreview_LightPanel"));
  lightPanel->setMinimumWidth(0);
  lightPanel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  lightPanel->setAttribute(Qt::WA_StyledBackground, true);
  lightPanel->setStyleSheet(
    QStringLiteral(
      "#MaterialAssemblerPreview_LightPanel { background: rgba(28, 31, 37, 220); }"
      "#MaterialAssemblerPreview_LightPanel QLabel { color: #e2e6ec; background: transparent; }"));
  auto* lightGrid = new QGridLayout{lightPanel};
  lightGrid->setContentsMargins(6, 3, 6, 3);
  lightGrid->setHorizontalSpacing(6);
  lightGrid->setVerticalSpacing(2);

  m_lightPresetCombo = new QComboBox{lightPanel};
  m_lightPresetCombo->setObjectName(
    QStringLiteral("MaterialAssemblerPreview_LightingPresetCombo"));
  m_lightPresetCombo->addItem(
    tr("Studio 3-Point"), static_cast<int>(MaterialPreviewLightingPreset::ThreePoint));
  m_lightPresetCombo->addItem(
    tr("Sunlight"), static_cast<int>(MaterialPreviewLightingPreset::Sunlight));
  m_lightPresetCombo->addItem(
    tr("Softbox"), static_cast<int>(MaterialPreviewLightingPreset::Softbox));
  m_lightPresetCombo->addItem(
    tr("Dark / Emissive"), static_cast<int>(MaterialPreviewLightingPreset::DarkEmissive));
  m_lightPresetCombo->setToolTip(tr("Select studio lighting rig preset"));
  m_lightPresetCombo->setMinimumContentsLength(6);
  m_lightPresetCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  m_lightPresetCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  connect(
    m_lightPresetCombo,
    qOverload<int>(&QComboBox::currentIndexChanged),
    this,
    [this](const int idx) {
      if (idx >= 0 && m_lightPresetCombo)
      {
        setLightingPreset(
          static_cast<MaterialPreviewLightingPreset>(m_lightPresetCombo->itemData(idx).toInt()));
      }
    });

  m_lightAngleControl = new FloatSliderSpinBox{-180.0, 180.0, 1.0, 0.0, 0, lightPanel};
  m_lightAngleControl->setSuffix(QString::fromUtf8("\u00B0"));
  m_lightAngleControl->setControlToolTip(
    tr("Rotate the preview studio light rig azimuth (-180\u00B0 to +180\u00B0; or RMB drag)"));
  m_lightAngleControl->slider()->setObjectName("MaterialAssemblerPreview_LightAngleSlider");
  m_lightAngleControl->slider()->setMinimumWidth(32);
  m_lightAngleControl->spinBox()->setObjectName("MaterialAssemblerPreview_LightAngleSpin");
  m_lightAngleControl->spinBox()->setFixedWidth(56);

  m_lightElevationControl = new FloatSliderSpinBox{-60.0, 80.0, 1.0, 0.0, 0, lightPanel};
  m_lightElevationControl->setSuffix(QString::fromUtf8("\u00B0"));
  m_lightElevationControl->setControlToolTip(
    tr("Tilt studio light rig elevation (-60\u00B0 to +80\u00B0; or RMB drag vertically)"));
  m_lightElevationControl->slider()->setObjectName("MaterialAssemblerPreview_LightElevationSlider");
  m_lightElevationControl->slider()->setMinimumWidth(32);
  m_lightElevationControl->spinBox()->setObjectName("MaterialAssemblerPreview_LightElevationSpin");
  m_lightElevationControl->spinBox()->setFixedWidth(56);

  m_lightIntensityControl = new FloatSliderSpinBox{0.0, 4.0, 0.05, 1.0, 2, lightPanel};
  m_lightIntensityControl->setSuffix(tr("x"));
  m_lightIntensityControl->setControlToolTip(
    tr("Scale studio light intensity (0.00x = dark for inspecting Emissive maps)"));
  m_lightIntensityControl->slider()->setObjectName("MaterialAssemblerPreview_LightIntensitySlider");
  m_lightIntensityControl->slider()->setMinimumWidth(32);
  m_lightIntensityControl->spinBox()->setObjectName("MaterialAssemblerPreview_LightIntensitySpin");
  m_lightIntensityControl->spinBox()->setFixedWidth(56);

  auto* resetLightBtn = new QToolButton{lightPanel};
  resetLightBtn->setText(tr("Reset"));
  resetLightBtn->setToolTip(
    tr("Reset lighting preset (Studio 3-Point), angle (0\u00B0), elevation (0\u00B0), and intensity (1.00x)"));
  connect(resetLightBtn, &QToolButton::clicked, this, [this]() {
    setLightingPreset(MaterialPreviewLightingPreset::ThreePoint);
    setLightAngleDegrees(0.0f);
    setLightElevationDegrees(0.0f);
    setLightIntensity(1.0f);
  });

  auto* presetLbl = new QLabel{tr("Preset:"), lightPanel};
  auto* angleLbl = new QLabel{tr("Angle:"), lightPanel};
  auto* elevLbl = new QLabel{tr("Elevation:"), lightPanel};
  auto* intensityLbl = new QLabel{tr("Intensity:"), lightPanel};

  lightGrid->addWidget(presetLbl, 0, 0);
  lightGrid->addWidget(m_lightPresetCombo, 0, 1);
  lightGrid->addWidget(angleLbl, 0, 2);
  lightGrid->addWidget(m_lightAngleControl, 0, 3);
  lightGrid->addWidget(resetLightBtn, 0, 4, 2, 1, Qt::AlignVCenter);
  lightGrid->addWidget(elevLbl, 1, 0);
  lightGrid->addWidget(m_lightElevationControl, 1, 1);
  lightGrid->addWidget(intensityLbl, 1, 2);
  lightGrid->addWidget(m_lightIntensityControl, 1, 3);
  lightGrid->setColumnStretch(1, 1);
  lightGrid->setColumnStretch(3, 1);

  connect(
    m_lightAngleControl,
    &FloatSliderSpinBox::valueChanged,
    this,
    [this](const double val) { setLightAngleDegrees(static_cast<float>(val)); });
  connect(
    m_lightElevationControl,
    &FloatSliderSpinBox::valueChanged,
    this,
    [this](const double val) { setLightElevationDegrees(static_cast<float>(val)); });
  connect(
    m_lightIntensityControl,
    &FloatSliderSpinBox::valueChanged,
    this,
    [this](const double val) { setLightIntensity(static_cast<float>(val)); });

  const auto onLightPress = [this]() { m_lightDragging = true; };
  const auto onLightRelease = [this]() {
    m_lightDragging = false;
    onInteractionSettled();
  };
  connect(m_lightAngleControl, &FloatSliderSpinBox::sliderPressed, this, onLightPress);
  connect(m_lightAngleControl, &FloatSliderSpinBox::sliderReleased, this, onLightRelease);
  connect(m_lightElevationControl, &FloatSliderSpinBox::sliderPressed, this, onLightPress);
  connect(m_lightElevationControl, &FloatSliderSpinBox::sliderReleased, this, onLightRelease);
  connect(m_lightIntensityControl, &FloatSliderSpinBox::sliderPressed, this, onLightPress);
  connect(m_lightIntensityControl, &FloatSliderSpinBox::sliderReleased, this, onLightRelease);

  // Status label sits directly over paintEvent()'s dark studio viewport (#16181c).
  m_statusLabel = new QLabel{this};
  m_statusLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  m_statusLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  m_statusLabel->setStyleSheet(
    QStringLiteral(
      "QLabel { color: #c0c7d1; background: transparent; font-size: 11px; padding: 2px 6px; }"));

  m_resizeDebounce = new QTimer{this};
  m_resizeDebounce->setSingleShot(true);
  m_resizeDebounce->setInterval(90);
  connect(m_resizeDebounce, &QTimer::timeout, this, [this]() {
    if (!isUsingSinkBridge())
    {
      const QSize target = desiredSoftwarePreviewDimensions();
      if (target != m_lastSoftwareFrameSize || !m_lastSoftwareAntialiased)
      {
        renderSoftwarePreview();
        update();
      }
    }
  });

  m_snapshotRetryTimer = new QTimer{this};
  m_snapshotRetryTimer->setSingleShot(true);
  m_snapshotRetryTimer->setInterval(16);
#ifdef TB_ENABLE_LIT_PREVIEW
  connect(m_snapshotRetryTimer, &QTimer::timeout, this, [this]() {
    if (m_bridgeBackend && m_bridgeInitialSynced && m_bridgePendingSnapshot)
    {
      pushStudioSnapshotToBridge(false);
    }
  });
#endif

  m_wheelRenderDebounce = new QTimer{this};
  m_wheelRenderDebounce->setSingleShot(true);
  m_wheelRenderDebounce->setInterval(16);
  connect(m_wheelRenderDebounce, &QTimer::timeout, this, [this]() {
    if (!isUsingSinkBridge())
    {
      renderSoftwarePreview();
      update();
    }
  });

  m_wheelSettleTimer = new QTimer{this};
  m_wheelSettleTimer->setSingleShot(true);
  m_wheelSettleTimer->setInterval(120);
  connect(m_wheelSettleTimer, &QTimer::timeout, this, [this]() {
    m_wheelZooming = false;
    onInteractionSettled();
  });

#ifdef TB_ENABLE_LIT_PREVIEW
  m_hiddenTeardownTimer = new QTimer{this};
  m_hiddenTeardownTimer->setSingleShot(true);
  m_hiddenTeardownTimer->setInterval(BridgeHiddenTeardownMs);
  connect(m_hiddenTeardownTimer, &QTimer::timeout, this, [this]() {
    if (!isVisible() && !m_reparenting && m_bridgeBackend)
    {
      // Release Sink subprocess + VRAM when hidden for an extended period while
      // keeping m_userStoppedBridge false so showEvent seamlessly restarts it.
      stopEngineLitInternal(false, true);
    }
  });
#endif

  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  layout->addWidget(topBarWidget);
  layout->addWidget(m_canvasArea, 1);
  layout->addWidget(lightPanel);
  layout->addWidget(m_statusLabel);
  setLayout(layout);
}

void MaterialAssemblerPreviewWidget::updateShapeButtons()
{
  if (m_sphereBtn)
  {
    m_sphereBtn->setChecked(m_shape == MaterialPreviewShape::Sphere);
  }
  if (m_cubeBtn)
  {
    m_cubeBtn->setChecked(m_shape == MaterialPreviewShape::RoundedCube);
  }
  if (m_cylinderBtn)
  {
    m_cylinderBtn->setChecked(m_shape == MaterialPreviewShape::Cylinder);
  }
  if (m_quadBtn)
  {
    m_quadBtn->setChecked(m_shape == MaterialPreviewShape::FlatQuad);
  }
}

MaterialPreviewShape MaterialAssemblerPreviewWidget::shape() const
{
  return m_shape;
}

void MaterialAssemblerPreviewWidget::setShape(const MaterialPreviewShape shape)
{
  if (m_shape == shape)
  {
    return;
  }
  m_shape = shape;
  updateShapeButtons();
#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_bridgeBackend && m_bridgeInitialSynced)
  {
    pushPreviewMeshToBridge();
  }
#endif
  if (!isUsingSinkBridge())
  {
    renderSoftwarePreview();
  }
  update();
}

float MaterialAssemblerPreviewWidget::lightAngleDegrees() const
{
  return m_lightAngleDeg;
}

void MaterialAssemblerPreviewWidget::setLightAngleDegrees(const float degrees)
{
  const float clamped = std::clamp(degrees, -180.0f, 180.0f);
  if (std::abs(clamped - m_lightAngleDeg) < 1e-4f)
  {
    return;
  }
  m_lightAngleDeg = clamped;
  if (m_lightAngleControl)
  {
    const auto block = QSignalBlocker{m_lightAngleControl};
    m_lightAngleControl->setValue(static_cast<double>(clamped));
  }
#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_bridgeBackend && m_bridgeInitialSynced)
  {
    pushStudioSnapshotToBridge(false);
  }
#endif
  if (!isUsingSinkBridge())
  {
    renderSoftwarePreview();
  }
  update();
}

float MaterialAssemblerPreviewWidget::lightElevationDegrees() const
{
  return m_lightElevationDeg;
}

void MaterialAssemblerPreviewWidget::setLightElevationDegrees(const float degrees)
{
  const float clamped = std::clamp(degrees, -60.0f, 80.0f);
  if (std::abs(clamped - m_lightElevationDeg) < 1e-4f)
  {
    return;
  }
  m_lightElevationDeg = clamped;
  if (m_lightElevationControl)
  {
    const auto block = QSignalBlocker{m_lightElevationControl};
    m_lightElevationControl->setValue(static_cast<double>(clamped));
  }
#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_bridgeBackend && m_bridgeInitialSynced)
  {
    pushStudioSnapshotToBridge(false);
  }
#endif
  if (!isUsingSinkBridge())
  {
    renderSoftwarePreview();
  }
  update();
}

float MaterialAssemblerPreviewWidget::lightIntensity() const
{
  return m_lightIntensity;
}

void MaterialAssemblerPreviewWidget::setLightIntensity(const float intensity)
{
  const float clamped = std::clamp(intensity, 0.0f, 4.0f);
  if (std::abs(clamped - m_lightIntensity) < 1e-4f)
  {
    return;
  }
  m_lightIntensity = clamped;
  if (m_lightIntensityControl)
  {
    const auto block = QSignalBlocker{m_lightIntensityControl};
    m_lightIntensityControl->setValue(static_cast<double>(clamped));
  }
#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_bridgeBackend && m_bridgeInitialSynced)
  {
    pushStudioSnapshotToBridge(false);
  }
#endif
  if (!isUsingSinkBridge())
  {
    renderSoftwarePreview();
  }
  update();
}

MaterialPreviewLightingPreset MaterialAssemblerPreviewWidget::lightingPreset() const
{
  return m_lightingPreset;
}

void MaterialAssemblerPreviewWidget::setLightingPreset(
  const MaterialPreviewLightingPreset preset)
{
  if (m_lightingPreset == preset)
  {
    return;
  }
  m_lightingPreset = preset;
  if (m_lightPresetCombo)
  {
    const auto block = QSignalBlocker{m_lightPresetCombo};
    const int idx = m_lightPresetCombo->findData(static_cast<int>(preset));
    if (idx >= 0)
    {
      m_lightPresetCombo->setCurrentIndex(idx);
    }
  }
#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_bridgeBackend && m_bridgeInitialSynced)
  {
    m_bridgeBackend->setCvar(
      "r_forceAmbient",
      m_lightingPreset == MaterialPreviewLightingPreset::DarkEmissive ? "0.04" : "0.25");
    pushStudioSnapshotToBridge(false);
  }
#endif
  if (!isUsingSinkBridge())
  {
    renderSoftwarePreview();
  }
  update();
}

float MaterialAssemblerPreviewWidget::uvScale() const
{
  return m_uvScale;
}

void MaterialAssemblerPreviewWidget::setUvScale(const float scale)
{
  const float clamped = std::clamp(scale, 0.25f, 16.0f);
  if (std::abs(clamped - m_uvScale) < 1e-4f)
  {
    return;
  }
  m_uvScale = clamped;
  if (m_uvScaleCombo)
  {
    const auto block = QSignalBlocker{m_uvScaleCombo};
    for (int i = 0; i < m_uvScaleCombo->count(); ++i)
    {
      if (std::abs(static_cast<float>(m_uvScaleCombo->itemData(i).toDouble()) - clamped) < 1e-3f)
      {
        m_uvScaleCombo->setCurrentIndex(i);
        break;
      }
    }
  }
#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_bridgeBackend && m_bridgeInitialSynced)
  {
    pushPreviewMeshToBridge();
  }
#endif
  if (!isUsingSinkBridge())
  {
    renderSoftwarePreview();
  }
  update();
}

void MaterialAssemblerPreviewWidget::resetCamera()
{
  m_yawDeg = DefaultYawDeg;
  m_pitchDeg = DefaultPitchDeg;
  m_distance = DefaultDistance;
#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_bridgeBackend)
  {
    pushCameraToBridge();
  }
#endif
  if (!isUsingSinkBridge())
  {
    renderSoftwarePreview();
  }
  update();
}

bool MaterialAssemblerPreviewWidget::isEngineLitActive() const
{
#ifdef TB_ENABLE_LIT_PREVIEW
  return m_bridgeBackend != nullptr && m_bridgeConnected;
#else
  return false;
#endif
}

bool MaterialAssemblerPreviewWidget::isUsingSinkBridge() const
{
#ifdef TB_ENABLE_LIT_PREVIEW
  return m_bridgeBackend != nullptr && m_bridgeConnected && m_bridgeHasFrame;
#else
  return false;
#endif
}

QSize MaterialAssemblerPreviewWidget::lastRenderedFrameSize() const
{
#ifdef TB_ENABLE_LIT_PREVIEW
  if (isUsingSinkBridge() && m_lastBridgeFrameSize.isValid())
  {
    return m_lastBridgeFrameSize;
  }
#endif
  return m_lastSoftwareFrameSize;
}

bool MaterialAssemblerPreviewWidget::isSoftwareAntialiased() const
{
  return m_lastSoftwareAntialiased;
}

void MaterialAssemblerPreviewWidget::setAutoStartBridge(const bool enabled)
{
  m_autoStartBridge = enabled;
}

void MaterialAssemblerPreviewWidget::setGamePath(std::filesystem::path gamePath)
{
  auto ctx = m_bridgeContext;
  ctx.gamePath = std::move(gamePath);
  setBridgeContext(std::move(ctx));
}

void MaterialAssemblerPreviewWidget::setBridgeContext(
  MaterialPreviewBridgeContext context)
{
  const bool gamePathChanged = (context.gamePath != m_bridgeContext.gamePath);
  const bool fsGameChanged = (context.fsGame != m_bridgeContext.fsGame);

  m_bridgeContext = std::move(context);
  m_gamePath = m_bridgeContext.gamePath;

#ifdef TB_ENABLE_LIT_PREVIEW
  if (gamePathChanged || fsGameChanged)
  {
    m_bridgeAutoStartSuppressed = false;
  }
  if (m_bridgeBackend && (gamePathChanged || fsGameChanged))
  {
    const bool shouldRestart = !m_bridgeContext.gamePath.empty() && isVisible();
    stopEngineLitInternal(false, false);
    if (shouldRestart)
    {
      startEngineLitPreview(false);
    }
  }
  else if (
    !m_bridgeBackend && isVisible() && m_autoStartBridge && !m_userStoppedBridge
    && !m_bridgeAutoStartSuppressed && !m_bridgeContext.gamePath.empty())
  {
    const auto discovery = lit::discoverSinkBridgeInFolder(
      m_bridgeContext.gamePath, m_bridgeContext.engineCandidates);
    if (discovery.status == lit::SinkBridgeDiscoveryStatus::Found)
    {
      startEngineLitWithExecutable(discovery.exePath);
    }
  }
#else
  (void)gamePathChanged;
  (void)fsGameChanged;
#endif

  updateStatusBadge();
}

void MaterialAssemblerPreviewWidget::setReparenting(const bool reparenting)
{
  m_reparenting = reparenting;
}

bool MaterialAssemblerPreviewWidget::isReparenting() const
{
  return m_reparenting;
}

bool MaterialAssemblerPreviewWidget::isInteracting() const
{
  return m_dragging || m_lightDragging || m_lightViewportDragging || m_interactiveDrag
         || m_wheelZooming;
}

void MaterialAssemblerPreviewWidget::onInteractionSettled()
{
  if (isInteracting() || isUsingSinkBridge())
  {
    return;
  }
  const QSize settledSize = desiredSoftwarePreviewDimensions();
  if (!m_lastSoftwareAntialiased || m_lastSoftwareFrameSize != settledSize)
  {
    renderSoftwarePreview();
    update();
  }
}

void MaterialAssemblerPreviewWidget::setInteractiveDrag(const bool dragging)
{
  if (m_interactiveDrag == dragging)
  {
    return;
  }
  m_interactiveDrag = dragging;
  if (!m_interactiveDrag)
  {
    onInteractionSettled();
  }
}

void MaterialAssemblerPreviewWidget::updateMaterial(
  const mdl::MaterialAssemblerSpec& spec,
  const mdl::MaterialAssemblerImages& images,
  const std::optional<img::Image>& precomputedRmao,
  const uint32_t dirtyMask)
{
  m_spec = spec;
  if ((dirtyMask & DirtyBaseColor) != 0u)
  {
    m_baseColor =
      mdl::resolveFilteredSlotImage(spec, images, mdl::MaterialComponentSlot::BaseColor);
    m_softwareMipDirtyMask |= DirtyBaseColor;
  }
  if ((dirtyMask & DirtyNormal) != 0u)
  {
    m_normal =
      mdl::resolveFilteredSlotImage(spec, images, mdl::MaterialComponentSlot::Normal);
    m_softwareMipDirtyMask |= DirtyNormal;
  }
  if ((dirtyMask & DirtyRmao) != 0u)
  {
    m_rmao = precomputedRmao.has_value() ? precomputedRmao
                                         : mdl::resolveEffectiveRmaoImage(spec, images);
    m_softwareMipDirtyMask |= DirtyRmao;
  }
  if ((dirtyMask & DirtyEmissive) != 0u)
  {
    m_emissive =
      mdl::resolveFilteredSlotImage(spec, images, mdl::MaterialComponentSlot::Emissive);
    m_softwareMipDirtyMask |= DirtyEmissive;
  }
  if ((dirtyMask & DirtyLegacySpec) != 0u)
  {
    m_legacySpecular = mdl::resolveFilteredSlotImage(
      spec, images, mdl::MaterialComponentSlot::LegacySpecular);
    m_softwareMipDirtyMask |= DirtyLegacySpec;
  }
  m_presence = images.presence(spec);

#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_bridgeBackend && m_bridgeInitialSynced)
  {
    pushMaterialToBridge(dirtyMask);
  }
#endif

  if (!isUsingSinkBridge())
  {
    renderSoftwarePreview();
  }
  update();
}

void MaterialAssemblerPreviewWidget::startEngineLitPreview(const bool allowTakeover)
{
  (void)allowTakeover;
#ifdef TB_ENABLE_LIT_PREVIEW
  m_userStoppedBridge = false;
  m_bridgeAutoStartSuppressed = false;
  if (m_bridgeBackend)
  {
    return;
  }

  const auto discovery = lit::discoverSinkBridgeInFolder(
    m_bridgeContext.gamePath, m_bridgeContext.engineCandidates);
  switch (discovery.status)
  {
  case lit::SinkBridgeDiscoveryStatus::Found:
    startEngineLitWithExecutable(discovery.exePath);
    return;
  case lit::SinkBridgeDiscoveryStatus::FoundWithoutHooks:
    m_wantEngineLit = false;
    m_bridgeStatusDetail = tr(
      "Found %1 in the game folder, but it does not have Sink Render Bridge hooks")
                             .arg(pathAsQString(discovery.exePath.filename()));
    updateStatusBadge();
    return;
  case lit::SinkBridgeDiscoveryStatus::NoGamePath:
    m_wantEngineLit = false;
    m_bridgeStatusDetail = tr("No game path configured for Sink Render Bridge");
    updateStatusBadge();
    return;
  case lit::SinkBridgeDiscoveryStatus::NotFound:
    m_wantEngineLit = false;
    m_bridgeStatusDetail =
      tr("No bridge-enabled Sink engine executable found in the configured game folder");
    updateStatusBadge();
    return;
  }
#endif
}

#ifdef TB_ENABLE_LIT_PREVIEW
void MaterialAssemblerPreviewWidget::startEngineLitWithExecutable(
  const std::filesystem::path& exePath)
{
  if (m_bridgeBackend || exePath.empty())
  {
    return;
  }

  // Isolated savepath so Material Assembler never touches the user's real D3BFGConfig.cfg
  // or collides with the main LitPreviewPanel bridge instance.
  const auto saveDir = SystemPaths::userDataDirectory() / "sink-bridge-save-matasm";
  std::error_code ec;
  std::filesystem::create_directories(saveDir, ec);

  const QSize physSize = desiredBridgePhysicalSize();

  lit::SinkBridgeConfig cfg{};
  cfg.engineExePath = exePath;
  cfg.basepath = m_bridgeContext.gamePath;
  cfg.fsGame = m_bridgeContext.fsGame;
  cfg.extraArgs = fmt::format(
    "+set fs_savepath \"{}\" +set fs_resourceLoadPriority 0", saveDir.generic_string());
  cfg.initialWidth = static_cast<std::uint32_t>(physSize.width());
  cfg.initialHeight = static_cast<std::uint32_t>(physSize.height());
  cfg.timeoutMs = 45000;

  m_bridgeGeneration = g_nextBridgeGeneration.fetch_add(1);
  m_bridgeSnapshotSeq = 0;
  m_bridgeConnected = false;
  m_bridgeHasFrame = false;
  m_bridgeInitialSynced = false;
  m_bridgePendingSnapshot = false;
  m_lastBridgeDispAlpha.reset();
  m_lastBridgeMtrText.clear();
  m_lastBridgeFrameSize = {};
  m_bridgeStatusDetail.clear();
  m_wantEngineLit = true;

  auto backend = std::make_shared<lit::SinkBridgeBackend>(std::move(cfg));
  backend->setWantDepth(false);
  backend->setFxPlaying(m_animateShaders);
  // Keep viewport rendering paused until initial CVars, material, lights, and mesh are pushed
  // so the first displayed frame is never an empty black frame.
  backend->setViewportVisible(false);
  backend->setCamera(lit::buildOrbitCamera(
    m_yawDeg,
    m_pitchDeg,
    m_distance,
    PreviewBridgeFov43Deg,
    static_cast<std::uint32_t>(physSize.width()),
    static_cast<std::uint32_t>(physSize.height())));

  const auto gen = m_bridgeGeneration;
  const QPointer<MaterialAssemblerPreviewWidget> self{this};
  const auto alive = m_alive;

  backend->setFrameReadyCallback([self, gen, alive]() {
    if (!alive->load(std::memory_order_acquire) || !qApp)
    {
      return;
    }
    QMetaObject::invokeMethod(
      qApp,
      [self, gen, alive]() {
        if (
          !alive->load(std::memory_order_acquire) || !self || !self->m_bridgeBackend
          || self->m_bridgeGeneration != gen || !self->m_bridgeInitialSynced)
        {
          return;
        }
        const bool firstFrame = !self->m_bridgeHasFrame;
        QSize frameSize;
        self->m_bridgeBackend->withLatestFrame([&](const lit::LitFrameView& frame) {
          if (frame.width > 0 && frame.height > 0 && frame.colorRgba)
          {
            frameSize = QSize{
              static_cast<int>(frame.width), static_cast<int>(frame.height)};
          }
        });
        if (frameSize.isValid())
        {
          self->m_bridgeHasFrame = true;
          const bool sizeChanged = (frameSize != self->m_lastBridgeFrameSize);
          self->m_lastBridgeFrameSize = frameSize;
          if (firstFrame || sizeChanged)
          {
            self->updateStatusBadge();
          }
        }
        self->update();
      },
      Qt::QueuedConnection);
  });

  backend->setReadyForSnapshotCallback([self, gen, alive]() {
    if (!alive->load(std::memory_order_acquire) || !qApp)
    {
      return;
    }
    QMetaObject::invokeMethod(
      qApp,
      [self, gen, alive]() {
        if (
          !alive->load(std::memory_order_acquire) || !self || !self->m_bridgeBackend
          || self->m_bridgeGeneration != gen)
        {
          return;
        }
        if (self->m_bridgePendingSnapshot && self->m_bridgeInitialSynced)
        {
          self->pushStudioSnapshotToBridge(false);
        }
      },
      Qt::QueuedConnection);
  });

  backend->setStatusChangedCallback([self, gen, alive]() {
    if (!alive->load(std::memory_order_acquire) || !qApp)
    {
      return;
    }
    QMetaObject::invokeMethod(
      qApp,
      [self, gen, alive]() {
        if (
          !alive->load(std::memory_order_acquire) || !self || !self->m_bridgeBackend
          || self->m_bridgeGeneration != gen)
        {
          return;
        }
        const auto st = self->m_bridgeBackend->status();
        if (st.connected && !self->m_bridgeInitialSynced)
        {
          self->m_bridgeConnected = true;
          self->m_bridgeInitialSynced = true;
          self->applyBridgeStudioCvars();
          self->pushMaterialToBridge(DirtyAll);
          self->pushStudioSnapshotToBridge(true);
          self->pushPreviewMeshToBridge();
          self->pushCameraToBridge();
          self->m_bridgeBackend->setViewportVisible(self->isVisible());
          self->updateStatusBadge();
        }
        else if (!st.starting && !st.connected && !st.lastError.empty())
        {
          self->m_bridgeAutoStartSuppressed = true;
          self->m_bridgeStatusDetail = QString::fromStdString(st.lastError);
          self->stopEngineLitInternal(true, false);
        }
        else
        {
          self->m_bridgeConnected = st.connected;
          self->updateStatusBadge();
        }
      },
      Qt::QueuedConnection);
  });

  m_bridgeBackend = std::move(backend);
  m_bridgeBackend->start();
  updateStatusBadge();
}
#endif

void MaterialAssemblerPreviewWidget::stopEngineLitPreview()
{
  m_userStoppedBridge = true;
  stopEngineLitInternal(true, false);
}

void MaterialAssemblerPreviewWidget::stopEngineLitInternal(
  const bool clearWant, const bool skipSoftwareFallback)
{
  if (clearWant)
  {
    m_wantEngineLit = false;
  }
  if (m_snapshotRetryTimer)
  {
    m_snapshotRetryTimer->stop();
  }

#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_hiddenTeardownTimer)
  {
    m_hiddenTeardownTimer->stop();
  }
  auto backend = std::move(m_bridgeBackend);
  m_bridgeConnected = false;
  m_bridgeHasFrame = false;
  m_bridgeInitialSynced = false;
  m_bridgePendingSnapshot = false;
  m_lastBridgeDispAlpha.reset();
  m_lastBridgeMtrText.clear();
  m_lastBridgeFrameSize = {};

  if (backend)
  {
    backend->setFrameReadyCallback({});
    backend->setReadyForSnapshotCallback({});
    backend->setStatusChangedCallback({});
    backend->stop();
    backend.reset();
  }

  if (!skipSoftwareFallback)
  {
    if (isVisible())
    {
      renderSoftwarePreview();
      update();
    }
    updateStatusBadge();
  }
#else
  (void)skipSoftwareFallback;
#endif
}

#ifdef TB_ENABLE_LIT_PREVIEW

QSize MaterialAssemblerPreviewWidget::desiredBridgePhysicalSize() const
{
  const QRect canvas = canvasLogicalRect();
  if (canvas.width() <= 4 || canvas.height() <= 4)
  {
    return QSize{512, 512};
  }
  const double dpr = std::max(1.0, devicePixelRatioF());
  double w = static_cast<double>(canvas.width()) * dpr;
  double h = static_cast<double>(canvas.height()) * dpr;
  const double maxSide = std::max(w, h);
  if (maxSide > static_cast<double>(BridgeMaxDim))
  {
    const double scale = static_cast<double>(BridgeMaxDim) / maxSide;
    w *= scale;
    h *= scale;
  }
  const int physW = std::clamp(static_cast<int>(std::lround(w)), BridgeMinDim, BridgeMaxDim);
  const int physH = std::clamp(static_cast<int>(std::lround(h)), BridgeMinDim, BridgeMaxDim);
  return QSize{physW, physH};
}

void MaterialAssemblerPreviewWidget::applyBridgeStudioCvars()
{
  if (!m_bridgeBackend)
  {
    return;
  }
  m_bridgeBackend->setCvar("r_antiAliasing", "4");
  m_bridgeBackend->setCvar("r_msaa", "4");
  m_bridgeBackend->setCvar("r_filmGrain", "0");
  m_bridgeBackend->setCvar("r_useSSAO", "1");
  m_bridgeBackend->setCvar("r_bloom", "1");
  m_bridgeBackend->setCvar("r_volumetricFog", "0");
  m_bridgeBackend->setCvar("r_skipShadows", "0");
  m_bridgeBackend->setCvar(
    "r_forceAmbient",
    m_lightingPreset == MaterialPreviewLightingPreset::DarkEmissive ? "0.04" : "0.25");
}

void MaterialAssemblerPreviewWidget::pushMaterialToBridge(const uint32_t dirtyMask)
{
  if (!m_bridgeBackend || !m_bridgeInitialSynced)
  {
    return;
  }

  std::string fullDecl =
    mdl::generateMaterialMtrText(m_spec, m_presence, VirtualPreviewDeclName);
  // Ensure empty / normal-only / RMAO-only / keyword-only materials still render a shaded
  // neutral grey studio surface instead of an unlit/invisible surface in Sink.
  if (
    !m_presence.hasBaseColor && !m_presence.hasEmissive
    && !advancedRawTextDeclaresStage(m_spec.keywords.advancedRawText))
  {
    const char* stageBlend =
      (m_spec.workflow == mdl::MaterialWorkflowMode::LegacySpecular) ? "diffusemap"
                                                                     : "basecolormap";
    const auto bracePos = fullDecl.rfind('}');
    if (bracePos != std::string::npos)
    {
      fullDecl.insert(
        bracePos,
        fmt::format("  {{\n    blend {}\n    map _white\n    rgb 0.55\n  }}\n", stageBlend));
    }
  }

  const bool forceAll = m_lastBridgeMtrText.empty();
  const bool declChanged = (forceAll || fullDecl != m_lastBridgeMtrText);
  const uint32_t effectiveMask = forceAll ? DirtyAll : dirtyMask;

  // Send the virtual material decl FIRST so Sink creates/rebinds the virtual image slots
  // before we push RGBA8 image overrides.
  if (declChanged)
  {
    m_lastBridgeMtrText = fullDecl;
    m_bridgeBackend->overrideDeclText(SRB_DECL_MATERIAL, VirtualPreviewDeclName, fullDecl);
    // Re-upsert preview mesh if decl changed after initial sync (recovers cleanly if the
    // user previously typed `nodraw` or a 0-stage decl that caused Sink to drop the mesh).
    if (!forceAll)
    {
      pushPreviewMeshToBridge();
    }
  }

  const auto uploadOrRevert = [&](
                                const std::string& imageName,
                                const std::optional<img::Image>& optImg,
                                const bool isNormalMap,
                                const bool isSrgb) {
    if (
      optImg.has_value() && optImg->width > 0 && optImg->height > 0
      && optImg->pixels.size() >= optImg->width * optImg->height * 4u)
    {
      if (optImg->width > MaxBridgeTextureDim || optImg->height > MaxBridgeTextureDim)
      {
        const double scale = std::min(
          static_cast<double>(MaxBridgeTextureDim) / static_cast<double>(optImg->width),
          static_cast<double>(MaxBridgeTextureDim) / static_cast<double>(optImg->height));
        const size_t nw = std::max<size_t>(
          1u, static_cast<size_t>(std::lround(static_cast<double>(optImg->width) * scale)));
        const size_t nh = std::max<size_t>(
          1u, static_cast<size_t>(std::lround(static_cast<double>(optImg->height) * scale)));
        img::Image fitted = img::resizeImageArea(*optImg, nw, nh, isNormalMap, isSrgb);
        const size_t byteCount = fitted.width * fitted.height * 4u;
        fitted.pixels.resize(byteCount);
        m_bridgeBackend->overrideImageRgba8(
          imageName,
          static_cast<std::uint32_t>(fitted.width),
          static_cast<std::uint32_t>(fitted.height),
          std::move(fitted.pixels));
      }
      else
      {
        const size_t byteCount = optImg->width * optImg->height * 4u;
        std::vector<std::uint8_t> rgba(
          optImg->pixels.begin(),
          optImg->pixels.begin() + static_cast<std::ptrdiff_t>(byteCount));
        m_bridgeBackend->overrideImageRgba8(
          imageName,
          static_cast<std::uint32_t>(optImg->width),
          static_cast<std::uint32_t>(optImg->height),
          std::move(rgba));
      }
    }
    else
    {
      m_bridgeBackend->overrideImageRgba8(imageName, 0u, 0u, {});
    }
  };

  if ((effectiveMask & DirtyBaseColor) != 0u)
  {
    uploadOrRevert(VirtualPreviewDeclName, m_baseColor, false, true);
  }
  if ((effectiveMask & DirtyNormal) != 0u)
  {
    uploadOrRevert(std::string{VirtualPreviewDeclName} + "_local", m_normal, true, false);
  }
  if ((effectiveMask & DirtyRmao) != 0u)
  {
    const auto rmaoName =
      std::string{VirtualPreviewDeclName}
      + std::string{mdl::rmaoSuffix(m_spec.includeDisplacementAlpha)};
    if (forceAll || m_lastBridgeDispAlpha != m_spec.includeDisplacementAlpha)
    {
      const auto inactiveRmaoName =
        std::string{VirtualPreviewDeclName}
        + std::string{mdl::rmaoSuffix(!m_spec.includeDisplacementAlpha)};
      m_bridgeBackend->overrideImageRgba8(inactiveRmaoName, 0u, 0u, {});
      m_lastBridgeDispAlpha = m_spec.includeDisplacementAlpha;
    }
    uploadOrRevert(rmaoName, m_rmao, false, false);
  }
  if ((effectiveMask & DirtyEmissive) != 0u)
  {
    uploadOrRevert(std::string{VirtualPreviewDeclName} + "_glow", m_emissive, false, true);
  }
  if ((effectiveMask & DirtyLegacySpec) != 0u)
  {
    uploadOrRevert(std::string{VirtualPreviewDeclName} + "_s", m_legacySpecular, false, true);
  }
}

void MaterialAssemblerPreviewWidget::pushStudioSnapshotToBridge(const bool initial)
{
  if (!m_bridgeBackend || !m_bridgeInitialSynced)
  {
    return;
  }

  if (!initial && !m_bridgeBackend->snapshotSlotFree())
  {
    m_bridgePendingSnapshot = true;
    if (m_snapshotRetryTimer && !m_snapshotRetryTimer->isActive())
    {
      m_snapshotRetryTimer->start();
    }
    return;
  }

  const lit::StudioLightRigParams lightParams{
    toLitLightPreset(m_lightingPreset),
    m_lightAngleDeg,
    m_lightElevationDeg,
    m_lightIntensity,
  };
  auto snap = lit::buildMaterialStudioSnapshot(
    m_bridgeGeneration, m_bridgeSnapshotSeq + 1, initial, lightParams);

  if (m_bridgeBackend->offerSnapshot(std::move(snap)))
  {
    ++m_bridgeSnapshotSeq;
    m_bridgePendingSnapshot = false;
    if (m_snapshotRetryTimer)
    {
      m_snapshotRetryTimer->stop();
    }
  }
  else
  {
    m_bridgePendingSnapshot = true;
    if (m_snapshotRetryTimer && !m_snapshotRetryTimer->isActive())
    {
      m_snapshotRetryTimer->start();
    }
  }
}

void MaterialAssemblerPreviewWidget::pushPreviewMeshToBridge()
{
  if (!m_bridgeBackend || !m_bridgeInitialSynced)
  {
    return;
  }
  auto surfaces = lit::buildMaterialPreviewMesh(
    toLitGeometryKind(m_shape), VirtualPreviewDeclName, m_uvScale);
  m_bridgeBackend->upsertCustomMesh(PreviewMeshHandle, std::move(surfaces));
}

void MaterialAssemblerPreviewWidget::pushCameraToBridge()
{
  if (!m_bridgeBackend)
  {
    return;
  }
  const QSize physSize = desiredBridgePhysicalSize();
  m_bridgeBackend->setCamera(lit::buildOrbitCamera(
    m_yawDeg,
    m_pitchDeg,
    m_distance,
    PreviewBridgeFov43Deg,
    static_cast<std::uint32_t>(physSize.width()),
    static_cast<std::uint32_t>(physSize.height())));
}

void MaterialAssemblerPreviewWidget::syncBridgeViewportSize()
{
  if (!m_bridgeBackend || !isVisible())
  {
    return;
  }
  const QSize physSize = desiredBridgePhysicalSize();
  m_bridgeBackend->setViewportSize(
    static_cast<std::uint32_t>(physSize.width()),
    static_cast<std::uint32_t>(physSize.height()));
  pushCameraToBridge();
}

#endif // TB_ENABLE_LIT_PREVIEW

void MaterialAssemblerPreviewWidget::updateStatusBadge()
{
  if (!m_statusLabel)
  {
    return;
  }

  const QString controlsHint =
    tr("LMB orbit \u00B7 RMB light \u00B7 Wheel zoom \u00B7 Dbl-click reset");

#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_engineLitBtn)
  {
    const auto block = QSignalBlocker{m_engineLitBtn};
    m_engineLitBtn->setChecked(m_bridgeBackend != nullptr);
    if (!m_bridgeStatusDetail.isEmpty() && !m_bridgeBackend)
    {
      m_engineLitBtn->setToolTip(
        tr("Toggle Sink Render Bridge (%1)").arg(m_bridgeStatusDetail));
    }
    else
    {
      m_engineLitBtn->setToolTip(
        tr("Toggle live Sink Render Bridge engine-parity preview (4x MSAA, native HiDPI)"));
    }
  }

  if (m_bridgeBackend && m_bridgeConnected && m_bridgeHasFrame)
  {
    const auto st = m_bridgeBackend->status();
    const QString gpu = st.gpuName.empty() ? tr("Vulkan") : QString::fromStdString(st.gpuName);
    const QSize sz = m_lastBridgeFrameSize.isValid()
                       ? m_lastBridgeFrameSize
                       : QSize{static_cast<int>(st.width), static_cast<int>(st.height)};
    const QString text =
      tr("Sink Bridge \u00B7 %1 \u00B7 4x MSAA \u00B7 %2\u00D7%3   |   %4")
        .arg(gpu)
        .arg(sz.width())
        .arg(sz.height())
        .arg(controlsHint);
    m_statusLabel->setText(text);
    m_statusLabel->setToolTip(text);
    return;
  }

  if (m_bridgeBackend)
  {
    const QString text =
      tr("Connecting to Sink Bridge\u2026 (Software PBR)   |   %1").arg(controlsHint);
    m_statusLabel->setText(text);
    m_statusLabel->setToolTip(text);
    return;
  }
#endif

  const QSize swSz = m_lastSoftwareFrameSize.isValid()
                       ? m_lastSoftwareFrameSize
                       : QSize{m_lastSoftwareSize, m_lastSoftwareSize};
  const QString aaMode = m_lastSoftwareAntialiased ? tr("4x RGSS") : tr("Interactive");
  const QString text =
    tr("Software PBR \u00B7 %1 \u00B7 %2\u00D7%3   |   %4")
      .arg(aaMode)
      .arg(swSz.width())
      .arg(swSz.height())
      .arg(controlsHint);
  m_statusLabel->setText(text);
#ifdef TB_ENABLE_LIT_PREVIEW
  if (!m_bridgeStatusDetail.isEmpty())
  {
    m_statusLabel->setToolTip(
      tr("%1\nSink Bridge: %2").arg(text, m_bridgeStatusDetail));
  }
  else
  {
    m_statusLabel->setToolTip(text);
  }
#else
  m_statusLabel->setToolTip(text);
#endif
}

QRect MaterialAssemblerPreviewWidget::canvasLogicalRect() const
{
  if (m_canvasArea && m_canvasArea->width() > 4 && m_canvasArea->height() > 4)
  {
    return m_canvasArea->geometry();
  }
  return rect().adjusted(4, 32, -4, -76);
}

QSize MaterialAssemblerPreviewWidget::desiredSoftwarePreviewDimensions() const
{
  const QRect canvas = canvasLogicalRect();
  if (canvas.width() <= 4 || canvas.height() <= 4)
  {
    return QSize{SoftwareMinMaxDim, SoftwareMinMaxDim};
  }
  const double dpr = std::max(1.0, devicePixelRatioF());
  double w = static_cast<double>(canvas.width()) * dpr;
  double h = static_cast<double>(canvas.height()) * dpr;
  const double maxDim = std::max(w, h);
  if (maxDim > static_cast<double>(SoftwareMaxDim))
  {
    const double scale = static_cast<double>(SoftwareMaxDim) / maxDim;
    w *= scale;
    h *= scale;
  }
  else if (maxDim < static_cast<double>(SoftwareMinMaxDim))
  {
    const double scale = static_cast<double>(SoftwareMinMaxDim) / maxDim;
    w *= scale;
    h *= scale;
  }
  const int outW =
    std::clamp(static_cast<int>(std::lround(w)), SoftwareMinAxisDim, SoftwareMaxDim);
  const int outH =
    std::clamp(static_cast<int>(std::lround(h)), SoftwareMinAxisDim, SoftwareMaxDim);
  return QSize{outW, outH};
}

void MaterialAssemblerPreviewWidget::syncSoftwareRendererMips()
{
  if (!m_softwareRenderer || m_softwareMipDirtyMask == 0u)
  {
    return;
  }
  if ((m_softwareMipDirtyMask & DirtyBaseColor) != 0u)
  {
    m_softwareRenderer->setBaseColor(m_baseColor);
  }
  if ((m_softwareMipDirtyMask & DirtyNormal) != 0u)
  {
    m_softwareRenderer->setNormal(m_normal);
  }
  if ((m_softwareMipDirtyMask & DirtyRmao) != 0u)
  {
    m_softwareRenderer->setRmao(m_rmao);
  }
  if ((m_softwareMipDirtyMask & DirtyEmissive) != 0u)
  {
    m_softwareRenderer->setEmissive(m_emissive);
  }
  if ((m_softwareMipDirtyMask & DirtyLegacySpec) != 0u)
  {
    m_softwareRenderer->setLegacySpecular(m_legacySpecular);
  }
  m_softwareMipDirtyMask = 0u;
}

void MaterialAssemblerPreviewWidget::renderSoftwarePreview()
{
  if (isUsingSinkBridge() || !m_softwareRenderer)
  {
    return;
  }

  syncSoftwareRendererMips();

  const bool interactive = isInteracting();
  QSize targetSize = desiredSoftwarePreviewDimensions();
  if (interactive)
  {
    const int maxDim = std::max(targetSize.width(), targetSize.height());
    if (maxDim > SoftwareInteractiveMaxDim)
    {
      const double scale =
        static_cast<double>(SoftwareInteractiveMaxDim) / static_cast<double>(maxDim);
      targetSize.setWidth(std::max(
        64, static_cast<int>(std::lround(static_cast<double>(targetSize.width()) * scale))));
      targetSize.setHeight(std::max(
        64, static_cast<int>(std::lround(static_cast<double>(targetSize.height()) * scale))));
    }
  }

  m_lastSoftwareFrameSize = targetSize;
  m_lastSoftwareSize = std::max(targetSize.width(), targetSize.height());
  m_lastSoftwareAntialiased = !interactive;

  SoftwarePreviewRenderParams params{};
  params.widthPx = targetSize.width();
  params.heightPx = targetSize.height();
  params.shape = m_shape;
  params.lightingPreset = m_lightingPreset;
  params.yawDeg = m_yawDeg;
  params.pitchDeg = m_pitchDeg;
  params.distance = m_distance;
  params.lightAzimuthDeg = m_lightAngleDeg;
  params.lightElevationDeg = m_lightElevationDeg;
  params.lightIntensity = m_lightIntensity;
  params.uvScale = m_uvScale;
  params.interactive = interactive;
  params.workflow = m_spec.workflow;
  params.twoSided = m_spec.keywords.twoSided;
  params.translucent = m_spec.keywords.translucent;
  params.alphaTest = m_spec.keywords.alphaTest;
  params.alphaTestThreshold = static_cast<float>(m_spec.keywords.alphaTestThreshold);

  m_displayImage = m_softwareRenderer->render(params);
  updateStatusBadge();
}

void MaterialAssemblerPreviewWidget::paintEvent(QPaintEvent*)
{
  QPainter painter{this};
  painter.fillRect(rect(), QColor{22, 24, 28});

  const QRect canvas = canvasLogicalRect();
  if (canvas.width() <= 4 || canvas.height() <= 4)
  {
    return;
  }

  const double dpr = std::max(1.0, devicePixelRatioF());
  const int expectedPhysW =
    static_cast<int>(std::lround(static_cast<double>(canvas.width()) * dpr));
  const int expectedPhysH =
    static_cast<int>(std::lround(static_cast<double>(canvas.height()) * dpr));

#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_bridgeBackend && m_bridgeConnected && m_bridgeHasFrame)
  {
    bool paintedBridge = false;
    m_bridgeBackend->withLatestFrame([&](const lit::LitFrameView& frame) {
      if (frame.width == 0 || frame.height == 0 || !frame.colorRgba)
      {
        return;
      }
      QImage img{
        frame.colorRgba,
        static_cast<int>(frame.width),
        static_cast<int>(frame.height),
        static_cast<qsizetype>(frame.colorPitch),
        QImage::Format_RGBA8888};
      if (
        static_cast<int>(frame.width) == expectedPhysW
        && static_cast<int>(frame.height) == expectedPhysH)
      {
        img.setDevicePixelRatio(dpr);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.drawImage(canvas.topLeft(), img);
      }
      else
      {
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter.drawImage(canvas, img);
      }
      paintedBridge = true;
    });
    if (paintedBridge)
    {
      return;
    }
  }
#endif

  if (m_displayImage.isNull())
  {
    return;
  }

  if (
    m_displayImage.width() == expectedPhysW && m_displayImage.height() == expectedPhysH)
  {
    QImage crisp = m_displayImage;
    crisp.setDevicePixelRatio(dpr);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    painter.drawImage(canvas.topLeft(), crisp);
  }
  else
  {
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.drawImage(canvas, m_displayImage);
  }
}

void MaterialAssemblerPreviewWidget::resizeEvent(QResizeEvent* event)
{
  QWidget::resizeEvent(event);
#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_bridgeBackend)
  {
    syncBridgeViewportSize();
  }
#endif
  if (m_resizeDebounce && !isUsingSinkBridge())
  {
    m_resizeDebounce->start();
  }
}

bool MaterialAssemblerPreviewWidget::event(QEvent* event)
{
  const bool handled = QWidget::event(event);
  if (
    event
    && (event->type() == QEvent::DevicePixelRatioChange
        || event->type() == QEvent::ScreenChangeInternal))
  {
#ifdef TB_ENABLE_LIT_PREVIEW
    if (m_bridgeBackend)
    {
      syncBridgeViewportSize();
    }
#endif
    if (m_resizeDebounce && !isUsingSinkBridge())
    {
      m_resizeDebounce->start();
    }
  }
  return handled;
}

void MaterialAssemblerPreviewWidget::mousePressEvent(QMouseEvent* event)
{
  const QPoint pos = event->position().toPoint();
  if (canvasLogicalRect().contains(pos))
  {
    if (event->button() == Qt::LeftButton)
    {
      m_dragging = true;
      m_lastMousePos = pos;
      setCursor(Qt::ClosedHandCursor);
      if (m_canvasArea)
      {
        m_canvasArea->setCursor(Qt::ClosedHandCursor);
      }
      event->accept();
      return;
    }
    if (event->button() == Qt::RightButton)
    {
      m_lightViewportDragging = true;
      m_lastMousePos = pos;
      setCursor(Qt::ClosedHandCursor);
      if (m_canvasArea)
      {
        m_canvasArea->setCursor(Qt::ClosedHandCursor);
      }
      event->accept();
      return;
    }
  }
  QWidget::mousePressEvent(event);
}

void MaterialAssemblerPreviewWidget::mouseMoveEvent(QMouseEvent* event)
{
  const QPoint pos = event->position().toPoint();
  if (m_dragging)
  {
    const QPoint delta = pos - m_lastMousePos;
    m_lastMousePos = pos;
    m_yawDeg += static_cast<float>(delta.x()) * 0.7f;
    m_pitchDeg =
      std::clamp(m_pitchDeg + static_cast<float>(delta.y()) * 0.5f, -80.0f, 80.0f);
#ifdef TB_ENABLE_LIT_PREVIEW
    if (m_bridgeBackend)
    {
      pushCameraToBridge();
    }
#endif
    if (!isUsingSinkBridge())
    {
      renderSoftwarePreview();
    }
    update();
    event->accept();
    return;
  }

  if (m_lightViewportDragging)
  {
    const QPoint delta = pos - m_lastMousePos;
    m_lastMousePos = pos;
    m_lightAngleDeg = wrapDegrees180(m_lightAngleDeg + static_cast<float>(delta.x()) * 0.8f);
    m_lightElevationDeg =
      std::clamp(m_lightElevationDeg - static_cast<float>(delta.y()) * 0.5f, -60.0f, 80.0f);

    if (m_lightAngleControl)
    {
      const auto block = QSignalBlocker{m_lightAngleControl};
      m_lightAngleControl->setValue(static_cast<double>(m_lightAngleDeg));
    }
    if (m_lightElevationControl)
    {
      const auto block = QSignalBlocker{m_lightElevationControl};
      m_lightElevationControl->setValue(static_cast<double>(m_lightElevationDeg));
    }

#ifdef TB_ENABLE_LIT_PREVIEW
    if (m_bridgeBackend && m_bridgeInitialSynced)
    {
      pushStudioSnapshotToBridge(false);
    }
#endif
    if (!isUsingSinkBridge())
    {
      renderSoftwarePreview();
    }
    update();
    event->accept();
    return;
  }

  QWidget::mouseMoveEvent(event);
}

void MaterialAssemblerPreviewWidget::mouseReleaseEvent(QMouseEvent* event)
{
  bool releasedDrag = false;
  if (event->button() == Qt::LeftButton && m_dragging)
  {
    m_dragging = false;
    releasedDrag = true;
  }
  else if (event->button() == Qt::RightButton && m_lightViewportDragging)
  {
    m_lightViewportDragging = false;
    releasedDrag = true;
  }

  if (releasedDrag)
  {
    if (!m_dragging && !m_lightViewportDragging)
    {
      unsetCursor();
      if (m_canvasArea)
      {
        m_canvasArea->setCursor(Qt::OpenHandCursor);
      }
    }
    onInteractionSettled();
    event->accept();
    return;
  }

  QWidget::mouseReleaseEvent(event);
}

void MaterialAssemblerPreviewWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
  if (
    event->button() == Qt::LeftButton
    && canvasLogicalRect().contains(event->position().toPoint()))
  {
    resetCamera();
    event->accept();
    return;
  }
  QWidget::mouseDoubleClickEvent(event);
}

void MaterialAssemblerPreviewWidget::wheelEvent(QWheelEvent* event)
{
  if (!canvasLogicalRect().contains(event->position().toPoint()))
  {
    QWidget::wheelEvent(event);
    return;
  }

  const float delta = static_cast<float>(event->angleDelta().y()) / 120.0f;
  m_distance = std::clamp(m_distance - delta * 18.0f, 110.0f, 420.0f);
#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_bridgeBackend)
  {
    pushCameraToBridge();
    if (isUsingSinkBridge())
    {
      update();
      event->accept();
      return;
    }
  }
#endif

  m_wheelZooming = true;
  if (m_wheelRenderDebounce && !m_wheelRenderDebounce->isActive())
  {
    m_wheelRenderDebounce->start();
  }
  if (m_wheelSettleTimer)
  {
    m_wheelSettleTimer->start();
  }
  event->accept();
}

void MaterialAssemblerPreviewWidget::hideEvent(QHideEvent* event)
{
#ifdef TB_ENABLE_LIT_PREVIEW
  // Keep Sink Bridge session warm across short tab switches, and tear down after
  // idle timeout so hidden tabs do not pin GPU VRAM indefinitely.
  if (!m_reparenting && m_bridgeBackend)
  {
    m_bridgeBackend->setViewportVisible(false);
    if (m_hiddenTeardownTimer)
    {
      m_hiddenTeardownTimer->start();
    }
  }
#endif
  QWidget::hideEvent(event);
}

void MaterialAssemblerPreviewWidget::showEvent(QShowEvent* event)
{
  QWidget::showEvent(event);
#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_hiddenTeardownTimer)
  {
    m_hiddenTeardownTimer->stop();
  }
  if (m_bridgeBackend)
  {
    if (m_bridgeInitialSynced)
    {
      m_bridgeBackend->setViewportVisible(true);
    }
    syncBridgeViewportSize();
  }
  else if (
    !m_reparenting && m_autoStartBridge && !m_userStoppedBridge
    && !m_bridgeAutoStartSuppressed && !m_bridgeContext.gamePath.empty())
  {
    const auto discovery = lit::discoverSinkBridgeInFolder(
      m_bridgeContext.gamePath, m_bridgeContext.engineCandidates);
    if (discovery.status == lit::SinkBridgeDiscoveryStatus::Found)
    {
      startEngineLitWithExecutable(discovery.exePath);
    }
  }
#endif

  if (!isUsingSinkBridge())
  {
    const QSize target = desiredSoftwarePreviewDimensions();
    if (m_displayImage.isNull() || m_lastSoftwareFrameSize != target || !m_lastSoftwareAntialiased)
    {
      renderSoftwarePreview();
      update();
    }
  }
}

} // namespace tb::ui
