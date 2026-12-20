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
#include "mdl/Polyhedron3.h"
#include "ui/CreateBrushesToolBase.h"
#include "ui/DrawShapeToolExtensionKind.h"
#include "ui/DrawShapeToolExtensionManager.h"
#include "ui/ShapeVolumeDraft.h"

#include "vm/bbox.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tb::ui
{
class MapDocument;

class AssembleBrushTool : public CreateBrushesToolBase
{
private:
  struct HistoryEntry
  {
    std::string name;
    mdl::Polyhedron3 polyhedron;
  };

  DrawShapeToolExtensionManager m_extensionManager;
  std::optional<DrawShapeToolExtensionKind> m_shapeKind;
  std::optional<ShapeVolumeDraft> m_pendingShapeVolume;
  std::unique_ptr<mdl::Polyhedron3> m_polyhedron;
  std::vector<HistoryEntry> m_undoStack;
  std::vector<HistoryEntry> m_redoStack;
  NotifierConnection m_notifierConnection;

public:
  Notifier<> undoStateDidChangeNotifier;
  Notifier<> modeDidChangeNotifier;

public:
  explicit AssembleBrushTool(MapDocument& document);

  MapDocument& document();
  const MapDocument& document() const;

  std::optional<DrawShapeToolExtensionKind> shapeKind() const;
  void setShapeKind(std::optional<DrawShapeToolExtensionKind> kind);
  ToolInteractionPolicy interactionPolicy() const override
  {
    return ToolInteractionPolicy{
      EmptySpaceClickPolicy::ToolHandled,
      EmptySpaceDragPolicy::ToolHandled,
      true,
      !m_shapeKind.has_value()};
  }

  DrawShapeToolExtensionManager& extensionManager();
  const DrawShapeToolExtensionManager& extensionManager() const;

  void updateShapePreview(const vm::bbox3d& bounds);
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
  std::string currentShapeName() const;
  std::optional<std::string> groupNameForCreatedBrushes() const;
  bool applyShapeToSelection();
  void logPendingExtensionWarning();

  const mdl::Polyhedron3& polyhedron() const;
  void update(const mdl::Polyhedron3& polyhedron);

  void commitPolyhedronChange(
    const mdl::Polyhedron3& previousPolyhedron,
    const mdl::Polyhedron3& newPolyhedron,
    std::string actionName);

  bool canUndo() const;
  bool canRedo() const;
  const std::string* undoName() const;
  const std::string* redoName() const;
  bool undo();
  bool redo();
  void clearHistory();
  void clearRedoHistory();

private:
  bool doActivate() override;
  bool doDeactivate() override;
  void doBrushesWereCreated() override;
};

} // namespace tb::ui
