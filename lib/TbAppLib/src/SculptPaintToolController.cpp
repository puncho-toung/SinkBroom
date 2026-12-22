/*
 Copyright (C) 2026 Kristian Duske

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

#include "ui/SculptPaintToolController.h"

#include "base/Color.h"
#include "mdl/BrushSculpt.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/SculptPaintTool.h"

#include "vm/intersection.h"
#include "vm/plane.h"
#include "vm/vec.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace tb::ui
{
namespace
{

std::vector<vm::vec3f> buildOutlineRing(
  const mdl::SculptFrame& frame,
  const mdl::SculptShape shape,
  const double radius,
  const double normalOffset)
{
  const auto pts2d = mdl::sculptShapeOutline2D(shape, 48u);
  std::vector<vm::vec3f> loop;
  loop.reserve(pts2d.size());
  for (const auto& p : pts2d)
  {
    const vm::vec3d worldPt =
      frame.center + frame.tangent * (p.x() * radius)
      + frame.bitangent * (p.y() * radius) + frame.normal * normalOffset;
    loop.emplace_back(worldPt);
  }
  return loop;
}

class SculptStrokeTracker : public GestureTracker
{
private:
  SculptPaintTool& m_tool;
  mdl::SculptFrame m_startFrame;
  mdl::SculptFrame m_strokeFrame;
  vm::vec3d m_lastAppliedCursor;
  vm::vec3d m_currentCursor;
  float m_lastMouseX = 0.0f;
  float m_lastMouseY = 0.0f;

public:
  SculptStrokeTracker(
    SculptPaintTool& tool,
    const mdl::SculptFrame& startFrame,
    const InputState& inputState)
    : m_tool{tool}
    , m_startFrame{startFrame}
    , m_strokeFrame{mdl::sculptStrokeFrame(startFrame, tool.operation())}
    , m_lastAppliedCursor{startFrame.center}
    , m_currentCursor{startFrame.center}
    , m_lastMouseX{inputState.mouseX()}
    , m_lastMouseY{inputState.mouseY()}
  {
    if (m_tool.beginStroke(startFrame))
    {
      m_tool.applyStrokeStep(startFrame.center);
    }
  }

  std::optional<vm::vec3d> activeDragPoint() const override { return m_currentCursor; }

  bool update(const InputState& inputState) override
  {
    if (!m_tool.dragging())
    {
      return false;
    }

    const float dx = inputState.mouseX() - m_lastMouseX;
    const float dy = inputState.mouseY() - m_lastMouseY;
    if (std::hypot(dx, dy) < 2.0f)
    {
      return true;
    }

    vm::vec3d cursorPos = m_lastAppliedCursor;
    if (const auto hitFrame = m_tool.pickSelectedBrushSurface(inputState.pickRay()))
    {
      cursorPos = hitFrame->center;
    }
    else
    {
      const vm::plane3d strokePlane{m_strokeFrame.center, m_strokeFrame.normal};
      if (const auto t = vm::intersect_ray_plane(inputState.pickRay(), strokePlane))
      {
        cursorPos = vm::point_at_distance(inputState.pickRay(), *t);
        if (m_tool.snapToGrid())
        {
          cursorPos = mdl::snapSculptFrameToGrid(
                        mdl::SculptFrame{
                          cursorPos,
                          m_strokeFrame.normal,
                          m_strokeFrame.tangent,
                          m_strokeFrame.bitangent},
                        m_tool.gridStep())
                        .center;
        }
      }
    }

    m_lastMouseX = inputState.mouseX();
    m_lastMouseY = inputState.mouseY();
    m_currentCursor = cursorPos;
    m_tool.setHoverFrame(mdl::SculptFrame{
      cursorPos, m_strokeFrame.normal, m_strokeFrame.tangent, m_strokeFrame.bitangent});

    const double stepSpacing = std::max(4.0, m_tool.size() * 0.12);
    if (vm::distance(cursorPos, m_lastAppliedCursor) >= stepSpacing)
    {
      m_lastAppliedCursor = cursorPos;
      m_tool.applyStrokeStep(cursorPos);
    }
    return true;
  }

  void end(const InputState&) override { m_tool.endStroke(); }

  void cancel() override { m_tool.cancelStroke(); }
};

} // namespace

SculptPaintToolController::SculptPaintToolController(SculptPaintTool& tool)
  : m_tool{tool}
{
}

SculptPaintToolController::~SculptPaintToolController() = default;

Tool& SculptPaintToolController::tool()
{
  return m_tool;
}

const Tool& SculptPaintToolController::tool() const
{
  return m_tool;
}

void SculptPaintToolController::mouseMove(const InputState& inputState)
{
  if (!m_tool.active() || m_tool.dragging())
  {
    return;
  }

  m_tool.setHoverFrame(m_tool.pickSelectedBrushSurface(inputState.pickRay()));
}

bool SculptPaintToolController::applyClickDab(const InputState& inputState)
{
  if (
    !m_tool.active() || !inputState.mouseButtonsPressed(MouseButtons::Left)
    || !inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return false;
  }

  auto startFrame = m_tool.pickSelectedBrushSurface(inputState.pickRay());
  if (!startFrame)
  {
    return false;
  }

  m_tool.setHoverFrame(startFrame);
  if (m_tool.beginStroke(*startFrame))
  {
    m_tool.applyStrokeStep(startFrame->center);
    m_tool.endStroke();
  }
  m_tool.setHoverFrame(m_tool.pickSelectedBrushSurface(inputState.pickRay()));
  return true;
}

bool SculptPaintToolController::mouseClick(const InputState& inputState)
{
  return applyClickDab(inputState);
}

bool SculptPaintToolController::mouseDoubleClick(const InputState& inputState)
{
  return applyClickDab(inputState);
}

std::unique_ptr<GestureTracker> SculptPaintToolController::acceptMouseDrag(
  const InputState& inputState)
{
  if (!m_tool.active())
  {
    return nullptr;
  }
  if (
    !inputState.mouseButtonsPressed(MouseButtons::Left)
    || !inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return nullptr;
  }

  auto startFrame = m_tool.pickSelectedBrushSurface(inputState.pickRay());
  if (!startFrame)
  {
    return nullptr;
  }

  m_tool.setHoverFrame(mdl::sculptStrokeFrame(*startFrame, m_tool.operation()));
  return std::make_unique<SculptStrokeTracker>(m_tool, *startFrame, inputState);
}

void SculptPaintToolController::setRenderOptions(
  const InputState&, render::RenderContext& renderContext) const
{
  if (m_tool.active())
  {
    renderContext.setHideOccludedSelection(true);
  }
}

void SculptPaintToolController::render(
  const InputState&,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  if (!m_tool.active())
  {
    return;
  }

  render::RenderService renderService{renderContext, renderBatch};
  renderService.setShowOccludedObjectsTransparent();
  renderService.setShowBackfaces();

  if (const auto& frame = m_tool.hoverFrame())
  {
    const double radius = m_tool.size();

    // Soft diffuse green area-of-effect fill and concentric fade outlines
    const auto innerRing = buildOutlineRing(*frame, m_tool.shape(), radius * 0.96, 1.5);
    const auto mainRing = buildOutlineRing(*frame, m_tool.shape(), radius, 1.5);
    const auto outerRing = buildOutlineRing(*frame, m_tool.shape(), radius * 1.06, 1.5);

    renderService.setForegroundColor(RgbaF{0.18f, 0.92f, 0.42f, 0.11f});
    renderService.renderFilledPolygon(mainRing);

    renderService.setLineWidth(4.5f);
    renderService.setForegroundColor(RgbaF{0.16f, 0.88f, 0.38f, 0.22f});
    renderService.renderPolygonOutline(outerRing);

    renderService.setLineWidth(2.0f);
    renderService.setForegroundColor(RgbaF{0.24f, 0.98f, 0.48f, 0.92f});
    renderService.renderPolygonOutline(mainRing);

    renderService.setLineWidth(1.5f);
    renderService.setForegroundColor(RgbaF{0.22f, 0.95f, 0.44f, 0.36f});
    renderService.renderPolygonOutline(innerRing);

    // Subtle hovered-normal direction tick at cursor center
    const double tickLen = std::clamp(radius * 0.25, 16.0, 96.0);
    renderService.setLineWidth(2.0f);
    renderService.setForegroundColor(RgbaF{0.30f, 1.0f, 0.55f, 0.90f});
    renderService.renderLine(
      vm::vec3f{frame->center},
      vm::vec3f{frame->center + frame->normal * tickLen});
  }

  const auto previewLines = m_tool.previewEdgeLines();
  if (!previewLines.empty())
  {
    renderService.setHideOccludedObjects();
    renderService.setLineWidth(1.5f);
    renderService.setForegroundColor(RgbaF{0.35f, 1.0f, 0.65f, 0.85f});
    renderService.renderLines(previewLines);
  }
}

bool SculptPaintToolController::cancel()
{
  if (m_tool.dragging())
  {
    m_tool.cancelStroke();
    return true;
  }
  return false;
}

} // namespace tb::ui
