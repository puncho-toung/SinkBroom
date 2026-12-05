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

#include "ui/TerrainSculptToolController.h"

#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/PickResult.h"
#include "mdl/TerrainNode.h"
#include "prefs/Preferences.h"
#include "render/RenderService.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/TerrainSculptTool.h"

#include "vm/ray.h"
#include "vm/vec.h"

#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace tb::ui
{
namespace
{

const mdl::Hit& terrainHit(const InputState& inputState)
{
  // review F5: the nearest hit on any node, when that is a tile the user can edit
  return mdl::terrainSculptHit(inputState.pickResult());
}

// LF3: the path's points are handles of their own hit type
const auto PathPointHitType = mdl::HitType::freeType();

std::optional<size_t> pathPointHit(const InputState& inputState)
{
  const auto& hit =
    inputState.pickResult().first(mdl::HitFilters::type(PathPointHitType));
  return hit.isMatch() ? std::optional<size_t>{hit.target<size_t>()} : std::nullopt;
}

bool pathMode(const TerrainSculptTool& tool)
{
  return tool.active() && tool.mode() == TerrainSculptTool::Mode::Path;
}

/** LF3: a drag on a path point moves it over the terrain; cancel puts it back. */
class PathPointDragTracker : public GestureTracker
{
private:
  TerrainSculptTool& m_tool;
  size_t m_index;
  vm::vec3d m_start;

public:
  PathPointDragTracker(TerrainSculptTool& tool, const size_t index)
    : m_tool{tool}
    , m_index{index}
    , m_start{tool.pathPoints()[index]}
  {
  }

  bool update(const InputState& inputState) override
  {
    if (const auto& hit = terrainHit(inputState); hit.isMatch())
    {
      m_tool.movePathPoint(m_index, hit.hitPoint());
    }
    return true;
  }

  void end(const InputState&) override {}

  void cancel() override { m_tool.movePathPoint(m_index, m_start); }
};

/** LF3: any other left drag on the terrain in the path mode, taken so no selected tile
 * moves. */
class PathIdleTracker : public GestureTracker
{
public:
  bool update(const InputState&) override { return true; }
  void end(const InputState&) override {}
  void cancel() override {}
};

/** LF3: the readout as one line of heads-up text. */
std::string pathReadoutText(const TerrainSculptTool& tool)
{
  const auto& settings = tool.pathSettings();
  auto text = std::string{"terrain path "} + terrainedit::PathPresetWord(settings.preset)
              + "  " + std::to_string(tool.pathPoints().size()) + " points";
  if (tool.pathPoints().size() < 2)
  {
    return text + "  (click on the terrain; Shift+click inserts)";
  }
  // fix round 2: why Depth changes nothing (a canyon of two risen ends)
  const auto* depthNote = terrainedit::PathDepthNote(settings, tool.pathPoints().size());
  const auto note =
    depthNote ? std::string{"  Depth unused: "} + depthNote : std::string{};
  const auto& readout = tool.pathReadout();
  if (readout.verdict == terrainedit::PATH_REFUSED)
  {
    return text + "  REFUSED: " + readout.why + note;
  }
  char numbers[64];
  std::snprintf(
    numbers, sizeof numbers, "  %.0f u  grade %.2f", readout.length, readout.worstGrade);
  text += numbers;
  if (readout.thinnestRoof >= 0)
  {
    text += "  roof " + std::to_string(readout.thinnestRoof);
  }
  // fix round 2: the box test estimates what the AAS will route (never optimistic)
  text += "  fits (estimate):";
  auto none = true;
  for (uint32_t box = 0; box < terrainedit::PATH_BOXES; ++box)
  {
    if (readout.fits & (1u << box))
    {
      text += std::string{" "} + terrainedit::PathBoxes[box].name;
      none = false;
    }
  }
  if (none)
  {
    text += " nothing";
  }
  if (readout.verdict == terrainedit::PATH_WARN)
  {
    text += "  WARNING: " + readout.why;
  }
  if (!note.empty())
  {
    // the note in place of the keys' hint, so the line keeps to the width of a view
    return text + note;
  }
  return text + "  (Enter applies, Backspace removes the last point, Esc clears)";
}

mdl::TerrainDabKind dabKind(const TerrainSculptTool& tool, const InputState& inputState)
{
  using namespace ModifierKeys;
  if (inputState.modifierKeysDown(CtrlCmd | Alt))
  {
    return mdl::TerrainDabKind::Paint;
  }
  if (inputState.modifierKeysDown(Shift | Alt))
  {
    return mdl::TerrainDabKind::Fit;
  }
  if (inputState.modifierKeysDown(Alt))
  {
    return mdl::TerrainDabKind::Smooth;
  }
  if (inputState.modifierKeysDown(CtrlCmd))
  {
    return mdl::TerrainDabKind::Lower;
  }
  return tool.modeKind();
}

const char* modeName(const mdl::TerrainDabKind kind)
{
  switch (kind)
  {
  case mdl::TerrainDabKind::Lower:
    return "lower";
  case mdl::TerrainDabKind::Smooth:
    return "smooth";
  case mdl::TerrainDabKind::Paint:
    return "paint";
  case mdl::TerrainDabKind::Fit:
    return "fit";
  case mdl::TerrainDabKind::Add:
    return "add";
  case mdl::TerrainDabKind::Carve:
    return "carve";
  case mdl::TerrainDabKind::Raise:
  default:
    return "raise";
  }
}

/** LF3: the path through its points, its band (the width either side), its points. */
void renderPath(
  const TerrainSculptTool& tool,
  const InputState& inputState,
  render::RenderService& renderService)
{
  const auto& points = tool.pathPoints();
  auto line = std::vector<vm::vec3f>{};
  for (const auto& p : points)
  {
    line.push_back(vm::vec3f{p});
  }
  renderService.setShowOccludedObjects();
  if (line.size() >= 2)
  {
    const auto width = float(tool.pathSettings().width);
    renderService.setForegroundColor(RgbaF{0.3f, 0.75f, 1.0f, 0.6f});
    renderService.setLineWidth(1.0f);
    for (size_t i = 0; i + 1 < line.size(); ++i)
    {
      const auto along =
        vm::vec3f{line[i + 1].x() - line[i].x(), line[i + 1].y() - line[i].y(), 0.0f};
      const auto length = vm::length(along);
      if (length > 0.0f)
      {
        const auto side = vm::vec3f{-along.y(), along.x(), 0.0f} * (width / length);
        renderService.renderLine(line[i] + side, line[i + 1] + side);
        renderService.renderLine(line[i] - side, line[i + 1] - side);
      }
    }
    renderService.setForegroundColor(RgbaF{0.3f, 0.9f, 1.0f, 1.0f});
    renderService.setLineWidth(2.0f);
    renderService.renderLineStrip(line);
  }
  renderService.setForegroundColor(RgbaF{0.3f, 0.9f, 1.0f, 1.0f});
  renderService.renderHandles(line);
  const auto handle = pathPointHit(inputState);
  if (handle && *handle < line.size())
  {
    renderService.renderHandleHighlight(line[*handle]);
  }
  else if (const auto& hit = terrainHit(inputState); hit.isMatch())
  {
    // where a click adds the next point
    renderService.setForegroundColor(RgbaF{1.0f, 0.85f, 0.2f, 1.0f});
    renderService.renderHandle(vm::vec3f{hit.hitPoint()});
  }
  renderService.renderHeadsUp(pathReadoutText(tool));
}

class SculptDragTracker : public GestureTracker
{
private:
  TerrainSculptTool& m_tool;
  mdl::TerrainDabKind m_kind;

public:
  SculptDragTracker(TerrainSculptTool& tool, const mdl::TerrainDabKind kind)
    : m_tool{tool}
    , m_kind{kind}
  {
  }

  void dabAt(const InputState& inputState)
  {
    const auto& hit = terrainHit(inputState);
    if (hit.isMatch())
    {
      m_tool.dab(hit.target<mdl::TerrainHit>(), hit.hitPoint(), m_kind);
    }
  }

  bool update(const InputState& inputState) override
  {
    dabAt(inputState);
    return true;
  }

  void end(const InputState& inputState) override
  {
    // Shift on release skips AutoFit (SC3.7); the fit brush ends with its own fit
    m_tool.endStroke(!inputState.modifierKeysDown(ModifierKeys::Shift));
  }

  void cancel() override { m_tool.cancelStroke(); }
};

} // namespace

TerrainSculptToolController::TerrainSculptToolController(TerrainSculptTool& tool)
  : m_tool{tool}
{
}

TerrainSculptToolController::~TerrainSculptToolController() = default;

Tool& TerrainSculptToolController::tool()
{
  return m_tool;
}

const Tool& TerrainSculptToolController::tool() const
{
  return m_tool;
}

void TerrainSculptToolController::pick(
  const InputState& inputState, mdl::PickResult& pickResult)
{
  if (!pathMode(m_tool))
  {
    return;
  }
  const auto radius = double(pref(Preferences::HandleRadius));
  const auto& points = m_tool.pathPoints();
  for (size_t i = 0; i < points.size(); ++i)
  {
    if (
      const auto distance =
        inputState.camera().pickPointHandle(inputState.pickRay(), points[i], radius))
    {
      pickResult.addHit(mdl::Hit{
        PathPointHitType,
        *distance,
        vm::point_at_distance(inputState.pickRay(), *distance),
        i});
    }
  }
}

bool TerrainSculptToolController::mouseClick(const InputState& inputState)
{
  if (!pathMode(m_tool) || !inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return false;
  }
  if (pathPointHit(inputState))
  {
    // a click on a point adds nothing
    return true;
  }
  const auto& hit = terrainHit(inputState);
  if (!hit.isMatch())
  {
    return false;
  }
  if (inputState.modifierKeysDown(ModifierKeys::Shift))
  {
    m_tool.insertPathPoint(hit.hitPoint());
  }
  else
  {
    m_tool.addPathPoint(hit.hitPoint());
  }
  return true;
}

std::unique_ptr<GestureTracker> TerrainSculptToolController::acceptMouseDrag(
  const InputState& inputState)
{
  if (pathMode(m_tool) && inputState.mouseButtons() == MouseButtons::Left)
  {
    if (const auto index = pathPointHit(inputState))
    {
      return std::make_unique<PathPointDragTracker>(m_tool, *index);
    }
    return terrainHit(inputState).isMatch() ? std::make_unique<PathIdleTracker>()
                                            : nullptr;
  }
  if (pathMode(m_tool))
  {
    return nullptr;
  }
  if (
    !m_tool.active() || inputState.mouseButtons() != MouseButtons::Left
    || !terrainHit(inputState).isMatch())
  {
    return nullptr;
  }

  m_tool.beginStroke();
  auto tracker = std::make_unique<SculptDragTracker>(m_tool, dabKind(m_tool, inputState));
  tracker->dabAt(inputState);
  return tracker;
}

void TerrainSculptToolController::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  if (!m_tool.active())
  {
    return;
  }
  if (pathMode(m_tool))
  {
    // drawn whether or not the mouse is over the terrain
    auto renderService = render::RenderService{renderContext, renderBatch};
    renderPath(m_tool, inputState, renderService);
    return;
  }
  const auto& hit = terrainHit(inputState);
  if (!hit.isMatch())
  {
    return;
  }

  const auto centre = vm::vec3f{hit.hitPoint()};
  const auto radius = float(m_tool.radius());
  auto circle = std::vector<vm::vec3f>{};
  constexpr auto segments = 48;
  for (int i = 0; i < segments; ++i)
  {
    const auto a = 2.0f * 3.14159265f * float(i) / float(segments);
    circle.push_back(centre + vm::vec3f{radius * std::cos(a), radius * std::sin(a), 0.0f});
  }

  auto renderService = render::RenderService{renderContext, renderBatch};
  renderService.setForegroundColor(RgbaF{1.0f, 0.85f, 0.2f, 1.0f});
  renderService.setLineWidth(2.0f);
  renderService.renderPolygonOutline(circle);
  renderService.renderHandle(centre);
  renderService.renderHeadsUp(
    std::string{"terrain "} + modeName(dabKind(m_tool, inputState)) + "  r "
    + std::to_string(m_tool.radius()) + "  amount " + std::to_string(m_tool.amount()));
}

bool TerrainSculptToolController::cancel()
{
  if (m_tool.strokeActive())
  {
    m_tool.cancelStroke();
    return true;
  }
  // LF3: Escape clears the path; with no path it falls through (deselect, close the
  // group)
  if (pathMode(m_tool) && !m_tool.pathPoints().empty())
  {
    m_tool.clearPath();
    return true;
  }
  return false;
}

} // namespace tb::ui
