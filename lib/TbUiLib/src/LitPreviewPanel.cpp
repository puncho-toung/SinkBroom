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

#include "ui/LitPreviewPanel.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QFileSystemWatcher>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QImage>
#include <QLabel>
#include <QMetaObject>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QSettings>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedLayout>
#include <QTimer>
#include <QVBoxLayout>
#include <QWindow>

#include "LitSessionGuard.h"
#include "LitViewportRegistry.h"
#include "base/Logger.h"
#include "base/Notifier.h"
#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "gl/PerspectiveCamera.h"
#include "lit/LitBackend.h"
#include "lit/SinkBridgeBackend.h"
#include "mdl/GameConfig.h"
#include "mdl/GameEngineConfig.h"
#include "mdl/GameEngineProfile.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "mdl/Map_World.h"
#include "prefs/Preferences.h"
#include "ui/LitDocumentObserver.h"
#include "ui/MapDocument.h"
#include "ui/QPathUtils.h"
#include "ui/SystemPaths.h"
#include "ui/ViewConstants.h"
#include "ui/WidgetState.h"

#ifdef TB_ENABLE_LIT_BESPOKE
#include "LitSessionHost.h"
#include "lit/GameContainerIndex.h"
#include "lit/LitSession.h"
#include "lit/MaterialService.h"
#include "ui/LitPreviewWindow.h"
#endif

#include "kd/result.h"
#include "kd/string_compare.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <utility>

namespace tb::ui
{
namespace
{

using namespace std::chrono_literals;

#ifdef TB_ENABLE_LIT_BESPOKE
constexpr auto DeferredStopInterval = 10ms;
#endif

auto lastGeneration = std::uint64_t{0};

constexpr auto StatusInterval = 250ms;
constexpr auto AssetWatcherDebounceMs = 150;

constexpr auto StatusLabelName = "LitPreviewPanel_Status";
constexpr auto StatusTimerName = "LitPreviewPanel_StatusTimer";
constexpr auto DebugViewName = "LitPreviewPanel_DebugView";
constexpr auto OverridesName = "LitPreviewPanel_Overrides";
constexpr auto SsaoName = "LitPreviewPanel_Ssao";
constexpr auto ProgressiveAaName = "LitPreviewPanel_ProgressiveAa";
constexpr auto ForceAmbientName = "LitPreviewPanel_ForceAmbient";
constexpr auto ForceAmbientValueName = "LitPreviewPanel_ForceAmbientValue";
constexpr auto CheckedSuffix = "Checked";
constexpr auto ValueSuffix = "Value";
constexpr auto ForceAmbientSteps = 20;

std::optional<std::filesystem::path>& settingsFileForTesting()
{
  static auto file = std::optional<std::filesystem::path>{};
  return file;
}

LitSessionGuard& sessionGuard()
{
  return litSessionGuard();
}

#ifdef TB_ENABLE_LIT_BESPOKE
bool environmentFlag(const char* name)
{
  const auto value = qEnvironmentVariable(name).trimmed().toLower();
  return value == "1" || value == "true" || value == "yes";
}

lit::SessionOptions sessionOptions(
  Logger& logger, const lit::EngineFrameOverrides& overrides)
{
  auto options = lit::SessionOptions{};
  options.ssaoForTesting = overrides.ssao;
  options.progressiveAaForTesting = overrides.progressiveAa;
  options.forceAmbientForTesting = overrides.forceAmbient;
#ifndef NDEBUG
  options.validation = true;
#endif
  options.forceFifo = environmentFlag("TB_LIT_FORCE_FIFO");
  if (const auto frameLog = qEnvironmentVariable("TB_LIT_FRAME_LOG"); !frameLog.isEmpty())
  {
    if (const auto path = pathFromQString(frameLog); path.is_absolute())
    {
      options.frameLogPath = path;
    }
    else
    {
      logger.warn() << "Lit preview: TB_LIT_FRAME_LOG must be an absolute path; "
                       "no frame log is written";
    }
  }
  return options;
}

auto& defaultIndexFolderForTesting()
{
  static auto folder = std::optional<std::filesystem::path>{};
  return folder;
}
#endif

bool isDeclFileExtension(const std::filesystem::path& extLower)
{
  return extLower == ".mtr" || extLower == ".fx" || extLower == ".prt"
         || extLower == ".skin" || extLower == ".def";
}

bool isImageFileExtension(const std::filesystem::path& extLower)
{
  return extLower == ".tga" || extLower == ".png" || extLower == ".dds"
         || extLower == ".jpg" || extLower == ".jpeg" || extLower == ".exr";
}

std::string toLowerAscii(std::string s)
{
  for (char& ch : s)
  {
    if (ch >= 'A' && ch <= 'Z')
    {
      ch = static_cast<char>(ch - 'A' + 'a');
    }
  }
  return s;
}

std::optional<std::string> makeVfsRelativePath(
  const std::filesystem::path& filePath,
  const std::vector<std::filesystem::path>& contentRoots)
{
  std::error_code ec;
  for (const auto& root : contentRoots)
  {
    const auto rel = std::filesystem::relative(filePath, root, ec);
    if (!ec && !rel.empty())
    {
      const auto str = rel.generic_string();
      if (!str.starts_with(".."))
      {
        return str;
      }
    }
  }
  return std::nullopt;
}

} // namespace

// Embedded RGBA8 preview canvas for when "3D Viewport" compositing is unchecked
class LitPreviewPanel::BridgeCanvasWidget : public QWidget
{
public:
  explicit BridgeCanvasWidget(QWidget* parent = nullptr)
    : QWidget{parent}
  {
    setMinimumSize(160, 120);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAttribute(Qt::WA_OpaquePaintEvent);
  }

  void setBackend(std::shared_ptr<lit::SinkBridgeBackend> backend)
  {
    m_backend = std::move(backend);
    if (m_backend && isVisible())
    {
      m_backend->setViewportVisible(true);
    }
    syncSizeToBackend();
    update();
  }

  void syncSizeToBackend()
  {
    if (!m_backend || !isVisible())
    {
      return;
    }
    const auto r = devicePixelRatioF();
    const auto w = static_cast<std::uint32_t>(
      std::max(16L, std::lround(static_cast<double>(width()) * r)));
    const auto h = static_cast<std::uint32_t>(
      std::max(16L, std::lround(static_cast<double>(height()) * r)));
    m_backend->setViewportSize(w, h);
  }

protected:
  void paintEvent(QPaintEvent*) override
  {
    QPainter p{this};
    p.fillRect(rect(), Qt::black);
    if (!m_backend)
    {
      return;
    }
    m_backend->withLatestFrame([&](const lit::LitFrameView& frame) {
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
      p.setRenderHint(QPainter::SmoothPixmapTransform, true);
      p.drawImage(rect(), img);
    });
  }

  void resizeEvent(QResizeEvent* event) override
  {
    QWidget::resizeEvent(event);
    syncSizeToBackend();
  }

  void showEvent(QShowEvent* event) override
  {
    QWidget::showEvent(event);
    if (m_backend)
    {
      m_backend->setViewportVisible(true);
      syncSizeToBackend();
    }
  }

  void hideEvent(QHideEvent* event) override
  {
    if (m_backend)
    {
      m_backend->setViewportVisible(false);
    }
    QWidget::hideEvent(event);
  }

private:
  std::shared_ptr<lit::SinkBridgeBackend> m_backend;
};

LitPreviewPanel::LitPreviewPanel(const SidebarContext& context, QWidget* parent)
  : SidebarPanel{parent}
  , m_document{context.document}
{
  createGui();
  connectObservers();

  m_notifierConnection += context.cameraDidChangeNotifier.connect(
    [&](const gl::Camera& camera) { cameraDidChange(camera); });

  updateStartPage();
}

std::vector<std::string> LitPreviewReport::problems() const
{
  auto result = std::vector<std::string>{};
  if (deviceReleaseCount != 0)
  {
    result.push_back(fmt::format(
      "The GPU device was still referenced {} times when it was released.",
      deviceReleaseCount));
  }
  if (nvrhiErrors != 0)
  {
    result.push_back(fmt::format("NVRHI reported {} errors.", nvrhiErrors));
  }
  if (frameLogError)
  {
    result.push_back(*frameLogError + ".");
  }
  if (deviceLost)
  {
    result.push_back("The GPU device was lost.");
  }
  for (const auto& message : messages)
  {
    result.push_back(message);
  }
  if (stopOverran)
  {
    result.push_back("The render thread took more than two seconds to stop.");
  }
  return result;
}

LitPreviewPanel::~LitPreviewPanel()
{
  m_alive->store(false, std::memory_order_release);
  m_notifierConnection.disconnect();
  stopBridgeSession({});
#ifdef TB_ENABLE_LIT_BESPOKE
  if (const auto report = endSession())
  {
    sessionDidEndNotifier(*report);
  }
#endif
  sessionGuard().release(this);
}

QString LitPreviewPanel::panelId() const
{
  return QString::fromLatin1(PanelId);
}

QString LitPreviewPanel::title() const
{
  return tr("Lit Preview");
}

std::filesystem::path LitPreviewPanel::iconPath() const
{
  return "LitPreview.svg";
}

void LitPreviewPanel::panelShown()
{
  updateStartPage();
  if (m_bridgeObserver)
  {
    m_bridgeObserver->requestFlush();
  }
#ifdef TB_ENABLE_LIT_BESPOKE
  if (m_host)
  {
    m_host->panelShown();
  }
#endif
}

void LitPreviewPanel::panelHidden()
{
#ifdef TB_ENABLE_LIT_BESPOKE
  stopSession({});
#endif
  // Keep Sink Bridge alive when rendering directly into the 3D viewport so the user
  // can collapse the sidebar while editing in the lit 3D viewport.
  if (m_bridgeBackend && !(m_in3DViewportBox && m_in3DViewportBox->isChecked()))
  {
    stopBridgeSession({});
  }
}

void LitPreviewPanel::setPrefabEditor(const bool prefabEditor)
{
  m_prefabEditor = prefabEditor;
  if (m_prefabEditor)
  {
    stop();
  }
  else
  {
    updateStartPage();
  }
}

bool LitPreviewPanel::hasActiveSession() const
{
  if (m_bridgeBackend != nullptr)
  {
    return true;
  }
#ifdef TB_ENABLE_LIT_BESPOKE
  return m_host != nullptr;
#else
  return false;
#endif
}

std::vector<std::filesystem::path> LitPreviewPanel::perGameEngineCandidates() const
{
  std::vector<std::filesystem::path> candidates;
  const auto& gameInfo = m_document.map().gameInfo();
  const auto gamePath = m_document.map().gamePath();

  // Prefer configured engine profiles residing inside the current game folder first,
  // then any other configured engine profile for this game.
  for (const auto& profile : gameInfo.gameEngineConfig.profiles)
  {
    if (!profile.path.empty() && profile.path.parent_path() == gamePath)
    {
      candidates.push_back(profile.path);
    }
  }
  for (const auto& profile : gameInfo.gameEngineConfig.profiles)
  {
    if (!profile.path.empty() && profile.path.parent_path() != gamePath)
    {
      candidates.push_back(profile.path);
    }
  }
  for (const auto& tool : gameInfo.gameConfig.compilationTools)
  {
    if (kdl::ci::str_is_equal(tool.name, "rbdoom3bfg"))
    {
      const auto toolPath = pref(tool.pathPreference);
      if (!toolPath.empty())
      {
        candidates.push_back(toolPath);
      }
    }
  }
  return candidates;
}

void LitPreviewPanel::start()
{
  if (hasActiveSession() || !unavailableReason().isEmpty())
  {
    return;
  }

  const auto gamePath = m_document.map().gamePath();
  const auto discovery =
    lit::discoverSinkBridgeInFolder(gamePath, perGameEngineCandidates());

  switch (discovery.status)
  {
  case lit::SinkBridgeDiscoveryStatus::Found:
    startBridgeSession(discovery.exePath);
    return;
  case lit::SinkBridgeDiscoveryStatus::FoundWithoutHooks:
    m_stopReason = tr(
      "Found %1 in the game folder, but it does not have Sink Render Bridge hooks. "
      "Deploy a bridge-enabled Sink / RBDoom3BFG build into the game folder.")
                     .arg(pathAsQString(discovery.exePath.filename()));
    m_stopProblems.clear();
    updateStartPage();
    return;
  case lit::SinkBridgeDiscoveryStatus::NoGamePath:
  case lit::SinkBridgeDiscoveryStatus::NotFound:
#ifdef TB_ENABLE_LIT_BESPOKE
    startBespokeSession();
    return;
#else
    m_stopReason = tr(
      "No Sink engine executable with render bridge hooks was found in the configured "
      "game folder. Set your Game Path in Preferences -> Games.");
    m_stopProblems.clear();
    updateStartPage();
    return;
#endif
  }
}

void LitPreviewPanel::stop()
{
  stopBridgeSession({});
#ifdef TB_ENABLE_LIT_BESPOKE
  stopSession({});
#endif
}

QString LitPreviewPanel::unavailableReason() const
{
  if (!mdl::hasLightEditor(m_document.map().gameInfo().gameConfig))
  {
    return tr("The lit preview needs an idTech 4 game.");
  }
  if (m_prefabEditor)
  {
    return tr("The lit preview is not available in a prefab editor.");
  }
  if (const auto* owner = sessionGuard().owner(); owner && owner != this)
  {
    return tr("Another window already runs the lit preview.");
  }
  return {};
}

void LitPreviewPanel::startBridgeSession(const std::filesystem::path& engineExePath)
{
  if (engineExePath.empty())
  {
    m_stopReason = tr("No Sink engine executable found in the configured game folder.");
    updateStartPage();
    return;
  }

  const auto gamePath = m_document.map().gamePath();
  const auto mods = mdl::enabledMods(m_document.map());
  const std::string fsGame = mods.empty() ? std::string{} : mods.back();

  // Isolated savepath so the bridge NEVER overwrites the user's real D3BFGConfig.cfg
  const auto saveDir = SystemPaths::userDataDirectory() / "sink-bridge-save";
  std::error_code ec;
  std::filesystem::create_directories(saveDir, ec);

  lit::SinkBridgeConfig cfg{};
  cfg.engineExePath = engineExePath;
  cfg.basepath = gamePath;
  cfg.fsGame = fsGame;
  cfg.extraArgs = fmt::format(
    "+set fs_savepath \"{}\" +set fs_resourceLoadPriority 0", saveDir.generic_string());
  cfg.initialWidth = 640;
  cfg.initialHeight = 360;
  cfg.timeoutMs = 45000;

  if (m_lastBridgeCamera)
  {
    const auto dpr = devicePixelRatioF();
    const auto physW = static_cast<std::uint32_t>(
      std::max(16L, std::lround(static_cast<double>(m_lastBridgeCamera->viewportWidthPx) * dpr)));
    const auto physH = static_cast<std::uint32_t>(
      std::max(16L, std::lround(static_cast<double>(m_lastBridgeCamera->viewportHeightPx) * dpr)));
    cfg.initialWidth = std::clamp(physW, 64u, 4096u);
    cfg.initialHeight = std::clamp(physH, 64u, 4096u);
  }

  m_bridgeGeneration = ++lastGeneration;
  m_bridgeFxPlaying = true;
  m_bridgeInitialCvarsApplied = false;
  m_stopReason.clear();
  m_stopProblems.clear();

  auto backend = std::make_shared<lit::SinkBridgeBackend>(std::move(cfg));
  if (m_lastBridgeCamera)
  {
    auto initCam = *m_lastBridgeCamera;
    initCam.viewportWidthPx = cfg.initialWidth;
    initCam.viewportHeightPx = cfg.initialHeight;
    backend->setCamera(initCam);
  }
  backend->setFxPlaying(true);

  const auto gen = m_bridgeGeneration;
  const QPointer<LitPreviewPanel> self{this};
  const auto alive = m_alive;

  backend->setFrameReadyCallback([self, gen, alive]() {
    if (!alive->load(std::memory_order_acquire) || !qApp)
    {
      return;
    }
    QMetaObject::invokeMethod(
      qApp,
      [self, gen, alive]() {
        if (!alive->load(std::memory_order_acquire) || !self || !self->m_bridgeBackend
            || self->m_bridgeGeneration != gen)
        {
          return;
        }
        if (self->m_in3DViewportBox && self->m_in3DViewportBox->isChecked())
        {
          LitViewportRegistry::instance().notifyFrameAvailable(&self->m_document);
        }
        else if (self->m_bridgeCanvas)
        {
          self->m_bridgeCanvas->update();
        }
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
        if (!alive->load(std::memory_order_acquire) || !self || !self->m_bridgeBackend
            || self->m_bridgeGeneration != gen)
        {
          return;
        }
        if (self->m_bridgeObserver)
        {
          self->m_bridgeObserver->readyForSnapshot();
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
        if (!alive->load(std::memory_order_acquire) || !self || !self->m_bridgeBackend
            || self->m_bridgeGeneration != gen)
        {
          return;
        }
        const auto st = self->m_bridgeBackend->status();
        if (st.connected && !self->m_bridgeInitialCvarsApplied)
        {
          self->m_bridgeInitialCvarsApplied = true;
          self->applyBridgeCvars();
          if (self->m_bridgeObserver)
          {
            self->m_bridgeObserver->requestFlush();
          }
        }
        else if (!st.starting && !st.connected && !st.lastError.empty())
        {
          const auto err = QString::fromStdString(st.lastError);
          self->m_document.logger().error()
            << "Sink Render Bridge: " << st.lastError;
          self->stopBridgeSession(err);
        }
      },
      Qt::QueuedConnection);
  });

  m_bridgeBackend = backend;

  // Wire LitDocumentObserver to stream delta snapshots directly to SinkBridgeBackend
  LitSnapshotTarget target;
  target.shown = [this]() { return m_bridgeBackend != nullptr; };
  target.slotFree = [this]() {
    return m_bridgeBackend && m_bridgeBackend->snapshotSlotFree();
  };
  target.offer = [this](std::shared_ptr<const lit::Snapshot> snap) {
    return m_bridgeBackend && m_bridgeBackend->offerSnapshot(std::move(snap));
  };
  target.reloadMaterials = [this]() {
    if (m_bridgeBackend)
    {
      m_bridgeBackend->reloadAllDecls(true);
      m_bridgeBackend->reloadAllImages(true);
    }
  };
  m_bridgeObserver =
    std::make_unique<LitDocumentObserver>(m_document, m_bridgeGeneration, std::move(target));

  // Connect live single-material & entity-def reload notifiers
  m_bridgeMapConnection.disconnect();
  auto& map = m_document.map();
  m_bridgeMapConnection += map.singleMaterialReloadedNotifier.connect(
    [this](const std::string& /* materialName */, const std::filesystem::path& relMtrPath) {
      if (m_bridgeBackend && !relMtrPath.empty())
      {
        m_bridgeBackend->reloadDeclFile(relMtrPath.generic_string(), true);
      }
    });
  m_bridgeMapConnection += map.entityDefinitionsDidChangeNotifier.connect([this]() {
    if (m_bridgeBackend)
    {
      m_bridgeBackend->reloadAllDecls(true);
    }
  });

  setupAssetWatcher();

  sessionGuard().claim(this, [this]() {
    stopBridgeSession(tr("Stopped because Material Assembler took over the lit preview."));
  });

  if (m_fxPlayPauseBtn)
  {
    m_fxPlayPauseBtn->setText(tr("Pause FX"));
  }

  m_bridgeBackend->start();
  updateBridgeDisplayMode();
  updateStartPage();
}

void LitPreviewPanel::stopBridgeSession(QString reason)
{
  if (!m_bridgeBackend)
  {
    return;
  }

  m_bridgeMapConnection.disconnect();
  teardownAssetWatcher();
  m_bridgeObserver.reset();
  LitViewportRegistry::instance().clearBackend(&m_document);
  if (m_bridgeCanvas)
  {
    m_bridgeCanvas->setBackend(nullptr);
  }

  auto backend = std::move(m_bridgeBackend);
  backend->setFrameReadyCallback({});
  backend->setReadyForSnapshotCallback({});
  backend->setStatusChangedCallback({});
  backend->stop();
  backend.reset();

  m_bridgeInitialCvarsApplied = false;
  sessionGuard().release(this);

  if (!reason.isEmpty())
  {
    m_stopReason = std::move(reason);
  }
  else
  {
    m_stopReason.clear();
  }
  m_stopProblems.clear();
  updateStartPage();
}

void LitPreviewPanel::applyBridgeCvars()
{
  if (!m_bridgeBackend)
  {
    return;
  }
  m_bridgeBackend->setCvar("r_useSSAO", m_ssaoBox->isChecked() ? "1" : "0");
  const double amb =
    static_cast<double>(m_forceAmbientSlider->value()) / static_cast<double>(ForceAmbientSteps);
  m_bridgeBackend->setCvar("r_forceAmbient", fmt::format("{:.2f}", amb));
  if (m_bloomBox)
  {
    m_bridgeBackend->setCvar("r_useBloom", m_bloomBox->isChecked() ? "1" : "0");
  }
  if (m_volFogBox)
  {
    m_bridgeBackend->setCvar(
      "r_useVolumetricFog", m_volFogBox->isChecked() ? "1" : "0");
  }
  if (m_shadowsBox)
  {
    m_bridgeBackend->setCvar("r_shadows", m_shadowsBox->isChecked() ? "1" : "0");
  }
}

void LitPreviewPanel::updateBridgeDisplayMode()
{
  const bool bridgeActive = (m_bridgeBackend != nullptr);
  const bool in3D = m_in3DViewportBox && m_in3DViewportBox->isChecked();

  if (m_bridgeControlsBar)
  {
    m_bridgeControlsBar->setVisible(bridgeActive);
  }
  if (m_bridgeCanvas)
  {
    m_bridgeCanvas->setBackend((bridgeActive && !in3D) ? m_bridgeBackend : nullptr);
    m_bridgeCanvas->setVisible(bridgeActive && !in3D);
  }
  if (m_bridge3DInfoLabel)
  {
    m_bridge3DInfoLabel->setVisible(bridgeActive && in3D);
  }
  if (m_debugView)
  {
    m_debugView->setVisible(!bridgeActive);
  }
  if (m_progressiveAaBox)
  {
    m_progressiveAaBox->setVisible(!bridgeActive);
  }

  if (bridgeActive)
  {
    if (in3D)
    {
      LitViewportRegistry::instance().setBackend(&m_document, m_bridgeBackend);
    }
    else
    {
      LitViewportRegistry::instance().clearBackend(&m_document);
      if (m_bridgeCanvas)
      {
        m_bridgeCanvas->syncSizeToBackend();
      }
      if (m_lastBridgeCamera)
      {
        lit::LitCamera embeddedCam = *m_lastBridgeCamera;
        if (m_bridgeCanvas)
        {
          const auto r = m_bridgeCanvas->devicePixelRatioF();
          embeddedCam.viewportWidthPx = static_cast<std::uint32_t>(
            std::max(16L, std::lround(static_cast<double>(m_bridgeCanvas->width()) * r)));
          embeddedCam.viewportHeightPx = static_cast<std::uint32_t>(
            std::max(16L, std::lround(static_cast<double>(m_bridgeCanvas->height()) * r)));
        }
        m_bridgeBackend->setCamera(embeddedCam);
      }
    }
  }
  else
  {
    LitViewportRegistry::instance().clearBackend(&m_document);
  }
}

void LitPreviewPanel::setupAssetWatcher()
{
  teardownAssetWatcher();

  const auto gamePath = m_document.map().gamePath();
  if (gamePath.empty())
  {
    return;
  }

  m_assetWatcher = new QFileSystemWatcher{this};
  m_assetReloadTimer = new QTimer{this};
  m_assetReloadTimer->setSingleShot(true);
  m_assetReloadTimer->setInterval(AssetWatcherDebounceMs);

  connect(m_assetReloadTimer, &QTimer::timeout, this, [this]() {
    flushAssetWatcherReloads();
  });
  connect(
    m_assetWatcher, &QFileSystemWatcher::fileChanged, this, [this](const QString& path) {
      m_pendingChangedFiles.insert(path.toStdString());
      if (m_assetReloadTimer)
      {
        m_assetReloadTimer->start();
      }
    });
  connect(
    m_assetWatcher,
    &QFileSystemWatcher::directoryChanged,
    this,
    [this](const QString& /* dir */) {
      m_pendingDirChanged = true;
      if (m_assetReloadTimer)
      {
        m_assetReloadTimer->start();
      }
    });

  std::vector<std::filesystem::path> roots;
  roots.push_back(gamePath / "base");
  for (const auto& mod : mdl::enabledMods(m_document.map()))
  {
    roots.push_back(gamePath / mod);
  }

  static constexpr std::array<const char*, 4> kSubdirs = {
    "materials", "fx", "particles", "textures"};
  std::error_code ec;
  for (const auto& root : roots)
  {
    for (const char* sub : kSubdirs)
    {
      const auto dir = root / sub;
      if (std::filesystem::is_directory(dir, ec) && !ec)
      {
        m_assetWatcher->addPath(pathAsQString(dir));
        // Watch immediate child subdirectories (e.g. textures/<pack>) without deep crawl
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
        {
          if (ec)
          {
            break;
          }
          if (entry.is_directory(ec) && !ec)
          {
            m_assetWatcher->addPath(pathAsQString(entry.path()));
          }
        }
      }
    }
  }
}

void LitPreviewPanel::teardownAssetWatcher()
{
  if (m_assetReloadTimer)
  {
    m_assetReloadTimer->stop();
    m_assetReloadTimer->deleteLater();
    m_assetReloadTimer = nullptr;
  }
  if (m_assetWatcher)
  {
    m_assetWatcher->deleteLater();
    m_assetWatcher = nullptr;
  }
  m_pendingChangedFiles.clear();
  m_pendingDirChanged = false;
}

void LitPreviewPanel::flushAssetWatcherReloads()
{
  if (!m_bridgeBackend)
  {
    m_pendingChangedFiles.clear();
    m_pendingDirChanged = false;
    return;
  }

  const auto gamePath = m_document.map().gamePath();
  std::vector<std::filesystem::path> roots;
  roots.push_back(gamePath / "base");
  for (const auto& mod : mdl::enabledMods(m_document.map()))
  {
    roots.push_back(gamePath / mod);
  }

  bool reloadedAnyDecl = false;
  bool reloadedAnyImage = false;
  for (const auto& fileStr : m_pendingChangedFiles)
  {
    const auto p = std::filesystem::path{fileStr};
    const auto extLower = std::filesystem::path{toLowerAscii(p.extension().string())};
    if (const auto vfs = makeVfsRelativePath(p, roots))
    {
      if (isDeclFileExtension(extLower))
      {
        m_bridgeBackend->reloadDeclFile(*vfs, true);
        reloadedAnyDecl = true;
      }
      else if (isImageFileExtension(extLower))
      {
        auto noExt = std::filesystem::path{*vfs};
        noExt.replace_extension();
        m_bridgeBackend->reloadImage(noExt.generic_string(), true);
        reloadedAnyImage = true;
      }
    }
  }

  if (m_pendingDirChanged)
  {
    if (!reloadedAnyDecl)
    {
      m_bridgeBackend->reloadAllDecls(true);
    }
    if (!reloadedAnyImage)
    {
      m_bridgeBackend->reloadAllImages(true);
    }
  }

  m_pendingChangedFiles.clear();
  m_pendingDirChanged = false;
}

#ifdef TB_ENABLE_LIT_BESPOKE
void LitPreviewPanel::startBespokeSession()
{
  auto eventHandler = [this](
                        const std::uint64_t generation,
                        const lit::SessionEvent event,
                        const std::string& message) {
    sessionEventReceived(generation, event, message);
  };

  auto camera = [this]() -> std::optional<lit::CameraState> {
    return m_lastCamera ? std::optional{*m_lastCamera} : std::nullopt;
  };

  if (!m_containerIndex)
  {
    m_containerIndex = std::make_shared<lit::GameContainerIndex>(
      m_containerIndexFolder ? *m_containerIndexFolder
      : defaultIndexFolderForTesting()
        ? *defaultIndexFolderForTesting()
        : SystemPaths::userDataDirectory() / "lit-preview");
  }

  auto host = std::make_unique<LitSessionHost>(
    sessionOptions(m_document.logger(), overrides()),
    ++lastGeneration,
    std::move(eventHandler),
    std::move(camera),
    m_document,
    m_document.map().gamePath(),
    m_containerIndex);
  host->start(*m_surfacePage) | kdl::transform([&](QWidget* container) {
    static_cast<QVBoxLayout*>(m_surfacePage->layout())->insertWidget(0, container, 1);
    m_host = std::move(host);
    m_materialsVersion = 0;
    m_stopReason.clear();
    m_stopProblems.clear();
    sessionGuard().claim(this, [this]() {
      stopSession(tr("Stopped because Material Assembler took over the lit preview."));
    });
  }) | kdl::transform_error([&](const auto& e) {
    host.reset();
    m_stopReason = QString::fromStdString(e.msg);
  });

  updateBridgeDisplayMode();
  updateStartPage();
}
#endif

lit::LitSession* LitPreviewPanel::sessionForTesting() const
{
#ifdef TB_ENABLE_LIT_BESPOKE
  return m_host ? m_host->session() : nullptr;
#else
  return nullptr;
#endif
}

lit::MaterialService* LitPreviewPanel::materialsForTesting() const
{
#ifdef TB_ENABLE_LIT_BESPOKE
  return m_host ? m_host->materials() : nullptr;
#else
  return nullptr;
#endif
}

std::uint64_t LitPreviewPanel::materialsVersionForTesting() const
{
#ifdef TB_ENABLE_LIT_BESPOKE
  return m_materialsVersion;
#else
  return 0;
#endif
}

void LitPreviewPanel::setDefaultIndexFolderForTesting(
  std::optional<std::filesystem::path> folder)
{
#ifdef TB_ENABLE_LIT_BESPOKE
  defaultIndexFolderForTesting() = std::move(folder);
#else
  (void)folder;
#endif
}

void LitPreviewPanel::setContainerIndexFolderForTesting(std::filesystem::path folder)
{
#ifdef TB_ENABLE_LIT_BESPOKE
  m_containerIndexFolder = std::move(folder);
  m_containerIndex.reset();
#else
  (void)folder;
#endif
}

void LitPreviewPanel::dropContainerIndexMemoryForTesting()
{
#ifdef TB_ENABLE_LIT_BESPOKE
  if (m_containerIndex)
  {
    m_containerIndex->dropMemoryForTesting();
  }
#endif
}

std::shared_ptr<lit::GameContainerIndex> LitPreviewPanel::containerIndexForTesting() const
{
#ifdef TB_ENABLE_LIT_BESPOKE
  return m_containerIndex;
#else
  return nullptr;
#endif
}

#ifdef TB_ENABLE_LIT_BESPOKE
lit::EngineFrameOverrides LitPreviewPanel::overrides() const
{
  auto overrides = lit::EngineFrameOverrides{};
  overrides.ssao = m_ssaoBox->isChecked();
  overrides.progressiveAa = m_progressiveAaBox->isChecked();
  overrides.forceAmbient =
    float(m_forceAmbientSlider->value()) / float(ForceAmbientSteps);
  return overrides;
}
#endif

void LitPreviewPanel::setSettingsFileForTesting(std::optional<std::filesystem::path> file)
{
  settingsFileForTesting() = std::move(file);
}

std::unique_ptr<QSettings> LitPreviewPanel::settings()
{
  if (const auto& file = settingsFileForTesting())
  {
    return std::make_unique<QSettings>(pathAsQString(*file), QSettings::IniFormat);
  }
  return std::make_unique<QSettings>();
}

void LitPreviewPanel::restoreOverrides()
{
  const bool defaultSsao = true;
  const bool defaultProgressiveAa = true;
  const float defaultForceAmbient = 0.5f;
  const auto stored = settings();
  const auto blockSsao = QSignalBlocker{m_ssaoBox};
  const auto blockProgressiveAa = QSignalBlocker{m_progressiveAaBox};
  const auto blockForceAmbient = QSignalBlocker{m_forceAmbientSlider};
  m_ssaoBox->setChecked(
    stored->value(widgetSettingsPath(m_ssaoBox, CheckedSuffix), defaultSsao).toBool());
  m_progressiveAaBox->setChecked(
    stored
      ->value(
        widgetSettingsPath(m_progressiveAaBox, CheckedSuffix), defaultProgressiveAa)
      .toBool());
  m_forceAmbientSlider->setValue(std::clamp(
    stored
      ->value(
        widgetSettingsPath(m_forceAmbientSlider, ValueSuffix),
        int(std::lround(defaultForceAmbient * float(ForceAmbientSteps))))
      .toInt(),
    0,
    ForceAmbientSteps));
  const double amb =
    static_cast<double>(m_forceAmbientSlider->value()) / static_cast<double>(ForceAmbientSteps);
  m_forceAmbientValue->setText(QString::number(amb, 'f', 2));
}

void LitPreviewPanel::overridesChanged()
{
  const auto stored = settings();
  stored->setValue(widgetSettingsPath(m_ssaoBox, CheckedSuffix), m_ssaoBox->isChecked());
  stored->setValue(
    widgetSettingsPath(m_progressiveAaBox, CheckedSuffix),
    m_progressiveAaBox->isChecked());
  stored->setValue(
    widgetSettingsPath(m_forceAmbientSlider, ValueSuffix), m_forceAmbientSlider->value());
  const double amb =
    static_cast<double>(m_forceAmbientSlider->value()) / static_cast<double>(ForceAmbientSteps);
  m_forceAmbientValue->setText(QString::number(amb, 'f', 2));

  if (m_bridgeBackend)
  {
    applyBridgeCvars();
  }
#ifdef TB_ENABLE_LIT_BESPOKE
  if (m_host)
  {
    m_host->setOverrides(overrides());
  }
#endif
}

bool LitPreviewPanel::claimSessionForTesting(const LitPreviewPanel& panel)
{
  return sessionGuard().claim(&panel);
}

void LitPreviewPanel::releaseSessionForTesting(const LitPreviewPanel& panel)
{
  sessionGuard().release(&panel);
}

void LitPreviewPanel::createGui()
{
  m_startButton = new QPushButton{tr("Start")};
  m_startButton->setObjectName("LitPreviewPanel_Start");
  m_startButton->setFocusPolicy(Qt::TabFocus);
  m_startButton->setMinimumWidth(0);
  m_stopButton = new QPushButton{tr("Stop")};
  m_stopButton->setObjectName("LitPreviewPanel_Stop");
  m_stopButton->setFocusPolicy(Qt::TabFocus);
  m_stopButton->setMinimumWidth(0);
  connect(m_startButton, &QPushButton::clicked, this, &LitPreviewPanel::start);
  connect(m_stopButton, &QPushButton::clicked, this, &LitPreviewPanel::stop);

  m_in3DViewportBox = new QCheckBox{tr("3D Viewport")};
  m_in3DViewportBox->setObjectName("LitPreviewPanel_In3DViewport");
  m_in3DViewportBox->setFocusPolicy(Qt::TabFocus);
  m_in3DViewportBox->setChecked(pref(Preferences::LitPreviewIn3DViewport));
  m_in3DViewportBox->setToolTip(
    tr("Composite Sink's live lit render directly into the main 3D viewport with grid and "
       "gizmos"));
  connect(m_in3DViewportBox, &QCheckBox::toggled, this, [this](const bool checked) {
    PreferenceManager::instance().setAndSave(Preferences::LitPreviewIn3DViewport, checked);
    updateBridgeDisplayMode();
  });

  auto* buttonLayout = new QHBoxLayout{};
  buttonLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::MediumVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::MediumVMargin);
  buttonLayout->addWidget(m_startButton);
  buttonLayout->addWidget(m_stopButton);
  buttonLayout->addWidget(m_in3DViewportBox);
  buttonLayout->addStretch(1);

  m_messageLabel = new QLabel{};
  m_messageLabel->setObjectName("LitPreviewPanel_Message");
  m_messageLabel->setAlignment(Qt::AlignCenter);
  m_messageLabel->setWordWrap(true);

  auto* startPageLayout = new QVBoxLayout{};
  startPageLayout->addWidget(m_messageLabel, 1);
  m_startPage = new QWidget{};
  m_startPage->setObjectName("LitPreviewPanel_StartPage");
  m_startPage->setLayout(startPageLayout);

  auto* surfacePageLayout = new QVBoxLayout{};
  surfacePageLayout->setContentsMargins(0, 0, 0, 0);
  m_surfacePage = new QWidget{};
  m_surfacePage->setObjectName("LitPreviewPanel_SurfacePage");
  m_surfacePage->setLayout(surfacePageLayout);
  m_surfacePage->setMinimumSize(160, 120);

  // Embedded canvas for Sink Bridge when "3D Viewport" is unchecked
  m_bridgeCanvas = new BridgeCanvasWidget{m_surfacePage};
  m_bridgeCanvas->setObjectName("LitPreviewPanel_BridgeCanvas");
  m_bridgeCanvas->setVisible(false);
  surfacePageLayout->addWidget(m_bridgeCanvas, 1);

  m_bridge3DInfoLabel = new QLabel{
    tr("Sink Render Bridge active in 3D Viewport.\n"
       "Edit brushes, lights, FX, and textures directly in the 3D view.\n"
       "Uncheck '3D Viewport' above to show an embedded preview here.")};
  m_bridge3DInfoLabel->setObjectName("LitPreviewPanel_Bridge3DInfo");
  m_bridge3DInfoLabel->setAlignment(Qt::AlignCenter);
  m_bridge3DInfoLabel->setWordWrap(true);
  m_bridge3DInfoLabel->setVisible(false);
  surfacePageLayout->addWidget(m_bridge3DInfoLabel, 1);

  // Live FX + Asset + CVar bar for Sink Bridge
  m_fxPlayPauseBtn = new QPushButton{tr("Pause FX")};
  m_fxPlayPauseBtn->setObjectName("LitPreviewPanel_FxPlayPause");
  m_fxPlayPauseBtn->setFocusPolicy(Qt::TabFocus);
  connect(m_fxPlayPauseBtn, &QPushButton::clicked, this, [this]() {
    m_bridgeFxPlaying = !m_bridgeFxPlaying;
    m_fxPlayPauseBtn->setText(m_bridgeFxPlaying ? tr("Pause FX") : tr("Play FX"));
    if (m_bridgeBackend)
    {
      m_bridgeBackend->setFxPlaying(m_bridgeFxPlaying);
    }
  });

  m_fxRestartBtn = new QPushButton{tr("Restart FX")};
  m_fxRestartBtn->setObjectName("LitPreviewPanel_FxRestart");
  m_fxRestartBtn->setFocusPolicy(Qt::TabFocus);
  connect(m_fxRestartBtn, &QPushButton::clicked, this, [this]() {
    if (m_bridgeBackend)
    {
      m_bridgeBackend->triggerAllFx();
    }
  });

  m_fxSpeedCombo = new QComboBox{};
  m_fxSpeedCombo->setObjectName("LitPreviewPanel_FxSpeed");
  m_fxSpeedCombo->setFocusPolicy(Qt::TabFocus);
  m_fxSpeedCombo->addItem("0.25x", 0.25);
  m_fxSpeedCombo->addItem("0.5x", 0.5);
  m_fxSpeedCombo->addItem("1x", 1.0);
  m_fxSpeedCombo->addItem("2x", 2.0);
  m_fxSpeedCombo->setCurrentIndex(2);
  connect(m_fxSpeedCombo, &QComboBox::currentIndexChanged, this, [this](const int idx) {
    if (m_bridgeBackend && idx >= 0)
    {
      m_bridgeBackend->setFxSpeed(m_fxSpeedCombo->itemData(idx).toFloat());
    }
  });

  m_fxTimeLabel = new QLabel{"0.0s"};
  m_fxTimeLabel->setObjectName("LitPreviewPanel_FxTime");

  m_reloadAssetsBtn = new QPushButton{tr("Reload Assets")};
  m_reloadAssetsBtn->setObjectName("LitPreviewPanel_ReloadAssets");
  m_reloadAssetsBtn->setFocusPolicy(Qt::TabFocus);
  m_reloadAssetsBtn->setToolTip(
    tr("Reload all Sink materials, FX, particles, and textures from disk"));
  connect(m_reloadAssetsBtn, &QPushButton::clicked, this, [this]() {
    if (m_bridgeBackend)
    {
      m_bridgeBackend->reloadAllDecls(true);
      m_bridgeBackend->reloadAllImages(true);
    }
  });

  m_bloomBox = new QCheckBox{tr("Bloom")};
  m_bloomBox->setObjectName("LitPreviewPanel_Bloom");
  m_bloomBox->setChecked(true);
  m_bloomBox->setFocusPolicy(Qt::TabFocus);
  connect(m_bloomBox, &QCheckBox::toggled, this, [this]() { applyBridgeCvars(); });

  m_volFogBox = new QCheckBox{tr("Vol. Fog")};
  m_volFogBox->setObjectName("LitPreviewPanel_VolFog");
  m_volFogBox->setChecked(true);
  m_volFogBox->setFocusPolicy(Qt::TabFocus);
  connect(m_volFogBox, &QCheckBox::toggled, this, [this]() { applyBridgeCvars(); });

  m_shadowsBox = new QCheckBox{tr("Shadows")};
  m_shadowsBox->setObjectName("LitPreviewPanel_Shadows");
  m_shadowsBox->setChecked(true);
  m_shadowsBox->setFocusPolicy(Qt::TabFocus);
  connect(m_shadowsBox, &QCheckBox::toggled, this, [this]() { applyBridgeCvars(); });

  auto* fxRow = new QHBoxLayout{};
  fxRow->setContentsMargins(0, 0, 0, 0);
  fxRow->setSpacing(LayoutConstants::NarrowHMargin);
  fxRow->addWidget(m_fxPlayPauseBtn);
  fxRow->addWidget(m_fxRestartBtn);
  fxRow->addWidget(m_fxSpeedCombo);
  fxRow->addWidget(m_fxTimeLabel);
  fxRow->addStretch(1);
  fxRow->addWidget(m_reloadAssetsBtn);

  auto* bridgeTogglesRow = new QHBoxLayout{};
  bridgeTogglesRow->setContentsMargins(0, 0, 0, 0);
  bridgeTogglesRow->setSpacing(LayoutConstants::MediumHMargin);
  bridgeTogglesRow->addWidget(m_bloomBox);
  bridgeTogglesRow->addWidget(m_volFogBox);
  bridgeTogglesRow->addWidget(m_shadowsBox);
  bridgeTogglesRow->addStretch(1);

  auto* bridgeBarLayout = new QVBoxLayout{};
  bridgeBarLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::NarrowVMargin);
  bridgeBarLayout->setSpacing(LayoutConstants::NarrowVMargin);
  bridgeBarLayout->addLayout(fxRow);
  bridgeBarLayout->addLayout(bridgeTogglesRow);

  m_bridgeControlsBar = new QWidget{};
  m_bridgeControlsBar->setObjectName("LitPreviewPanel_BridgeControls");
  m_bridgeControlsBar->setLayout(bridgeBarLayout);
  m_bridgeControlsBar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  m_bridgeControlsBar->setVisible(false);
  surfacePageLayout->addWidget(m_bridgeControlsBar);

  // Status line + debug view combo (exact objectNames and heights preserved for tests)
  auto* statusLabel = new QLabel{};
  statusLabel->setObjectName(StatusLabelName);
  statusLabel->setWordWrap(false);
  statusLabel->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::NarrowVMargin);
  statusLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  statusLabel->setFixedHeight(
    statusLabel->fontMetrics().height() + 2 * LayoutConstants::NarrowVMargin);
  statusLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);

  auto* debugView = new QComboBox{};
  m_debugView = debugView;
  debugView->setObjectName(DebugViewName);
  debugView->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  debugView->setMinimumContentsLength(9);
  debugView->addItem(tr("No debug view"));
  debugView->addItem(tr("Shadow atlas"));
  debugView->addItem(tr("Shadow tiles by age"));
  debugView->setCurrentIndex(0);
  debugView->setToolTip(tr("Draw a shadow debug view over the lit preview"));
  debugView->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  debugView->setFixedHeight(statusLabel->maximumHeight());

#ifdef TB_ENABLE_LIT_BESPOKE
  const auto chosenView = [debugView] {
    return lit::DebugView(std::clamp(debugView->currentIndex(), 0, 2));
  };
  connect(debugView, &QComboBox::currentIndexChanged, this, [this, chosenView] {
    if (auto* session = m_host ? m_host->session() : nullptr)
    {
      session->setDebugView(chosenView());
    }
  });
#endif

  auto* statusLayout = new QHBoxLayout{};
  statusLayout->setContentsMargins(0, 0, 0, 0);
  statusLayout->setSpacing(0);
  statusLayout->addWidget(statusLabel, 1);
  statusLayout->addWidget(debugView);
  surfacePageLayout->addLayout(statusLayout);

  // LP6.6 (C74): frame overrides row
  m_ssaoBox = new QCheckBox{tr("SSAO")};
  m_ssaoBox->setObjectName(SsaoName);
  m_ssaoBox->setToolTip(
    tr("Screen-space ambient occlusion, as the engine's r_useSSAO 1"));
  m_progressiveAaBox = new QCheckBox{tr("Progressive AA")};
  m_progressiveAaBox->setObjectName(ProgressiveAaName);
  m_progressiveAaBox->setToolTip(
    tr("Once the camera stops, 16 jittered frames are averaged, as the engine's TAA"));
  auto* forceAmbientLabel = new QLabel{tr("Force ambient")};
  m_forceAmbientSlider = new QSlider{Qt::Horizontal};
  m_forceAmbientSlider->setObjectName(ForceAmbientName);
  m_forceAmbientSlider->setRange(0, ForceAmbientSteps);
  m_forceAmbientSlider->setSingleStep(1);
  m_forceAmbientSlider->setPageStep(2);
  m_forceAmbientSlider->setMinimumWidth(48);
  m_forceAmbientSlider->setToolTip(
    tr("The ambient pass's strength, as the engine's r_forceAmbient (0 to 1)"));
  m_forceAmbientValue = new QLabel{};
  m_forceAmbientValue->setObjectName(ForceAmbientValueName);
  m_forceAmbientValue->setMinimumWidth(
    m_forceAmbientValue->fontMetrics().horizontalAdvance("0.00"));
  for (auto* widget : std::initializer_list<QWidget*>{
         m_ssaoBox, m_progressiveAaBox, m_forceAmbientSlider})
  {
    widget->setFocusPolicy(Qt::TabFocus);
  }
  auto* togglesRow = new QHBoxLayout{};
  togglesRow->setContentsMargins(0, 0, 0, 0);
  togglesRow->setSpacing(LayoutConstants::MediumHMargin);
  togglesRow->addWidget(m_ssaoBox);
  togglesRow->addWidget(m_progressiveAaBox);
  togglesRow->addStretch(1);

  auto* ambientRow = new QHBoxLayout{};
  ambientRow->setContentsMargins(0, 0, 0, 0);
  ambientRow->setSpacing(LayoutConstants::NarrowHMargin);
  ambientRow->addWidget(forceAmbientLabel);
  ambientRow->addWidget(m_forceAmbientSlider, 1);
  ambientRow->addWidget(m_forceAmbientValue);

  auto* overridesLayout = new QVBoxLayout{};
  overridesLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::NarrowVMargin);
  overridesLayout->setSpacing(LayoutConstants::NarrowVMargin);
  overridesLayout->addLayout(togglesRow);
  overridesLayout->addLayout(ambientRow);
  auto* overridesRow = new QWidget{};
  overridesRow->setObjectName(OverridesName);
  overridesRow->setLayout(overridesLayout);
  overridesRow->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  overridesRow->setFixedHeight(overridesRow->sizeHint().height());
  surfacePageLayout->addWidget(overridesRow);
  restoreOverrides();
  connect(m_ssaoBox, &QCheckBox::toggled, this, [this] { overridesChanged(); });
  connect(m_progressiveAaBox, &QCheckBox::toggled, this, [this] { overridesChanged(); });
  connect(
    m_forceAmbientSlider, &QSlider::valueChanged, this, [this] { overridesChanged(); });

  auto* statusTimer = new QTimer{this};
  statusTimer->setObjectName(StatusTimerName);
  statusTimer->setInterval(StatusInterval);
  connect(statusTimer, &QTimer::timeout, this, [this, statusLabel, debugView] {
    if (m_bridgeBackend)
    {
      const auto st = m_bridgeBackend->status();
      QString text;
      if (st.starting)
      {
        text = tr("Starting Sink Render Bridge...");
      }
      else if (st.connected)
      {
        const double gpuMs = static_cast<double>(st.lastGpuTimeUs) / 1000.0;
        text = QString::fromStdString(fmt::format(
          "Sink Bridge | {} | {}x{} | {:.1f} ms | {} draws, {} lights",
          st.gpuName,
          st.width,
          st.height,
          gpuMs,
          st.lastNumDraws,
          st.lastNumLights));
      }
      else if (!st.lastError.empty())
      {
        text = QString::fromStdString(st.lastError);
      }
      if (text != statusLabel->text())
      {
        statusLabel->setText(text);
        statusLabel->setToolTip(text);
      }
      if (m_fxTimeLabel)
      {
        m_fxTimeLabel->setText(
          QString::number(static_cast<double>(st.fxTimeMs) / 1000.0, 'f', 1) + "s");
      }
      return;
    }

#ifdef TB_ENABLE_LIT_BESPOKE
    auto* session = m_host ? m_host->session() : nullptr;
    const auto chosen = lit::DebugView(std::clamp(debugView->currentIndex(), 0, 2));
    if (session && session->debugView() != chosen)
    {
      session->setDebugView(chosen);
    }
    const auto status = session ? m_host->status() : lit::SessionStatus{};
    const auto programs =
      session ? session->programReport() : std::vector<lit::ProgramReport>{};
    const auto text = session
                        ? QString::fromStdString(lit::sessionStatusLine(status, programs))
                      : m_host ? tr("starting")
                               : QString{};
    const auto tooltip =
      session ? QString::fromStdString(lit::sessionStatusTooltip(status, programs))
              : text;
    if (text != statusLabel->text())
    {
      statusLabel->setText(text);
    }
    if (tooltip != statusLabel->toolTip())
    {
      statusLabel->setToolTip(tooltip);
    }
#else
    (void)debugView;
    statusLabel->clear();
#endif
  });

  m_stack = new QStackedLayout{};

  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  layout->addLayout(buttonLayout);
  layout->addLayout(m_stack, 1);
  setLayout(layout);

  m_stack->addWidget(m_startPage);
  m_stack->addWidget(m_surfacePage);
}

void LitPreviewPanel::connectObservers()
{
  m_notifierConnection +=
    sessionGuard().ownerDidChangeNotifier.connect([&] { updateStartPage(); });

  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([&] {
    if (hasActiveSession())
    {
      const auto msg = tr("A map was loaded. Press Start to preview it.");
      stopBridgeSession(msg);
#ifdef TB_ENABLE_LIT_BESPOKE
      stopSession(msg);
#endif
    }
    else
    {
      updateStartPage();
    }
  });

  m_notifierConnection +=
    PreferenceManager::instance().preferenceDidChangeNotifier.connect(
      [&](const std::filesystem::path& path) {
        if (
          hasActiveSession()
          && path == m_document.map().gameInfo().gamePathPreference.path)
        {
          const auto msg = tr("The game path changed. Press Start to preview with it.");
          stopBridgeSession(msg);
#ifdef TB_ENABLE_LIT_BESPOKE
          stopSession(msg);
#endif
        }
        else if (path == Preferences::LitPreviewIn3DViewport.path && m_in3DViewportBox)
        {
          const QSignalBlocker blocker{m_in3DViewportBox};
          m_in3DViewportBox->setChecked(pref(Preferences::LitPreviewIn3DViewport));
          updateBridgeDisplayMode();
        }
      });

  m_notifierConnection += LitViewportRegistry::instance().toggleRequestedNotifier.connect(
    [this](const MapDocument* doc) {
      if (doc != &m_document)
      {
        return;
      }
      if (hasActiveSession())
      {
        stop();
      }
      else if (unavailableReason().isEmpty())
      {
        if (m_in3DViewportBox && !m_in3DViewportBox->isChecked())
        {
          m_in3DViewportBox->setChecked(true);
        }
        start();
      }
    });
}

void LitPreviewPanel::cameraDidChange(const gl::Camera& camera)
{
  const auto& viewport = camera.viewport();
  const auto* perspectiveCamera = dynamic_cast<const gl::PerspectiveCamera*>(&camera);

  if (!m_lastBridgeCamera)
  {
    m_lastBridgeCamera = std::make_unique<lit::LitCamera>();
  }
  m_lastBridgeCamera->position = camera.position();
  m_lastBridgeCamera->direction = camera.direction();
  m_lastBridgeCamera->right = camera.right();
  m_lastBridgeCamera->up = camera.up();
  m_lastBridgeCamera->zoomedFovDeg =
    perspectiveCamera ? perspectiveCamera->zoomedFov() : 90.0f;
  m_lastBridgeCamera->nearPlane = camera.nearPlane();
  m_lastBridgeCamera->farPlane = camera.farPlane();
  if (viewport.width > 0 && viewport.height > 0)
  {
    m_lastBridgeCamera->viewportWidthPx = static_cast<std::uint32_t>(viewport.width);
    m_lastBridgeCamera->viewportHeightPx = static_cast<std::uint32_t>(viewport.height);
  }

  // Only push camera from here when rendering in the embedded sidebar canvas;
  // when rendering in the 3D viewport, MapView3D pushes DPR-scaled camera directly.
  if (m_bridgeBackend && !(m_in3DViewportBox && m_in3DViewportBox->isChecked()))
  {
    lit::LitCamera embeddedCam = *m_lastBridgeCamera;
    if (m_bridgeCanvas)
    {
      const auto r = m_bridgeCanvas->devicePixelRatioF();
      embeddedCam.viewportWidthPx = static_cast<std::uint32_t>(
        std::max(16L, std::lround(static_cast<double>(m_bridgeCanvas->width()) * r)));
      embeddedCam.viewportHeightPx = static_cast<std::uint32_t>(
        std::max(16L, std::lround(static_cast<double>(m_bridgeCanvas->height()) * r)));
    }
    m_bridgeBackend->setCamera(embeddedCam);
  }

#ifdef TB_ENABLE_LIT_BESPOKE
  if (!m_lastCamera)
  {
    m_lastCamera = std::make_unique<lit::CameraState>();
  }
  *m_lastCamera = lit::CameraState{
    camera.position(),
    camera.direction(),
    camera.up(),
    perspectiveCamera ? perspectiveCamera->zoomedFov() : 90.0f,
    std::uint32_t(std::max(viewport.width, 0)),
    std::uint32_t(std::max(viewport.height, 0)),
  };

  if (m_host)
  {
    m_host->setCamera(*m_lastCamera);
  }
#endif
}

#ifdef TB_ENABLE_LIT_BESPOKE
void LitPreviewPanel::sessionEventReceived(
  const std::uint64_t generation,
  const lit::SessionEvent event,
  const std::string& message)
{
  if (!m_host || m_host->generation() != generation)
  {
    return;
  }

  auto& logger = m_document.logger();
  switch (event)
  {
  case lit::SessionEvent::Ready:
    logger.info() << message;
    break;
  case lit::SessionEvent::Parked:
  case lit::SessionEvent::SwapchainOutOfDate:
  case lit::SessionEvent::ReadyForSnapshot:
    break;
  case lit::SessionEvent::MaterialsPublished:
    if (auto* materials = m_host->materials())
    {
      m_materialsVersion = materials->table()->version;
    }
    break;
  case lit::SessionEvent::Warning:
    logger.warn() << "Lit preview: " << message;
    break;
  case lit::SessionEvent::MaterialInfo:
    logger.info() << "Lit preview materials: " << message;
    break;
  case lit::SessionEvent::MaterialWarning:
    logger.warn() << "Lit preview materials: " << message;
    break;
  case lit::SessionEvent::DeviceLost:
  case lit::SessionEvent::Error:
    logger.error() << "Lit preview: " << message;
    deferStopSession(QString::fromStdString(message), generation);
    break;
  }
}

void LitPreviewPanel::deferStopSession(QString reason, const std::uint64_t generation)
{
  QTimer::singleShot(
    0, this, [this, generation, deferredReason = std::move(reason)]() mutable {
      stopSession(std::move(deferredReason), generation);
    });
}

void LitPreviewPanel::stopSession(
  QString reason, const std::optional<std::uint64_t> generation)
{
  if (!m_host || (generation && m_host->generation() != *generation))
  {
    if (!generation)
    {
      updateStartPage();
    }
    return;
  }

  if (m_host->busy())
  {
    QTimer::singleShot(
      DeferredStopInterval,
      this,
      [this,
       hostGeneration = m_host->generation(),
       deferredReason = std::move(reason)]() mutable {
        stopSession(std::move(deferredReason), hostGeneration);
      });
    return;
  }

  const auto self = QPointer<LitPreviewPanel>{this};
  const auto report = endSession();
  if (!self)
  {
    return;
  }
  if (report)
  {
    m_stopReason = std::move(reason);
    m_stopProblems.clear();
    auto& logger = m_document.logger();
    if (report->hadDevice)
    {
      const auto megabytes = [](const std::optional<std::uint64_t>& bytes) {
        return bytes ? fmt::format("{:.1f} MB", double(*bytes) / (1024.0 * 1024.0))
                     : std::string{"unknown"};
      };
      logger.info() << fmt::format(
        "Lit preview stopped after {} frames; VRAM in use: {} at start, {} at stop",
        report->framesPresented,
        megabytes(report->vramAtStartBytes),
        megabytes(report->vramAtStopBytes));
    }
    for (const auto& problem : report->problems())
    {
      logger.warn() << "Lit preview: " << problem;
      m_stopProblems +=
        (m_stopProblems.isEmpty() ? "" : " ") + QString::fromStdString(problem);
    }
    sessionDidEndNotifier(*report);
  }
  updateStartPage();
}

std::optional<LitPreviewReport> LitPreviewPanel::endSession()
{
  if (!m_host)
  {
    return std::nullopt;
  }

  auto report = std::optional<LitPreviewReport>{};
  if (m_host->busy())
  {
    m_host->abandon();
    static_cast<void>(m_host.release());
  }
  else
  {
    auto host = std::move(m_host);
    const auto self = QPointer<LitPreviewPanel>{this};
    report = host->teardown();
    host.reset();
    if (!self)
    {
      return report;
    }
  }
  sessionGuard().release(this);
  return report;
}
#endif

void LitPreviewPanel::updateStartPage()
{
  const bool active = hasActiveSession();
  const auto reason = unavailableReason();
  m_startButton->setEnabled(!active && reason.isEmpty());
  m_stopButton->setEnabled(active);
  const auto text = !reason.isEmpty() ? reason
                    : !m_stopReason.isEmpty()
                      ? m_stopReason
                      : tr("Press Start to see the map lit as the engine draws it.");
  m_messageLabel->setText(
    active || m_stopProblems.isEmpty()
      ? text
      : text + "\n" + tr("The last session did not stop cleanly: ") + m_stopProblems);
  m_stack->setCurrentWidget(active ? m_surfacePage : m_startPage);

  if (auto* statusTimer = findChild<QTimer*>(StatusTimerName))
  {
    if (active && !statusTimer->isActive())
    {
      statusTimer->start();
    }
    else if (!active)
    {
      statusTimer->stop();
      if (auto* statusLabel = findChild<QLabel*>(StatusLabelName))
      {
        statusLabel->clear();
        statusLabel->setToolTip({});
      }
    }
  }
}

} // namespace tb::ui
