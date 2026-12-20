/*
 Copyright (C) 2010 Kristian Duske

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
#include "mdl/Brush.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/Hit.h"
#include "mdl/HitType.h"
#include "mdl/PolygonDecomposition.h"
#include "ui/Tool.h"

#include "kd/flat_map.h"

#include "vm/bbox.h"
#include "vm/plane.h"
#include "vm/ray.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace tb
{
namespace gl
{
class Camera;
}

namespace mdl
{
class BrushFace;
class BrushNode;
class Grid;
class Node;
class PickResult;
struct SelectionChange;
} // namespace mdl

namespace render
{
class BrushRenderer;
class PatchRenderer;
class RenderBatch;
class RenderContext;
} // namespace render

namespace ui
{
class ClipStrategy;
class MapDocument;

struct ClipVolumeFaceHit
{
  size_t brushIndex = 0u;
  size_t faceIndex = 0u;
  vm::vec3d normal;
  vm::vec3d center;
  bool isCapFace = false;
  bool isMaxCap = false;
};

class ClipTool : public Tool
{
public:
  static const mdl::HitType::Type PointHitType;
  static const mdl::HitType::Type VolumeVertexHitType;
  static const mdl::HitType::Type VolumeEdgeHitType;
  static const mdl::HitType::Type VolumeFaceHitType;

  enum class ClipSide
  {
    Front,
    Both,
    Back
  };

private:
  struct StateSnapshot
  {
    std::vector<vm::vec3d> clipPoints;
    std::vector<std::vector<vm::vec3d>> clipHelpVectors;

    std::vector<vm::vec3d> polygonPoints;
    std::vector<std::vector<vm::vec3d>> polygonHelpVectors;
    std::optional<vm::plane3d> polygonPlane;
    bool polygonClosed = false;

    std::vector<mdl::Brush> volumeBrushes;
    std::optional<mdl::CoplanarPolygonDecomposition> volumeBaseDecomp;
    double volumeDepthMin = 0.0;
    double volumeDepthMax = 0.0;
  };

  struct HistoryEntry
  {
    std::string name;
    StateSnapshot state;
  };

  struct PolygonDragState
  {
    size_t index = 0u;
    vm::vec3d originalPosition;
    StateSnapshot preDragSnapshot;
  };

private:
  MapDocument& m_document;

  ClipSide m_clipSide = ClipSide::Front;
  std::unique_ptr<ClipStrategy> m_strategy;

  kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>> m_frontBrushes;
  kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>> m_backBrushes;

  std::unique_ptr<render::BrushRenderer> m_remainingBrushRenderer;
  std::unique_ptr<render::BrushRenderer> m_clippedBrushRenderer;
  std::unique_ptr<render::PatchRenderer> m_remainingPatchRenderer;
  std::unique_ptr<render::PatchRenderer> m_clippedPatchRenderer;

  // Polygon2D state (closed 3-pt loop or 4+ pt arbitrary concave subtraction polygon)
  std::vector<vm::vec3d> m_polygonPoints;
  std::vector<std::vector<vm::vec3d>> m_polygonHelpVectors;
  std::optional<vm::plane3d> m_polygonPlane;
  bool m_polygonClosed = false;
  std::optional<mdl::CoplanarPolygonDecomposition> m_polygonDecomp;
  std::string m_polygonError;
  std::optional<PolygonDragState> m_polygonDragState;

  // Live Shift+Drag extrusion preview for Polygon2D
  std::vector<std::unique_ptr<mdl::BrushNode>> m_extrudePreviewNodes;
  std::optional<vm::bbox3d> m_extrudePreviewBounds;

  // PointClipStrategy drag undo tracking
  std::optional<StateSnapshot> m_pointDragPreSnapshot;
  std::vector<vm::vec3d> m_pointDragStartPoints;

  // Volume3D state (single convex brush or K-brush concave compound volume)
  std::vector<mdl::Brush> m_volumeBrushes;
  std::optional<mdl::CoplanarPolygonDecomposition> m_volumeBaseDecomp;
  double m_volumeDepthMin = 0.0;
  double m_volumeDepthMax = 0.0;
  std::vector<std::unique_ptr<mdl::BrushNode>> m_volumePreviewNodes;
  std::unique_ptr<render::BrushRenderer> m_volumeBrushRenderer;

  // Auto-Trim state
  std::optional<mdl::BrushFaceHandle> m_trimFaceHandle;
  std::optional<mdl::BrushFaceHandle> m_hoveredTrimFace;
  double m_trimWidth = 16.0;
  bool m_trimFullDepth = true;
  double m_trimDepth = 16.0;

  // Tool-local undo/redo history
  std::vector<HistoryEntry> m_undoStack;
  std::vector<HistoryEntry> m_redoStack;

  bool m_snapToGrid = true;
  bool m_ignoreNotifications = false;
  bool m_dragging = false;

  std::function<void(int, std::function<void()>)> m_deferredScheduler;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  mdl::Node* m_pendingSwapNode = nullptr;
  bool m_pendingSwapCommitsSelection = true;
  std::chrono::steady_clock::time_point m_pendingSwapTime{};
  float m_pendingSwapMouseX = 0.0f;
  float m_pendingSwapMouseY = 0.0f;
  uint64_t m_pendingSwapGeneration = 0u;

  bool m_justEnteredPolygonFromThreePts = false;
  std::chrono::steady_clock::time_point m_enteredPolygonFromThreePtsTime{};

  size_t m_lastHistoryModCount = 0u;

  NotifierConnection m_notifierConnection;

public:
  Notifier<> parametersDidChangeNotifier;
  Notifier<> volumeDidChangeNotifier;
  Notifier<> undoStateDidChangeNotifier;

public:
  explicit ClipTool(MapDocument& document);
  ~ClipTool() override;

  using DeferredCallbackScheduler =
    std::function<void(int delayMs, std::function<void()> callback)>;

  void setDeferredCallbackScheduler(DeferredCallbackScheduler scheduler);
  void scheduleDeferredCallback(int delayMs, std::function<void()> callback) const;
  bool hasDeferredCallbackScheduler() const;

  bool selectSingleNode(mdl::Node& node);

  bool hasActiveSubOperation() const;
  bool hasPendingSelectionSwap() const;
  bool flushPendingSelectionSwap();
  void cancelPendingSelectionSwap();
  void schedulePendingSelectionSwap(
    mdl::Node& node,
    float mouseX,
    float mouseY,
    int delayMs,
    bool commitSelectionSwap = true);
  bool isSecondClickOnPendingSwap(
    const mdl::Node& node,
    float mouseX,
    float mouseY,
    int maxWindowMs,
    float maxDistPx) const;
  bool justEnteredPolygonFromThreePtsWithin(int windowMs) const;

  MapDocument& document() const;
  const mdl::Grid& grid() const;
  double gridStep() const;
  const vm::bbox3d& worldBounds() const;

  bool snapToGrid() const;
  void setSnapToGrid(bool snapToGrid);

  bool dragging() const;
  void setDragging(bool dragging);

  ClipSide clipSide() const;
  void setClipSide(ClipSide side);
  void toggleSide();

  void pick(
    const vm::ray3d& pickRay, const gl::Camera& camera, mdl::PickResult& pickResult);

  void render(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const mdl::PickResult& pickResult,
    const std::optional<vm::ray3d>& pickRay = std::nullopt,
    bool shiftDown = false);

private:
  void renderBrushes(
    render::RenderContext& renderContext, render::RenderBatch& renderBatch);
  void renderStrategy(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const mdl::PickResult& pickResult);
  void renderPolygon2D(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const mdl::PickResult& pickResult,
    const std::optional<vm::ray3d>& pickRay,
    bool shiftDown) const;
  void renderVolume3D(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const mdl::PickResult& pickResult) const;
  void renderAutoTrim(
    render::RenderContext& renderContext, render::RenderBatch& renderBatch) const;

public:
  void renderFeedback(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const vm::vec3d& point) const;

public:
  bool hasBrushes() const;
  bool hasGeometry() const;
  bool canClip() const;
  void performClip();
  bool performAction();

private:
  kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>> clipBrushes();

public:
  std::optional<vm::vec3d> defaultClipPointPos() const;

  bool canAddPoint(const vm::vec3d& point) const;
  bool hasPoints() const;
  size_t pointCount() const;
  void addPoint(const vm::vec3d& point, const std::vector<vm::vec3d>& helpVectors);
  bool canRemoveLastPoint() const;
  bool removeLastPoint();

  std::optional<std::tuple<vm::vec3d, vm::vec3d>> beginDragPoint(
    const mdl::PickResult& pickResult);
  void beginDragLastPoint();
  bool dragPoint(const vm::vec3d& newPosition, const std::vector<vm::vec3d>& helpVectors);
  void endDragPoint();
  void cancelDragPoint();

  void setFace(const mdl::BrushFaceHandle& face);
  bool reset();
  bool cancel();

  // Polygon2D API
  bool hasPolygon() const;
  bool isPolygonClosed() const;
  bool canClosePolygon() const;
  bool closePolygon();
  const std::vector<vm::vec3d>& polygonPoints() const;
  std::optional<vm::plane3d> polygonPlane() const;
  const std::optional<mdl::CoplanarPolygonDecomposition>& polygonDecomposition() const;
  const std::string& polygonError() const;
  bool canPerformPolygonSubtract() const;
  bool performPolygonFullDepthSubtract();
  bool updatePolygonExtrudePreview(double signedDelta);
  bool commitPolygonExtrude(double signedDelta, std::string actionName);
  void cancelPolygonExtrudePreview();

  // Volume3D API
  bool hasVolume() const;
  bool isSingleVolumeBrush() const;
  bool isCompoundVolume() const;
  const std::vector<mdl::Brush>& volumeBrushes() const;
  std::optional<mdl::Brush> volumeBrush() const;
  std::optional<vm::bbox3d> volumeBounds() const;
  const std::optional<mdl::CoplanarPolygonDecomposition>& volumeBaseDecomposition() const;
  double volumeDepthMin() const;
  double volumeDepthMax() const;
  void setVolumeBrush(mdl::Brush brush);
  void setVolumeBrushes(
    std::vector<mdl::Brush> brushes,
    std::optional<mdl::CoplanarPolygonDecomposition> baseDecomp = std::nullopt,
    double depthMin = 0.0,
    double depthMax = 0.0);
  bool setVolumeFromBounds(const vm::bbox3d& bounds);
  void clearVolume();

  bool moveVolumeVertex(const vm::vec3d& oldPos, const vm::vec3d& delta, mdl::Brush& base);
  bool moveVolumeEdge(
    const vm::segment3d& oldSeg, const vm::vec3d& delta, mdl::Brush& base);
  bool extrudeVolumeFace(size_t faceIndex, const vm::vec3d& normalDelta, mdl::Brush& base);
  bool extrudeCompoundVolumeCap(
    bool isMaxCap, double signedDelta, double baseDepthMin, double baseDepthMax);
  bool moveVolume(const vm::vec3d& delta);
  bool moveVolumeFromBase(
    const std::vector<mdl::Brush>& baseBrushes,
    const std::optional<mdl::CoplanarPolygonDecomposition>& baseDecomp,
    double baseDepthMin,
    double baseDepthMax,
    const vm::vec3d& delta);
  void recordVolumeEdit(const mdl::Brush& previousBrush, std::string actionName);
  void recordVolumeStateEdit(
    const std::vector<mdl::Brush>& previousBrushes,
    const std::optional<mdl::CoplanarPolygonDecomposition>& previousDecomp,
    double previousDepthMin,
    double previousDepthMax,
    std::string actionName);

  std::optional<mdl::Hit> pickVolume(
    const vm::ray3d& pickRay, const gl::Camera& camera, double handleRadius) const;
  bool canPerformSubtract() const;
  bool performSubtract();

  // Auto-Trim API
  double trimWidth() const;
  void setTrimWidth(double width);
  bool trimFullDepth() const;
  void setTrimFullDepth(bool fullDepth);
  double trimDepth() const;
  void setTrimDepth(double depth);
  bool hasTrimFace() const;
  const std::optional<mdl::BrushFaceHandle>& trimFaceHandle() const;
  void setTrimFace(std::optional<mdl::BrushFaceHandle> faceHandle);
  bool setTrimDepthFromFace(
    const mdl::BrushFaceHandle& faceHandle, const vm::vec3d& hitPoint);
  const std::optional<mdl::BrushFaceHandle>& hoveredTrimFaceHandle() const;
  void updateHoveredTrimFace(std::optional<mdl::BrushFaceHandle> faceHandle);
  std::optional<mdl::BrushFaceHandle> pickAutoTrimFace(
    const mdl::PickResult& pickResult) const;
  bool canPerformAutoTrim() const;
  bool performAutoTrim();

  // Tool-local Undo/Redo API
  bool canUndo() const;
  bool canRedo() const;
  const std::string* undoName() const;
  const std::string* redoName() const;
  bool undo();
  bool redo();
  void clearHistory();
  void clearRedoHistory();

  ToolInteractionPolicy interactionPolicy() const override
  {
    if (!hasGeometry() && !hasPoints() && !hasPolygon() && !hasVolume() && !hasTrimFace())
    {
      return ToolInteractionPolicy{
        EmptySpaceClickPolicy::NoOpKeepArmed,
        EmptySpaceDragPolicy::BrushMarquee,
        true,
        false};
    }
    return ToolInteractionPolicy{
      EmptySpaceClickPolicy::ToolHandled,
      EmptySpaceDragPolicy::ToolHandled,
      true,
      false};
  }

private:
  StateSnapshot captureSnapshot() const;
  void restoreSnapshot(StateSnapshot snapshot);
  void pushHistory(std::string actionName, StateSnapshot preSnapshot);
  bool commitPendingSelectionSwap(uint64_t generation);

  void recomputePolygonDecomposition();
  void clearPolygonState();
  void rebuildVolumePreviewNodes();
  void clearAllState(bool notify);

  bool executeBrushAndPatchSubtraction(
    const std::vector<mdl::Brush>& subBrushes,
    const std::string& txName,
    bool includePatches = true);

  bool validateStrategyFaceHandle();
  bool isFaceHandleValid(const std::optional<mdl::BrushFaceHandle>& faceHandle) const;
  bool isTrimFaceValid() const;
  bool isHoveredTrimFaceValid() const;

  void resetStrategy();
  void update();

  void clearBrushes();
  void updateBrushes();

  void setFaceAttributes(
    const std::vector<mdl::BrushFace>& faces, mdl::BrushFace& toSet) const;

  void clearRenderers();
  void updateRenderers();
  void addBrushesToRenderer(
    const kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>>& map,
    render::BrushRenderer& brushRenderer,
    render::PatchRenderer& patchRenderer);

  bool keepFrontBrushes() const;
  bool keepBackBrushes() const;

private:
  bool doActivate() override;
  bool doDeactivate() override;

  void connectObservers();
  void refresh();
  void documentWasLoaded();
  void selectionDidChange(const mdl::SelectionChange& selectionChange);
  void nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes);
  void nodesWereRemoved(const std::vector<mdl::Node*>& nodes);
  void nodesDidChange(const std::vector<mdl::Node*>& nodes);
  void nodeStateDidChange(const std::vector<mdl::Node*>& nodes);
  void handleGroupStateChanged();
};

} // namespace ui
} // namespace tb
