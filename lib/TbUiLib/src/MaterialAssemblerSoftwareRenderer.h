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

#include "img/Image.h"
#include "mdl/MaterialAssembler.h"
#include "ui/MaterialAssemblerPreviewWidget.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace tb::ui
{

enum class SoftwareMipMode
{
  Srgb,
  Normal,
  Linear,
};

/**
 * Precomputed RGBA8 mipmap pyramid supporting sRGB-correct, normal-renormalized,
 * and linear downsampling with trilinear sampling. Built once per dirty slot image.
 */
class SoftwareMipChain
{
public:
  struct MipLevel
  {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
  };

  void build(const img::Image& src, SoftwareMipMode mode);
  void clear();

  bool valid() const { return !m_levels.empty(); }
  SoftwareMipMode mode() const { return m_mode; }
  int baseWidth() const { return m_levels.empty() ? 0 : m_levels.front().width; }
  int baseHeight() const { return m_levels.empty() ? 0 : m_levels.front().height; }
  int mipCount() const { return static_cast<int>(m_levels.size()); }

  /**
   * Trilinearly samples the mip chain at wrapped UV (u, v) and continuous LOD.
   * - SoftwareMipMode::Srgb   -> outRgba[0..2] in linear light, outRgba[3] in [0, 1]
   * - SoftwareMipMode::Normal -> outRgba[0..2] in [-1, 1], outRgba[3] in [0, 1]
   * - SoftwareMipMode::Linear -> outRgba[0..3] in [0, 1]
   */
  void sampleTrilinear(float u, float v, float lod, float outRgba[4]) const;

private:
  void sampleBilinearLevel(int levelIdx, float u, float v, float outRgba[4]) const;

  SoftwareMipMode m_mode = SoftwareMipMode::Linear;
  std::vector<MipLevel> m_levels;
};

struct SoftwarePreviewRenderParams
{
  int widthPx = 256;
  int heightPx = 256;
  MaterialPreviewShape shape = MaterialPreviewShape::Sphere;
  MaterialPreviewLightingPreset lightingPreset = MaterialPreviewLightingPreset::ThreePoint;
  float yawDeg = -32.0f;
  float pitchDeg = 18.0f;
  float distance = 220.0f;
  float lightAzimuthDeg = 0.0f;
  float lightElevationDeg = 0.0f;
  float lightIntensity = 1.0f;
  float uvScale = 1.0f;
  bool interactive = false;
  mdl::MaterialWorkflowMode workflow = mdl::MaterialWorkflowMode::PbrRmao;
  bool twoSided = false;
  bool translucent = false;
  bool alphaTest = false;
  float alphaTestThreshold = 0.5f;
};

/**
 * Anti-aliased CPU PBR fallback renderer for MaterialAssemblerPreviewWidget.
 * Uses cached trilinear mip chains, ray differentials, 4x RGSS supersampling on settled
 * frames, analytical studio IBL, GGX direct lighting, and ACES filmic tone mapping.
 */
class MaterialAssemblerSoftwareRenderer
{
public:
  void setBaseColor(const std::optional<img::Image>& img);
  void setNormal(const std::optional<img::Image>& img);
  void setRmao(const std::optional<img::Image>& img);
  void setEmissive(const std::optional<img::Image>& img);
  void setLegacySpecular(const std::optional<img::Image>& img);

  QImage render(const SoftwarePreviewRenderParams& params) const;

private:
  SoftwareMipChain m_baseColor;
  SoftwareMipChain m_normal;
  SoftwareMipChain m_rmao;
  SoftwareMipChain m_emissive;
  SoftwareMipChain m_legacySpecular;
};

} // namespace tb::ui
