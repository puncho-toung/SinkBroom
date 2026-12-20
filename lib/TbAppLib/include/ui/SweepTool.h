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

#pragma once

#include "base/Notifier.h"
#include "base/NotifierConnection.h"
#include "mdl/EdgeSweep.h"
#include "mdl/Hit.h"
#include "mdl/HitType.h"
#include "ui/Tool.h"

#include "vm/bbox.h"
#include "vm/ray.h"
#include "vm/segment.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tb
{
namespace gl
{
class Camera;
}

namespace mdl
{
class BrushNode;
class Grid;
class Node;
class PickResult;
struct SelectionChange;
} // namespace mdl

namespace render
{
class BrushRenderer;
class RenderBatch;
class RenderContext;
} // namespace render

namespace ui
{
class MapDocument;

struct SweepBrushEdge
{
  mdl::BrushNode* brushNode = nullptr;
  vm::segment3d segment;
};

struct SweepSharedFace
{
  mdl::BrushNode* brushNode = nullptr;
  size_t faceIndex = 0u;
};

struct SweepBrushTarget
{
  mdl::BrushNode* brushNode = nullptr;
  size_t faceIndex = 0u;
  SweepBrushEdge grabbedEdge;
  bool straightOnly = false;
  double across = 0.0;
  double lift = 0.0;
};

/**
 * Edge-driven Sweep tool for brushes.
 *
 * Select one or more edges sharing a single brush face and drag across that face:
 * on a 3- or 4-edged face, 1 edge builds a Bend on the active strip [0..across] (lifting
 * past the curve radius adds a vertical riser prism beneath the curve, and dragging past
 * the far edge appends a separate exit-tangent straight prism) and 2 edges Fold about
 * their halfway line; 3+ edges, or any edges of a face with 5 or more edges, raise Dome
 * panels meeting over the face centroid. During a drag, the mouse wheel changes Steps,
 * Shift+Wheel adjusts the Pitch Angle in 15-degree increments, and Alt+Wheel adjusts the
 * Arc Turn Angle in 15-degree increments. Preview brushes are added as new brush nodes
 * under the source brush's parent in one "Sweep" transaction on LMB release.
 */
class SweepTool : public Tool
{
public:
  static constexpr int MinSteps = 1;
  static constexpr int MaxSteps = 16;
  static constexpr int DefaultSteps = 4;

  static constexpr int MinElbowSegments = 1;
  static constexpr int MaxElbowSegments = 16;
  static constexpr int DefaultElbowSegments = 1;

  static constexpr double MinArcTurnAngle = 1.0;
  static constexpr double MaxArcTurnAngle = 180.0;
  static constexpr double DefaultArcTurnAngle = 90.0;
  static constexpr double ArcTurnScrollStep = 15.0;

  static constexpr double MinPitchAngle = -75.0;
  static constexpr double MaxPitchAngle = 75.0;
  static constexpr double DefaultPitchAngle = 0.0;
  static constexpr double PitchScrollStep = 15.0;

  static const mdl::HitType::Type BrushEdgeHitType;

private:
  MapDocument& m_document;
  int m_steps = DefaultSteps;
  int m_elbowSegments = DefaultElbowSegments;
  double m_arcTurnAngle = DefaultArcTurnAngle;
  double m_pitchAngle = DefaultPitchAngle;
  bool m_snapToGrid = true;

  bool m_dragging = false;
  bool m_multiDrag = false;
  double m_dragAcross = 0.0;
  double m_dragLift = 0.0;
  int m_dragRollNotches = 0;
  double m_dragRollAngle = 0.0;
  mdl::BrushNode* m_dragSourceBrush = nullptr;
  std::optional<size_t> m_dragFaceIndex;
  std::optional<SweepBrushEdge> m_dragGrabbedEdge;
  std::vector<SweepBrushTarget> m_dragTargets;
  std::optional<mdl::MultiSweepGroupMode> m_dragGroupMode;

  std::optional<mdl::EdgeSweepResult> m_lastResult;
  std::vector<mdl::EdgeSweepResult> m_lastResults;
  std::optional<mdl::EdgeSweepKind> m_dragSweepKind;
  std::vector<mdl::EdgeSweepKind> m_dragTargetKinds;
  size_t m_builderDroppedCount = 0u;
  std::string m_lastErrorMessage;
  bool m_restorePreviewAfterMaterialChange = false;

  struct PreviewTargetKey
  {
    mdl::BrushNode* brushNode = nullptr;
    size_t faceIndex = 0u;
    vm::segment3d grabbedSegment;
    bool straightOnly = false;
    double across = 0.0;
    double lift = 0.0;
  };

  struct PreviewKey
  {
    bool multiDrag = false;
    double across = 0.0;
    double lift = 0.0;
    int rollNotches = 0;
    double rollAngle = 0.0;
    int steps = DefaultSteps;
    int elbowSegments = DefaultElbowSegments;
    double arcTurnAngle = DefaultArcTurnAngle;
    double pitchAngle = DefaultPitchAngle;
    bool snapToGrid = true;
    double gridSize = 0.0;
    std::optional<size_t> faceIndex;
    std::vector<PreviewTargetKey> targets;
  };
  std::optional<PreviewKey> m_builtPreviewKey;
  uint64_t m_previewBuildCount = 0u;

  struct EdgeTrack
  {
    size_t faceA = 0u;
    size_t faceB = 0u;
    size_t faceCount = 0u;
  };
  std::vector<SweepBrushEdge> m_selectedEdges;
  std::vector<std::optional<EdgeTrack>> m_selectedEdgeTracks;
  std::optional<SweepSharedFace> m_sharedFace;

  struct PreviewBrushEntry
  {
    mdl::BrushNode* sourceBrush = nullptr;
    std::unique_ptr<mdl::BrushNode> node;
  };

  std::unique_ptr<render::BrushRenderer> m_brushRenderer;
  std::vector<PreviewBrushEntry> m_previewBrushes;

  NotifierConnection m_notifierConnection;

public:
  Notifier<> parametersDidChangeNotifier;
  Notifier<> selectionDidChangeNotifier;

public:
  explicit SweepTool(MapDocument& document);
  ~SweepTool() override;

  bool doActivate() override;
  bool doDeactivate() override;
  ToolInteractionPolicy interactionPolicy() const override
  {
    return ToolInteractionPolicy{
      EmptySpaceClickPolicy::NoOpKeepArmed,
      EmptySpaceDragPolicy::ComponentLassoWhenSelected,
      true,
      false};
  }

  const MapDocument& document() const { return m_document; }
  const mdl::Grid& grid() const;
  double gridStep() const;
  const vm::bbox3d& worldBounds() const;

  int steps() const;
  void setSteps(int steps);

  int elbowSegments() const;
  void setElbowSegments(int segments);

  double arcTurnAngle() const;
  void setArcTurnAngle(double degrees);

  double pitchAngle() const;
  void setPitchAngle(double degrees);

  bool snapToGrid() const;
  void setSnapToGrid(bool snapToGrid);

  bool dragging() const;
  bool multiDragging() const;
  double dragAcross() const;
  double dragLift() const;
  int dragRollNotches() const;
  const std::vector<SweepBrushTarget>& dragTargets() const;
  const std::optional<mdl::MultiSweepGroupMode>& dragGroupMode() const;
  const std::optional<mdl::EdgeSweepResult>& lastResult() const;
  const std::vector<mdl::EdgeSweepResult>& lastResults() const;
  size_t totalDroppedCount() const;
  std::string dragStatusText() const;
  std::string dragParamsText() const;

  bool hasSelectedEdges() const;
  size_t selectedEdgeCount() const;
  const std::vector<SweepBrushEdge>& selectedEdges() const;
  std::vector<mdl::BrushNode*> selectedEdgeBrushes() const;
  size_t selectedBrushCount() const;
  std::vector<SweepBrushEdge> selectedEdgesForBrush(const mdl::BrushNode* brushNode) const;
  std::optional<size_t> sharedFaceForBrush(const mdl::BrushNode* brushNode) const;
  const std::optional<SweepSharedFace>& sharedFace() const;

  bool isEdgeSelected(mdl::BrushNode* brushNode, const vm::segment3d& segment) const;
  void selectEdge(mdl::BrushNode* brushNode, const vm::segment3d& segment, bool toggle);
  void clearSelection();

  std::optional<mdl::Hit> pickEdge(
    const vm::ray3d& pickRay, const gl::Camera& camera, double handleRadius) const;

  std::optional<mdl::EdgeSweepInput> buildSweepInput(
    mdl::BrushNode* brushNode,
    size_t faceIndex,
    const SweepBrushEdge& grabbedEdge) const;

  void beginDrag(
    const SweepBrushEdge& grabbedEdge, std::optional<size_t> resolvedFaceIndex);
  void setDragFaceIndex(size_t faceIndex);
  void updateDrag(double across, double lift, int rollNotches, double rollAngle = 0.0);
  void beginMultiDrag(
    const SweepBrushEdge& grabbedEdge,
    std::vector<SweepBrushTarget> targets,
    std::optional<mdl::MultiSweepGroupMode> mode = std::nullopt);
  void setMultiDragTargets(
    std::vector<SweepBrushTarget> targets,
    std::optional<mdl::MultiSweepGroupMode> mode = std::nullopt);
  void updateMultiDrag(
    const std::vector<SweepBrushTarget>& targets, int rollNotches, double rollAngle = 0.0);
  bool endDrag();
  void cancelDrag();
  bool cancel();

  bool hasPreview() const;
  size_t previewBrushCount() const;
  uint64_t previewBuildCount() const;
  void updatePreview();
  void clearPreview();

  void render(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const mdl::PickResult& pickResult) const;

private:
  void resetDragState();
  PreviewKey currentPreviewKey() const;
  static bool previewKeysEqual(const PreviewKey& lhs, const PreviewKey& rhs);
  void buildPreviewBrushesForTarget(
    mdl::BrushNode* sourceBrushNode,
    size_t faceIndex,
    const mdl::EdgeSweepResult& sweepResult);
  void recomputeSharedFace();
  void rebuildEdgeTracks();
  void connectObservers();
  void documentWasLoaded();
  void selectionDidChange(const mdl::SelectionChange& selectionChange);
  void nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes);
  void nodesDidChange(const std::vector<mdl::Node*>& nodes);
  void nodeLockingDidChange(const std::vector<mdl::Node*>& nodes);
  void nodeVisibilityDidChange(const std::vector<mdl::Node*>& nodes);
  void handleNodeStateChange();
  void materialCollectionsWillChange();
  void materialCollectionsDidChange();
  void gridDidChange();
  void pruneInvalidSelections();
};

} // namespace ui
} // namespace tb
