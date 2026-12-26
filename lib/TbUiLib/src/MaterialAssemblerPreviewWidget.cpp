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
#include <QThreadPool>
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
#include <latch>
#include <mutex>
#include <thread>

#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)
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

inline const std::array<float, 256>& srgbByteToLinearLut()
{
  static const auto lut = []() {
    auto t = std::array<float, 256>{};
    for (size_t i = 0; i < 256; ++i)
    {
      t[i] = std::pow(static_cast<float>(i) / 255.0f, 2.2f);
    }
    return t;
  }();
  return lut;
}

inline const std::array<unsigned char, 4096>& filmicMappedToSrgbByteLut()
{
  static const auto lut = []() {
    auto t = std::array<unsigned char, 4096>{};
    for (size_t i = 0; i < 4096; ++i)
    {
      const float mapped = static_cast<float>(i) / 4095.0f;
      const float srgb = std::clamp(std::pow(mapped, 1.0f / 2.2f), 0.0f, 1.0f) * 255.0f;
      t[i] = static_cast<unsigned char>(std::lround(srgb));
    }
    return t;
  }();
  return lut;
}

inline std::array<unsigned char, 4> sampleNearestBytes(
  const img::Image& image, const float u, const float v)
{
  const float fu = u - std::floor(u);
  const float fv = v - std::floor(v);
  const size_t px = std::min(
    static_cast<size_t>(fu * static_cast<float>(image.width)), image.width - 1);
  const size_t py = std::min(
    static_cast<size_t>(fv * static_cast<float>(image.height)), image.height - 1);
  const size_t off = (py * image.width + px) * 4;
  return {
    image.pixels[off + 0],
    image.pixels[off + 1],
    image.pixels[off + 2],
    image.pixels[off + 3],
  };
}

inline Vec3 srgbToLinear(const Vec3& c)
{
  const auto& lut = srgbByteToLinearLut();
  return {
    lut[static_cast<size_t>(std::clamp(c.x, 0.0f, 1.0f) * 255.0f + 0.5f)],
    lut[static_cast<size_t>(std::clamp(c.y, 0.0f, 1.0f) * 255.0f + 0.5f)],
    lut[static_cast<size_t>(std::clamp(c.z, 0.0f, 1.0f) * 255.0f + 0.5f)],
  };
}

inline unsigned char linearToSrgbByteFast(const float v)
{
  if (v <= 0.0f)
  {
    return 0u;
  }
  const float mapped = v / (1.0f + v);
  const size_t idx =
    std::min<size_t>(4095u, static_cast<size_t>(mapped * 4095.0f + 0.5f));
  return filmicMappedToSrgbByteLut()[idx];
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
  const float oneMinusVdotH = 1.0f - vdoth;
  const float om2 = oneMinusVdotH * oneMinusVdotH;
  const float fresnelPow = om2 * om2 * oneMinusVdotH;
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

#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)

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

#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)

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
  int snapshotRetryCount = 0;
  std::optional<lit::PreviewId> activeGeomNodeId;
  std::string lastMtrBody;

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

#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)
  m_notifierConnection +=
    litSessionGuard().ownerDidChangeNotifier.connect([this]() { updateStatusBadge(); });
#endif

  renderSoftwarePreview();
  updateStatusBadge();
}

MaterialAssemblerPreviewWidget::~MaterialAssemblerPreviewWidget()
{
  m_notifierConnection.disconnect();
  stopEngineLitInternal(true, true);
  if (m_softwareRenderPool)
  {
    m_softwareRenderPool->waitForDone();
    m_softwareRenderPool.reset();
  }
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

#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)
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
  // Always sits over the dark studio preview viewport, so keep explicit high-contrast
  // light label ink on the dark translucent overlay regardless of application theme.
  // Scope the dark background strictly to the container ID so descendant spinboxes and
  // the Reset tool button retain normal theme styling (readable under Ossuary).
  auto* lightPanel = new QWidget{this};
  lightPanel->setObjectName(QStringLiteral("MaterialAssemblerPreview_LightPanel"));
  lightPanel->setAttribute(Qt::WA_StyledBackground, true);
  lightPanel->setStyleSheet(
    QStringLiteral(
      "#MaterialAssemblerPreview_LightPanel { background: rgba(28, 31, 37, 220); }"
      "#MaterialAssemblerPreview_LightPanel QLabel { color: #e2e6ec; background: transparent; }"));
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

  // Status label sits directly over paintEvent()'s dark studio viewport (rgb(22, 24, 28)).
  m_statusLabel = new QLabel{this};
  m_statusLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  m_statusLabel->setStyleSheet(
    QStringLiteral("QLabel { color: #c0c7d1; background: transparent; font-size: 11px; padding: 2px 6px; }"));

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

  m_snapshotRetryTimer = new QTimer{this};
  m_snapshotRetryTimer->setSingleShot(true);

  m_wheelRenderDebounce = new QTimer{this};
  m_wheelRenderDebounce->setSingleShot(true);
  m_wheelRenderDebounce->setInterval(16);
  connect(m_wheelRenderDebounce, &QTimer::timeout, this, [this]() {
    if (!isEngineLitActive())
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
    if (!isEngineLitActive() && m_lastSoftwareSize < desiredSoftwarePreviewSize())
    {
      renderSoftwarePreview();
      update();
    }
  });
  m_snapshotRetryTimer->setInterval(16);
#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)
  connect(m_snapshotRetryTimer, &QTimer::timeout, this, [this]() {
    if (!m_engineBackend || !m_engineBackend->session)
    {
      return;
    }
    if (!m_engineBackend->dirtyGeom && !m_engineBackend->dirtyLights)
    {
      m_engineBackend->snapshotRetryCount = 0;
      return;
    }
    if (flushPendingStudioSnapshot())
    {
      m_engineBackend->snapshotRetryCount = 0;
      {
        auto lock = std::scoped_lock{m_engineBackend->mutex};
        m_engineBackend->dirty = true;
      }
      m_engineBackend->cv.notify_one();
    }
    else if (++m_engineBackend->snapshotRetryCount < 60)
    {
      m_snapshotRetryTimer->start();
    }
  });
#endif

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
#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)
  if (m_engineBackend)
  {
    pushSceneAndCameraToEngineBackend(true, false);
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
#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)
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
#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)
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
#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)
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

void MaterialAssemblerPreviewWidget::setReparenting(const bool reparenting)
{
  m_reparenting = reparenting;
}

bool MaterialAssemblerPreviewWidget::isReparenting() const
{
  return m_reparenting;
}

void MaterialAssemblerPreviewWidget::setInteractiveDrag(const bool dragging)
{
  if (m_interactiveDrag == dragging)
  {
    return;
  }
  m_interactiveDrag = dragging;
  if (
    !m_interactiveDrag && !isEngineLitActive()
    && m_lastSoftwareSize < desiredSoftwarePreviewSize())
  {
    renderSoftwarePreview();
    update();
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
  }
  if ((dirtyMask & DirtyNormal) != 0u)
  {
    m_normal =
      mdl::resolveFilteredSlotImage(spec, images, mdl::MaterialComponentSlot::Normal);
  }
  if ((dirtyMask & DirtyRmao) != 0u)
  {
    m_rmao = precomputedRmao.has_value() ? precomputedRmao
                                         : mdl::resolveEffectiveRmaoImage(spec, images);
  }
  if ((dirtyMask & DirtyEmissive) != 0u)
  {
    m_emissive =
      mdl::resolveFilteredSlotImage(spec, images, mdl::MaterialComponentSlot::Emissive);
  }
  if ((dirtyMask & DirtyLegacySpec) != 0u)
  {
    m_legacySpecular = mdl::resolveFilteredSlotImage(
      spec, images, mdl::MaterialComponentSlot::LegacySpecular);
  }
  m_presence = images.presence(spec);

#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)
  if (m_engineBackend)
  {
    pushMaterialToEngineBackend(dirtyMask);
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
#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)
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

void MaterialAssemblerPreviewWidget::stopEngineLitInternal(
  const bool clearWant, const bool skipSoftwareFallback)
{
  if (clearWant)
  {
    m_wantEngineLit = false;
  }
#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)
  if (!m_engineBackend)
  {
    litSessionGuard().release(this);
    if (!skipSoftwareFallback)
    {
      updateStatusBadge();
    }
    return;
  }

  if (m_snapshotRetryTimer)
  {
    m_snapshotRetryTimer->stop();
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

#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)

void MaterialAssemblerPreviewWidget::pushMaterialToEngineBackend(const uint32_t dirtyMask)
{
  if (!m_engineBackend || !m_engineBackend->materials)
  {
    return;
  }
  auto* mats = m_engineBackend->materials.get();
  const uint32_t effectiveMask = m_engineBackend->lastMtrBody.empty() ? DirtyAll : dirtyMask;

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

  if ((effectiveMask & DirtyBaseColor) != 0u)
  {
    setOrClear(VirtualPreviewDeclName, m_baseColor);
  }
  if ((effectiveMask & DirtyNormal) != 0u)
  {
    setOrClear(std::string{VirtualPreviewDeclName} + "_local", m_normal);
  }
  if ((effectiveMask & DirtyRmao) != 0u)
  {
    const auto rmaoName =
      std::string{VirtualPreviewDeclName}
      + std::string{mdl::rmaoSuffix(m_spec.includeDisplacementAlpha)};
    const auto inactiveRmaoName =
      std::string{VirtualPreviewDeclName}
      + std::string{mdl::rmaoSuffix(!m_spec.includeDisplacementAlpha)};
    mats->clearImageOverride(inactiveRmaoName);
    setOrClear(rmaoName, m_rmao);
  }
  if ((effectiveMask & DirtyEmissive) != 0u)
  {
    setOrClear(std::string{VirtualPreviewDeclName} + "_glow", m_emissive);
  }
  if ((effectiveMask & DirtyLegacySpec) != 0u)
  {
    setOrClear(std::string{VirtualPreviewDeclName} + "_s", m_legacySpecular);
  }

  const auto body =
    mdl::generateMaterialMtrBody(m_spec, m_presence, VirtualPreviewDeclName);
  if (body != m_engineBackend->lastMtrBody)
  {
    m_engineBackend->lastMtrBody = body;
    static_cast<void>(mats->reparseMaterial(VirtualPreviewDeclName, body));
  }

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
    if (!flushPendingStudioSnapshot())
    {
      m_engineBackend->snapshotRetryCount = 0;
      if (m_snapshotRetryTimer && !m_snapshotRetryTimer->isActive())
      {
        m_snapshotRetryTimer->start();
      }
    }
    else if (m_snapshotRetryTimer)
    {
      m_snapshotRetryTimer->stop();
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
#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)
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
  const int size =
    (m_dragging || m_lightDragging || m_interactiveDrag || m_wheelZooming)
      ? std::min(fullSize, 192)
      : fullSize;
  m_lastSoftwareSize = size;
  auto imgOut = QImage{size, size, QImage::Format_RGBA8888};

  // Ensure LUTs are initialized once on the calling thread before spawning workers
  const auto& srgbLut = srgbByteToLinearLut();
  (void)filmicMappedToSrgbByteLut();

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
  const float sphereC = dot3(eye, eye) - radius * radius;
  const float invSize = 1.0f / static_cast<float>(size);
  const float invTwoPi = 1.0f / (2.0f * Pi);
  const float invPi = 1.0f / Pi;
  const float invTwoRadius = 1.0f / (2.0f * radius);
  constexpr float Inv255 = 1.0f / 255.0f;

  const bool hasValidBase = m_baseColor.has_value() && m_baseColor->width > 0
                            && m_baseColor->height > 0
                            && m_baseColor->pixels.size()
                                 >= m_baseColor->width * m_baseColor->height * 4;
  const bool hasValidNormal = m_normal.has_value() && m_normal->width > 0
                              && m_normal->height > 0
                              && m_normal->pixels.size()
                                   >= m_normal->width * m_normal->height * 4;
  const bool hasValidRmao = !isLegacy && m_rmao.has_value() && m_rmao->width > 0
                            && m_rmao->height > 0
                            && m_rmao->pixels.size() >= m_rmao->width * m_rmao->height * 4;
  const bool hasValidSpec = isLegacy && m_legacySpecular.has_value()
                            && m_legacySpecular->width > 0 && m_legacySpecular->height > 0
                            && m_legacySpecular->pixels.size()
                                 >= m_legacySpecular->width * m_legacySpecular->height * 4;
  const bool hasValidEmissive = m_emissive.has_value() && m_emissive->width > 0
                                && m_emissive->height > 0
                                && m_emissive->pixels.size()
                                     >= m_emissive->width * m_emissive->height * 4;
  const Vec3 fallbackAlbedoLin = srgbToLinear({0.55f, 0.55f, 0.58f});
  const float alphaThresh = static_cast<float>(m_spec.keywords.alphaTestThreshold);

  auto* const baseBits = imgOut.bits();
  const qsizetype stride = imgOut.bytesPerLine();

  const auto renderRows = [&](const int yBegin, const int yEnd) {
    for (int py = yBegin; py < yEnd; ++py)
    {
      auto* row = baseBits + static_cast<qsizetype>(py) * stride;
      const float ndcY = 1.0f - 2.0f * (static_cast<float>(py) + 0.5f) * invSize;
      const Vec3 rowBaseDir = fwd + up * (ndcY * tanHalfFov);
      const float bgGrad = 0.09f + 0.07f * (1.0f - static_cast<float>(py) * invSize);
      const Vec3 bgColor = {bgGrad, bgGrad * 1.04f, bgGrad * 1.12f};

      for (int px = 0; px < size; ++px)
      {
        const float ndcX = 2.0f * (static_cast<float>(px) + 0.5f) * invSize - 1.0f;
        const Vec3 rayDir = normalize3(rowBaseDir + right * (ndcX * tanHalfFov));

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
          const float disc = b * b - sphereC;
          if (disc >= 0.0f)
          {
            const float t = -b - std::sqrt(disc);
            if (t > 0.0f)
            {
              hit = true;
              hitPos = eye + rayDir * t;
              geomN = hitPos * (1.0f / radius);
              const float phi = std::atan2(geomN.y, geomN.x);
              const float theta = std::acos(std::clamp(geomN.z, -1.0f, 1.0f));
              u = (phi * invTwoPi + 0.5f) * 2.0f;
              v = theta * invPi;
              const float rxy = std::hypot(geomN.x, geomN.y);
              tangent = (rxy > 1e-5f) ? Vec3{-geomN.y / rxy, geomN.x / rxy, 0.0f}
                                      : Vec3{1.0f, 0.0f, 0.0f};
              bitangent = normalize3(cross3(tangent, geomN));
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
                  geomN =
                    (rayDir.y > 0.0f) ? Vec3{0.0f, -1.0f, 0.0f} : Vec3{0.0f, 1.0f, 0.0f};
                  tangent = {1.0f, 0.0f, 0.0f};
                  bitangent = {0.0f, 0.0f, -1.0f};
                  u = (p.x + radius) * invTwoRadius;
                  v = 1.0f - (p.z + radius) * invTwoRadius;
                }
              }
            }
          }
        }

        Vec3 finalColor = bgColor;

        if (hit)
        {
          Vec3 albedoLin = fallbackAlbedoLin;
          float baseAlpha = 1.0f;
          if (hasValidBase)
          {
            const auto b = sampleNearestBytes(*m_baseColor, u, v);
            albedoLin = {srgbLut[b[0]], srgbLut[b[1]], srgbLut[b[2]]};
            baseAlpha = static_cast<float>(b[3]) * Inv255;
          }
          const bool discarded = m_spec.keywords.alphaTest && baseAlpha < alphaThresh;
          if (!discarded)
          {
            Vec3 N = geomN;
            if (hasValidNormal)
            {
              const auto nb = sampleNearestBytes(*m_normal, u, v);
              const float nx = static_cast<float>(nb[0]) * (2.0f * Inv255) - 1.0f;
              const float ny = static_cast<float>(nb[1]) * (2.0f * Inv255) - 1.0f;
              const float nz =
                std::max(static_cast<float>(nb[2]) * (2.0f * Inv255) - 1.0f, 0.05f);
              N = normalize3(tangent * nx + bitangent * ny + geomN * nz);
            }

            float roughness = 0.72f;
            float metallic = 0.0f;
            float ao = 1.0f;
            Vec3 f0Override = {0.04f, 0.04f, 0.04f};
            if (hasValidRmao)
            {
              const auto rb = sampleNearestBytes(*m_rmao, u, v);
              roughness = std::clamp(static_cast<float>(rb[0]) * Inv255, 0.04f, 1.0f);
              metallic = static_cast<float>(rb[1]) * Inv255;
              ao = static_cast<float>(rb[2]) * Inv255;
            }
            else if (hasValidSpec)
            {
              const auto sb = sampleNearestBytes(*m_legacySpecular, u, v);
              f0Override = {srgbLut[sb[0]], srgbLut[sb[1]], srgbLut[sb[2]]};
              const float specLum =
                (0.2126f * static_cast<float>(sb[0]) + 0.7152f * static_cast<float>(sb[1])
                 + 0.0722f * static_cast<float>(sb[2]))
                * Inv255;
              roughness = std::clamp(1.0f - specLum * 0.75f, 0.12f, 0.92f);
            }

            const Vec3 V = normalize3(eye - hitPos);
            Vec3 lit = albedoLin * (0.08f * intensity * ao);
            for (const auto& light : lights)
            {
              lit = lit
                    + ggxLightContribution(
                        N,
                        V,
                        light.dir,
                        light.color,
                        albedoLin,
                        roughness,
                        metallic,
                        f0Override,
                        isLegacy)
                        * ao;
            }

            if (hasValidEmissive)
            {
              const auto eb = sampleNearestBytes(*m_emissive, u, v);
              lit = lit + Vec3{srgbLut[eb[0]], srgbLut[eb[1]], srgbLut[eb[2]]} * 1.6f;
            }

            if (m_spec.keywords.translucent)
            {
              const float alpha = std::clamp(baseAlpha * 0.65f, 0.15f, 0.85f);
              finalColor = lit * alpha + bgColor * (1.0f - alpha);
            }
            else
            {
              finalColor = lit;
            }
          }
        }

        row[px * 4 + 0] = linearToSrgbByteFast(finalColor.x);
        row[px * 4 + 1] = linearToSrgbByteFast(finalColor.y);
        row[px * 4 + 2] = linearToSrgbByteFast(finalColor.z);
        row[px * 4 + 3] = 255;
      }
    }
  };

  const int maxThreads = std::clamp(QThread::idealThreadCount(), 1, 8);
  const int numBands = (size >= 128 && maxThreads > 1) ? std::min(maxThreads, size / 32) : 1;
  if (numBands <= 1)
  {
    renderRows(0, size);
  }
  else
  {
    if (!m_softwareRenderPool)
    {
      m_softwareRenderPool = std::make_unique<QThreadPool>();
      m_softwareRenderPool->setMaxThreadCount(maxThreads);
    }
    auto* pool = m_softwareRenderPool.get();
    std::latch done{numBands - 1};
    const int bandH = (size + numBands - 1) / numBands;
    for (int b = 0; b < numBands - 1; ++b)
    {
      const int y0 = b * bandH;
      const int y1 = std::min(size, y0 + bandH);
      pool->start([&renderRows, &done, y0, y1]() {
        if (y0 < y1)
        {
          renderRows(y0, y1);
        }
        done.count_down();
      });
    }
    const int lastY0 = (numBands - 1) * bandH;
    if (lastY0 < size)
    {
      renderRows(lastY0, size);
    }
    done.wait();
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
#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)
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
#if defined(TB_ENABLE_LIT_PREVIEW) && defined(TB_ENABLE_LIT_BESPOKE)
  if (m_engineBackend)
  {
    pushSceneAndCameraToEngineBackend(false);
    update();
    event->accept();
    return;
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
  if (!m_reparenting)
  {
    stopEngineLitInternal(false);
  }
  QWidget::hideEvent(event);
}

void MaterialAssemblerPreviewWidget::showEvent(QShowEvent* event)
{
  QWidget::showEvent(event);
  if (!m_reparenting && m_wantEngineLit && !isEngineLitActive())
  {
    startEngineLitPreview(false);
  }
}

} // namespace tb::ui
