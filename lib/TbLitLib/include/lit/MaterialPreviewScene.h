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
#include "lit/Snapshot.h"

#include "vm/vec.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tb::lit
{

enum class MaterialPreviewGeometryKind : std::uint8_t
{
  Sphere,
  RoundedCube,
  Cylinder,
  FlatQuad,
};

enum class StudioLightPreset : std::uint8_t
{
  ThreePoint,
  Sunlight,
  Softbox,
  DarkEmissive,
};

struct StudioLightRigParams
{
  StudioLightPreset preset = StudioLightPreset::ThreePoint;
  float azimuthDeg = 0.0f;
  float elevationDeg = 0.0f;
  float intensity = 1.0f;
};

struct StudioLightSpec
{
  vm::vec3f position{0.0f, 0.0f, 0.0f};
  vm::vec3f direction{0.0f, 0.0f, -1.0f};
  float radius = 512.0f;
  vm::vec3f color{1.0f, 1.0f, 1.0f};
};

std::vector<StudioLightSpec> buildStudioLightSpecs(const StudioLightRigParams& params);

std::vector<LitCustomSurface> buildMaterialPreviewMesh(
  MaterialPreviewGeometryKind kind,
  const std::string& materialName,
  float uvScale = 1.0f);

std::shared_ptr<const Snapshot> buildMaterialStudioSnapshot(
  std::uint64_t generation,
  std::uint64_t sequence,
  bool initial,
  const StudioLightRigParams& lightParams);

LitCamera buildOrbitCamera(
  float yawDeg,
  float pitchDeg,
  float distance,
  float fovDeg,
  std::uint32_t viewportWidthPx,
  std::uint32_t viewportHeightPx);

} // namespace tb::lit
