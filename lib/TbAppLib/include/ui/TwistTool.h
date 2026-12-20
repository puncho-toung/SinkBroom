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
#include "mdl/Hit.h"
#include "mdl/HitType.h"
#include "ui/Tool.h"

#include "vm/ray.h"
#include "vm/vec.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <utility>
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
class PatchNode;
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
class MapDocument;

enum class TwistAnchorKind
{
  Corner,
  Face,
  CardinalAxis
};

struct TwistAnchor
{
  vm::vec3d position;
  vm::vec3d axis;
  TwistAnchorKind kind = TwistAnchorKind::Face;
};

/**
 * Twist tool for brushes and Bezier patches.
 *
 * Highlights corner vertices and face center vertices across the selection.
 * Selecting one spawns a single-axis rotation ring centered on its orthogonal axis
 * above the face/corner and sized to encompass the full projected footprint underneath.
 */
class TwistTool : public Tool
{
public:
  static constexpr int MinSlices = 1;
  static constexpr int MaxSlices = 64;

  static const mdl::HitType::Type AnchorHitType;
  static const mdl::HitType::Type RingHitType;

private:
  MapDocument& m_document;

  std::vector<TwistAnchor> m_anchors;
  std::optional<TwistAnchor> m_selectedAnchor;
  bool m_anchorExplicitlySelected = false;

  size_t m_axisIdx = 2u; // Z default
  vm::vec3d m_axisDir{0.0, 0.0, 1.0};
  vm::vec3d m_pivot{0.0, 0.0, 0.0};
  vm::vec3d m_widgetCenter{0.0, 0.0, 0.0};
  vm::vec3d m_axisLineStart{0.0, 0.0, -24.0};
  vm::vec3d m_axisLineEnd{0.0, 0.0, 32.0};
  double m_footprintRadius = 16.0;
  double m_ringRadius = 16.0;
  double m_minProj = -1.0;
  double m_maxProj = 1.0;

  double m_angle = 0.0; // signed radians
  int m_slices = 8;
  bool m_centered = true;
  bool m_snapToGrid = false;
  bool m_dragging = false;
  bool m_restorePreviewAfterMaterialChange = false;

  std::vector<std::pair<mdl::BrushNode*, std::vector<std::unique_ptr<mdl::BrushNode>>>>
    m_previewBrushes;
  std::vector<std::pair<mdl::PatchNode*, std::unique_ptr<mdl::PatchNode>>>
    m_previewPatches;

  std::unique_ptr<render::BrushRenderer> m_brushRenderer;
  std::unique_ptr<render::PatchRenderer> m_patchRenderer;

  NotifierConnection m_notifierConnection;

public:
  Notifier<> parametersDidChangeNotifier;

public:
  explicit TwistTool(MapDocument& document);
  ~TwistTool() override;

  bool doActivate() override;
  bool doDeactivate() override;

  const mdl::Grid& grid() const;
  bool applies() const;
  bool dragging() const;
  bool hasPreview() const;

  const std::vector<TwistAnchor>& anchors() const;
  const std::optional<TwistAnchor>& selectedAnchor() const;
  bool hasExplicitlySelectedAnchor() const;
  void selectAnchor(const TwistAnchor& anchor);
  void clearSelectedAnchor();

  const vm::vec3d& axisDir() const;
  const vm::vec3d& widgetCenter() const;
  double footprintRadius() const;
  double ringRadius() const;

  size_t axis() const;
  void setAxis(size_t axisIdx);

  double angle() const;
  void setAngle(double angleRadians);

  int slices() const;
  void setSlices(int slices);

  bool centered() const;
  void setCentered(bool centered);

  bool snapToGrid() const;
  void setSnapToGrid(bool snapToGrid);

  vm::vec3d pivot() const;
  void setPivot(const vm::vec3d& pivot);
  void resetPivot();

  std::optional<mdl::Hit> pick(
    const vm::ray3d& pickRay, const gl::Camera& camera, double handleRadius) const;

  void beginTwistDrag();
  void applyTwistDrag(double angleRadians);
  void applyTwistDrag(size_t axisIdx, double angleRadians);
  bool commitTwist();
  void cancelTwistDrag();

  void reset();
  bool cancel();

  void render(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const mdl::PickResult& pickResult) const;

private:
  struct WidgetGeometry
  {
    vm::vec3d axisDir{0.0, 0.0, 1.0};
    vm::vec3d widgetCenter{0.0, 0.0, 0.0};
    vm::vec3d axisLineStart{0.0, 0.0, -24.0};
    vm::vec3d axisLineEnd{0.0, 0.0, 32.0};
    double footprintRadius = 16.0;
    double ringRadius = 16.0;
    double minProj = -1.0;
    double maxProj = 1.0;
  };

  void refreshAnchors();
  WidgetGeometry computeWidgetGeometryFor(
    const vm::vec3d& pivot, const vm::vec3d& axisDir, TwistAnchorKind kind) const;
  void recomputeWidgetGeometry();
  void selectDefaultCardinalAnchor(size_t axisIdx);
  void updatePreview();
  void clearPreview();
  void connectObservers();
  void documentWasLoaded();
  void selectionDidChange(const mdl::SelectionChange& selectionChange);
  void nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes);
  void nodesDidChange(const std::vector<mdl::Node*>& nodes);
  void nodeStateDidChange(const std::vector<mdl::Node*>& nodes);
  void editorContextDidChange();
  void materialCollectionsWillChange();
  void materialCollectionsDidChange();
  void gridDidChange();
};

} // namespace ui
} // namespace tb
