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

#pragma once

#include "base/Notifier.h"
#include "base/NotifierConnection.h"
#include "ui/CreateBrushesToolBase.h"
#include "ui/CurveShapeGeometry.h"

#include "vm/plane.h"
#include "vm/ray.h"
#include "vm/vec.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace tb::ui
{
class MapDocument;

class CurveShapeTool : public CreateBrushesToolBase
{
private:
  struct StateSnapshot
  {
    std::vector<vm::vec3d> points;
    std::vector<vm::vec3d> pointNormals;
    bool closed = false;
    std::optional<vm::plane3d> plane;
    double extrudeHeight = 0.0;
  };

  struct HistoryEntry
  {
    std::string name;
    StateSnapshot state;
  };

  CurveShapeParameters m_params;
  std::vector<vm::vec3d> m_points;
  std::vector<vm::vec3d> m_pointNormals;
  bool m_closed = false;
  std::optional<vm::plane3d> m_plane;
  double m_extrudeHeight = 0.0;
  CurveBandGeometry m_band;
  std::vector<CurveSurfacePiece> m_surfacePieces;
  bool m_isCoplanar = true;
  size_t m_builtBrushCount = 0u;
  size_t m_skippedBrushCount = 0u;
  bool m_needsExtrudeHint = false;
  bool m_farClickHint = false;
  std::vector<HistoryEntry> m_undoStack;
  std::vector<HistoryEntry> m_redoStack;
  NotifierConnection m_notifierConnection;

public:
  Notifier<> parametersDidChangeNotifier;
  Notifier<> undoStateDidChangeNotifier;
  Notifier<> toolWillBeDestroyedNotifier;

  explicit CurveShapeTool(MapDocument& document);
  ~CurveShapeTool() override;

  MapDocument& document();
  const MapDocument& document() const;

  const CurveShapeParameters& parameters() const;
  void setWidth(double width);
  void setCornerStyle(CurveCornerStyle style);
  void setFacesPer90(size_t facesPer90);
  void setExtrudeOrientation(CurveExtrudeOrientation orientation);
  void cycleExtrudeOrientation(int delta);

  const std::vector<vm::vec3d>& points() const;
  const std::vector<vm::vec3d>& pointNormals() const;
  vm::vec3d pointNormalAt(size_t index) const;
  bool isCoplanar() const;
  bool isBrushTrackingActive() const;
  bool closed() const;
  const std::optional<vm::plane3d>& plane() const;
  double extrudeHeight() const;
  bool isExtruded() const;
  const CurveBandGeometry& bandGeometry() const;
  const std::vector<CurveSurfacePiece>& surfacePieces() const;
  vm::vec3d activeExtrudeDirection(
    const std::optional<vm::vec3d>& nearPoint = std::nullopt) const;
  size_t builtBrushCount() const;
  size_t skippedBrushCount() const;
  bool needsExtrudeHint() const;
  bool farClickHint() const;
  void setFarClickHint(bool hint);

  bool addPoint(
    const vm::vec3d& point,
    const vm::plane3d& plane,
    std::optional<vm::vec3d> surfaceNormal = std::nullopt);
  bool closeCurve();
  bool resetExtrudeHeight();
  bool removeLastPoint();
  void clearCurve();

  void setExtrudeHeightPreview(double height);
  void commitExtrudeHeight(double previousHeight, double newHeight);
  std::optional<vm::vec3d> pickFlatBand(const vm::ray3d& ray) const;
  std::optional<std::string> groupNameForCreatedBrushes() const;
  bool commitBrushes();

  bool canUndo() const;
  bool canRedo() const;
  const std::string* undoName() const;
  const std::string* redoName() const;
  bool undo();
  bool redo();
  void clearHistory();
  void clearRedoHistory();

private:
  StateSnapshot currentSnapshot() const;
  void applySnapshot(const StateSnapshot& snapshot);
  void pushUndoState(StateSnapshot previousState, std::string actionName);
  void rebuildGeometryAndPreview();
  void rebuildPreviewBrushesOnly();
  void resetAllState();

  bool doActivate() override;
  bool doDeactivate() override;
  void doBrushesWereCreated() override;
};

} // namespace tb::ui
