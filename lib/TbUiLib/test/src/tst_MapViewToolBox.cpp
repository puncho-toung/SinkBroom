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

#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedLayout>
#include <QStackedWidget>
#include <QToolButton>
#include <QWidget>

#include "mdl/AasOverlay.h"
#include "mdl/ArchShapes.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/NodeHandleManager.h"
#include "mdl/NodeHandles.h"
#include "mdl/PickResult.h"
#include "render/AasOverlayRenderer.h"
#include "ui/Action.h"
#include "ui/ActionManager.h"
#include "ui/ActionMenu.h"
#include "ui/AssembleBrushTool.h"
#include "ui/AssemblePatchTool.h"
#include "ui/BrushToolPalette.h"
#include "ui/CatchConfig.h"
#include "ui/ClipTool.h" // IWYU pragma: keep
#include "ui/ControlPointTool.h"
#include "ui/CurveShapeTool.h"
#include "ui/CurveShapeToolPage.h"
#include "ui/DrawShapeTool.h"
#include "ui/DrawShapeToolExtensionManager.h"
#include "ui/DrawShapeToolParameters.h"
#include "ui/DropTracker.h"
#include "ui/EdgeTool.h"
#include "ui/EdgeToolController.h"
#include "ui/ExtrudeTool.h"
#include "ui/FaceTool.h"
#include "ui/GestureTracker.h"
#include "ui/HandleDragTracker.h"
#include "ui/InputState.h"
#include "ui/LightVolumeTool.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"
#include "ui/MapViewToolBox.h"
#include "ui/MarqueeSelectTool.h"
#include "ui/MoveObjectsTool.h"
#include "ui/RotateTool.h" // IWYU pragma: keep
#include "ui/RotateToolController.h"
#include "ui/RotateToolPage.h"
#include "ui/ScaleTool.h"
#include "ui/ShearTool.h"
#include "ui/SweepTool.h"
#include "ui/ToolChain.h"
#include "ui/ToolController.h"
#include "ui/ToolDescriptor.h"
#include "ui/VertexTool.h" // IWYU pragma: keep

#include "kd/overload.h"
#include "kd/result.h"

#include "vm/approx.h"
#include "vm/bbox.h"
#include "vm/plane.h"
#include "vm/ray.h"
#include "vm/scalar.h"
#include "vm/segment.h"
#include "vm/vec.h"
#include "vm/vec_io.h" // IWYU pragma: keep

#include <algorithm>
#include <filesystem>
#include <functional>
#include <memory>
#include <ranges>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

class NoTracker : public GestureTracker
{
public:
  bool update(const InputState&) override { return true; }
  void end(const InputState&) override {}
  void cancel() override {}
};

/**
 * A controller that takes every drag, so that the tool box drags.
 */
class DragController : public ToolController
{
private:
  Tool& m_tool;

public:
  explicit DragController(Tool& tool)
    : m_tool{tool}
  {
  }

  Tool& tool() override { return m_tool; }
  const Tool& tool() const override { return m_tool; }

  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState&) override
  {
    return std::make_unique<NoTracker>();
  }
};

} // namespace

TEST_CASE("MapViewToolBox")
{
  auto documentFixture = MapDocumentFixture{};
  auto& document = documentFixture.create(mdl::Doom3BFGFixtureConfig);

  auto toolPages = QWidget{};
  auto* toolPageLayout = new QStackedLayout{&toolPages};
  auto toolBox = MapViewToolBox{document, toolPageLayout};

  auto& lightVolumeTool = toolBox.lightVolumeTool();

  SECTION("lightVolumeTool")
  {
    SECTION("is inactive until the light editor panel activates it")
    {
      CHECK_FALSE(lightVolumeTool.active());
    }

    SECTION("its handles are active without it, and the modal tools suppress them")
    {
      // the handles work whenever the move tool does (D56)
      auto& handles = lightVolumeTool.handles();
      CHECK(handles.active());

      toolBox.toggleTool(lightVolumeTool);
      CHECK(handles.active());
      toolBox.toggleTool(lightVolumeTool);

      // the clip and sweep tools need selected brushes
      auto& map = document.map();
      auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
      auto* brushNode = new mdl::BrushNode{
        builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material")
        | kdl::value()};
      REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushNode}}}).empty());
      const auto selectBrush = [&]() {
        mdl::deselectAll(map);
        mdl::selectNodes(map, {brushNode});
      };
      const auto selectNothing = [&]() { mdl::deselectAll(map); };

      for (const auto& [modalTool, select] :
           std::vector<std::pair<Tool*, std::function<void()>>>{
             {&toolBox.rotateTool(), selectNothing},
             {&toolBox.scaleTool(), selectNothing},
             {&toolBox.shearTool(), selectNothing},
             {&toolBox.sweepTool(), selectBrush},
             {&toolBox.vertexTool(), selectNothing},
             {&toolBox.edgeTool(), selectNothing},
             {&toolBox.faceTool(), selectNothing},
             {&toolBox.controlPointTool(), selectNothing},
             {&toolBox.clipTool(), selectBrush},
             {&toolBox.assembleBrushTool(), selectNothing},
             {&toolBox.assemblePatchTool(), selectNothing},
             {&toolBox.curveShapeTool(), selectNothing}})
      {
        select();
        toolBox.toggleTool(*modalTool);
        REQUIRE(modalTool->active());
        CHECK_FALSE(handles.active());
        CHECK(handles.active() == toolBox.moveObjectsTool().active());

        toolBox.toggleTool(*modalTool);
        CHECK(handles.active());
      }
    }

    SECTION("is in both exclusive groups")
    {
      // the vertex tool is only in the second group
      toolBox.toggleTool(toolBox.vertexTool());
      REQUIRE(toolBox.vertexToolActive());

      toolBox.toggleTool(lightVolumeTool);
      CHECK(toolBox.lightVolumeToolActive());
      CHECK_FALSE(toolBox.vertexToolActive());

      // the rotate tool is only in the first group
      toolBox.toggleTool(toolBox.rotateTool());
      CHECK(toolBox.rotateToolActive());
      CHECK_FALSE(toolBox.lightVolumeToolActive());
    }

    SECTION("suppresses the extrude and default tools, not the move tool")
    {
      REQUIRE(toolBox.moveObjectsTool().active());
      REQUIRE(toolBox.extrudeTool().active());
      REQUIRE(toolBox.marqueeSelectTool().active());
      REQUIRE_FALSE(toolBox.drawShapeTool().active());

      toolBox.toggleTool(lightVolumeTool);
      CHECK(toolBox.moveObjectsTool().active());
      CHECK_FALSE(toolBox.extrudeTool().active());
      // MarqueeSelectTool stays active for Ctrl+empty-space additive marquee (policy-gated)
      CHECK(toolBox.marqueeSelectTool().active());
      CHECK_FALSE(toolBox.drawShapeTool().active());

      toolBox.toggleTool(lightVolumeTool);
      CHECK(toolBox.moveObjectsTool().active());
      CHECK(toolBox.extrudeTool().active());
      CHECK(toolBox.marqueeSelectTool().active());
      CHECK_FALSE(toolBox.drawShapeTool().active());

      toolBox.setDefaultToolMode(DefaultToolMode::DrawShape);
      REQUIRE(toolBox.drawShapeTool().active());
      toolBox.toggleTool(lightVolumeTool);
      CHECK_FALSE(toolBox.drawShapeTool().active());
      toolBox.toggleTool(lightVolumeTool);
      CHECK(toolBox.drawShapeTool().active());
    }

    SECTION("is deactivated by Esc")
    {
      toolBox.toggleTool(lightVolumeTool);
      REQUIRE(toolBox.deactivateCurrentTool());
      CHECK_FALSE(lightVolumeTool.active());
    }

    SECTION("a handle drag ends quietly when a modal tool suppresses the handles")
    {
      auto& map = document.map();
      auto* lightNode = new mdl::EntityNode{mdl::Entity{{
        {"classname", "light"},
        {"origin", "0 0 0"},
      }}};
      REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), {lightNode}}}).empty());
      mdl::selectNodes(map, {lightNode});
      const auto properties = lightNode->entity().properties();
      const auto undoName = *map.undoCommandName();

      // the handles work without the tool (D56)
      REQUIRE(lightVolumeTool.beginDrag(mdl::Hit{
        LightVolumeTool::FaceCenterHitType,
        0.0,
        vm::vec3d{0, 0, 0},
        BBoxSide{vm::vec3d{1, 0, 0}}}));
      REQUIRE(lightVolumeTool.update(vm::vec3d{32, 0, 0}));

      toolBox.toggleTool(toolBox.rotateTool());
      REQUIRE_FALSE(lightVolumeTool.handles().active());
      CHECK_FALSE(lightVolumeTool.isDragging());
      CHECK(lightNode->entity().properties() == properties);

      CHECK_FALSE(lightVolumeTool.update(vm::vec3d{32, 0, 0}));
      lightVolumeTool.endDrag();
      CHECK(lightNode->entity().properties() == properties);
      CHECK(*map.undoCommandName() == undoName);
    }

    SECTION("turns off when it leaves draw mode, once the drag has gone (D56)")
    {
      // Esc, or the end of a drawn volume
      toolBox.toggleTool(lightVolumeTool);
      lightVolumeTool.setMode(LightVolumeTool::Mode::Draw);
      lightVolumeTool.setMode(LightVolumeTool::Mode::Handles);
      CHECK(lightVolumeTool.active());

      QApplication::processEvents();
      CHECK_FALSE(lightVolumeTool.active());
      CHECK(toolBox.extrudeTool().active());
      CHECK(toolBox.marqueeSelectTool().active());

      // drawing again in the meantime keeps it on
      toolBox.toggleTool(lightVolumeTool);
      lightVolumeTool.setMode(LightVolumeTool::Mode::Draw);
      lightVolumeTool.setMode(LightVolumeTool::Mode::Handles);
      lightVolumeTool.setMode(LightVolumeTool::Mode::Draw);
      QApplication::processEvents();
      CHECK(lightVolumeTool.active());
    }

    SECTION("does not turn off under a drag that has not gone")
    {
      // a drag of another controller of the move tool, which the tool box tracks
      auto chain = ToolChain{};
      chain.append(std::make_unique<DragController>(toolBox.moveObjectsTool()));
      const auto inputState = InputState{0.0f, 0.0f};
      toolBox.startMouseDrag(chain, inputState);
      REQUIRE(toolBox.dragging());

      toolBox.toggleTool(lightVolumeTool);
      lightVolumeTool.setMode(LightVolumeTool::Mode::Draw);
      lightVolumeTool.setMode(LightVolumeTool::Mode::Handles);
      QApplication::processEvents();
      CHECK(lightVolumeTool.active());

      toolBox.endMouseDrag(inputState);
    }

    SECTION("is deactivated when a map is loaded")
    {
      toolBox.toggleTool(lightVolumeTool);
      lightVolumeTool.setMode(LightVolumeTool::Mode::Draw);
      document.documentWasLoadedNotifier();
      CHECK_FALSE(lightVolumeTool.active());
      CHECK(lightVolumeTool.mode() == LightVolumeTool::Mode::Handles);
    }
  }

  SECTION("nudgeLightVolumeElement")
  {
    // MapViewBase::moveObjects offers each step of the keys that move objects here first
    // and moves the selection only if this returns false (D68)
    auto& map = document.map();
    CHECK_FALSE(toolBox.nudgeLightVolumeElement({16, 0, 0}));

    auto* lightNode = new mdl::EntityNode{mdl::Entity{{
      {"classname", "light"},
      {"origin", "0 0 0"},
      {"light_target", "0 0 -256"},
      {"light_right", "-128 0 0"},
      {"light_up", "0 -128 0"},
    }}};
    REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), {lightNode}}}).empty());
    mdl::selectNodes(map, {lightNode});

    // no clicked element: the keys move the light
    CHECK_FALSE(toolBox.nudgeLightVolumeElement({16, 0, 0}));

    // the clicked base takes the step and shears the far cap
    auto pickResult = mdl::PickResult{};
    lightVolumeTool.pickSurfaces(vm::ray3d{{0, 0, -1000}, {0, 0, 1}}, pickResult);
    const auto& baseHit =
      pickResult.first(mdl::HitFilters::type(LightVolumeTool::SurfaceHitType));
    REQUIRE(baseHit.isMatch());
    REQUIRE(baseHit.target<LightSurfaceHit>().element == mdl::LightElement::Base);
    lightVolumeTool.setClickedSurface(baseHit);

    CHECK(toolBox.nudgeLightVolumeElement({16, 0, 0}));
    CHECK(*lightNode->entity().property("light_target") == "15.52 0 -256.01");
    CHECK(*lightNode->entity().property("origin") == "0 0 0");

    // a modal tool suppresses the handles, and the keys move the light again
    toolBox.toggleTool(toolBox.rotateTool());
    REQUIRE(toolBox.rotateToolActive());
    CHECK_FALSE(toolBox.nudgeLightVolumeElement({16, 0, 0}));
    toolBox.toggleTool(toolBox.rotateTool());
    CHECK(toolBox.nudgeLightVolumeElement({16, 0, 0}));
  }

  SECTION("lightVolumeToolActive")
  {
    CHECK_FALSE(toolBox.lightVolumeToolActive());
    toolBox.toggleTool(lightVolumeTool);
    CHECK(toolBox.lightVolumeToolActive());
  }

  SECTION("anyModalToolActive")
  {
    // Delete, Cut, Group, Flip and Edit > Move keep working (D31)
    toolBox.toggleTool(lightVolumeTool);
    REQUIRE(toolBox.lightVolumeToolActive());
    CHECK_FALSE(toolBox.anyModalToolActive());
  }

  SECTION("updateToolPage")
  {
    // the resting default tool's page (Select at start) is shown when no modal tool is active
    const auto* selectPage = toolPageLayout->currentWidget();
    REQUIRE(selectPage != nullptr);
    REQUIRE(toolBox.defaultToolMode() == DefaultToolMode::Select);

    toolBox.toggleTool(lightVolumeTool);
    CHECK(toolPageLayout->currentIndex() == 0);
    CHECK(toolPageLayout->currentWidget() != selectPage);

    toolBox.toggleTool(lightVolumeTool);
    CHECK(toolPageLayout->currentWidget() == selectPage);

    toolBox.toggleDefaultToolMode();
    const auto* drawShapePage = toolPageLayout->currentWidget();
    CHECK(drawShapePage != selectPage);

    toolBox.toggleTool(lightVolumeTool);
    CHECK(toolPageLayout->currentWidget() != drawShapePage);

    toolBox.toggleTool(lightVolumeTool);
    CHECK(toolPageLayout->currentWidget() == drawShapePage);

    toolBox.toggleAssemblePatchTool();
    CHECK(toolBox.assemblePatchToolActive());
    CHECK(toolPageLayout->currentWidget() != drawShapePage);

    toolBox.toggleAssemblePatchTool();
    CHECK(toolPageLayout->currentWidget() == drawShapePage);
  }

  SECTION("defaultToolMode")
  {
    CHECK(toolBox.defaultToolMode() == DefaultToolMode::Select);
    CHECK(toolBox.marqueeSelectTool().active());
    CHECK_FALSE(toolBox.drawShapeTool().active());

    toolBox.toggleDefaultToolMode();
    CHECK(toolBox.defaultToolMode() == DefaultToolMode::DrawShape);
    CHECK(toolBox.marqueeSelectTool().active());
    CHECK(toolBox.drawShapeTool().active());

    toolBox.toggleTool(toolBox.rotateTool());
    CHECK(toolBox.rotateToolActive());
    CHECK(toolBox.marqueeSelectTool().active());
    CHECK_FALSE(toolBox.drawShapeTool().active());
    CHECK(toolBox.hasActiveModalTool());

    REQUIRE(toolBox.deactivateCurrentTool());
    CHECK_FALSE(toolBox.hasActiveModalTool());
    CHECK(toolBox.defaultToolMode() == DefaultToolMode::DrawShape);
    CHECK(toolBox.marqueeSelectTool().active());
    CHECK(toolBox.drawShapeTool().active());

    // AssembleBrushTool keeps Cuboid available inside Brush Tools
    toolBox.toggleAssembleBrushTool();
    REQUIRE(toolBox.assembleBrushToolActive());
    toolBox.assembleBrushTool().setShapeKind(DrawShapeToolExtensionKind::Cuboid);
    CHECK(toolBox.assembleBrushTool().shapeKind() == DrawShapeToolExtensionKind::Cuboid);
    REQUIRE(toolBox.deactivateCurrentTool());
    CHECK(toolBox.drawShapeTool().active());

    // Simulate document load: resets back to Select default mode
    document.documentWasLoadedNotifier();
    CHECK(toolBox.defaultToolMode() == DefaultToolMode::Select);
    CHECK(toolBox.marqueeSelectTool().active());
    CHECK_FALSE(toolBox.drawShapeTool().active());
  }

  SECTION("assemblePatchTool exclusivity, editor context, and tool undo routing")
  {
    auto& map = document.map();
    toolBox.toggleAssemblePatchTool();
    REQUIRE(toolBox.assemblePatchToolActive());
    CHECK(toolBox.marqueeSelectTool().active());
    CHECK(map.editorContext().blockSelection());

    toolBox.assemblePatchTool().setShapeKind(PatchShapeKind::QuadSphere);
    CHECK_FALSE(map.editorContext().blockSelection());

    toolBox.assemblePatchTool().setShapeKind(PatchShapeKind::Freeform);
    CHECK(map.editorContext().blockSelection());

    toolBox.assemblePatchTool().commitPolyhedronChange(
      mdl::Polyhedron3{}, mdl::Polyhedron3{std::vector<vm::vec3d>{{0, 0, 0}}}, "Add Patch Vertex");
    CHECK(toolBox.canUndoTool());
    REQUIRE(toolBox.undoTool());
    CHECK(toolBox.assemblePatchTool().polyhedron().empty());
    REQUIRE(toolBox.redoTool());
    CHECK(toolBox.assemblePatchTool().polyhedron().vertexCount() == 1u);

    toolBox.toggleAssembleBrushTool();
    CHECK_FALSE(toolBox.assemblePatchToolActive());
    CHECK(toolBox.assembleBrushToolActive());
  }

  SECTION("curveShapeTool exclusivity, editor context, tool page, and tool undo routing")
  {
    auto& map = document.map();
    const auto* selectPage = toolPageLayout->currentWidget();
    REQUIRE(selectPage != nullptr);

    toolBox.toggleCurveShapeTool();
    REQUIRE(toolBox.curveShapeToolActive());
    CHECK(toolBox.marqueeSelectTool().active());
    CHECK_FALSE(toolBox.moveObjectsTool().active());
    CHECK_FALSE(toolBox.extrudeTool().active());
    CHECK(map.editorContext().blockSelection());

    // Duplicate CurveShapeToolPage was removed from MapViewBar (A8): shows empty page at index 0
    CHECK(toolPageLayout->currentIndex() == 0);
    CHECK(toolPageLayout->currentWidget() != selectPage);

    // Local undo/redo routing through MapViewToolBox
    const auto xyPlane = vm::horizontal_plane(vm::vec3d{0.0, 0.0, 0.0});
    REQUIRE(toolBox.curveShapeTool().addPoint({0.0, 0.0, 0.0}, xyPlane));
    CHECK(toolBox.canUndoTool());
    REQUIRE(toolBox.toolUndoCommandName() != nullptr);
    REQUIRE(toolBox.undoTool());
    CHECK(toolBox.curveShapeTool().points().empty());
    CHECK(toolBox.canRedoTool());
    REQUIRE(toolBox.redoTool());
    CHECK(toolBox.curveShapeTool().points().size() == 1u);

    // Exclusive with both group 1 (rotate) and group 2 (vertex)
    toolBox.toggleTool(toolBox.vertexTool());
    CHECK(toolBox.vertexToolActive());
    CHECK_FALSE(toolBox.curveShapeToolActive());
    CHECK_FALSE(map.editorContext().blockSelection());

    toolBox.toggleCurveShapeTool();
    CHECK(toolBox.curveShapeToolActive());
    CHECK_FALSE(toolBox.vertexToolActive());

    toolBox.toggleTool(toolBox.rotateTool());
    CHECK(toolBox.rotateToolActive());
    CHECK_FALSE(toolBox.curveShapeToolActive());
  }

  SECTION("rotateTool coexists with vertex, edge, and face tools")
  {
    auto& map = document.map();
    auto builder = mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brushNode = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "material")
      | kdl::value()};
    REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), {brushNode}}}).empty());
    mdl::selectNodes(map, {brushNode});

    auto chain = ToolChain{};
    chain.append(std::make_unique<RotateToolController3D>(toolBox.rotateTool()));
    chain.append(std::make_unique<EdgeToolController>(toolBox.edgeTool()));

    SECTION("EdgeTool then RotateTool: coexistence and Esc order")
    {
      toolBox.toggleEdgeTool();
      REQUIRE(toolBox.edgeToolActive());

      const auto edge = mdl::EdgeHandle{vm::segment3d{{0, 0, 64}, {64, 0, 64}}};
      map.nodeHandles().selectHandle<mdl::EdgeHandle>(edge);
      toolBox.edgeTool().notifyToolHandleSelectionChanged();

      toolBox.toggleRotateTool();
      CHECK(toolBox.edgeToolActive());
      CHECK(toolBox.rotateToolActive());
      CHECK(map.nodeHandles().isHandleSelected<mdl::EdgeHandle>(edge));
      CHECK(toolBox.rotateTool().componentMode() == RotateTool::ComponentMode::Edge);
      CHECK(toolBox.rotateTool().hasVisibleHandle());
      CHECK(toolBox.rotateToolCenter() == vm::approx{vm::vec3d{32, 0, 64}});

      // First Esc closes only RotateTool; EdgeTool and its edge selection remain intact
      CHECK(toolBox.cancel(chain));
      CHECK_FALSE(toolBox.rotateToolActive());
      CHECK(toolBox.edgeToolActive());
      CHECK(map.nodeHandles().isHandleSelected<mdl::EdgeHandle>(edge));

      // Second Esc deselects handles; EdgeTool stays active
      CHECK(toolBox.cancel(chain));
      CHECK(toolBox.edgeToolActive());
      CHECK_FALSE(map.nodeHandles().anyHandleSelected<mdl::EdgeHandle>());

      // Third Esc closes EdgeTool
      CHECK(toolBox.cancel(chain));
      CHECK_FALSE(toolBox.edgeToolActive());
    }

    SECTION("RotateTool then EdgeTool: first Esc and deactivateCurrentTool close RotateTool")
    {
      toolBox.toggleRotateTool();
      REQUIRE(toolBox.rotateToolActive());

      toolBox.toggleEdgeTool();
      CHECK(toolBox.rotateToolActive());
      CHECK(toolBox.edgeToolActive());
      CHECK(toolBox.rotateTool().componentMode() == RotateTool::ComponentMode::Edge);
      CHECK_FALSE(toolBox.rotateTool().hasVisibleHandle());

      const auto edge = mdl::EdgeHandle{vm::segment3d{{0, 0, 64}, {64, 0, 64}}};
      map.nodeHandles().selectHandle<mdl::EdgeHandle>(edge);
      toolBox.edgeTool().notifyToolHandleSelectionChanged();
      CHECK(toolBox.rotateTool().hasVisibleHandle());

      // First Esc closes RotateTool even though RotateTool was activated before EdgeTool
      CHECK(toolBox.cancel(chain));
      CHECK_FALSE(toolBox.rotateToolActive());
      CHECK(toolBox.edgeToolActive());
      CHECK(map.nodeHandles().isHandleSelected<mdl::EdgeHandle>(edge));

      // Re-open RotateTool, then verify deactivateCurrentTool() also closes RotateTool first
      toolBox.toggleRotateTool();
      REQUIRE(toolBox.rotateToolActive());
      CHECK(toolBox.deactivateCurrentTool());
      CHECK_FALSE(toolBox.rotateToolActive());
      CHECK(toolBox.edgeToolActive());
      CHECK(map.nodeHandles().isHandleSelected<mdl::EdgeHandle>(edge));
    }

    SECTION("FaceTool and VertexTool coexist with RotateTool")
    {
      toolBox.toggleFaceTool();
      toolBox.toggleRotateTool();
      CHECK(toolBox.faceToolActive());
      CHECK(toolBox.rotateToolActive());
      CHECK(toolBox.rotateTool().componentMode() == RotateTool::ComponentMode::Face);

      // Switching from FaceTool to VertexTool keeps RotateTool active
      toolBox.toggleVertexTool();
      CHECK_FALSE(toolBox.faceToolActive());
      CHECK(toolBox.vertexToolActive());
      CHECK(toolBox.rotateToolActive());
      CHECK(toolBox.rotateTool().componentMode() == RotateTool::ComponentMode::Vertex);
    }

    SECTION("scaleTool, shearTool, and sweepTool remain exclusive with edgeTool and faceTool")
    {
      toolBox.toggleEdgeTool();
      REQUIRE(toolBox.edgeToolActive());

      toolBox.toggleScaleTool();
      CHECK(toolBox.scaleToolActive());
      CHECK_FALSE(toolBox.edgeToolActive());

      toolBox.toggleFaceTool();
      CHECK(toolBox.faceToolActive());
      CHECK_FALSE(toolBox.scaleToolActive());

      toolBox.toggleShearTool();
      CHECK(toolBox.shearToolActive());
      CHECK_FALSE(toolBox.faceToolActive());

      toolBox.toggleEdgeTool();
      CHECK(toolBox.edgeToolActive());
      CHECK_FALSE(toolBox.shearToolActive());

      toolBox.toggleSweepTool();
      CHECK(toolBox.sweepToolActive());
      CHECK_FALSE(toolBox.edgeToolActive());

      // sweepTool is also exclusive with vertexTool
      toolBox.toggleVertexTool();
      CHECK(toolBox.vertexToolActive());
      CHECK_FALSE(toolBox.sweepToolActive());

      toolBox.toggleSweepTool();
      CHECK(toolBox.sweepToolActive());
      CHECK_FALSE(toolBox.vertexToolActive());
      toolBox.toggleSweepTool();
      CHECK_FALSE(toolBox.sweepToolActive());

      // Sweep can arm even with only faces selected (standardized A1 arming)
      mdl::deselectAll(map);
      mdl::selectBrushFaces(map, {mdl::BrushFaceHandle{brushNode, 0}});
      CHECK(toolBox.canToggleSweepTool());
    }

    SECTION("manual hinge pivot survives component commands and tracks direct vertex drag")
    {
      toolBox.toggleVertexTool();
      toolBox.toggleRotateTool();
      REQUIRE(toolBox.vertexToolActive());
      REQUIRE(toolBox.rotateToolActive());

      const auto corner = mdl::VertexHandle{vm::vec3d{64, 64, 64}};
      const auto hit =
        mdl::Hit{mdl::VertexHandle::HandleHitType, 0.0, corner.position, corner};
      REQUIRE(toolBox.vertexTool().select({hit}, false));
      CHECK(toolBox.rotateToolCenter() == vm::approx{vm::vec3d{64, 64, 64}});

      // Direct VertexTool drag on an already-selected handle moves the default pivot
      REQUIRE(toolBox.vertexTool().startMove({hit}));
      CHECK(
        toolBox.vertexTool().move(vm::vec3d{16, 0, 0}) == VertexTool::MoveResult::Continue);
      toolBox.vertexTool().endMove();
      CHECK(toolBox.rotateToolCenter() == vm::approx{vm::vec3d{80, 64, 64}});

      // Set a manual hinge pivot; arrow nudge, fixed rotation, ring drag and their undos
      // must keep it intact
      toolBox.rotateTool().setRotationCenter(vm::vec3d{0, 0, 0});

      toolBox.vertexTool().moveSelection(vm::vec3d{0, 0, -8});
      CHECK(toolBox.rotateToolCenter() == vm::approx{vm::vec3d{0, 0, 0}});

      toolBox.rotateTool().applyFixedRotation(
        vm::vec3d{0, 0, 0}, vm::vec3d{0, 0, 1}, vm::to_radians(15.0));
      CHECK(toolBox.rotateToolCenter() == vm::approx{vm::vec3d{0, 0, 0}});
      map.undoCommand();
      CHECK(toolBox.rotateToolCenter() == vm::approx{vm::vec3d{0, 0, 0}});

      toolBox.rotateTool().beginRotation();
      CHECK(toolBox.rotateTool().applyRotation(
        vm::vec3d{0, 0, 0}, vm::vec3d{0, 0, 1}, vm::to_radians(15.0)));
      toolBox.rotateTool().commitRotation();
      CHECK(toolBox.rotateToolCenter() == vm::approx{vm::vec3d{0, 0, 0}});
      map.undoCommand();
      CHECK(toolBox.rotateToolCenter() == vm::approx{vm::vec3d{0, 0, 0}});

      // Translate drag followed by undo still resets the shifted manual pivot
      toolBox.rotateTool().beginTranslate();
      CHECK(
        toolBox.rotateTool().applyTranslate(vm::vec3d{16, 0, 0}) == DragStatus::Continue);
      toolBox.rotateTool().commitTranslate();
      CHECK(toolBox.rotateToolCenter() == vm::approx{vm::vec3d{16, 0, 0}});
      map.undoCommand();
      CHECK(toolBox.rotateToolCenter() == vm::approx{vm::vec3d{80, 64, 56}});
    }

    SECTION("RotateToolPage disables center controls and clears center text without a target")
    {
      toolBox.toggleRotateTool();
      REQUIRE(toolBox.rotateToolActive());

      auto* rotatePage = qobject_cast<RotateToolPage*>(toolPageLayout->currentWidget());
      REQUIRE(rotatePage != nullptr);

      QComboBox* centerCombo = nullptr;
      for (auto* combo : rotatePage->findChildren<QComboBox*>())
      {
        if (combo->isEditable())
        {
          centerCombo = combo;
          break;
        }
      }
      QPushButton* resetButton = nullptr;
      QPushButton* applyButton = nullptr;
      for (auto* button : rotatePage->findChildren<QPushButton*>())
      {
        if (button->text() == "Reset")
        {
          resetButton = button;
        }
        else if (button->text() == "Apply")
        {
          applyButton = button;
        }
      }
      REQUIRE(centerCombo != nullptr);
      REQUIRE(resetButton != nullptr);
      REQUIRE(applyButton != nullptr);

      (void)toolBox.rotateTool().handle();
      CHECK(centerCombo->isEnabled());
      CHECK(resetButton->isEnabled());
      CHECK(applyButton->isEnabled());
      CHECK_FALSE(centerCombo->currentText().isEmpty());

      mdl::deselectAll(map);
      CHECK_FALSE(centerCombo->isEnabled());
      CHECK_FALSE(resetButton->isEnabled());
      CHECK_FALSE(applyButton->isEnabled());
      CHECK(centerCombo->currentText().isEmpty());
    }

    SECTION("Shift-clicked brush face enables RotateTool and RotateToolPage labels match component pivot modes")
    {
      const auto hasLabelText = [](QWidget* page, const QString& text) {
        for (auto* lbl : page->findChildren<QLabel*>())
        {
          if (lbl->text() == text)
          {
            return true;
          }
        }
        return false;
      };

      toolBox.toggleRotateTool();
      REQUIRE(toolBox.rotateToolActive());
      auto* rotatePage = qobject_cast<RotateToolPage*>(toolPageLayout->currentWidget());
      REQUIRE(rotatePage != nullptr);
      CHECK(hasLabelText(rotatePage, "Rotate objects"));

      toolBox.toggleVertexTool();
      CHECK(hasLabelText(rotatePage, "Rotate around vertex"));

      toolBox.toggleEdgeTool();
      CHECK(hasLabelText(rotatePage, "Rotate around edge"));

      toolBox.toggleFaceTool();
      CHECK(hasLabelText(rotatePage, "Rotate around face"));

      toolBox.deactivateAllTools();
      mdl::deselectAll(map);
      const auto topIndex = brushNode->brush().findFace(vm::vec3d{0, 0, 1});
      REQUIRE(topIndex.has_value());
      mdl::selectBrushFaces(map, {mdl::BrushFaceHandle{brushNode, *topIndex}});

      CHECK(toolBox.canToggleRotateTool());
      toolBox.toggleRotateTool();
      REQUIRE(toolBox.rotateToolActive());
      rotatePage = qobject_cast<RotateToolPage*>(toolPageLayout->currentWidget());
      REQUIRE(rotatePage != nullptr);
      CHECK(hasLabelText(rotatePage, "Rotate around face"));
      CHECK(toolBox.rotateToolCenter() == vm::approx{vm::vec3d{32, 32, 64}});
    }
  }

  SECTION("BrushToolPalette arch preset row 0, Curve integration, and B toggle parity")
  {
    BrushToolPalette palette{document, toolBox};

    // Arch Preset dropdown sits at row 0 (absolute top) of Arch Parameters form
    palette.shapeButton(DrawShapeToolExtensionKind::Arch)->click();
    REQUIRE(toolBox.assembleBrushToolActive());
    CHECK(palette.currentPageIndex() == 5);

    auto* paramStack = palette.findChild<QStackedWidget*>();
    REQUIRE(paramStack != nullptr);
    auto* archPage = paramStack->widget(5);
    REQUIRE(archPage != nullptr);
    auto* archForm = archPage->findChild<QFormLayout*>();
    REQUIRE(archForm != nullptr);
    auto* presetCombo = palette.findChild<QComboBox*>("archPresetComboBox");
    REQUIRE(presetCombo != nullptr);

    auto* row0Field = archForm->itemAt(0, QFormLayout::FieldRole);
    auto* row0Label = archForm->itemAt(0, QFormLayout::LabelRole);
    REQUIRE(row0Field != nullptr);
    REQUIRE(row0Label != nullptr);
    CHECK(row0Field->widget() == presetCombo);
    auto* row0LabelWidget = qobject_cast<QLabel*>(row0Label->widget());
    REQUIRE(row0LabelWidget != nullptr);
    CHECK(row0LabelWidget->text() == "Preset");

    // Verify dynamic arch presets using surviving presets
    const auto presets = mdl::allArchPresets();
    CHECK(presetCombo->count() == int(presets.size()));
    const auto findPresetIndex = [&](const mdl::ArchPreset p) {
      return int(std::ranges::find(presets, p) - presets.begin());
    };
    presetCombo->setCurrentIndex(findPresetIndex(mdl::ArchPreset::RoundSegmental));
    CHECK(
      toolBox.assembleBrushTool().extensionManager().parameters().archProfile().preset
      == mdl::ArchPreset::RoundSegmental);
    presetCombo->setCurrentIndex(findPresetIndex(mdl::ArchPreset::GothicOgee));
    CHECK(
      toolBox.assembleBrushTool().extensionManager().parameters().archProfile().preset
      == mdl::ArchPreset::GothicOgee);

    // Clicking Curve button activates CurveShapeTool, shows Page 9, and hides Apply button
    auto* curveBtn = palette.curveButton();
    REQUIRE(curveBtn != nullptr);
    CHECK(curveBtn->isEnabled());
    curveBtn->click();

    CHECK(toolBox.curveShapeToolActive());
    CHECK_FALSE(toolBox.assembleBrushToolActive());
    CHECK(curveBtn->isChecked());
    CHECK(palette.currentPageIndex() == 9);
    CHECK(palette.applyButton()->isHidden());
    CHECK_FALSE(palette.applyButton()->isEnabled());

    auto* widthSpin = palette.findChild<QDoubleSpinBox*>("curveWidthSpin");
    auto* cornerCombo = palette.findChild<QComboBox*>("curveCornerStyleCombo");
    auto* facesSpin = palette.findChild<QSpinBox*>("curveFacesPer90Spin");
    auto* extrudeCombo = palette.findChild<QComboBox*>("curveExtrudeOrientationCombo");
    auto* clearBtn = palette.findChild<QPushButton*>("curveClearButton");
    REQUIRE(widthSpin != nullptr);
    REQUIRE(cornerCombo != nullptr);
    REQUIRE(facesSpin != nullptr);
    REQUIRE(extrudeCombo != nullptr);
    REQUIRE(clearBtn != nullptr);

    // Bidirectional sync: palette -> CurveShapeTool -> palette & CurveShapeToolPage
    widthSpin->setValue(64.0);
    CHECK(toolBox.curveShapeTool().parameters().width == 64.0);

    cornerCombo->setCurrentIndex(
      cornerCombo->findData(static_cast<int>(CurveCornerStyle::Square)));
    CHECK(toolBox.curveShapeTool().parameters().cornerStyle == CurveCornerStyle::Square);
    CHECK_FALSE(facesSpin->isEnabled());

    cornerCombo->setCurrentIndex(
      cornerCombo->findData(static_cast<int>(CurveCornerStyle::Rounded)));
    CHECK(toolBox.curveShapeTool().parameters().cornerStyle == CurveCornerStyle::Rounded);
    CHECK(facesSpin->isEnabled());
    facesSpin->setValue(6);
    CHECK(toolBox.curveShapeTool().parameters().facesPer90 == 6u);

    extrudeCombo->setCurrentIndex(
      extrudeCombo->findData(static_cast<int>(CurveExtrudeOrientation::X)));
    CHECK(
      toolBox.curveShapeTool().parameters().extrudeOrientation
      == CurveExtrudeOrientation::X);

    // Duplicate CurveShapeToolPage was removed from MapViewBar (A8) — controls live exclusively in BrushToolPalette
    CHECK(qobject_cast<CurveShapeToolPage*>(toolPageLayout->currentWidget()) == nullptr);

    toolBox.curveShapeTool().cycleExtrudeOrientation(1);
    CHECK(
      static_cast<CurveExtrudeOrientation>(extrudeCombo->currentData().toInt())
      == CurveExtrudeOrientation::Y);

    // Clear button clears placed points
    const auto xyPlane = vm::horizontal_plane(vm::vec3d{0.0, 0.0, 0.0});
    REQUIRE(toolBox.curveShapeTool().addPoint({0.0, 0.0, 0.0}, xyPlane));
    REQUIRE_FALSE(toolBox.curveShapeTool().points().empty());
    clearBtn->click();
    CHECK(toolBox.curveShapeTool().points().empty());

    // Switching from Curve to another brush shape reactivates AssembleBrushTool
    palette.shapeButton(DrawShapeToolExtensionKind::Cylinder)->click();
    CHECK(toolBox.assembleBrushToolActive());
    CHECK_FALSE(toolBox.curveShapeToolActive());
    CHECK(toolBox.assembleBrushTool().shapeKind() == DrawShapeToolExtensionKind::Cylinder);
    CHECK(palette.currentPageIndex() == 3);
    CHECK_FALSE(palette.applyButton()->isHidden());

    // Pressing B (toggleAssembleBrushTool) while CurveShapeTool is active deactivates it
    curveBtn->click();
    REQUIRE(toolBox.curveShapeToolActive());
    toolBox.toggleAssembleBrushTool();
    CHECK_FALSE(toolBox.curveShapeToolActive());
    CHECK_FALSE(toolBox.assembleBrushToolActive());

    // Standalone Curve Shape Tool is removed from the top toolbar, retained in main menu
    ActionManager actionManager;
    std::vector<std::filesystem::path> toolbarPaths;
    actionManager.visitToolBar(kdl::overload(
      [](const MenuSeparator&) {},
      [&](const MenuAction& item) {
        toolbarPaths.push_back(item.action.preference().path);
      },
      [](const auto&, const Menu&) {}));
    CHECK(
      std::ranges::find(
        toolbarPaths, std::filesystem::path{"Menu/Edit/Tools/Curve Shape Tool"})
      == toolbarPaths.end());
    CHECK(actionManager.actionsMap().contains("Menu/Edit/Tools/Curve Shape Tool"));
  }

  SECTION("Mutual exclusion leaves zero hung armings across stacked combos and AAS pick modes")
  {
    auto& map = document.map();
    const auto builder =
      mdl::BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
    auto* brush = new mdl::BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
    mdl::addNodes(map, {{&mdl::parentForNodes(map), {brush}}});
    mdl::selectNodes(map, {brush});

    // Stacked (Rotate, Vertex) -> switching to unrelated tool clears entire stack
    toolBox.toggleVertexTool();
    toolBox.toggleRotateTool();
    REQUIRE(toolBox.vertexToolActive());
    REQUIRE(toolBox.rotateToolActive());

    toolBox.toggleBevelTool();
    CHECK(toolBox.bevelToolActive());
    CHECK_FALSE(toolBox.vertexToolActive());
    CHECK_FALSE(toolBox.rotateToolActive());

    // Stacked (Scale, Vertex) -> switching to ClipTool clears entire stack
    toolBox.toggleVertexTool();
    toolBox.toggleScaleTool();
    REQUIRE(toolBox.vertexToolActive());
    REQUIRE(toolBox.scaleToolActive());

    toolBox.toggleClipTool();
    CHECK(toolBox.clipToolActive());
    CHECK_FALSE(toolBox.vertexToolActive());
    CHECK_FALSE(toolBox.scaleToolActive());

    // Without an AAS overlay, enabling AAS pick mode must not leave a hung modal tool
    document.setAasEdgePickMode(true);
    CHECK_FALSE(toolBox.aasEdgePickToolActive());
    CHECK_FALSE(document.aasEdgePickMode());

    // AAS pick mode folded into ToolBox: mutually exclusive with modal tools and cleared by Esc
    document.setAasOverlayRenderer(
      std::make_unique<render::AasOverlayRenderer>(std::make_shared<mdl::AasOverlay>()));
    document.setAasEdgePickMode(true);
    CHECK(toolBox.aasEdgePickToolActive());
    CHECK_FALSE(toolBox.clipToolActive());

    document.setAasAreaPickMode(true);
    CHECK(toolBox.aasAreaPickToolActive());
    CHECK_FALSE(toolBox.aasEdgePickToolActive());
    CHECK_FALSE(document.aasEdgePickMode());

    toolBox.toggleAssembleBrushTool();
    CHECK(toolBox.assembleBrushToolActive());
    CHECK_FALSE(toolBox.aasAreaPickToolActive());
    CHECK_FALSE(document.aasAreaPickMode());

    document.setAasEdgePickMode(true);
    REQUIRE(toolBox.aasEdgePickToolActive());
    int aasDeactivateCount = 0;
    auto countConn = NotifierConnection{};
    countConn += toolBox.toolDeactivatedNotifier.connect(
      [&](Tool& t) {
        if (&t != &toolBox.extrudeTool() && &t != &toolBox.moveObjectsTool())
        {
          ++aasDeactivateCount;
        }
      });
    REQUIRE(toolBox.deactivateCurrentTool());
    CHECK(aasDeactivateCount == 1);
    CHECK_FALSE(toolBox.aasEdgePickToolActive());
    CHECK_FALSE(document.aasEdgePickMode());
    CHECK_FALSE(toolBox.hasActiveModalTool());
    document.setAasOverlayRenderer(nullptr);

    // ToolDescriptor "light_volume_tool" arm activates LightVolumeTool in ToolBox
    const auto* lightDesc = findToolDescriptor("light_volume_tool");
    REQUIRE(lightDesc != nullptr);
    REQUIRE(lightDesc->canActivate(toolBox));
    lightDesc->arm(toolBox);
    CHECK(toolBox.lightVolumeToolActive());
    CHECK(toolBox.lightVolumeTool().mode() == LightVolumeTool::Mode::Draw);
    lightDesc->toggle(toolBox);
    CHECK_FALSE(toolBox.lightVolumeToolActive());
  }

  SECTION("active3DCursorOverride tracks drag, drop, and pending shape volumes")
  {
    class PointDragTracker : public GestureTracker
    {
    private:
      vm::vec3d m_point;

    public:
      explicit PointDragTracker(const vm::vec3d& point)
        : m_point{point}
      {
      }

      bool update(const InputState&) override { return true; }
      void end(const InputState&) override {}
      void cancel() override {}
      std::optional<vm::vec3d> activeDragPoint() const override { return m_point; }
    };

    class PointDropTracker : public DropTracker
    {
    private:
      vm::vec3d m_point;

    public:
      explicit PointDropTracker(const vm::vec3d& point)
        : m_point{point}
      {
      }

      bool move(const InputState&) override { return true; }
      bool drop(const InputState&) override { return true; }
      void leave(const InputState&) override {}
      std::optional<vm::vec3d> activeDropPoint() const override { return m_point; }
    };

    class PointDragDropController : public ToolController
    {
    private:
      Tool& m_tool;
      vm::vec3d m_dragPt;
      vm::vec3d m_dropPt;

    public:
      PointDragDropController(
        Tool& tool, const vm::vec3d& dragPt, const vm::vec3d& dropPt)
        : m_tool{tool}
        , m_dragPt{dragPt}
        , m_dropPt{dropPt}
      {
      }

      Tool& tool() override { return m_tool; }
      const Tool& tool() const override { return m_tool; }

      std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState&) override
      {
        return std::make_unique<PointDragTracker>(m_dragPt);
      }

      bool shouldAcceptDrop(const InputState&, const std::string&) const override
      {
        return true;
      }

      std::unique_ptr<DropTracker> acceptDrop(
        const InputState&, const std::string&) override
      {
        return std::make_unique<PointDropTracker>(m_dropPt);
      }
    };

    CHECK_FALSE(toolBox.active3DCursorOverride().has_value());

    // 1. Pending ShapeVolumeDraft on DrawShapeTool reports its extruded topCorner
    auto draft = ShapeVolumeDraft{};
    draft.baseBounds = vm::bbox3d{{0, 0, 0}, {64, 64, 0}};
    draft.currentBounds = vm::bbox3d{{0, 0, 0}, {64, 64, 48}};
    draft.extrusionAnchor = vm::vec3d{64, 64, 0};
    draft.extrusionAxis = vm::axis::z;
    draft.baseCoord = 0.0;
    toolBox.drawShapeTool().beginShapeVolumeExtrusion(draft);
    REQUIRE(toolBox.active3DCursorOverride().has_value());
    CHECK(*toolBox.active3DCursorOverride() == vm::approx{vm::vec3d{64, 64, 48}});
    toolBox.drawShapeTool().cancelPendingShapeVolume();
    CHECK_FALSE(toolBox.active3DCursorOverride().has_value());

    // 2. Active drag tracker takes priority
    auto chain = ToolChain{};
    chain.append(std::make_unique<PointDragDropController>(
      toolBox.moveObjectsTool(), vm::vec3d{16, 32, 48}, vm::vec3d{80, 96, 112}));
    const auto inputState = InputState{0.0f, 0.0f};
    toolBox.startMouseDrag(chain, inputState);
    REQUIRE(toolBox.active3DCursorOverride().has_value());
    CHECK(*toolBox.active3DCursorOverride() == vm::approx{vm::vec3d{16, 32, 48}});
    toolBox.endMouseDrag(inputState);
    CHECK_FALSE(toolBox.active3DCursorOverride().has_value());

    // 3. Active drop tracker reports its drop point
    REQUIRE(toolBox.dragEnter(chain, inputState, "entity:info_player_start"));
    REQUIRE(toolBox.active3DCursorOverride().has_value());
    CHECK(*toolBox.active3DCursorOverride() == vm::approx{vm::vec3d{80, 96, 112}});
    toolBox.dragLeave(chain, inputState);
    CHECK_FALSE(toolBox.active3DCursorOverride().has_value());
  }
}

} // namespace tb::ui
