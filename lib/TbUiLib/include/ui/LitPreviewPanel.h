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

#include <QString>

#include "base/Notifier.h"
#include "base/NotifierConnection.h"
#include "ui/SidebarPanel.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

class QCheckBox;
class QComboBox;
class QFileSystemWatcher;
class QLabel;
class QPushButton;
class QSettings;
class QSlider;
class QStackedLayout;
class QTimer;
class QWidget;

namespace tb::gl
{
class Camera;
}

namespace tb::lit
{
struct CameraState;
struct EngineFrameOverrides;
class GameContainerIndex;
struct LitCamera;
class LitSession;
class MaterialService;
class SinkBridgeBackend;
enum class SessionEvent;
} // namespace tb::lit

namespace tb::ui
{
class LitDocumentObserver;
class LitSessionHost;
class MapDocument;

/**
 * What a lit preview session left when it stopped. The panel logs a report with problems
 * and shows them on its Start page, and passes every report to sessionDidEndNotifier.
 */
struct LitPreviewReport
{
  std::uint64_t generation = 0;
  // phase B ran: the session had a device
  bool hadDevice = false;
  // what the NVRHI device's last Release() returned; 0 expected
  std::uint32_t deviceReleaseCount = 0;
  std::size_t nvrhiErrors = 0;
  bool deviceLost = false;
  std::optional<std::string> frameLogError;
  // the warnings and errors raised while the session stopped
  std::vector<std::string> messages;
  // the render thread took longer than two seconds to stop; the stop waited on
  bool stopOverran = false;
  std::uint64_t framesPresented = 0;
  std::uint64_t swapchainGenerations = 0;
  // swapchain handshakes that had to wait for the render thread to park
  std::uint64_t parkTimeouts = 0;
  // the device-local VRAM in use when the session had its device and once its objects
  // were released, when the device reports it
  std::optional<std::uint64_t> vramAtStartBytes;
  std::optional<std::uint64_t> vramAtStopBytes;
  // the session host's teardown steps, in the order they ran
  std::vector<std::string> teardownSteps;

  // what a user should know, one sentence each; empty after a clean stop
  std::vector<std::string> problems() const;
};

/**
 * The Lit Preview sidebar panel: drives either the out-of-process Sink Engine Render
 * Bridge (exact game lighting, FX, and live texture/decl hot-reload directly inside
 * MapView3D or an embedded panel canvas) or the legacy bespoke Vulkan/NVRHI skeleton.
 *
 * Opening the panel never starts a session or loads Vulkan.
 */
class LitPreviewPanel : public SidebarPanel
{
  Q_OBJECT
public:
  static constexpr auto PanelId = "LitPreview";

private:
  class BridgeCanvasWidget;

  MapDocument& m_document;
  bool m_prefabEditor = false;

  QPushButton* m_startButton = nullptr;
  QPushButton* m_stopButton = nullptr;
  QCheckBox* m_in3DViewportBox = nullptr;
  QComboBox* m_debugView = nullptr;

  QStackedLayout* m_stack = nullptr;
  QWidget* m_startPage = nullptr;
  QLabel* m_messageLabel = nullptr;
  QWidget* m_surfacePage = nullptr;

  // Sink Render Bridge surface controls (shown on surface page when bridge is active)
  BridgeCanvasWidget* m_bridgeCanvas = nullptr;
  QLabel* m_bridge3DInfoLabel = nullptr;
  QWidget* m_bridgeControlsBar = nullptr;
  QPushButton* m_fxPlayPauseBtn = nullptr;
  QPushButton* m_fxRestartBtn = nullptr;
  QComboBox* m_fxSpeedCombo = nullptr;
  QLabel* m_fxTimeLabel = nullptr;
  QPushButton* m_reloadAssetsBtn = nullptr;
  QCheckBox* m_bloomBox = nullptr;
  QCheckBox* m_volFogBox = nullptr;
  QCheckBox* m_shadowsBox = nullptr;

  // LP6.6 (C74): the overrides' controls (preserved for both bespoke & bridge CVars)
  QCheckBox* m_ssaoBox = nullptr;
  QCheckBox* m_progressiveAaBox = nullptr;
  QSlider* m_forceAmbientSlider = nullptr;
  QLabel* m_forceAmbientValue = nullptr;

  // why the last session stopped, unless Stop or a close stopped it
  QString m_stopReason;
  // what the last session's teardown found wrong
  QString m_stopProblems;

  // Last camera reported by the 3D view (kept as plain values)
  std::unique_ptr<lit::LitCamera> m_lastBridgeCamera;
  std::shared_ptr<lit::SinkBridgeBackend> m_bridgeBackend;
  std::unique_ptr<LitDocumentObserver> m_bridgeObserver;
  std::uint64_t m_bridgeGeneration = 0;
  bool m_bridgeFxPlaying = true;
  bool m_bridgeInitialCvarsApplied = false;
  std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);

  // Debounced live file watcher for .mtr, .fx, .prt, .skin, .def, and textures
  QFileSystemWatcher* m_assetWatcher = nullptr;
  QTimer* m_assetReloadTimer = nullptr;
  std::unordered_set<std::string> m_pendingChangedFiles;
  bool m_pendingDirChanged = false;
  NotifierConnection m_bridgeMapConnection;

#ifdef TB_ENABLE_LIT_BESPOKE
  std::unique_ptr<lit::CameraState> m_lastCamera;
  std::unique_ptr<LitSessionHost> m_host;
  std::uint64_t m_materialsVersion = 0;
  std::shared_ptr<lit::GameContainerIndex> m_containerIndex;
  std::optional<std::filesystem::path> m_containerIndexFolder;
#endif

  NotifierConnection m_notifierConnection;

public:
  // after every session's teardown, also one that ended with the panel
  Notifier<const LitPreviewReport&> sessionDidEndNotifier;

  explicit LitPreviewPanel(const SidebarContext& context, QWidget* parent = nullptr);
  ~LitPreviewPanel() override;

  QString panelId() const override;
  QString title() const override;
  std::filesystem::path iconPath() const override;

  void panelShown() override;
  void panelHidden() override;

  void setPrefabEditor(bool prefabEditor);

  void start();
  void stop();

  QString unavailableReason() const;

#ifdef TB_ENABLE_LIT_BESPOKE
  lit::EngineFrameOverrides overrides() const;
#endif
  static void setSettingsFileForTesting(std::optional<std::filesystem::path> file);

  lit::LitSession* sessionForTesting() const;
  lit::MaterialService* materialsForTesting() const;
  std::uint64_t materialsVersionForTesting() const;
  void setContainerIndexFolderForTesting(std::filesystem::path folder);
  static void setDefaultIndexFolderForTesting(
    std::optional<std::filesystem::path> folder);
  void dropContainerIndexMemoryForTesting();
  std::shared_ptr<lit::GameContainerIndex> containerIndexForTesting() const;
  static bool claimSessionForTesting(const LitPreviewPanel& panel);
  static void releaseSessionForTesting(const LitPreviewPanel& panel);

private:
  void createGui();
  void connectObservers();
  static std::unique_ptr<QSettings> settings();
  void restoreOverrides();
  void overridesChanged();

  void cameraDidChange(const gl::Camera& camera);

  // Sink Render Bridge backend lifecycle (zero-config per-game-folder discovery)
  std::vector<std::filesystem::path> perGameEngineCandidates() const;
  void startBridgeSession(const std::filesystem::path& engineExePath);
  void stopBridgeSession(QString reason);
  void applyBridgeCvars();
  void updateBridgeDisplayMode();
  void setupAssetWatcher();
  void teardownAssetWatcher();
  void flushAssetWatcherReloads();
  bool hasActiveSession() const;

#ifdef TB_ENABLE_LIT_BESPOKE
  void startBespokeSession();
  void sessionEventReceived(
    std::uint64_t generation, lit::SessionEvent event, const std::string& message);
  void stopSession(
    QString reason, std::optional<std::uint64_t> generation = std::nullopt);
  void deferStopSession(QString reason, std::uint64_t generation);
  std::optional<LitPreviewReport> endSession();
#endif

  void updateStartPage();
};

} // namespace tb::ui
