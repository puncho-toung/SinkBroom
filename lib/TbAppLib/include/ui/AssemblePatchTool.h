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
#include "base/Result.h"
#include "mdl/BezierPatch.h"
#include "mdl/Polyhedron3.h"
#include "ui/DrawShapeToolExtensionManager.h"
#include "ui/ShapeVolumeDraft.h"
#include "ui/Tool.h"

#include "vm/bbox.h"
#include "vm/ray.h"
#include "vm/util.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tb
{
namespace mdl
{
class Grid;
class PatchNode;
} // namespace mdl

namespace render
{
class PatchRenderer;
class RenderBatch;
class RenderContext;
} // namespace render

namespace ui
{
class MapDocument;

enum class PatchShapeKind
{
  Freeform,
  Sheet,
  Cuboid,
  Stairs,
  Arch,
  Cylinder,
  Cone,
  UvSphere,
  IcoSphere,
  QuadSphere,
};

constexpr bool uses3DVolumeDraw(const PatchShapeKind kind)
{
  switch (kind)
  {
  case PatchShapeKind::Stairs:
  case PatchShapeKind::Arch:
  case PatchShapeKind::Cone:
  case PatchShapeKind::UvSphere:
  case PatchShapeKind::IcoSphere:
  case PatchShapeKind::QuadSphere:
    return true;
  case PatchShapeKind::Freeform:
  case PatchShapeKind::Sheet:
  case PatchShapeKind::Cuboid:
  case PatchShapeKind::Cylinder:
    return false;
  }
  return false;
}

/**
 * Interactive tool for drawing native Bezier patches:
 * - Freeform mode mirrors the Brush Tool: click/drag vertices into a 2D shape, Shift+drag
 *   to extrude a 3D patch shell immediately, or press Enter for a flat patch.
 * - Sheet & primitive modes draw native Bezier patch geometry or reshape existing selected
 *   brushes/patches cleanly with vertex, edge, face, sculpt, and control-point support.
 */
class AssemblePatchTool : public Tool
{
private:
  struct HistoryEntry
  {
    std::string name;
    mdl::Polyhedron3 polyhedron;
  };

  MapDocument& m_document;
  DrawShapeToolExtensionManager m_extensionManager;
  PatchShapeKind m_shapeKind = PatchShapeKind::Freeform;
  std::optional<ShapeVolumeDraft> m_pendingShapeVolume;
  size_t m_pointRowCount = 3u;
  size_t m_pointColumnCount = 3u;
  bool m_groupCreatedPatches = false;

  std::unique_ptr<mdl::Polyhedron3> m_polyhedron;
  std::unique_ptr<render::PatchRenderer> m_patchRenderer;
  std::vector<std::unique_ptr<mdl::PatchNode>> m_previewPatches;

  std::vector<HistoryEntry> m_undoStack;
  std::vector<HistoryEntry> m_redoStack;
  NotifierConnection m_notifierConnection;

public:
  Notifier<> modeDidChangeNotifier;
  Notifier<> undoStateDidChangeNotifier;

public:
  explicit AssemblePatchTool(MapDocument& document);
  ~AssemblePatchTool() override;

  MapDocument& document();
  const MapDocument& document() const;
  const mdl::Grid& grid() const;

  PatchShapeKind shapeKind() const;
  void setShapeKind(PatchShapeKind kind);
  ToolInteractionPolicy interactionPolicy() const override
  {
    return ToolInteractionPolicy{
      EmptySpaceClickPolicy::ToolHandled,
      EmptySpaceDragPolicy::ToolHandled,
      true,
      m_shapeKind == PatchShapeKind::Freeform};
  }

  size_t pointRowCount() const;
  void setPointRowCount(size_t rows);

  size_t pointColumnCount() const;
  void setPointColumnCount(size_t cols);
  void setPointGridSize(size_t rows, size_t cols);

  bool groupCreatedPatches() const;
  void setGroupCreatedPatches(bool group);

  DrawShapeToolExtensionManager& extensionManager();
  const DrawShapeToolExtensionManager& extensionManager() const;

  const mdl::Polyhedron3& polyhedron() const;
  bool hasPreviewPatches() const;
  const std::vector<std::unique_ptr<mdl::PatchNode>>& previewPatches() const;

  void updatePolyhedron(const mdl::Polyhedron3& polyhedron);
  void commitPolyhedronChange(
    const mdl::Polyhedron3& previousPolyhedron,
    const mdl::Polyhedron3& newPolyhedron,
    std::string actionName);

  void updateShapePreview(
    const vm::bbox3d& bounds, std::optional<vm::axis::type> sheetAxis = std::nullopt);
  bool hasPendingShapeVolume() const;
  const std::optional<ShapeVolumeDraft>& pendingShapeVolume() const;
  void beginShapeVolumeExtrusion(ShapeVolumeDraft draft);
  bool updateShapeVolumeExtrusion(const InputState& inputState, bool forceTrack = false);
  bool commitPendingShapeVolume();
  bool cancelPendingShapeVolume();
  void handleShapeVolumeMouseDown(const InputState& inputState);
  bool handleShapeVolumeMouseUp(const InputState& inputState);
  bool handleShapeVolumeMouseClick(const InputState& inputState);
  bool handleShapeVolumeMouseDoubleClick(const InputState& inputState);
  bool canStartShapeVolumeDrag() const;
  void clearPreview();

  std::optional<std::string> groupNameForCreatedPatches() const;
  bool createPatches(std::optional<std::string> groupName);
  bool createFlatPatchesFromPolyhedron();
  bool applyShapeToSelection();

  bool canUndo() const;
  bool canRedo() const;
  const std::string* undoName() const;
  const std::string* redoName() const;
  bool undo();
  bool redo();
  void clearHistory();
  void clearRedoHistory();

  void render(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const std::optional<vm::ray3d>& pickRay = std::nullopt,
    bool shiftDown = false) const;

private:
  bool doActivate() override;
  bool doDeactivate() override;

  Result<std::vector<mdl::BezierPatch>> buildPatchesForKind(
    PatchShapeKind kind,
    const vm::bbox3d& bounds,
    vm::axis::type sheetAxis,
    const std::string& materialOverride = "") const;
  void setPreviewPatches(std::vector<mdl::BezierPatch> patches);
  std::string currentShapeName() const;
};

} // namespace ui
} // namespace tb
