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

#include <QImage>
#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QWidget>

#include "mdl/HotspotSheet.h"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace tb::ui
{

enum class HotspotPreviewChannel
{
  Colour,
  Normal,
  Rmao,
};

/**
 * Interactive 2D hotspot sheet canvas used inside TextureDoc.
 * Supports wheel zoom about cursor, right/middle pan, right-click context menu,
 * 64-texel snap grid, armed Draw Island mode, plain-drag lasso select, click/Ctrl-click
 * selection, drag-move / Ctrl+drag duplicate-move, edge/corner resize handles,
 * Colour/Normal/RMAO + Mip preview, and drag-drop of materials.
 */
class HotspotSheetCanvas : public QWidget
{
  Q_OBJECT
public:
  enum class DrawTool
  {
    Select,
    DrawRect,
    DrawPolygon,
  };

private:
  enum class DragMode
  {
    None,
    Pan,
    Lasso,
    DrawIsland,
    MoveIslands,
    ResizeIsland,
    MoveVertex,
  };

  enum ResizeEdge : unsigned
  {
    EdgeNone = 0,
    EdgeLeft = 1 << 0,
    EdgeRight = 1 << 1,
    EdgeTop = 1 << 2,
    EdgeBottom = 1 << 3,
  };

  mdl::HotspotSheet m_sheet;
  std::unordered_set<uint32_t> m_selectedIds;
  DrawTool m_drawTool = DrawTool::Select;
  std::vector<vm::vec2i> m_draftPolyVertices;
  vm::vec2i m_hoverSnapTexel{0, 0};
  bool m_hasHoverSnap = false;

  QImage m_baseImage;
  QSize m_baseNativeSize;
  QImage m_mipBaseImage;
  std::unordered_map<std::string, QImage> m_regionImages;
  std::unordered_map<std::string, QSize> m_regionNativeSizes;
  std::unordered_map<std::string, QImage> m_mipRegionImages;
  HotspotPreviewChannel m_channel = HotspotPreviewChannel::Colour;
  int m_mipLevel = 0;

  double m_zoom = 0.25;
  QPointF m_pan{24.0, 24.0};

  DragMode m_dragMode = DragMode::None;
  Qt::MouseButton m_dragButton = Qt::NoButton;
  QPointF m_pressWidgetPos;
  QPointF m_lastWidgetPos;
  QPointF m_pressTexelPos;
  QPointF m_currentTexelPos;
  bool m_panMoved = false;
  bool m_ctrlDuplicateActive = false;
  std::optional<uint32_t> m_ctrlToggleDeselectId;

  uint32_t m_resizeIslandId = 0;
  unsigned m_resizeEdges = EdgeNone;
  mdl::HotspotIsland m_resizeOrigIsland;
  uint32_t m_moveVertexIslandId = 0;
  size_t m_moveVertexIndex = 0;
  mdl::HotspotIsland m_moveVertexOrigIsland;
  std::vector<mdl::HotspotIsland> m_moveOrigIslands;
  std::vector<mdl::HotspotIsland> m_previewIslands;

public:
  explicit HotspotSheetCanvas(QWidget* parent = nullptr);

  void setSheet(const mdl::HotspotSheet& sheet);
  const mdl::HotspotSheet& sheet() const;

  void setSelectedIslandIds(const std::unordered_set<uint32_t>& ids);
  const std::unordered_set<uint32_t>& selectedIslandIds() const;

  void setDrawTool(DrawTool tool);
  DrawTool drawTool() const;

  void setDrawIslandArmed(bool armed);
  bool drawIslandArmed() const;

  const std::vector<vm::vec2i>& draftPolygonVertices() const;
  bool commitDraftPolygon();
  void cancelDraftPolygon();

  void setBaseImage(const QImage& image, const QSize& nativeSize = {});
  void setRegionImages(
    std::unordered_map<std::string, QImage> images,
    std::unordered_map<std::string, QSize> nativeSizes = {});
  void setPreviewChannel(HotspotPreviewChannel channel);
  void setMipLevel(int mipLevel);
  int mipLevel() const { return m_mipLevel; }
  const QImage& cachedMipBaseImage() const { return m_mipBaseImage; }

  void zoomToFit();

signals:
  void drawToolChanged(HotspotSheetCanvas::DrawTool tool);
  void selectionChanged(const std::unordered_set<uint32_t>& selectedIds);
  void islandsCommitted(const std::vector<mdl::HotspotIsland>& islands, const QString& description);
  void islandCreated(const mdl::HotspotIsland& island);
  void duplicateRequested();
  void deleteRequested();
  void splitRequested();
  void setKindRequested(mdl::HotspotIslandKind kind);
  void nudgeRequested(int dx, int dy, bool duplicate);
  void materialDropped(const QString& materialName);
  void materialDroppedOnIsland(uint32_t islandId, const QString& materialName);

protected:
  void paintEvent(QPaintEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void focusOutEvent(QFocusEvent* event) override;
  void dragEnterEvent(QDragEnterEvent* event) override;
  void dropEvent(QDropEvent* event) override;

private:
  void cancelActiveDrag();
  QPointF widgetToTexel(const QPointF& p) const;
  QPointF texelToWidget(const QPointF& t) const;
  vm::vec2i snappedTexelFromWidget(const QPointF& widgetPos) const;
  QRectF islandWidgetRect(const mdl::HotspotIsland& island) const;
  QPolygonF islandWidgetPolygon(const mdl::HotspotIsland& island) const;
  QImage computeMipImage(const QImage& src, const QSize& nativeSize) const;
  void rebuildMipBaseImage();
  void rebuildMipRegionImages();

  unsigned hitTestResizeHandles(const mdl::HotspotIsland& island, const QPointF& widgetPos) const;
  std::optional<size_t> hitTestPolygonVertex(
    const mdl::HotspotIsland& island, const QPointF& widgetPos) const;
  const mdl::HotspotIsland* hitTestIsland(const QPointF& texelPos) const;
  void showContextMenu(const QPoint& globalPos);
};

} // namespace tb::ui
