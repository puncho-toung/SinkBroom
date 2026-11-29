/*
 Copyright (C) 2026 NecroGame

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

#include "mdl/Map_Terrain.h"
#include "ui/Tool.h"

#include "vm/vec.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace tb::mdl
{
struct TerrainHit;
}

namespace tb::ui
{
class MapDocument;

/**
 * The terrain sculpt tool (Phase 2C, WP3.6 and WP3.7; the shell of ReyondBroom's SculptTool
 * without its normal-directed vertex moves): one mdl::TerrainStroke per drag, a dab whenever
 * the picked point moves by a quarter of the radius. The page picks the mode (raise, lower,
 * smooth, paint, fit brush, add, carve), radius, amount, falloff, the stamp's half height and
 * shape and the material; a held modifier overrides the mode for one drag (Ctrl lower, Alt
 * smooth, Ctrl + Alt paint, Shift + Alt fit). Shift on release skips AutoFit (SC3.7).
 */
class TerrainSculptTool : public Tool
{
public:
  enum class Mode
  {
    Raise,
    Lower,
    Smooth,
    Paint,
    Fit,
    Add,
    Carve,
  };

private:
  MapDocument& m_document;
  std::unique_ptr<mdl::TerrainStroke> m_stroke;
  Mode m_mode = Mode::Raise;
  int32_t m_radius = 256;
  int32_t m_amount = 4;
  uint8_t m_falloff = 0;
  int32_t m_stampHeight = 64;
  bool m_stampBox = false;
  std::string m_material;
  std::optional<vm::vec2d> m_lastDab;
  mdl::TerrainStrokeResult m_lastResult;
  std::string m_lockedReported; // the last "locked <tile>" refusal logged in this stroke

public:
  explicit TerrainSculptTool(MapDocument& document);
  ~TerrainSculptTool() override;

  Mode mode() const;
  void setMode(Mode mode);
  int32_t radius() const;
  void setRadius(int32_t radius);
  int32_t amount() const;
  void setAmount(int32_t amount);
  uint8_t falloff() const;
  void setFalloff(uint8_t falloff);
  int32_t stampHeight() const;
  void setStampHeight(int32_t height);
  bool stampBox() const;
  void setStampBox(bool box);
  const std::string& material() const;
  void setMaterial(std::string material);

  /** The dab kind of the page's mode. */
  mdl::TerrainDabKind modeKind() const;

  bool strokeActive() const;
  void beginStroke();
  /** One dab at the picked point; skipped while it is within a quarter radius of the last. */
  void dab(const mdl::TerrainHit& hit, const vm::vec3d& point, mdl::TerrainDabKind kind);
  void endStroke(bool fit);
  void cancelStroke();

  const mdl::TerrainStrokeResult& lastResult() const;

private:
  bool doActivate() override;
  bool doDeactivate() override;
};

} // namespace tb::ui
