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

#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/PickResult.h"
#include "mdl/TerrainNode.h"
#include "render/RenderService.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/TerrainSculptTool.h"

#include "vm/vec.h"

#include <cmath>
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

std::unique_ptr<GestureTracker> TerrainSculptToolController::acceptMouseDrag(
  const InputState& inputState)
{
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
  return false;
}

} // namespace tb::ui
