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

#include "lit/Snapshot.h"

#include "vm/vec.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tb::lit
{

struct LitCamera
{
  vm::vec3f position{0.0f, 0.0f, 0.0f};
  vm::vec3f direction{1.0f, 0.0f, 0.0f};
  vm::vec3f right{0.0f, -1.0f, 0.0f};
  vm::vec3f up{0.0f, 0.0f, 1.0f};
  float zoomedFovDeg = 90.0f;
  float nearPlane = 1.0f;
  float farPlane = 8000.0f;
  std::uint32_t viewportWidthPx = 640;
  std::uint32_t viewportHeightPx = 360;
};

struct LitFrameView
{
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t colorPitch = 0;
  std::uint32_t depthPitch = 0;
  const std::uint8_t* colorRgba = nullptr;
  const float* depthR32F = nullptr;
  float effectiveZNear = 1.0f;
  bool reversedZ = true;
  bool topDown = true;
  std::uint64_t frameSeq = 0;
  std::uint32_t gpuTimeUs = 0;
  std::uint32_t numLights = 0;
  std::uint32_t numDraws = 0;
  LitCamera renderedCamera{};
};

struct LitFxPlaybackState
{
  bool playing = true;
  float speed = 1.0f;
  std::uint32_t timeMs = 0;
};

struct LitBackendStatus
{
  bool connected = false;
  bool starting = false;
  std::string gpuName;
  std::string lastError;
  std::uint64_t framesRendered = 0;
  std::uint32_t lastGpuTimeUs = 0;
  std::uint32_t lastNumLights = 0;
  std::uint32_t lastNumDraws = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t fxTimeMs = 0;
  bool fxPlaying = true;
};

struct SinkBridgeConfig
{
  std::filesystem::path engineExePath;
  std::filesystem::path basepath;
  std::string fsGame;
  std::string extraArgs;
  std::uint32_t initialWidth = 640;
  std::uint32_t initialHeight = 360;
  std::uint32_t timeoutMs = 45000;
};

struct LitCustomVertex
{
  vm::vec3f pos{0.0f, 0.0f, 0.0f};
  vm::vec2f uv{0.0f, 0.0f};
  vm::vec3f normal{0.0f, 0.0f, 1.0f};
  vm::vec4f tangent{1.0f, 0.0f, 0.0f, 1.0f};
  std::array<std::uint8_t, 4> color{255u, 255u, 255u, 255u};
};

struct LitCustomSurface
{
  std::string materialName;
  std::vector<LitCustomVertex> vertices;
  std::vector<std::uint32_t> indices;
  bool hasNormal = true;
  bool hasTangent = true;
  bool hasColor = false;
  bool texelUv = false;
};

/**
 * Qt-free, GPU-SDK-free backend contract for driving an external or embedded lit
 * renderer from TrenchBroom's delta Snapshot stream.
 */
class ILitBackend
{
public:
  virtual ~ILitBackend() = default;

  virtual bool start() = 0;
  virtual void stop() = 0;
  virtual bool isRunning() const = 0;

  virtual void setCamera(const LitCamera& camera) = 0;
  virtual void setViewportVisible(bool visible) = 0;
  virtual void setViewportSize(std::uint32_t widthPx, std::uint32_t heightPx) = 0;

  virtual bool snapshotSlotFree() const = 0;
  virtual bool offerSnapshot(std::shared_ptr<const Snapshot> snapshot) = 0;

  virtual void setCvar(std::string name, std::string value) = 0;
  virtual void reloadDeclFile(std::string vfsPath, bool force = true) = 0;
  virtual void reloadAllDecls(bool force = true) = 0;
  virtual void overrideDeclText(
    std::uint32_t srbDeclType,
    std::string name,
    std::optional<std::string> textUtf8) = 0;
  virtual void reloadImage(std::string imageName, bool force = true) = 0;
  virtual void reloadAllImages(bool force = true) = 0;
  virtual void overrideImageRgba8(
    std::string imageName,
    std::uint32_t width,
    std::uint32_t height,
    std::vector<std::uint8_t> rgba8) = 0;

  virtual void setFxPlaying(bool playing) = 0;
  virtual void setFxSpeed(float speed) = 0;
  virtual void triggerAllFx() = 0;

  virtual void setExposureStops(float /*exposureStops*/) {}
  virtual void setWantDepth(bool /*wantDepth*/) {}
  virtual void upsertCustomMesh(
    std::uint64_t /*meshHandle*/,
    std::vector<LitCustomSurface> /*surfaces*/,
    vm::vec3f /*origin*/ = vm::vec3f{0.0f, 0.0f, 0.0f},
    std::array<float, 9> /*axis3x3*/ = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f})
  {
  }
  virtual void destroyCustomMesh(std::uint64_t /*meshHandle*/) {}

  virtual void setFrameReadyCallback(std::function<void()> cb) = 0;
  virtual void setReadyForSnapshotCallback(std::function<void()> cb) = 0;
  virtual void setStatusChangedCallback(std::function<void()> cb) = 0;

  virtual bool withLatestFrame(const std::function<void(const LitFrameView&)>& fn) const = 0;
  virtual LitBackendStatus status() const = 0;
};

} // namespace tb::lit
