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

#include "lit/LitBackend.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

struct srb_vertex_s;

namespace tb::lit
{

// Zero-spawn per-game-folder renderer hook discovery & capability probe.
enum class SinkBridgeDiscoveryStatus
{
  Found,
  FoundWithoutHooks,
  NoGamePath,
  NotFound,
};

struct SinkBridgeDiscoveryResult
{
  SinkBridgeDiscoveryStatus status = SinkBridgeDiscoveryStatus::NotFound;
  std::filesystem::path exePath;
  std::string detail;
};

bool hasSinkBridgeHooks(const std::filesystem::path& exePath);

SinkBridgeDiscoveryResult discoverSinkBridgeInFolder(
  const std::filesystem::path& gamePath,
  const std::vector<std::filesystem::path>& extraCandidates = {});

// Exposed pure geometry conversion helpers for unit testing without spawning Sink.
std::string normalizeBridgeMaterialName(std::string_view rawName);

void triangulateBrushFaceForBridge(
  const SnapshotFace& face,
  const std::vector<vm::vec3d>& snapshotVertices,
  std::vector<srb_vertex_s>& outVerts,
  std::vector<std::uint32_t>& outIndices);

bool subdividePatchForBridge(
  const SnapshotPatch& patch,
  const std::vector<vm::vec<double, 5>>& snapshotControlPoints,
  std::vector<srb_vertex_s>& outVerts,
  std::vector<std::uint32_t>& outIndices,
  std::string* outError = nullptr);

/**
 * Out-of-process Sink Render Bridge backend (ILitBackend).
 * Runs all IPC, delta Snapshot ingestion, and frame capture on a dedicated worker thread;
 * exposes double-buffered RGBA8 + reversed-Z R32F frames for GL compositing or QImage display.
 */
class SinkBridgeBackend final : public ILitBackend
{
public:
  explicit SinkBridgeBackend(SinkBridgeConfig config);
  ~SinkBridgeBackend() override;

  SinkBridgeBackend(const SinkBridgeBackend&) = delete;
  SinkBridgeBackend& operator=(const SinkBridgeBackend&) = delete;

  bool start() override;
  void stop() override;
  bool isRunning() const override;

  void setCamera(const LitCamera& camera) override;
  void setViewportVisible(bool visible) override;
  void setViewportSize(std::uint32_t widthPx, std::uint32_t heightPx) override;

  bool snapshotSlotFree() const override;
  bool offerSnapshot(std::shared_ptr<const Snapshot> snapshot) override;

  void setCvar(std::string name, std::string value) override;
  void reloadDeclFile(std::string vfsPath, bool force = true) override;
  void reloadAllDecls(bool force = true) override;
  void overrideDeclText(
    std::uint32_t srbDeclType,
    std::string name,
    std::optional<std::string> textUtf8) override;
  void reloadImage(std::string imageName, bool force = true) override;
  void reloadAllImages(bool force = true) override;
  void overrideImageRgba8(
    std::string imageName,
    std::uint32_t width,
    std::uint32_t height,
    std::vector<std::uint8_t> rgba8) override;

  void setFxPlaying(bool playing) override;
  void setFxSpeed(float speed) override;
  void triggerAllFx() override;

  void setExposureStops(float exposureStops) override;
  void setWantDepth(bool wantDepth) override;
  void upsertCustomMesh(
    std::uint64_t meshHandle,
    std::vector<LitCustomSurface> surfaces,
    vm::vec3f origin = vm::vec3f{0.0f, 0.0f, 0.0f},
    std::array<float, 9> axis3x3 = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f}) override;
  void destroyCustomMesh(std::uint64_t meshHandle) override;

  void setFrameReadyCallback(std::function<void()> cb) override;
  void setReadyForSnapshotCallback(std::function<void()> cb) override;
  void setStatusChangedCallback(std::function<void()> cb) override;

  bool withLatestFrame(const std::function<void(const LitFrameView&)>& fn) const override;
  LitBackendStatus status() const override;

private:
  struct PendingCommand
  {
    enum class Kind
    {
      SetCvar,
      ReloadDeclFile,
      ReloadAllDecls,
      OverrideDecl,
      ReloadImage,
      ReloadAllImages,
      OverrideImage,
      UpsertCustomMesh,
      DestroyCustomMesh,
      TriggerAllFx,
    };

    Kind kind = Kind::SetCvar;
    std::string name;
    std::string value;
    std::uint32_t declType = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    bool flag = false;
    std::optional<std::string> optText;
    std::vector<std::uint8_t> pixels;
    std::uint64_t customHandle = 0;
    std::vector<LitCustomSurface> surfaces;
    vm::vec3f origin{0.0f, 0.0f, 0.0f};
    std::array<float, 9> axis3x3{1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
  };

  struct FrameBufferSlot
  {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    float effectiveZNear = 1.0f;
    bool reversedZ = true;
    bool topDown = true;
    std::uint64_t frameSeq = 0;
    std::uint32_t gpuTimeUs = 0;
    std::uint32_t numLights = 0;
    std::uint32_t numDraws = 0;
    LitCamera renderedCamera{};
    std::vector<std::uint8_t> colorRgba;
    std::vector<float> depthR32F;
  };

  void workerMain();
  void notifyStatusChanged();

  SinkBridgeConfig m_config;

  mutable std::mutex m_mutex;
  std::condition_variable m_cv;
  std::uint64_t m_wakeups = 0;
  bool m_stopRequested = false;
  std::atomic<bool> m_running{false};
  std::thread m_worker;

  LitCamera m_camera{};
  bool m_hasCamera = false;
  bool m_cameraDirty = true;
  bool m_viewportVisible = true;
  std::uint32_t m_desiredWidth = 640;
  std::uint32_t m_desiredHeight = 360;
  std::chrono::steady_clock::time_point m_resizeReadyAt{};

  std::shared_ptr<const Snapshot> m_pendingSnapshot;
  std::deque<PendingCommand> m_commands;

  bool m_fxPlaying = true;
  float m_fxSpeed = 1.0f;
  std::uint32_t m_fxTimeMs = 0;
  float m_exposureStops = 0.0f;
  bool m_wantDepth = true;
  bool m_renderDirty = true;

  LitBackendStatus m_status{};

  mutable std::mutex m_cbMutex;
  std::function<void()> m_onFrameReady;
  std::function<void()> m_onReadyForSnapshot;
  std::function<void()> m_onStatusChanged;

  mutable std::mutex m_frameMutex;
  FrameBufferSlot m_frames[2];
  int m_frontIdx = -1;
};

} // namespace tb::lit
