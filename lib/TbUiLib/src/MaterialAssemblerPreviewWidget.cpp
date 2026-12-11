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

#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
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

#include "img/ImageFilters.h"
#include "ui/FloatSliderSpinBox.h"

#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

#ifdef TB_ENABLE_LIT_PREVIEW
#include <QVersionNumber>
#include <QVulkanInstance>

#include "LitSessionGuard.h"
#include "lit/FeedHost.h"
#include "lit/FeedScene.h"
#include "lit/GameDeclSource.h"
#include "lit/ImageOverride.h"
#include "lit/LitSession.h"
#include "lit/MaterialDecls.h"
#include "lit/MaterialService.h"

#include "kd/string_compare.h"
#endif

namespace tb::ui
{
namespace
{

constexpr int SoftwarePreviewSize = 240;
constexpr int EnginePreviewSize = 384;
constexpr size_t MaxPreviewTextureDim = 1024;
constexpr float Pi = 3.14159265358979323846f;

struct Vec3
{
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;

  Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
  Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
  Vec3 operator*(const float s) const { return {x * s, y * s, z * s}; }
  Vec3 operator*(const Vec3& o) const { return {x * o.x, y * o.y, z * o.z}; }
};

inline Vec3 rotateZ(const Vec3& v, const float degrees)
{
  const float rad = degrees * (Pi / 180.0f);
  const float c = std::cos(rad);
  const float s = std::sin(rad);
  return {v.x * c - v.y * s, v.x * s + v.y * c, v.z};
}

inline float dot3(const Vec3& a, const Vec3& b)
{
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 cross3(const Vec3& a, const Vec3& b)
{
  return {
    a.y * b.z - a.z * b.y,
    a.z * b.x - a.x * b.z,
    a.x * b.y - a.y * b.x,
  };
}

inline Vec3 normalize3(const Vec3& v)
{
  const float len = std::sqrt(dot3(v, v));
  if (len <= 1e-6f)
  {
    return {0.0f, 0.0f, 1.0f};
  }
  return v * (1.0f / len);
}

inline std::array<float, 4> sampleNearest(
  const std::optional<img::Image>& image, const float u, const float v,
  const std::array<float, 4>& fallback)
{
  if (
    !image.has_value() || image->width == 0 || image->height == 0
    || image->pixels.size() < image->width * image->height * 4)
  {
    return fallback;
  }
  const float fu = u - std::floor(u);
  const float fv = v - std::floor(v);
  const size_t px = std::min(
    static_cast<size_t>(fu * static_cast<float>(image->width)), image->width - 1);
  const size_t py = std::min(
    static_cast<size_t>(fv * static_cast<float>(image->height)), image->height - 1);
  const size_t off = (py * image->width + px) * 4;
  constexpr float Inv255 = 1.0f / 255.0f;
  return {
    static_cast<float>(image->pixels[off + 0]) * Inv255,
    static_cast<float>(image->pixels[off + 1]) * Inv255,
    static_cast<float>(image->pixels[off + 2]) * Inv255,
    static_cast<float>(image->pixels[off + 3]) * Inv255,
  };
}

inline Vec3 srgbToLinear(const Vec3& c)
{
  return {
    std::pow(std::clamp(c.x, 0.0f, 1.0f), 2.2f),
    std::pow(std::clamp(c.y, 0.0f, 1.0f), 2.2f),
    std::pow(std::clamp(c.z, 0.0f, 1.0f), 2.2f),
  };
}

inline float linearToSrgbByte(const float v)
{
  // ACES-like filmic curve + sRGB encode
  const float mapped = v / (1.0f + v);
  return std::clamp(std::pow(std::max(mapped, 0.0f), 1.0f / 2.2f), 0.0f, 1.0f) * 255.0f;
}

inline Vec3 ggxLightContribution(
  const Vec3& N,
  const Vec3& V,
  const Vec3& L,
  const Vec3& lightColor,
  const Vec3& albedoLinear,
  const float roughness,
  const float metallic,
  const Vec3& f0Override,
  const bool isLegacySpec)
{
  const float ndotl = std::max(dot3(N, L), 0.0f);
  if (ndotl <= 0.0f)
  {
    return {0.0f, 0.0f, 0.0f};
  }
  const float ndotv = std::max(dot3(N, V), 1e-4f);
  const Vec3 H = normalize3(L + V);
  const float ndoth = std::max(dot3(N, H), 0.0f);
  const float vdoth = std::max(dot3(V, H), 0.0f);

  const float a = std::max(roughness * roughness, 0.02f);
  const float a2 = a * a;
  const float denom = ndoth * ndoth * (a2 - 1.0f) + 1.0f;
  const float D = a2 / (Pi * denom * denom + 1e-6f);

  const float k = (roughness + 1.0f) * (roughness + 1.0f) * 0.125f;
  const float gV = ndotv / (ndotv * (1.0f - k) + k);
  const float gL = ndotl / (ndotl * (1.0f - k) + k);
  const float G = gV * gL;

  const Vec3 f0 = isLegacySpec
                    ? f0Override
                    : Vec3{
                        0.04f + (albedoLinear.x - 0.04f) * metallic,
                        0.04f + (albedoLinear.y - 0.04f) * metallic,
                        0.04f + (albedoLinear.z - 0.04f) * metallic,
                      };
  const float fresnelPow = std::pow(1.0f - vdoth, 5.0f);
  const Vec3 F = {
    f0.x + (1.0f - f0.x) * fresnelPow,
    f0.y + (1.0f - f0.y) * fresnelPow,
    f0.z + (1.0f - f0.z) * fresnelPow,
  };

  const Vec3 spec = F * ((D * G) / std::max(4.0f * ndotv * ndotl, 1e-4f));
  const Vec3 kD = isLegacySpec
                    ? Vec3{1.0f - F.x, 1.0f - F.y, 1.0f - F.z}
                    : Vec3{
                        (1.0f - F.x) * (1.0f - metallic),
                        (1.0f - F.y) * (1.0f - metallic),
                        (1.0f - F.z) * (1.0f - metallic),
                      };
  const Vec3 diffuse = (albedoLinear * kD) * (1.0f / Pi);
  return (diffuse + spec) * lightColor * ndotl;
}

#ifdef TB_ENABLE_LIT_PREVIEW

constexpr const char* VirtualPreviewMtrPath = "materials/_tb_material_assembler.mtr";
constexpr const char* VirtualPreviewMtrFile = "_tb_material_assembler.mtr";
constexpr const char* VirtualPreviewDeclName = "textures/_tb_ma/preview";
constexpr const char* VirtualPreviewMapMat = "_tb_ma/preview";
constexpr const char* VirtualBackdropMapMat = "_tb_ma/backdrop";

/**
 * Wraps an optional GameDeclSource to inject a virtual preview .mtr declaration
 * without writing any files into the game folder (C8).
 */
class OverlayDeclSource : public lit::DeclSource
{
public:
  OverlayDeclSource(std::unique_ptr<lit::DeclSource> inner, std::string virtualText)
    : m_inner{std::move(inner)}
    , m_virtualText{std::move(virtualText)}
  {
  }

  std::vector<std::string> listFiles(
    const std::string& folder, const std::string& extension) override
  {
    auto files = m_inner ? m_inner->listFiles(folder, extension)
                         : std::vector<std::string>{};
    if (kdl::ci::str_is_equal(folder, "materials") && kdl::ci::str_is_equal(extension, ".mtr"))
    {
      files.emplace_back(VirtualPreviewMtrFile);
    }
    return files;
  }

  std::optional<std::string> readFile(
    const std::string& path, std::int64_t* timestamp) override
  {
    if (kdl::ci::str_is_equal(path, VirtualPreviewMtrPath))
    {
      if (timestamp)
      {
        *timestamp = 1;
      }
      return m_virtualText;
    }
    return m_inner ? m_inner->readFile(path, timestamp) : std::nullopt;
  }

  lit::GameFileProbe probe(const std::string& path) override
  {
    if (kdl::ci::str_is_equal(path, VirtualPreviewMtrPath))
    {
      auto p = lit::GameFileProbe{};
      p.kind = lit::GameFileProbe::Kind::Loose;
      p.time = 1;
      p.size = m_virtualText.size();
      return p;
    }
    return m_inner ? m_inner->probe(path) : lit::GameFileProbe{};
  }

  std::optional<std::string> readGameFile(
    const std::string& path, lit::GameFileProbe* found) override
  {
    return m_inner ? m_inner->readGameFile(path, found) : std::nullopt;
  }

  std::optional<std::string> readGameFileHead(
    const std::string& path, std::size_t maxBytes, lit::GameFileProbe* found) override
  {
    return m_inner ? m_inner->readGameFileHead(path, maxBytes, found) : std::nullopt;
  }

  std::optional<std::string> gameRelativePath(const std::string& filePath) const override
  {
    return m_inner ? m_inner->gameRelativePath(filePath) : std::nullopt;
  }

  bool usingResourceFiles() const override
  {
    return m_inner ? m_inner->usingResourceFiles() : false;
  }

  std::vector<lit::DeclFileTime> looseFileTimes(
    const std::string& folder, const std::string& extension) const override
  {
    return m_inner ? m_inner->looseFileTimes(folder, extension)
                   : std::vector<lit::DeclFileTime>{};
  }

  std::vector<std::string> takeWarnings() override
  {
    return m_inner ? m_inner->takeWarnings() : std::vector<std::string>{};
  }

  void closeFiles() override
  {
    if (m_inner)
    {
      m_inner->closeFiles();
    }
  }

  void looseFilesMayHaveChanged() override
  {
    if (m_inner)
    {
      m_inner->looseFilesMayHaveChanged();
    }
  }

  bool changedWhileRead() const override
  {
    return m_inner ? m_inner->changedWhileRead() : false;
  }

  std::size_t containerCount() const override
  {
    return m_inner ? m_inner->containerCount() : 0u;
  }

  lit::ContainerTablesOrigin containerTablesOrigin() const override
  {
    return m_inner ? m_inner->containerTablesOrigin() : lit::ContainerTablesOrigin{};
  }

private:
  std::unique_ptr<lit::DeclSource> m_inner;
  std::string m_virtualText;
};

lit::ImageOverride makePreviewOverride(const img::Image& src)
{
  img::Image fitted = src;
  if (fitted.width > MaxPreviewTextureDim || fitted.height > MaxPreviewTextureDim)
  {
    const double scale = std::min(
      static_cast<double>(MaxPreviewTextureDim) / static_cast<double>(fitted.width),
      static_cast<double>(MaxPreviewTextureDim) / static_cast<double>(fitted.height));
    const size_t nw = std::max<size_t>(1u, static_cast<size_t>(std::lround(fitted.width * scale)));
    const size_t nh = std::max<size_t>(1u, static_cast<size_t>(std::lround(fitted.height * scale)));
    fitted = img::resizeImageBilinear(fitted, nw, nh);
  }

  auto raw = lit::RawImagePixels{};
  raw.width = static_cast<int>(fitted.width);
  raw.height = static_cast<int>(fitted.height);
  raw.faces = 1;
  raw.format = lit::ImagePixelFormat::RGBA8;
  raw.bytes.assign(fitted.pixels.begin(), fitted.pixels.end());

  auto ov = lit::ImageOverride{};
  ov.image = std::move(raw);
  ov.editorSize = lit::EditorImageSize{
    static_cast<int>(src.width),
    static_cast<int>(src.height),
    lit::EditorImageSize::State::Ready,
    {}};
  return ov;
}

constexpr lit::PreviewId SphereNodeId = 2;
constexpr lit::PreviewId QuadNodeId = 3;

void addStudioLights(
  lit::Snapshot& snap, const float lightAngleDeg, const float lightIntensity)
{
  const float intensity = std::clamp(lightIntensity, 0.0f, 4.0f);
  const auto rotPos = [&](const double x, const double y, const double z) {
    const double rad = static_cast<double>(lightAngleDeg) * (static_cast<double>(Pi) / 180.0);
    const double c = std::cos(rad);
    const double s = std::sin(rad);
    return vm::vec3d{x * c - y * s, x * s + y * c, z};
  };
  lit::feed::pointLight(
    snap,
    10,
    rotPos(140.0, -160.0, 140.0),
    520.0,
    vm::vec3f{1.0f * intensity, 0.96f * intensity, 0.90f * intensity});
  lit::feed::pointLight(
    snap,
    11,
    rotPos(-160.0, -120.0, 40.0),
    480.0,
    vm::vec3f{0.45f * intensity, 0.55f * intensity, 0.72f * intensity});
  lit::feed::pointLight(
    snap,
    12,
    rotPos(40.0, 180.0, 130.0),
    500.0,
    vm::vec3f{0.75f * intensity, 0.80f * intensity, 0.92f * intensity});
}

std::shared_ptr<const lit::Snapshot> buildStudioSnapshot(
  const MaterialPreviewShape shape,
  const std::uint64_t generation,
  const std::uint64_t seq,
  const bool initial,
  const std::optional<lit::PreviewId> previousGeomNodeId,
  const bool includeGeometry,
  const bool includeLights,
  const float lightAngleDeg,
  const float lightIntensity)
{
  auto snap = std::make_shared<lit::Snapshot>();
  snap->generation = generation;
  snap->sequence = seq;

  if (initial)
  {
    lit::feed::worldspawn(*snap, 1);
  }
  if (initial || includeLights)
  {
    addStudioLights(*snap, lightAngleDeg, lightIntensity);
  }
  if (includeGeometry)
  {
    if (!initial && previousGeomNodeId.has_value())
    {
      snap->removed.push_back(*previousGeomNodeId);
    }
    if (shape == MaterialPreviewShape::Sphere)
    {
      static_cast<void>(lit::feed::patchDef3Sphere(
        *snap, 1, SphereNodeId, vm::vec3d{0.0, 0.0, 0.0}, 64.0, VirtualPreviewMapMat, 12, 12));
    }
    else
    {
      static_cast<void>(lit::feed::quadBrush(
        *snap,
        1,
        QuadNodeId,
        vm::vec3d{0.0, 0.0, 0.0},
        vm::vec3d{0.0, -1.0, 0.0},
        64.0,
        VirtualPreviewMapMat,
        VirtualBackdropMapMat,
        0.5));
    }
  }

  return snap;
}

#endif // TB_ENABLE_LIT_PREVIEW

} // namespace

#ifdef TB_ENABLE_LIT_PREVIEW

struct MaterialAssemblerPreviewWidget::EngineLitBackend
{
  std::unique_ptr<QVulkanInstance> instance;
  bool dispatcherInitialised = false;
  std::shared_ptr<lit::feed::GuardedListener> listener;
  std::unique_ptr<lit::MaterialService> materials;
  std::unique_ptr<lit::LitSession> session;
  std::uint64_t generation = 1;
  std::uint64_t snapshotSeq = 0;
  bool hasInitialSnapshot = false;
  bool dirtyGeom = false;
  bool dirtyLights = false;
  std::optional<lit::PreviewId> activeGeomNodeId;

  std::mutex mutex;
  std::condition_variable cv;
  bool stopWorker = false;
  bool dirty = false;
  std::thread worker;
  std::string lastError;
};

#endif

MaterialAssemblerPreviewWidget::MaterialAssemblerPreviewWidget(
  std::filesystem::path gamePath, QWidget* parent)
  : QWidget{parent}
  , m_gamePath{std::move(gamePath)}
{
  setMinimumSize(260, 280);
  createGui();

#ifdef TB_ENABLE_LIT_PREVIEW
  m_notifierConnection +=
    litSessionGuard().ownerDidChangeNotifier.connect([this]() { updateStatusBadge(); });
#endif

  renderSoftwarePreview();
  updateStatusBadge();
}

MaterialAssemblerPreviewWidget::~MaterialAssemblerPreviewWidget()
{
  m_notifierConnection.disconnect();
  stopEngineLitPreview();
}

void MaterialAssemblerPreviewWidget::createGui()
{
  auto* topBar = new QHBoxLayout{};
  topBar->setContentsMargins(4, 4, 4, 4);
  topBar->setSpacing(4);

  m_sphereBtn = new QPushButton{tr("Sphere"), this};
  m_sphereBtn->setCheckable(true);
  m_sphereBtn->setChecked(true);
  m_quadBtn = new QPushButton{tr("Flat Quad"), this};
  m_quadBtn->setCheckable(true);
  m_quadBtn->setChecked(false);

  connect(m_sphereBtn, &QPushButton::clicked, this, [this]() {
    setShape(MaterialPreviewShape::Sphere);
  });
  connect(m_quadBtn, &QPushButton::clicked, this, [this]() {
    setShape(MaterialPreviewShape::FlatQuad);
  });

  topBar->addWidget(m_sphereBtn);
  topBar->addWidget(m_quadBtn);
  topBar->addStretch(1);

#ifdef TB_ENABLE_LIT_PREVIEW
  m_engineLitBtn = new QPushButton{tr("Engine Lit"), this};
  m_engineLitBtn->setCheckable(true);
  m_engineLitBtn->setToolTip(
    tr("Toggle RBDOOM-3-BFG engine-parity lit preview (uses the process's single Vulkan session)"));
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
  m_canvasArea->setAttribute(Qt::WA_TransparentForMouseEvents, true);
  m_canvasArea->setAttribute(Qt::WA_NoSystemBackground, true);

  // Compact studio lighting controls (Light Angle + Light Intensity)
  auto* lightPanel = new QWidget{this};
  lightPanel->setStyleSheet("QWidget { background: rgba(28, 31, 37, 220); }");
  auto* lightGrid = new QGridLayout{lightPanel};
  lightGrid->setContentsMargins(6, 4, 6, 4);
  lightGrid->setHorizontalSpacing(6);
  lightGrid->setVerticalSpacing(2);

  m_lightAngleControl = new FloatSliderSpinBox{-180.0, 180.0, 1.0, 0.0, 0, lightPanel};
  m_lightAngleControl->setSuffix(QString::fromUtf8("\u00B0"));
  m_lightAngleControl->setControlToolTip(
    tr("Rotate the preview studio light rig around the material (-180\u00B0 to +180\u00B0)"));
  m_lightAngleControl->slider()->setObjectName("MaterialAssemblerPreview_LightAngleSlider");
  m_lightAngleControl->spinBox()->setObjectName("MaterialAssemblerPreview_LightAngleSpin");

  m_lightIntensityControl = new FloatSliderSpinBox{0.0, 4.0, 0.05, 1.0, 2, lightPanel};
  m_lightIntensityControl->setSuffix(tr("x"));
  m_lightIntensityControl->setControlToolTip(
    tr("Scale studio light intensity (0.00x = dark for inspecting Emissive maps)"));
  m_lightIntensityControl->slider()->setObjectName("MaterialAssemblerPreview_LightIntensitySlider");
  m_lightIntensityControl->spinBox()->setObjectName("MaterialAssemblerPreview_LightIntensitySpin");

  auto* resetLightBtn = new QToolButton{lightPanel};
  resetLightBtn->setText(tr("Reset"));
  resetLightBtn->setToolTip(tr("Reset lighting angle (0\u00B0) and intensity (1.00x)"));
  connect(resetLightBtn, &QToolButton::clicked, this, [this]() {
    setLightAngleDegrees(0.0f);
    setLightIntensity(1.0f);
  });

  auto* angleLbl = new QLabel{tr("Light Angle:"), lightPanel};
  auto* intensityLbl = new QLabel{tr("Light Intensity:"), lightPanel};
  lightGrid->addWidget(angleLbl, 0, 0);
  lightGrid->addWidget(m_lightAngleControl, 0, 1);
  lightGrid->addWidget(resetLightBtn, 0, 2, 2, 1, Qt::AlignVCenter);
  lightGrid->addWidget(intensityLbl, 1, 0);
  lightGrid->addWidget(m_lightIntensityControl, 1, 1);
  lightGrid->setColumnStretch(1, 1);

  connect(
    m_lightAngleControl,
    &FloatSliderSpinBox::valueChanged,
    this,
    [this](const double val) { setLightAngleDegrees(static_cast<float>(val)); });
  connect(
    m_lightIntensityControl,
    &FloatSliderSpinBox::valueChanged,
    this,
    [this](const double val) { setLightIntensity(static_cast<float>(val)); });

  const auto onLightPress = [this]() { m_lightDragging = true; };
  const auto onLightRelease = [this]() {
    m_lightDragging = false;
    if (!isEngineLitActive() && m_lastSoftwareSize < desiredSoftwarePreviewSize())
    {
      renderSoftwarePreview();
      update();
    }
  };
  connect(m_lightAngleControl, &FloatSliderSpinBox::sliderPressed, this, onLightPress);
  connect(m_lightAngleControl, &FloatSliderSpinBox::sliderReleased, this, onLightRelease);
  connect(m_lightIntensityControl, &FloatSliderSpinBox::sliderPressed, this, onLightPress);
  connect(m_lightIntensityControl, &FloatSliderSpinBox::sliderReleased, this, onLightRelease);

  m_statusLabel = new QLabel{this};
  m_statusLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  m_statusLabel->setStyleSheet("QLabel { color: #9ea6b2; font-size: 11px; padding: 2px 6px; }");

  m_resizeDebounce = new QTimer{this};
  m_resizeDebounce->setSingleShot(true);
  m_resizeDebounce->setInterval(100);
  connect(m_resizeDebounce, &QTimer::timeout, this, [this]() {
    if (!isEngineLitActive())
    {
      const int target = desiredSoftwarePreviewSize();
      if (target != m_lastSoftwareSize)
      {
        renderSoftwarePreview();
        update();
      }
    }
  });

  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  layout->addLayout(topBar);
  layout->addWidget(m_canvasArea, 1);
  layout->addWidget(lightPanel);
  layout->addWidget(m_statusLabel);
  setLayout(layout);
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
  if (m_sphereBtn)
  {
    m_sphereBtn->setChecked(shape == MaterialPreviewShape::Sphere);
  }
  if (m_quadBtn)
  {
    m_quadBtn->setChecked(shape == MaterialPreviewShape::FlatQuad);
  }
#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_engineBackend)
  {
    pushSceneAndCameraToEngineBackend(true, false);
  }
#endif
  renderSoftwarePreview();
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
  if (m_engineBackend)
  {
    pushSceneAndCameraToEngineBackend(false, true);
  }
  else
  {
    renderSoftwarePreview();
  }
#else
  renderSoftwarePreview();
#endif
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
  if (m_engineBackend)
  {
    pushSceneAndCameraToEngineBackend(false, true);
  }
  else
  {
    renderSoftwarePreview();
  }
#else
  renderSoftwarePreview();
#endif
  update();
}

bool MaterialAssemblerPreviewWidget::isEngineLitActive() const
{
#ifdef TB_ENABLE_LIT_PREVIEW
  return m_engineBackend && m_engineBackend->session != nullptr;
#else
  return false;
#endif
}

void MaterialAssemblerPreviewWidget::setGamePath(std::filesystem::path gamePath)
{
  m_gamePath = std::move(gamePath);
  updateStatusBadge();
}

void MaterialAssemblerPreviewWidget::updateMaterial(
  const mdl::MaterialAssemblerSpec& spec,
  const mdl::MaterialAssemblerImages& images,
  const std::optional<img::Image>& precomputedRmao)
{
  m_spec = spec;
  m_baseColor = mdl::resolveFilteredSlotImage(spec, images, mdl::MaterialComponentSlot::BaseColor);
  m_normal = mdl::resolveFilteredSlotImage(spec, images, mdl::MaterialComponentSlot::Normal);
  m_rmao = precomputedRmao.has_value() ? precomputedRmao : mdl::resolveEffectiveRmaoImage(spec, images);
  m_emissive = mdl::resolveFilteredSlotImage(spec, images, mdl::MaterialComponentSlot::Emissive);
  m_legacySpecular =
    mdl::resolveFilteredSlotImage(spec, images, mdl::MaterialComponentSlot::LegacySpecular);
  m_presence = images.presence(spec);

#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_engineBackend)
  {
    pushMaterialToEngineBackend();
  }
#endif

  if (!isEngineLitActive())
  {
    renderSoftwarePreview();
  }
  update();
}

void MaterialAssemblerPreviewWidget::startEngineLitPreview(const bool allowTakeover)
{
#ifdef TB_ENABLE_LIT_PREVIEW
  m_wantEngineLit = true;
  if (m_engineBackend)
  {
    return;
  }

  if (litSessionGuard().owner() && litSessionGuard().owner() != this)
  {
    if (!allowTakeover || !litSessionGuard().requestYield(this))
    {
      updateStatusBadge();
      return;
    }
  }

  if (!litSessionGuard().claim(this, [this]() { stopEngineLitPreview(); }))
  {
    updateStatusBadge();
    return;
  }

  auto backend = std::make_unique<EngineLitBackend>();
  backend->instance = std::make_unique<QVulkanInstance>();
  if (backend->instance->supportedApiVersion() < QVersionNumber{1, 2})
  {
    m_wantEngineLit = false;
    litSessionGuard().release(this);
    m_statusLabel->setText(tr("Software PBR (Vulkan 1.2 unavailable)"));
    if (m_engineLitBtn)
    {
      m_engineLitBtn->setChecked(false);
    }
    return;
  }

  backend->instance->setApiVersion(QVersionNumber{1, 2});
  backend->instance->setFlags(QVulkanInstance::NoDebugOutputRedirect);
  if (!backend->instance->create())
  {
    m_wantEngineLit = false;
    litSessionGuard().release(this);
    m_statusLabel->setText(tr("Software PBR (Vulkan instance failed)"));
    if (m_engineLitBtn)
    {
      m_engineLitBtn->setChecked(false);
    }
    return;
  }

  auto handles = lit::InstanceHandles{};
  handles.instance = backend->instance->vkInstance();
  handles.getInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
    backend->instance->getInstanceProcAddr("vkGetInstanceProcAddr"));
  for (const auto& ext : backend->instance->extensions())
  {
    handles.enabledExtensions.push_back(ext.toStdString());
  }

  if (!lit::initInstanceDispatcher(handles))
  {
    m_wantEngineLit = false;
    backend->instance.reset();
    litSessionGuard().release(this);
    m_statusLabel->setText(tr("Software PBR (Vulkan dispatcher busy)"));
    if (m_engineLitBtn)
    {
      m_engineLitBtn->setChecked(false);
    }
    return;
  }
  backend->dispatcherInitialised = true;

  // Virtual material declarations injected in-memory (C8: zero writes to game dir)
  const std::string virtualDeclText =
    std::string{VirtualPreviewDeclName} + "\n"
    "{\n"
    "  qer_editorimage _white\n"
    "  basecolormap _white\n"
    "}\n\n"
    "textures/_tb_ma/backdrop\n"
    "{\n"
    "  qer_editorimage _black\n"
    "  {\n"
    "    blend diffusemap\n"
    "    map _black\n"
    "  }\n"
    "}\n";

  backend->listener = std::make_shared<lit::feed::GuardedListener>();

  auto matOpts = lit::MaterialServiceOptions{};
  matOpts.makeSource = [gamePath = m_gamePath, virtualDeclText](
                         const std::atomic<bool>& cancel) {
    std::unique_ptr<lit::DeclSource> inner;
    if (!gamePath.empty())
    {
      inner = std::make_unique<lit::GameDeclSource>(gamePath, &cancel);
    }
    return std::unique_ptr<lit::DeclSource>{
      std::make_unique<OverlayDeclSource>(std::move(inner), virtualDeclText)};
  };
  matOpts.parseAll = true;
  matOpts.listener = lit::feed::GuardedListener::listener(backend->listener);
  auto matRes = lit::MaterialService::create(std::move(matOpts));
  if (matRes.is_error())
  {
    m_wantEngineLit = false;
    backend->instance.reset();
    static_cast<void>(lit::resetDispatcher());
    litSessionGuard().release(this);
    m_statusLabel->setText(tr("Software PBR (Material service unavailable)"));
    if (m_engineLitBtn)
    {
      m_engineLitBtn->setChecked(false);
    }
    return;
  }
  backend->materials = std::move(matRes).value();

  auto sessOpts = lit::SessionOptions{};
  sessOpts.gamePath = m_gamePath;
  static std::atomic<std::uint64_t> nextGen{1000};
  backend->generation = nextGen.fetch_add(1);

  auto selfForEvents = QPointer<MaterialAssemblerPreviewWidget>{this};
  auto sessionRes = lit::LitSession::create(
    handles,
    VK_NULL_HANDLE,
    static_cast<std::uint32_t>(EnginePreviewSize),
    static_cast<std::uint32_t>(EnginePreviewSize),
    std::move(sessOpts),
    [selfForEvents](const lit::SessionEvent ev, std::string, const std::uint64_t) {
      if (ev == lit::SessionEvent::ReadyForSnapshot && selfForEvents)
      {
        QMetaObject::invokeMethod(
          selfForEvents,
          [selfForEvents]() {
            if (selfForEvents && selfForEvents->flushPendingStudioSnapshot())
            {
              {
                auto lock = std::scoped_lock{selfForEvents->m_engineBackend->mutex};
                selfForEvents->m_engineBackend->dirty = true;
              }
              selfForEvents->m_engineBackend->cv.notify_one();
            }
          },
          Qt::QueuedConnection);
      }
    },
    backend->generation,
    backend->materials.get());

  if (sessionRes.is_error())
  {
    m_wantEngineLit = false;
    backend->listener->detach();
    backend->materials->requestStop();
    backend->instance.reset();
    static_cast<void>(lit::resetDispatcher());
    backend->materials->join();
    backend->materials.reset();
    litSessionGuard().release(this);
    m_statusLabel->setText(tr("Software PBR (Engine Lit unavailable)"));
    if (m_engineLitBtn)
    {
      m_engineLitBtn->setChecked(false);
    }
    return;
  }

  backend->session = std::move(sessionRes).value();
  backend->listener->attach(backend->session.get());
  backend->session->setExposed(true);

  m_engineBackend = std::move(backend);
  pushMaterialToEngineBackend();
  pushSceneAndCameraToEngineBackend(true, true);

  // Start background readback worker so GUI thread never blocks on GPU frames
  auto self = QPointer<MaterialAssemblerPreviewWidget>{this};
  auto* be = m_engineBackend.get();
  be->worker = std::thread{[be, self]() {
    while (true)
    {
      {
        auto lock = std::unique_lock{be->mutex};
        be->cv.wait(lock, [&]() { return be->stopWorker || be->dirty; });
        if (be->stopWorker)
        {
          break;
        }
        be->dirty = false;
      }

      auto imgRes = be->session->readbackLdr(std::chrono::milliseconds{2500});
      if (imgRes.is_success())
      {
        const auto& ldr = imgRes.value();
        if (ldr.width > 0 && ldr.height > 0 && ldr.rgba.size() >= ldr.width * ldr.height * 4)
        {
          auto qimg = QImage{
            static_cast<int>(ldr.width), static_cast<int>(ldr.height), QImage::Format_RGBA8888};
          for (std::uint32_t y = 0; y < ldr.height; ++y)
          {
            std::memcpy(
              qimg.scanLine(static_cast<int>(y)),
              ldr.rgba.data() + y * ldr.width * 4,
              ldr.width * 4);
          }
          QMetaObject::invokeMethod(
            self,
            [self, frame = std::move(qimg)]() mutable {
              if (!self || !self->isEngineLitActive())
              {
                return;
              }
              self->m_displayImage = std::move(frame);
              self->update();
            },
            Qt::QueuedConnection);
        }
      }
    }
  }};

  updateStatusBadge();
#else
  (void)allowTakeover;
#endif
}

void MaterialAssemblerPreviewWidget::stopEngineLitPreview()
{
  stopEngineLitInternal(true);
}

void MaterialAssemblerPreviewWidget::stopEngineLitInternal(const bool clearWant)
{
  if (clearWant)
  {
    m_wantEngineLit = false;
  }
#ifdef TB_ENABLE_LIT_PREVIEW
  if (!m_engineBackend)
  {
    litSessionGuard().release(this);
    updateStatusBadge();
    return;
  }

  auto backend = std::move(m_engineBackend);

  // Teardown order per FEED.md §8:
  // 1. Detach guarded listener so no tableChanged() calls reach session during teardown
  if (backend->listener)
  {
    backend->listener->detach();
  }

  // 2. Wake & join readback worker (requestStop wakes any blocked readbackLdr immediately)
  {
    auto lock = std::scoped_lock{backend->mutex};
    backend->stopWorker = true;
  }
  backend->cv.notify_all();
  if (backend->session)
  {
    backend->session->requestStop();
  }
  if (backend->worker.joinable())
  {
    backend->worker.join();
  }

  // 3. Request parse thread stop before stopping session
  if (backend->materials)
  {
    backend->materials->requestStop();
  }

  // 4. Stop render thread, release GPU objects, destroy VkDevice, drop session
  if (backend->session)
  {
    backend->session->stopRenderThread();
    backend->session->releaseGpuObjects();
    backend->session->destroyVkDevice();
    backend->session.reset();
  }

  // 5. Destroy QVulkanInstance, then reset Vulkan dispatcher
  backend->instance.reset();
  if (backend->dispatcherInitialised)
  {
    static_cast<void>(lit::resetDispatcher());
  }

  // 6. Last: destroy MaterialService registry on its parse thread and join it
  if (backend->materials)
  {
    backend->materials->join();
    backend->materials.reset();
  }

  litSessionGuard().release(this);
  if (isVisible())
  {
    renderSoftwarePreview();
    update();
  }
  updateStatusBadge();
#endif
}

#ifdef TB_ENABLE_LIT_PREVIEW

void MaterialAssemblerPreviewWidget::pushMaterialToEngineBackend()
{
  if (!m_engineBackend || !m_engineBackend->materials)
  {
    return;
  }
  auto* mats = m_engineBackend->materials.get();

  auto setOrClear = [&](const std::string& name, const std::optional<img::Image>& img) {
    if (img.has_value() && img->width > 0 && img->height > 0)
    {
      static_cast<void>(mats->setImageOverride(name, makePreviewOverride(*img)));
    }
    else
    {
      mats->clearImageOverride(name);
    }
  };

  setOrClear(VirtualPreviewDeclName, m_baseColor);
  setOrClear(std::string{VirtualPreviewDeclName} + "_local", m_normal);
  const auto rmaoName =
    std::string{VirtualPreviewDeclName} + std::string{mdl::rmaoSuffix(m_spec.includeDisplacementAlpha)};
  const auto inactiveRmaoName =
    std::string{VirtualPreviewDeclName}
    + std::string{mdl::rmaoSuffix(!m_spec.includeDisplacementAlpha)};
  mats->clearImageOverride(inactiveRmaoName);
  setOrClear(rmaoName, m_rmao);
  setOrClear(std::string{VirtualPreviewDeclName} + "_glow", m_emissive);
  setOrClear(std::string{VirtualPreviewDeclName} + "_s", m_legacySpecular);

  const auto body =
    mdl::generateMaterialMtrBody(m_spec, m_presence, VirtualPreviewDeclName);
  static_cast<void>(mats->reparseMaterial(VirtualPreviewDeclName, body));

  {
    auto lock = std::scoped_lock{m_engineBackend->mutex};
    m_engineBackend->dirty = true;
  }
  m_engineBackend->cv.notify_one();
}

bool MaterialAssemblerPreviewWidget::flushPendingStudioSnapshot()
{
  if (!m_engineBackend || !m_engineBackend->session)
  {
    return false;
  }
  const bool initial = !m_engineBackend->hasInitialSnapshot;
  const lit::PreviewId nextNodeId =
    (m_shape == MaterialPreviewShape::Sphere) ? SphereNodeId : QuadNodeId;
  const bool needGeom =
    initial || (m_engineBackend->dirtyGeom && m_engineBackend->activeGeomNodeId != nextNodeId);
  const bool needLights = initial || m_engineBackend->dirtyLights;
  if (!needGeom && !needLights)
  {
    return false;
  }

  auto snap = buildStudioSnapshot(
    m_shape,
    m_engineBackend->generation,
    m_engineBackend->snapshotSeq + 1,
    initial,
    m_engineBackend->activeGeomNodeId,
    needGeom,
    needLights,
    m_lightAngleDeg,
    m_lightIntensity);

  if (m_engineBackend->session->offerSnapshot(snap))
  {
    ++m_engineBackend->snapshotSeq;
    m_engineBackend->hasInitialSnapshot = true;
    if (needGeom)
    {
      m_engineBackend->activeGeomNodeId = nextNodeId;
      m_engineBackend->dirtyGeom = false;
    }
    if (needLights)
    {
      m_engineBackend->dirtyLights = false;
    }
    return true;
  }
  return false;
}

void MaterialAssemblerPreviewWidget::pushSceneAndCameraToEngineBackend(
  const bool rebuildScene, const bool rebuildLights)
{
  if (!m_engineBackend || !m_engineBackend->session)
  {
    return;
  }
  if (rebuildScene)
  {
    m_engineBackend->dirtyGeom = true;
  }
  if (rebuildLights)
  {
    m_engineBackend->dirtyLights = true;
  }
  if (m_engineBackend->dirtyGeom || m_engineBackend->dirtyLights)
  {
    const bool initial = !m_engineBackend->hasInitialSnapshot;
    if (!flushPendingStudioSnapshot() && initial)
    {
      for (int attempt = 0; attempt < 50; ++attempt)
      {
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
        if (flushPendingStudioSnapshot())
        {
          break;
        }
      }
    }
  }

  const float yawRad = m_yawDeg * (Pi / 180.0f);
  const float pitchRad = m_pitchDeg * (Pi / 180.0f);
  const float cp = std::cos(pitchRad);
  const auto eye = vm::vec3f{
    m_distance * cp * std::sin(yawRad),
    -m_distance * cp * std::cos(yawRad),
    m_distance * std::sin(pitchRad),
  };
  auto cam = lit::feed::cameraLookingAt(eye, vm::vec3f{0.0f, 0.0f, 0.0f}, 45.0f);
  cam.viewportWidth = static_cast<std::uint32_t>(EnginePreviewSize);
  cam.viewportHeight = static_cast<std::uint32_t>(EnginePreviewSize);
  m_engineBackend->session->setCamera(cam);

  {
    auto lock = std::scoped_lock{m_engineBackend->mutex};
    m_engineBackend->dirty = true;
  }
  m_engineBackend->cv.notify_one();
}

#endif // TB_ENABLE_LIT_PREVIEW

void MaterialAssemblerPreviewWidget::updateStatusBadge()
{
  if (!m_statusLabel)
  {
    return;
  }
#ifdef TB_ENABLE_LIT_PREVIEW
  const bool active = isEngineLitActive();
  if (m_engineLitBtn)
  {
    m_engineLitBtn->setChecked(active);
  }
  if (active)
  {
    m_statusLabel->setText(tr("Engine Lit (RBDOOM-3-BFG) — Drag to orbit, wheel to zoom"));
  }
  else if (litSessionGuard().owner() && litSessionGuard().owner() != this)
  {
    m_statusLabel->setText(
      tr("Software PBR (Lit Preview panel active — click Engine Lit to take over)"));
  }
  else
  {
    m_statusLabel->setText(
      tr("Software PBR — Click 'Engine Lit' for RBDOOM shader parity"));
  }
#else
  m_statusLabel->setText(tr("Software PBR — Drag to orbit, wheel to zoom"));
#endif
}

int MaterialAssemblerPreviewWidget::desiredSoftwarePreviewSize() const
{
  const QRect avail =
    (m_canvasArea && m_canvasArea->width() > 4 && m_canvasArea->height() > 4)
      ? m_canvasArea->geometry().adjusted(4, 2, -4, -2)
      : rect().adjusted(4, 34, -4, -84);
  const int side = std::min(std::max(0, avail.width()), std::max(0, avail.height()));
  if (side <= 0)
  {
    return SoftwarePreviewSize;
  }
  const int scaled = static_cast<int>(std::lround(static_cast<double>(side) * devicePixelRatioF()));
  return std::clamp(scaled, SoftwarePreviewSize, 512);
}

void MaterialAssemblerPreviewWidget::renderSoftwarePreview()
{
  if (isEngineLitActive())
  {
    return;
  }

  const int fullSize = desiredSoftwarePreviewSize();
  const int size = (m_dragging || m_lightDragging) ? std::min(fullSize, 192) : fullSize;
  m_lastSoftwareSize = size;
  auto imgOut = QImage{size, size, QImage::Format_RGBA8888};

  const float yawRad = m_yawDeg * (Pi / 180.0f);
  const float pitchRad = m_pitchDeg * (Pi / 180.0f);
  const float cp = std::cos(pitchRad);

  const Vec3 eye = {
    m_distance * cp * std::sin(yawRad),
    -m_distance * cp * std::cos(yawRad),
    m_distance * std::sin(pitchRad),
  };
  const Vec3 fwd = normalize3(Vec3{0.0f, 0.0f, 0.0f} - eye);
  const Vec3 right = normalize3(cross3(fwd, Vec3{0.0f, 0.0f, 1.0f}));
  const Vec3 up = normalize3(cross3(right, fwd));
  const float tanHalfFov = std::tan(22.5f * (Pi / 180.0f));

  // Adjustable 3-point studio light rig (matches EngineLitBackend)
  struct StudioLight
  {
    Vec3 dir;
    Vec3 color;
  };
  const float intensity = std::clamp(m_lightIntensity, 0.0f, 4.0f);
  const std::array<StudioLight, 3> lights = {{
    {normalize3(rotateZ({140.0f, -160.0f, 140.0f}, m_lightAngleDeg)),
     Vec3{2.4f, 2.30f, 2.15f} * intensity},
    {normalize3(rotateZ({-160.0f, -120.0f, 40.0f}, m_lightAngleDeg)),
     Vec3{0.65f, 0.80f, 1.05f} * intensity},
    {normalize3(rotateZ({40.0f, 180.0f, 130.0f}, m_lightAngleDeg)),
     Vec3{1.15f, 1.22f, 1.40f} * intensity},
  }};

  const bool isLegacy = (m_spec.workflow == mdl::MaterialWorkflowMode::LegacySpecular);
  const float radius = 64.0f;

  for (int py = 0; py < size; ++py)
  {
    auto* row = imgOut.scanLine(py);
    const float ndcY = 1.0f - 2.0f * (static_cast<float>(py) + 0.5f) / static_cast<float>(size);
    for (int px = 0; px < size; ++px)
    {
      const float ndcX = 2.0f * (static_cast<float>(px) + 0.5f) / static_cast<float>(size) - 1.0f;
      const Vec3 rayDir = normalize3(fwd + right * (ndcX * tanHalfFov) + up * (ndcY * tanHalfFov));

      bool hit = false;
      Vec3 hitPos{};
      Vec3 geomN{};
      Vec3 tangent{};
      Vec3 bitangent{};
      float u = 0.0f;
      float v = 0.0f;

      if (m_shape == MaterialPreviewShape::Sphere)
      {
        const float b = dot3(eye, rayDir);
        const float c = dot3(eye, eye) - radius * radius;
        const float disc = b * b - c;
        if (disc >= 0.0f)
        {
          const float t = -b - std::sqrt(disc);
          if (t > 0.0f)
          {
            hit = true;
            hitPos = eye + rayDir * t;
            geomN = normalize3(hitPos);
            const float phi = std::atan2(geomN.y, geomN.x);
            const float theta = std::acos(std::clamp(geomN.z, -1.0f, 1.0f));
            u = (phi / (2.0f * Pi) + 0.5f) * 2.0f;
            v = theta / Pi;
            tangent = normalize3({-std::sin(phi), std::cos(phi), 0.0f});
            bitangent = normalize3(cross3(geomN, tangent));
          }
        }
      }
      else
      {
        // Flat Quad in plane y = 0, x in [-64, 64], z in [-64, 64], facing -Y
        if (std::abs(rayDir.y) > 1e-5f)
        {
          const float t = -eye.y / rayDir.y;
          if (t > 0.0f)
          {
            const Vec3 p = eye + rayDir * t;
            if (std::abs(p.x) <= radius && std::abs(p.z) <= radius)
            {
              if (rayDir.y > 0.0f || m_spec.keywords.twoSided)
              {
                hit = true;
                hitPos = p;
                geomN = (rayDir.y > 0.0f) ? Vec3{0.0f, -1.0f, 0.0f} : Vec3{0.0f, 1.0f, 0.0f};
                tangent = {1.0f, 0.0f, 0.0f};
                bitangent = {0.0f, 0.0f, -1.0f};
                u = (p.x + radius) / (2.0f * radius);
                v = 1.0f - (p.z + radius) / (2.0f * radius);
              }
            }
          }
        }
      }

      // Studio dark gradient backdrop
      const float bgGrad = 0.09f + 0.07f * (1.0f - static_cast<float>(py) / static_cast<float>(size));
      Vec3 finalColor = {bgGrad, bgGrad * 1.04f, bgGrad * 1.12f};

      if (hit)
      {
        const auto baseSample = sampleNearest(m_baseColor, u, v, {0.55f, 0.55f, 0.58f, 1.0f});
        const bool discarded =
          m_spec.keywords.alphaTest
          && baseSample[3] < static_cast<float>(m_spec.keywords.alphaTestThreshold);
        if (!discarded)
        {
          const Vec3 albedoLin = srgbToLinear({baseSample[0], baseSample[1], baseSample[2]});

          Vec3 N = geomN;
          if (m_normal.has_value())
          {
            const auto ns = sampleNearest(m_normal, u, v, {0.5f, 0.5f, 1.0f, 1.0f});
            const float nx = ns[0] * 2.0f - 1.0f;
            const float ny = ns[1] * 2.0f - 1.0f;
            const float nz = std::max(ns[2] * 2.0f - 1.0f, 0.05f);
            N = normalize3(tangent * nx + bitangent * ny + geomN * nz);
          }

          float roughness = 0.72f;
          float metallic = 0.0f;
          float ao = 1.0f;
          Vec3 f0Override = {0.04f, 0.04f, 0.04f};
          if (!isLegacy && m_rmao.has_value())
          {
            const auto rs = sampleNearest(m_rmao, u, v, {0.8f, 0.0f, 1.0f, 1.0f});
            roughness = std::clamp(rs[0], 0.04f, 1.0f);
            metallic = std::clamp(rs[1], 0.0f, 1.0f);
            ao = std::clamp(rs[2], 0.0f, 1.0f);
          }
          else if (isLegacy && m_legacySpecular.has_value())
          {
            const auto ss = sampleNearest(m_legacySpecular, u, v, {0.2f, 0.2f, 0.2f, 1.0f});
            f0Override = srgbToLinear({ss[0], ss[1], ss[2]});
            const float specLum = 0.2126f * ss[0] + 0.7152f * ss[1] + 0.0722f * ss[2];
            roughness = std::clamp(1.0f - specLum * 0.75f, 0.12f, 0.92f);
          }

          const Vec3 V = normalize3(eye - hitPos);
          Vec3 lit = albedoLin * (0.08f * intensity * ao);
          for (const auto& light : lights)
          {
            lit = lit
                  + ggxLightContribution(
                    N, V, light.dir, light.color, albedoLin, roughness, metallic, f0Override, isLegacy)
                      * ao;
          }

          if (m_emissive.has_value())
          {
            const auto es = sampleNearest(m_emissive, u, v, {0.0f, 0.0f, 0.0f, 1.0f});
            lit = lit + srgbToLinear({es[0], es[1], es[2]}) * 1.6f;
          }

          if (m_spec.keywords.translucent)
          {
            const float alpha = std::clamp(baseSample[3] * 0.65f, 0.15f, 0.85f);
            finalColor = lit * alpha + finalColor * (1.0f - alpha);
          }
          else
          {
            finalColor = lit;
          }
        }
      }

      row[px * 4 + 0] = static_cast<unsigned char>(std::lround(linearToSrgbByte(finalColor.x)));
      row[px * 4 + 1] = static_cast<unsigned char>(std::lround(linearToSrgbByte(finalColor.y)));
      row[px * 4 + 2] = static_cast<unsigned char>(std::lround(linearToSrgbByte(finalColor.z)));
      row[px * 4 + 3] = 255;
    }
  }

  m_displayImage = std::move(imgOut);
}

void MaterialAssemblerPreviewWidget::paintEvent(QPaintEvent*)
{
  QPainter painter{this};
  painter.fillRect(rect(), QColor{22, 24, 28});

  const QRect avail =
    (m_canvasArea && m_canvasArea->width() > 4 && m_canvasArea->height() > 4)
      ? m_canvasArea->geometry().adjusted(4, 2, -4, -2)
      : rect().adjusted(4, 34, -4, -84);
  if (avail.width() > 4 && avail.height() > 4 && !m_displayImage.isNull())
  {
    const int side = std::min(avail.width(), avail.height());
    const QRect target{
      avail.center().x() - side / 2,
      avail.center().y() - side / 2,
      side,
      side,
    };
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.drawImage(target, m_displayImage);
  }
}

void MaterialAssemblerPreviewWidget::resizeEvent(QResizeEvent* event)
{
  QWidget::resizeEvent(event);
  if (m_resizeDebounce && !isEngineLitActive())
  {
    m_resizeDebounce->start();
  }
}

void MaterialAssemblerPreviewWidget::mousePressEvent(QMouseEvent* event)
{
  if (event->button() == Qt::LeftButton)
  {
    m_dragging = true;
    m_lastMousePos = event->pos();
    event->accept();
    return;
  }
  QWidget::mousePressEvent(event);
}

void MaterialAssemblerPreviewWidget::mouseMoveEvent(QMouseEvent* event)
{
  if (m_dragging)
  {
    const QPoint delta = event->pos() - m_lastMousePos;
    m_lastMousePos = event->pos();
    m_yawDeg += static_cast<float>(delta.x()) * 0.7f;
    m_pitchDeg = std::clamp(m_pitchDeg + static_cast<float>(delta.y()) * 0.5f, -80.0f, 80.0f);
#ifdef TB_ENABLE_LIT_PREVIEW
    if (m_engineBackend)
    {
      pushSceneAndCameraToEngineBackend(false);
    }
    else
    {
      renderSoftwarePreview();
    }
#else
    renderSoftwarePreview();
#endif
    update();
    event->accept();
    return;
  }
  QWidget::mouseMoveEvent(event);
}

void MaterialAssemblerPreviewWidget::mouseReleaseEvent(QMouseEvent* event)
{
  if (event->button() == Qt::LeftButton && m_dragging)
  {
    m_dragging = false;
    if (!isEngineLitActive() && m_lastSoftwareSize < desiredSoftwarePreviewSize())
    {
      renderSoftwarePreview();
      update();
    }
    event->accept();
    return;
  }
  QWidget::mouseReleaseEvent(event);
}

void MaterialAssemblerPreviewWidget::wheelEvent(QWheelEvent* event)
{
  const float delta = static_cast<float>(event->angleDelta().y()) / 120.0f;
  m_distance = std::clamp(m_distance - delta * 18.0f, 110.0f, 420.0f);
#ifdef TB_ENABLE_LIT_PREVIEW
  if (m_engineBackend)
  {
    pushSceneAndCameraToEngineBackend(false);
  }
  else
  {
    renderSoftwarePreview();
  }
#else
  renderSoftwarePreview();
#endif
  update();
  event->accept();
}

void MaterialAssemblerPreviewWidget::hideEvent(QHideEvent* event)
{
  stopEngineLitInternal(false);
  QWidget::hideEvent(event);
}

void MaterialAssemblerPreviewWidget::showEvent(QShowEvent* event)
{
  QWidget::showEvent(event);
  if (m_wantEngineLit && !isEngineLitActive())
  {
    startEngineLitPreview(false);
  }
}

} // namespace tb::ui
