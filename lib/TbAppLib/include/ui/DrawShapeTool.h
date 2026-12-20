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
#include "ui/CreateBrushesToolBase.h"
#include "ui/DrawShapeToolExtensionKind.h"
#include "ui/DrawShapeToolExtensionManager.h"
#include "ui/ShapeVolumeDraft.h"

#include <optional>
#include <string>

namespace tb::ui
{
class MapDocument;

class DrawShapeTool : public CreateBrushesToolBase
{
private:
  NotifierConnection m_notifierConnection;

public:
  Notifier<> pendingShapeVolumeDidChangeNotifier;

  explicit DrawShapeTool(MapDocument& document);
  void update(const vm::bbox3d& bounds);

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

  DrawShapeToolExtensionManager& extensionManager();
  DrawShapeToolExtensionKind currentExtensionKind() const;
  void applyExtensionParameters();
  void logPendingExtensionWarning();

  std::optional<std::string> groupNameForCreatedBrushes() const;
  ToolInteractionPolicy interactionPolicy() const override
  {
    return ToolInteractionPolicy{
      EmptySpaceClickPolicy::ToolHandled,
      EmptySpaceDragPolicy::ToolHandled,
      true,
      false};
  }

private:
  DrawShapeToolExtensionManager m_extensionManager;
  std::optional<ShapeVolumeDraft> m_pendingShapeVolume;
  bool doDeactivate() override;
  void doBrushesWereCreated() override;
};

} // namespace tb::ui
