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

#include "base/Notifier.h"
#include "base/NotifierConnection.h"
#include "mdl/Map_Terrain.h"
#include "ui/Tool.h"

#include "vm/vec.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tb::mdl
{
class Command;
struct TerrainHit;
class UndoableCommand;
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
 *
 * LF3, the path mode: points clicked on the terrain, held here (nothing is added to the
 * map), edited until applied, applied as one stroke (one undo step, no AutoFit). They
 * stay when the mode or the tool is left and go with a new document. An applied path is
 * kept with its stroke id: an undo of that stroke brings it back for editing, a redo
 * takes it away again.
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
    Path, // LF3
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

  // LF3: the path's points (map frame, on the surface where clicked), each preset's
  // sliders, the readout (built on first use after a change), the applied paths by stroke
  // id
  struct AppliedPath
  {
    uint32_t strokeId = 0;
    std::vector<vm::vec3d> points;
    terrainedit::PathSettings settings;
  };
  std::vector<vm::vec3d> m_pathPoints;
  uint8_t m_pathPreset = terrainedit::PATH_CANYON;
  std::array<terrainedit::PathSettings, terrainedit::PATH_PRESETS> m_pathSettings;
  mutable std::optional<terrainedit::PathReadout> m_pathReadout;
  std::vector<AppliedPath> m_appliedPaths;
  std::optional<uint32_t> m_restoredStroke; // an undo brought this applied path back
  NotifierConnection m_notifierConnection;

public:
  /** LF3: the path's points, preset or sliders changed (the page shows them). */
  Notifier<> pathDidChangeNotifier;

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

  // LF3, the path mode
  const std::vector<vm::vec3d>& pathPoints() const;
  void addPathPoint(const vm::vec3d& point);
  /** Into the segment nearest the point in plan (Shift+click); appended to a path of one.
   */
  void insertPathPoint(const vm::vec3d& point);
  void movePathPoint(size_t index, const vm::vec3d& point);
  void removeLastPathPoint();
  void clearPath();
  uint8_t pathPreset() const;
  /** Switches the preset; each preset keeps its own sliders. */
  void setPathPreset(uint8_t preset);
  const terrainedit::PathSettings& pathSettings() const;
  void setPathSettings(const terrainedit::PathSettings& settings);
  /** The readout of the path against the document, rebuilt after a change of either. */
  const terrainedit::PathReadout& pathReadout() const;
  /** One stroke (one undo step, no AutoFit); clears the path when applied. Logs a
   * refusal. */
  bool applyPath();

private:
  void pathChanged();
  void documentChanged();
  void documentLoaded();
  void commandDone(mdl::Command& command);
  void commandUndone(mdl::UndoableCommand& command);

  bool doActivate() override;
  bool doDeactivate() override;
};

} // namespace tb::ui
