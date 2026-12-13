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

#include "ui/HotspotSheetCanvas.h"
#include "ui/HotspotUiUtils.h"

#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QVarLengthArray>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace tb::ui
{
namespace
{

constexpr double MinZoom = 0.05;
constexpr double MaxZoom = 10.0;
constexpr double HandleHitRadiusPx = 7.0;

QRectF normalizedRect(const QPointF& a, const QPointF& b)
{
  return QRectF{
    std::min(a.x(), b.x()),
    std::min(a.y(), b.y()),
    std::abs(b.x() - a.x()),
    std::abs(b.y() - a.y())};
}

} // namespace

HotspotSheetCanvas::HotspotSheetCanvas(QWidget* parent)
  : QWidget{parent}
{
  setFocusPolicy(Qt::StrongFocus);
  setMouseTracking(true);
  setAcceptDrops(true);
  setMinimumSize(360, 360);
}

void HotspotSheetCanvas::cancelActiveDrag()
{
  m_dragMode = DragMode::None;
  m_dragButton = Qt::NoButton;
  m_previewIslands.clear();
  m_moveOrigIslands.clear();
  m_ctrlDuplicateActive = false;
  m_ctrlToggleDeselectId.reset();
}

void HotspotSheetCanvas::setSheet(const mdl::HotspotSheet& sheet)
{
  cancelActiveDrag();
  m_sheet = sheet;
  auto validIds = std::unordered_set<uint32_t>{};
  validIds.reserve(m_sheet.islands.size());
  for (const auto& isl : m_sheet.islands)
  {
    validIds.insert(isl.id);
  }
  std::erase_if(m_selectedIds, [&](const uint32_t id) { return !validIds.contains(id); });
  update();
}

const mdl::HotspotSheet& HotspotSheetCanvas::sheet() const
{
  return m_sheet;
}

void HotspotSheetCanvas::setSelectedIslandIds(const std::unordered_set<uint32_t>& ids)
{
  if (m_selectedIds == ids)
  {
    return;
  }
  m_selectedIds = ids;
  update();
}

const std::unordered_set<uint32_t>& HotspotSheetCanvas::selectedIslandIds() const
{
  return m_selectedIds;
}

void HotspotSheetCanvas::setDrawTool(const DrawTool tool)
{
  if (m_drawTool == tool)
  {
    return;
  }
  cancelActiveDrag();
  m_drawTool = tool;
  if (tool != DrawTool::DrawPolygon)
  {
    m_draftPolyVertices.clear();
  }
  setCursor(tool == DrawTool::Select ? Qt::ArrowCursor : Qt::CrossCursor);
  emit drawToolChanged(tool);
  update();
}

HotspotSheetCanvas::DrawTool HotspotSheetCanvas::drawTool() const
{
  return m_drawTool;
}

void HotspotSheetCanvas::setDrawIslandArmed(const bool armed)
{
  if (armed)
  {
    setDrawTool(DrawTool::DrawRect);
  }
  else if (m_drawTool == DrawTool::DrawRect)
  {
    setDrawTool(DrawTool::Select);
  }
}

bool HotspotSheetCanvas::drawIslandArmed() const
{
  return m_drawTool == DrawTool::DrawRect;
}

const std::vector<vm::vec2i>& HotspotSheetCanvas::draftPolygonVertices() const
{
  return m_draftPolyVertices;
}

bool HotspotSheetCanvas::commitDraftPolygon()
{
  auto canonical = mdl::canonicalizeHotspotPolygon(m_draftPolyVertices);
  if (!mdl::isSimpleHotspotPolygon(canonical))
  {
    return false;
  }
  auto island = mdl::HotspotIsland{};
  island.id = m_sheet.nextIslandId;
  island.kind = mdl::HotspotIslandKind::Island;
  island.vertices = std::move(canonical);
  island.syncBoundsFromVertices();
  island.seed = mdl::generateRandomHotspotSeed();
  island.name = "Polygon " + std::to_string(island.id);
  m_draftPolyVertices.clear();
  emit islandCreated(island);
  update();
  return true;
}

void HotspotSheetCanvas::cancelDraftPolygon()
{
  if (!m_draftPolyVertices.empty())
  {
    m_draftPolyVertices.clear();
    update();
  }
}

void HotspotSheetCanvas::setBaseImage(const QImage& image, const QSize& nativeSize)
{
  const auto effNative =
    (nativeSize.width() > 0 && nativeSize.height() > 0) ? nativeSize : image.size();
  if (
    image.cacheKey() == m_baseImage.cacheKey() && effNative == m_baseNativeSize
    && image.isNull() == m_baseImage.isNull())
  {
    return;
  }
  m_baseImage = image;
  m_baseNativeSize = effNative;
  rebuildMipBaseImage();
  update();
}

void HotspotSheetCanvas::setRegionImages(
  std::unordered_map<std::string, QImage> images,
  std::unordered_map<std::string, QSize> nativeSizes)
{
  bool unchanged = (images.size() == m_regionImages.size());
  if (unchanged)
  {
    for (const auto& [key, img] : images)
    {
      const auto it = m_regionImages.find(key);
      if (
        it == m_regionImages.end() || it->second.cacheKey() != img.cacheKey()
        || it->second.isNull() != img.isNull())
      {
        unchanged = false;
        break;
      }
      const auto newNsIt = nativeSizes.find(key);
      const auto newNs = (newNsIt != nativeSizes.end() && newNsIt->second.width() > 0
                          && newNsIt->second.height() > 0)
                           ? newNsIt->second
                           : img.size();
      const auto oldNsIt = m_regionNativeSizes.find(key);
      const auto oldNs =
        (oldNsIt != m_regionNativeSizes.end()) ? oldNsIt->second : it->second.size();
      if (newNs != oldNs)
      {
        unchanged = false;
        break;
      }
    }
  }
  if (unchanged)
  {
    return;
  }

  m_regionImages = std::move(images);
  m_regionNativeSizes.clear();
  m_regionNativeSizes.reserve(m_regionImages.size());
  for (const auto& [key, img] : m_regionImages)
  {
    const auto nsIt = nativeSizes.find(key);
    const auto ns = (nsIt != nativeSizes.end() && nsIt->second.width() > 0
                     && nsIt->second.height() > 0)
                      ? nsIt->second
                      : img.size();
    m_regionNativeSizes.emplace(key, ns);
  }
  rebuildMipRegionImages();
  update();
}

void HotspotSheetCanvas::setPreviewChannel(const HotspotPreviewChannel channel)
{
  if (m_channel == channel)
  {
    return;
  }
  m_channel = channel;
  update();
}

void HotspotSheetCanvas::setMipLevel(const int mipLevel)
{
  const int clamped = std::clamp(mipLevel, 0, 4);
  if (m_mipLevel == clamped)
  {
    return;
  }
  m_mipLevel = clamped;
  rebuildMipBaseImage();
  rebuildMipRegionImages();
  update();
}

void HotspotSheetCanvas::zoomToFit()
{
  const double margin = 24.0;
  const double availW = std::max(64.0, static_cast<double>(width()) - 2.0 * margin);
  const double availH = std::max(64.0, static_cast<double>(height()) - 2.0 * margin);
  const double imgW = std::max(1, m_sheet.imageWidth);
  const double imgH = std::max(1, m_sheet.imageHeight);

  m_zoom = std::clamp(std::min(availW / imgW, availH / imgH), MinZoom, MaxZoom);
  m_pan = QPointF{
    (static_cast<double>(width()) - imgW * m_zoom) * 0.5,
    (static_cast<double>(height()) - imgH * m_zoom) * 0.5};
  update();
}

QPointF HotspotSheetCanvas::widgetToTexel(const QPointF& p) const
{
  return QPointF{(p.x() - m_pan.x()) / m_zoom, (p.y() - m_pan.y()) / m_zoom};
}

QPointF HotspotSheetCanvas::texelToWidget(const QPointF& t) const
{
  return QPointF{m_pan.x() + t.x() * m_zoom, m_pan.y() + t.y() * m_zoom};
}

vm::vec2i HotspotSheetCanvas::snappedTexelFromWidget(const QPointF& widgetPos) const
{
  const auto raw = widgetToTexel(widgetPos);
  const int snap = std::max(1, m_sheet.snap);
  const int sx = std::clamp(
    mdl::snapTexelCoord(static_cast<int>(std::lround(raw.x())), snap),
    0,
    m_sheet.imageWidth);
  const int sy = std::clamp(
    mdl::snapTexelCoord(static_cast<int>(std::lround(raw.y())), snap),
    0,
    m_sheet.imageHeight);
  return {sx, sy};
}

QRectF HotspotSheetCanvas::islandWidgetRect(const mdl::HotspotIsland& island) const
{
  const auto tl = texelToWidget(QPointF{static_cast<double>(island.x), static_cast<double>(island.y)});
  const auto br = texelToWidget(QPointF{
    static_cast<double>(island.x + island.width),
    static_cast<double>(island.y + island.height)});
  return QRectF{tl, br};
}

QPolygonF HotspotSheetCanvas::islandWidgetPolygon(const mdl::HotspotIsland& island) const
{
  return hotspotIslandToQPolygonF(
    island, [this](const QPointF& t) { return texelToWidget(t); });
}

QImage HotspotSheetCanvas::computeMipImage(
  const QImage& src, const QSize& nativeSize) const
{
  if (src.isNull() || m_mipLevel <= 0)
  {
    return src;
  }
  const int baseW = nativeSize.width() > 0 ? nativeSize.width() : src.width();
  const int baseH = nativeSize.height() > 0 ? nativeSize.height() : src.height();
  const int mw = std::min(src.width(), std::max(1, baseW >> m_mipLevel));
  const int mh = std::min(src.height(), std::max(1, baseH >> m_mipLevel));
  if (mw == src.width() && mh == src.height())
  {
    return src;
  }
  return src.scaled(mw, mh, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

void HotspotSheetCanvas::rebuildMipBaseImage()
{
  m_mipBaseImage = computeMipImage(m_baseImage, m_baseNativeSize);
}

void HotspotSheetCanvas::rebuildMipRegionImages()
{
  m_mipRegionImages.clear();
  m_mipRegionImages.reserve(m_regionImages.size());
  for (const auto& [key, img] : m_regionImages)
  {
    const auto nsIt = m_regionNativeSizes.find(key);
    const auto ns = (nsIt != m_regionNativeSizes.end()) ? nsIt->second : img.size();
    m_mipRegionImages.emplace(key, computeMipImage(img, ns));
  }
}

unsigned HotspotSheetCanvas::hitTestResizeHandles(
  const mdl::HotspotIsland& island, const QPointF& widgetPos) const
{
  if (island.isPolygon())
  {
    return EdgeNone;
  }
  const auto r = islandWidgetRect(island);
  const bool nearL = std::abs(widgetPos.x() - r.left()) <= HandleHitRadiusPx;
  const bool nearR = std::abs(widgetPos.x() - r.right()) <= HandleHitRadiusPx;
  const bool nearT = std::abs(widgetPos.y() - r.top()) <= HandleHitRadiusPx;
  const bool nearB = std::abs(widgetPos.y() - r.bottom()) <= HandleHitRadiusPx;
  const bool inX =
    widgetPos.x() >= r.left() - HandleHitRadiusPx && widgetPos.x() <= r.right() + HandleHitRadiusPx;
  const bool inY =
    widgetPos.y() >= r.top() - HandleHitRadiusPx && widgetPos.y() <= r.bottom() + HandleHitRadiusPx;

  unsigned edges = EdgeNone;
  if (nearL && inY)
  {
    edges |= EdgeLeft;
  }
  else if (nearR && inY)
  {
    edges |= EdgeRight;
  }
  if (nearT && inX)
  {
    edges |= EdgeTop;
  }
  else if (nearB && inX)
  {
    edges |= EdgeBottom;
  }
  return edges;
}

std::optional<size_t> HotspotSheetCanvas::hitTestPolygonVertex(
  const mdl::HotspotIsland& island, const QPointF& widgetPos) const
{
  if (!island.isPolygon())
  {
    return std::nullopt;
  }
  constexpr double VertexHitRadius = 8.0;
  for (size_t i = 0; i < island.vertices.size(); ++i)
  {
    const auto wp = texelToWidget(QPointF{
      static_cast<double>(island.vertices[i].x()),
      static_cast<double>(island.vertices[i].y())});
    const double dx = widgetPos.x() - wp.x();
    const double dy = widgetPos.y() - wp.y();
    if (dx * dx + dy * dy <= VertexHitRadius * VertexHitRadius)
    {
      return i;
    }
  }
  return std::nullopt;
}

const mdl::HotspotIsland* HotspotSheetCanvas::hitTestIsland(const QPointF& texelPos) const
{
  // Iterate backwards so topmost/latest island wins
  for (auto it = m_sheet.islands.rbegin(); it != m_sheet.islands.rend(); ++it)
  {
    if (
      texelPos.x() < it->x || texelPos.x() > it->x + it->width || texelPos.y() < it->y
      || texelPos.y() > it->y + it->height)
    {
      continue;
    }
    if (it->isPolygon())
    {
      if (mdl::pointInHotspotPolygon({texelPos.x(), texelPos.y()}, it->vertices))
      {
        return &(*it);
      }
    }
    else
    {
      return &(*it);
    }
  }
  return nullptr;
}

void HotspotSheetCanvas::paintEvent(QPaintEvent*)
{
  auto painter = QPainter{this};
  painter.setRenderHint(QPainter::Antialiasing, false);

  // Dark canvas backdrop
  painter.fillRect(rect(), QColor{28, 30, 34});

  const auto sheetRect = QRectF{
    texelToWidget(QPointF{0.0, 0.0}),
    texelToWidget(QPointF{
      static_cast<double>(m_sheet.imageWidth),
      static_cast<double>(m_sheet.imageHeight)})};

  // Checkerboard sheet background
  painter.fillRect(sheetRect, QColor{48, 50, 56});

  // Base image (ONLY for single-source or baked atlas sheets; never in loose multi-source mode)
  if (!m_sheet.looseMode && !m_mipBaseImage.isNull())
  {
    painter.drawImage(sheetRect, m_mipBaseImage);
  }

  // Draw per-region source textures ONLY for loose multi-source sheets
  const auto viewRect = QRectF{rect()};
  const auto& activeIslands =
    !m_previewIslands.empty() ? m_previewIslands : m_sheet.islands;
  if (m_sheet.looseMode)
  {
    for (const auto& island : activeIslands)
    {
      if (island.sourceMaterial.empty())
      {
        continue;
      }
      const auto r = islandWidgetRect(island);
      if (!r.intersects(viewRect))
      {
        continue;
      }
      if (const auto it = m_mipRegionImages.find(island.sourceMaterial);
          it != m_mipRegionImages.end() && !it->second.isNull())
      {
        if (island.isPolygon())
        {
          painter.save();
          QPainterPath clipPath;
          clipPath.addPolygon(islandWidgetPolygon(island));
          clipPath.closeSubpath();
          painter.setClipPath(clipPath);
          painter.drawImage(r, it->second);
          painter.restore();
        }
        else
        {
          painter.drawImage(r, it->second);
        }
      }
    }
  }

  // 64-texel (or sheet.snap) snap grid (viewport-culled and batched)
  const int snap = std::max(1, m_sheet.snap);
  if (snap * m_zoom >= 4.0)
  {
    const auto vis = sheetRect.intersected(viewRect);
    if (!vis.isEmpty())
    {
      const auto tlTex = widgetToTexel(vis.topLeft());
      const auto brTex = widgetToTexel(vis.bottomRight());
      const int minX =
        std::max(0, static_cast<int>(std::floor(tlTex.x() / static_cast<double>(snap))) * snap);
      const int maxX = std::min(
        m_sheet.imageWidth,
        static_cast<int>(std::ceil(brTex.x() / static_cast<double>(snap))) * snap);
      const int minY =
        std::max(0, static_cast<int>(std::floor(tlTex.y() / static_cast<double>(snap))) * snap);
      const int maxY = std::min(
        m_sheet.imageHeight,
        static_cast<int>(std::ceil(brTex.y() / static_cast<double>(snap))) * snap);

      QVarLengthArray<QLineF, 256> gridLines;
      for (int x = minX; x <= maxX; x += snap)
      {
        const double wx = m_pan.x() + static_cast<double>(x) * m_zoom;
        gridLines.append(QLineF{wx, vis.top(), wx, vis.bottom()});
      }
      for (int y = minY; y <= maxY; y += snap)
      {
        const double wy = m_pan.y() + static_cast<double>(y) * m_zoom;
        gridLines.append(QLineF{vis.left(), wy, vis.right(), wy});
      }
      if (!gridLines.isEmpty())
      {
        painter.setPen(QPen{QColor{255, 255, 255, 42}, 1.0});
        painter.drawLines(gridLines.constData(), static_cast<int>(gridLines.size()));
      }
    }
  }

  // Sheet border
  painter.setPen(QPen{QColor{200, 200, 210, 180}, 1.5});
  painter.drawRect(sheetRect);

  // Draw islands (frustum-culled to visible viewport for smooth 4096-sheet performance)
  for (const auto& island : activeIslands)
  {
    const auto r = islandWidgetRect(island);
    if (!r.intersects(viewRect))
    {
      continue;
    }
    const bool selected = m_selectedIds.contains(island.id);
    const bool isTrim = island.kind != mdl::HotspotIslandKind::Island;

    const auto fillColor = selected ? QColor{76, 175, 255, 72}
                           : isTrim ? QColor{255, 193, 7, 44}
                                    : QColor{180, 180, 190, 42};
    const auto borderColor = selected ? QColor{96, 200, 255, 240}
                             : isTrim ? QColor{255, 200, 60, 210}
                                      : QColor{220, 220, 230, 185};

    if (island.isPolygon())
    {
      painter.save();
      painter.setRenderHint(QPainter::Antialiasing, true);
      const auto poly = islandWidgetPolygon(island);
      painter.setBrush(fillColor);
      painter.setPen(QPen{borderColor, selected ? 2.0 : 1.5});
      painter.drawPolygon(poly);

      // Draw draggable vertex handles on selected polygonal islands
      if (selected)
      {
        painter.setBrush(QColor{255, 255, 255, 245});
        painter.setPen(QPen{QColor{20, 90, 160, 255}, 1.5});
        for (const auto& pt : poly)
        {
          painter.drawEllipse(pt, 4.5, 4.5);
        }
      }
      painter.restore();

      if (r.width() >= 42.0 && r.height() >= 20.0)
      {
        const auto label = !island.name.empty()
                             ? QString::fromStdString(island.name)
                             : QString{"#%1 (%2v)"}.arg(island.id).arg(island.vertices.size());
        const auto vc = texelToWidget(hotspotIslandVisualCenterTexel(island));
        const auto labelRect = QRectF{vc.x() - 48.0, vc.y() - 10.0, 96.0, 20.0};
        painter.setPen(QColor{255, 255, 255, 235});
        painter.drawText(labelRect, Qt::AlignCenter, label);
      }
    }
    else
    {
      painter.fillRect(r, fillColor);
      painter.setPen(QPen{borderColor, selected ? 2.0 : 1.25});
      painter.drawRect(r);

      // Label if large enough on screen
      if (r.width() >= 36.0 && r.height() >= 18.0)
      {
        const auto label = !island.name.empty()
                             ? QString::fromStdString(island.name)
                             : QString{"#%1 (%2x%3)"}.arg(island.id).arg(island.width).arg(island.height);
        painter.setPen(QColor{255, 255, 255, 230});
        painter.drawText(r.adjusted(4, 2, -4, -2), Qt::AlignTop | Qt::AlignLeft, label);
      }
    }
  }

  // Draw live Draw-Polygon preview (grid-snapped vertices + rubber-band edge + close target)
  if (m_drawTool == DrawTool::DrawPolygon)
  {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);

    if (!m_draftPolyVertices.empty())
    {
      QPolygonF draftPoly;
      for (const auto& v : m_draftPolyVertices)
      {
        draftPoly.append(
          texelToWidget(QPointF{static_cast<double>(v.x()), static_cast<double>(v.y())}));
      }

      if (m_draftPolyVertices.size() >= 3u)
      {
        const bool validPoly = mdl::isSimpleHotspotPolygon(
          mdl::canonicalizeHotspotPolygon(m_draftPolyVertices));
        painter.setBrush(
          validPoly ? QColor{80, 220, 120, 48} : QColor{230, 80, 80, 48});
        painter.setPen(Qt::NoPen);
        painter.drawPolygon(draftPoly);
      }

      painter.setBrush(Qt::NoBrush);
      painter.setPen(QPen{QColor{90, 240, 130, 240}, 2.0});
      painter.drawPolyline(draftPoly);

      if (m_hasHoverSnap)
      {
        const auto hoverW = texelToWidget(QPointF{
          static_cast<double>(m_hoverSnapTexel.x()),
          static_cast<double>(m_hoverSnapTexel.y())});
        painter.setPen(QPen{QColor{90, 240, 130, 210}, 1.5, Qt::DashLine});
        painter.drawLine(draftPoly.last(), hoverW);
        if (m_draftPolyVertices.size() >= 2u)
        {
          painter.setPen(QPen{QColor{90, 240, 130, 110}, 1.0, Qt::DotLine});
          painter.drawLine(hoverW, draftPoly.first());
        }
      }

      // Draw placed vertices; highlight v[0] as the close target once >= 3 vertices placed
      for (size_t i = 0; i < m_draftPolyVertices.size(); ++i)
      {
        const auto pt = draftPoly[static_cast<int>(i)];
        const bool isCloseTarget = (i == 0 && m_draftPolyVertices.size() >= 3u);
        painter.setBrush(
          isCloseTarget ? QColor{255, 220, 70, 255} : QColor{110, 245, 145, 255});
        painter.setPen(QPen{QColor{15, 25, 20, 255}, 1.5});
        painter.drawEllipse(pt, isCloseTarget ? 6.0 : 4.5, isCloseTarget ? 6.0 : 4.5);
      }
    }

    // Live grid-snapped crosshair cursor marker
    if (m_hasHoverSnap)
    {
      const auto hp = texelToWidget(QPointF{
        static_cast<double>(m_hoverSnapTexel.x()),
        static_cast<double>(m_hoverSnapTexel.y())});
      painter.setBrush(QColor{120, 255, 160, 220});
      painter.setPen(QPen{QColor{20, 40, 28, 255}, 1.2});
      painter.drawEllipse(hp, 3.5, 3.5);
    }

    painter.restore();
  }

  // Draw live Draw-Island preview rectangle
  if (m_dragMode == DragMode::DrawIsland)
  {
    const int x0 = std::clamp(mdl::snapTexelCoord(static_cast<int>(std::round(m_pressTexelPos.x())), snap), 0, m_sheet.imageWidth);
    const int y0 = std::clamp(mdl::snapTexelCoord(static_cast<int>(std::round(m_pressTexelPos.y())), snap), 0, m_sheet.imageHeight);
    const int x1 = std::clamp(mdl::snapTexelCoord(static_cast<int>(std::round(m_currentTexelPos.x())), snap), 0, m_sheet.imageWidth);
    const int y1 = std::clamp(mdl::snapTexelCoord(static_cast<int>(std::round(m_currentTexelPos.y())), snap), 0, m_sheet.imageHeight);
    const auto rx = QRectF{
      texelToWidget(QPointF{static_cast<double>(std::min(x0, x1)), static_cast<double>(std::min(y0, y1))}),
      texelToWidget(QPointF{static_cast<double>(std::max(x0, x1)), static_cast<double>(std::max(y0, y1))})};
    painter.fillRect(rx, QColor{80, 220, 120, 64});
    painter.setPen(QPen{QColor{90, 240, 130, 240}, 2.0, Qt::DashLine});
    painter.drawRect(rx);
    const int rw = std::abs(x1 - x0);
    const int rh = std::abs(y1 - y0);
    if (rx.width() >= 48.0 && rx.height() >= 20.0 && rw > 0 && rh > 0)
    {
      painter.setPen(QColor{230, 255, 235, 240});
      painter.drawText(
        rx.adjusted(4, 2, -4, -2),
        Qt::AlignCenter,
        QString{"%1 x %2"}.arg(rw).arg(rh));
    }
  }
  else if (m_dragMode == DragMode::Lasso)
  {
    const auto lasso = normalizedRect(m_pressWidgetPos, m_lastWidgetPos);
    painter.fillRect(lasso, QColor{100, 180, 255, 40});
    painter.setPen(QPen{QColor{120, 200, 255, 220}, 1.5, Qt::DashLine});
    painter.drawRect(lasso);
  }
}

void HotspotSheetCanvas::wheelEvent(QWheelEvent* event)
{
  const double delta = event->angleDelta().y();
  if (delta == 0.0)
  {
    return;
  }
  const auto cursorPos = event->position();
  const auto before = widgetToTexel(cursorPos);
  const double factor = delta > 0.0 ? 1.1 : (1.0 / 1.1);
  m_zoom = std::clamp(m_zoom * factor, MinZoom, MaxZoom);
  const auto after = texelToWidget(before);
  m_pan += (cursorPos - after);
  update();
  event->accept();
}

void HotspotSheetCanvas::mousePressEvent(QMouseEvent* event)
{
  setFocus();

  if (m_dragMode != DragMode::None)
  {
    if (event->button() == Qt::RightButton && m_dragButton == Qt::LeftButton)
    {
      cancelActiveDrag();
      update();
      event->accept();
    }
    else
    {
      event->ignore();
    }
    return;
  }

  m_pressWidgetPos = event->position();
  m_lastWidgetPos = event->position();
  m_pressTexelPos = widgetToTexel(event->position());
  m_currentTexelPos = m_pressTexelPos;

  if (event->button() == Qt::MiddleButton || event->button() == Qt::RightButton)
  {
    m_dragMode = DragMode::Pan;
    m_dragButton = event->button();
    m_panMoved = false;
    event->accept();
    return;
  }

  if (event->button() != Qt::LeftButton)
  {
    return;
  }

  if (m_drawTool == DrawTool::DrawRect)
  {
    m_dragMode = DragMode::DrawIsland;
    m_dragButton = Qt::LeftButton;
    update();
    event->accept();
    return;
  }

  if (m_drawTool == DrawTool::DrawPolygon)
  {
    const auto snapped = snappedTexelFromWidget(event->position());
    m_hoverSnapTexel = snapped;
    m_hasHoverSnap = true;

    // Close polygon if clicking on/near the first vertex with >= 3 points
    if (m_draftPolyVertices.size() >= 3u)
    {
      const auto v0W = texelToWidget(QPointF{
        static_cast<double>(m_draftPolyVertices.front().x()),
        static_cast<double>(m_draftPolyVertices.front().y())});
      const double dx = event->position().x() - v0W.x();
      const double dy = event->position().y() - v0W.y();
      if (snapped == m_draftPolyVertices.front() || (dx * dx + dy * dy) <= 10.0 * 10.0)
      {
        commitDraftPolygon();
        event->accept();
        return;
      }
    }

    // Avoid consecutive duplicate vertices
    if (m_draftPolyVertices.empty() || m_draftPolyVertices.back() != snapped)
    {
      m_draftPolyVertices.push_back(snapped);
    }
    update();
    event->accept();
    return;
  }

  // Check polygon vertex handles and rect resize handles on currently selected islands first
  for (const auto& island : m_sheet.islands)
  {
    if (!m_selectedIds.contains(island.id))
    {
      continue;
    }
    if (island.isPolygon())
    {
      if (const auto vIdx = hitTestPolygonVertex(island, event->position()))
      {
        m_dragMode = DragMode::MoveVertex;
        m_dragButton = Qt::LeftButton;
        m_moveVertexIslandId = island.id;
        m_moveVertexIndex = *vIdx;
        m_moveVertexOrigIsland = island;
        m_previewIslands = m_sheet.islands;
        event->accept();
        return;
      }
      continue;
    }
    const auto edges = hitTestResizeHandles(island, event->position());
    if (edges != EdgeNone)
    {
      m_dragMode = DragMode::ResizeIsland;
      m_dragButton = Qt::LeftButton;
      m_resizeIslandId = island.id;
      m_resizeEdges = edges;
      m_resizeOrigIsland = island;
      m_previewIslands = m_sheet.islands;
      event->accept();
      return;
    }
  }

  // Check island click / move
  const bool ctrlDown = event->modifiers().testFlag(Qt::ControlModifier);
  if (const auto* hit = hitTestIsland(m_pressTexelPos))
  {
    m_ctrlToggleDeselectId.reset();
    if (ctrlDown)
    {
      if (m_selectedIds.contains(hit->id))
      {
        // Defer toggle-deselect until release so Ctrl+drag duplicates selected islands.
        m_ctrlToggleDeselectId = hit->id;
      }
      else
      {
        m_selectedIds.insert(hit->id);
        emit selectionChanged(m_selectedIds);
      }
      m_ctrlDuplicateActive = true;
    }
    else
    {
      if (!m_selectedIds.contains(hit->id))
      {
        m_selectedIds = {hit->id};
        emit selectionChanged(m_selectedIds);
      }
      m_ctrlDuplicateActive = false;
    }

    if (!m_selectedIds.empty())
    {
      m_dragMode = DragMode::MoveIslands;
      m_dragButton = Qt::LeftButton;
      m_moveOrigIslands = m_sheet.islands;
      m_previewIslands = m_sheet.islands;
    }
    update();
    event->accept();
    return;
  }

  // Plain drag on empty space draws a lasso (D4)
  if (!ctrlDown && !m_selectedIds.empty())
  {
    m_selectedIds.clear();
    emit selectionChanged(m_selectedIds);
  }
  m_dragMode = DragMode::Lasso;
  m_dragButton = Qt::LeftButton;
  update();
  event->accept();
}

void HotspotSheetCanvas::mouseDoubleClickEvent(QMouseEvent* event)
{
  if (event->button() == Qt::LeftButton && m_drawTool == DrawTool::DrawPolygon
      && m_draftPolyVertices.size() >= 3u)
  {
    commitDraftPolygon();
    event->accept();
    return;
  }
  QWidget::mouseDoubleClickEvent(event);
}

void HotspotSheetCanvas::mouseMoveEvent(QMouseEvent* event)
{
  const auto pos = event->position();
  m_currentTexelPos = widgetToTexel(pos);

  if (m_dragMode == DragMode::Pan)
  {
    const auto delta = pos - m_lastWidgetPos;
    if ((pos - m_pressWidgetPos).manhattanLength() > 4.0)
    {
      m_panMoved = true;
    }
    m_pan += delta;
    m_lastWidgetPos = pos;
    update();
    event->accept();
    return;
  }

  if (m_dragMode == DragMode::DrawIsland || m_dragMode == DragMode::Lasso)
  {
    m_lastWidgetPos = pos;
    update();
    event->accept();
    return;
  }

  const int snap = std::max(1, m_sheet.snap);

  if (m_dragMode == DragMode::MoveIslands)
  {
    const int dx = mdl::snapTexelCoord(
      static_cast<int>(std::round(m_currentTexelPos.x() - m_pressTexelPos.x())), snap);
    const int dy = mdl::snapTexelCoord(
      static_cast<int>(std::round(m_currentTexelPos.y() - m_pressTexelPos.y())), snap);

    m_previewIslands = m_moveOrigIslands;
    if (m_ctrlDuplicateActive && (dx != 0 || dy != 0))
    {
      uint32_t nextId = m_sheet.nextIslandId;
      for (const auto& orig : m_moveOrigIslands)
      {
        if (!m_selectedIds.contains(orig.id))
        {
          continue;
        }
        auto copy = orig;
        copy.id = nextId++;
        copy.seed = mdl::generateRandomHotspotSeed();
        const int newX =
          std::clamp(orig.x + dx, 0, std::max(0, m_sheet.imageWidth - orig.width));
        const int newY =
          std::clamp(orig.y + dy, 0, std::max(0, m_sheet.imageHeight - orig.height));
        translateHotspotIsland(copy, newX, newY);
        m_previewIslands.push_back(std::move(copy));
      }
    }
    else
    {
      for (auto& island : m_previewIslands)
      {
        if (!m_selectedIds.contains(island.id))
        {
          continue;
        }
        const int newX =
          std::clamp(island.x + dx, 0, std::max(0, m_sheet.imageWidth - island.width));
        const int newY =
          std::clamp(island.y + dy, 0, std::max(0, m_sheet.imageHeight - island.height));
        translateHotspotIsland(island, newX, newY);
      }
    }
    m_lastWidgetPos = pos;
    update();
    event->accept();
    return;
  }

  if (m_dragMode == DragMode::ResizeIsland)
  {
    const int tx = std::clamp(
      mdl::snapTexelCoord(static_cast<int>(std::round(m_currentTexelPos.x())), snap),
      0,
      m_sheet.imageWidth);
    const int ty = std::clamp(
      mdl::snapTexelCoord(static_cast<int>(std::round(m_currentTexelPos.y())), snap),
      0,
      m_sheet.imageHeight);

    m_previewIslands = m_sheet.islands;
    for (auto& island : m_previewIslands)
    {
      if (island.id != m_resizeIslandId)
      {
        continue;
      }
      int left = m_resizeOrigIsland.x;
      int right = m_resizeOrigIsland.x + m_resizeOrigIsland.width;
      int top = m_resizeOrigIsland.y;
      int bottom = m_resizeOrigIsland.y + m_resizeOrigIsland.height;

      if (m_resizeEdges & EdgeLeft)
      {
        left = std::min(tx, right - snap);
      }
      if (m_resizeEdges & EdgeRight)
      {
        right = std::max(tx, left + snap);
      }
      if (m_resizeEdges & EdgeTop)
      {
        top = std::min(ty, bottom - snap);
      }
      if (m_resizeEdges & EdgeBottom)
      {
        bottom = std::max(ty, top + snap);
      }
      island.x = std::clamp(left, 0, std::max(0, m_sheet.imageWidth - snap));
      island.y = std::clamp(top, 0, std::max(0, m_sheet.imageHeight - snap));
      island.width = std::clamp(
        right - island.x, snap, std::max(snap, m_sheet.imageWidth - island.x));
      island.height = std::clamp(
        bottom - island.y, snap, std::max(snap, m_sheet.imageHeight - island.y));
      break;
    }
    m_lastWidgetPos = pos;
    update();
    event->accept();
    return;
  }

  if (m_dragMode == DragMode::MoveVertex)
  {
    const auto snapped = snappedTexelFromWidget(pos);
    m_previewIslands = m_sheet.islands;
    for (auto& island : m_previewIslands)
    {
      if (island.id == m_moveVertexIslandId && m_moveVertexIndex < island.vertices.size())
      {
        island.vertices[m_moveVertexIndex] = snapped;
        island.syncBoundsFromVertices();
        break;
      }
    }
    m_lastWidgetPos = pos;
    update();
    event->accept();
    return;
  }

  // Live snapped preview while in DrawPolygon mode
  if (m_drawTool == DrawTool::DrawPolygon)
  {
    m_hoverSnapTexel = snappedTexelFromWidget(pos);
    m_hasHoverSnap = true;
    update();
    event->accept();
    return;
  }

  // Hover cursor hint for polygon vertex handles & rect resize handles
  if (m_drawTool == DrawTool::Select)
  {
    bool overVertex = false;
    unsigned hoverEdges = EdgeNone;
    for (const auto& island : m_sheet.islands)
    {
      if (!m_selectedIds.contains(island.id))
      {
        continue;
      }
      if (island.isPolygon())
      {
        if (hitTestPolygonVertex(island, pos).has_value())
        {
          overVertex = true;
          break;
        }
      }
      else
      {
        hoverEdges = hitTestResizeHandles(island, pos);
        if (hoverEdges != EdgeNone)
        {
          break;
        }
      }
    }
    if (overVertex)
    {
      setCursor(Qt::SizeAllCursor);
    }
    else if ((hoverEdges & (EdgeLeft | EdgeRight)) && (hoverEdges & (EdgeTop | EdgeBottom)))
    {
      setCursor(
        ((hoverEdges & EdgeLeft) && (hoverEdges & EdgeTop))
            || ((hoverEdges & EdgeRight) && (hoverEdges & EdgeBottom))
          ? Qt::SizeFDiagCursor
          : Qt::SizeBDiagCursor);
    }
    else if (hoverEdges & (EdgeLeft | EdgeRight))
    {
      setCursor(Qt::SizeHorCursor);
    }
    else if (hoverEdges & (EdgeTop | EdgeBottom))
    {
      setCursor(Qt::SizeVerCursor);
    }
    else
    {
      setCursor(Qt::ArrowCursor);
    }
  }
}

void HotspotSheetCanvas::mouseReleaseEvent(QMouseEvent* event)
{
  if (m_dragMode != DragMode::None && m_dragButton != Qt::NoButton
      && event->button() != m_dragButton)
  {
    event->ignore();
    return;
  }

  const int snap = std::max(1, m_sheet.snap);

  if (m_dragMode == DragMode::Pan)
  {
    const bool openMenu = event->button() == Qt::RightButton && !m_panMoved;
    m_dragMode = DragMode::None;
    m_dragButton = Qt::NoButton;
    if (openMenu)
    {
      if (const auto* hit = hitTestIsland(widgetToTexel(event->position())))
      {
        if (!m_selectedIds.contains(hit->id))
        {
          m_selectedIds = {hit->id};
          emit selectionChanged(m_selectedIds);
        }
      }
      showContextMenu(event->globalPosition().toPoint());
    }
    event->accept();
    return;
  }

  if (m_dragMode == DragMode::DrawIsland)
  {
    const int x0 = std::clamp(
      mdl::snapTexelCoord(static_cast<int>(std::round(m_pressTexelPos.x())), snap),
      0,
      m_sheet.imageWidth);
    const int y0 = std::clamp(
      mdl::snapTexelCoord(static_cast<int>(std::round(m_pressTexelPos.y())), snap),
      0,
      m_sheet.imageHeight);
    const int x1 = std::clamp(
      mdl::snapTexelCoord(static_cast<int>(std::round(m_currentTexelPos.x())), snap),
      0,
      m_sheet.imageWidth);
    const int y1 = std::clamp(
      mdl::snapTexelCoord(static_cast<int>(std::round(m_currentTexelPos.y())), snap),
      0,
      m_sheet.imageHeight);

    const int left = std::min(x0, x1);
    const int top = std::min(y0, y1);
    const int w = std::abs(x1 - x0);
    const int h = std::abs(y1 - y0);
    m_dragMode = DragMode::None;
    m_dragButton = Qt::NoButton;

    if (w >= snap && h >= snap)
    {
      auto island = mdl::HotspotIsland{};
      island.id = m_sheet.nextIslandId;
      island.x = left;
      island.y = top;
      island.width = w;
      island.height = h;
      island.seed = mdl::generateRandomHotspotSeed();
      island.name = "Region " + std::to_string(island.id);
      // Leave sourceMaterial empty: single-source sheets cut sub-rects from
      // sheet.materials.front(), and empty regions on multi-source sheets await a material.
      emit islandCreated(island);
    }
    update();
    event->accept();
    return;
  }

  if (m_dragMode == DragMode::Lasso)
  {
    const auto lasso = normalizedRect(m_pressWidgetPos, m_lastWidgetPos);
    if (lasso.width() > 3.0 || lasso.height() > 3.0)
    {
      auto nextSel = event->modifiers().testFlag(Qt::ControlModifier)
                       ? m_selectedIds
                       : std::unordered_set<uint32_t>{};
      for (const auto& island : m_sheet.islands)
      {
        const bool hit = island.isPolygon()
                           ? islandWidgetPolygon(island).intersects(QPolygonF{lasso})
                           : lasso.intersects(islandWidgetRect(island));
        if (hit)
        {
          nextSel.insert(island.id);
        }
      }
      m_selectedIds = std::move(nextSel);
      emit selectionChanged(m_selectedIds);
    }
    m_dragMode = DragMode::None;
    m_dragButton = Qt::NoButton;
    update();
    event->accept();
    return;
  }

  if (m_dragMode == DragMode::MoveIslands)
  {
    const auto committed = std::move(m_previewIslands);
    m_previewIslands.clear();
    m_moveOrigIslands.clear();
    m_dragMode = DragMode::None;
    m_dragButton = Qt::NoButton;
    const bool wasDuplicate = m_ctrlDuplicateActive;
    m_ctrlDuplicateActive = false;
    const auto deferredDeselect = m_ctrlToggleDeselectId;
    m_ctrlToggleDeselectId.reset();
    if (!committed.empty() && committed != m_sheet.islands)
    {
      if (wasDuplicate && committed.size() > m_sheet.islands.size())
      {
        auto dupIds = std::unordered_set<uint32_t>{};
        for (size_t i = m_sheet.islands.size(); i < committed.size(); ++i)
        {
          dupIds.insert(committed[i].id);
        }
        m_selectedIds = std::move(dupIds);
      }
      emit islandsCommitted(
        committed,
        wasDuplicate ? tr("Duplicate & Move Regions") : tr("Move Regions"));
      if (wasDuplicate)
      {
        emit selectionChanged(m_selectedIds);
      }
    }
    else if (deferredDeselect.has_value())
    {
      m_selectedIds.erase(*deferredDeselect);
      emit selectionChanged(m_selectedIds);
    }
    update();
    event->accept();
    return;
  }

  if (m_dragMode == DragMode::ResizeIsland)
  {
    const auto committed = std::move(m_previewIslands);
    m_previewIslands.clear();
    m_dragMode = DragMode::None;
    m_dragButton = Qt::NoButton;
    if (!committed.empty() && committed != m_sheet.islands)
    {
      emit islandsCommitted(committed, tr("Resize Region"));
    }
    update();
    event->accept();
    return;
  }

  if (m_dragMode == DragMode::MoveVertex)
  {
    auto committed = std::move(m_previewIslands);
    m_previewIslands.clear();
    m_dragMode = DragMode::None;
    m_dragButton = Qt::NoButton;
    bool validCommit = !committed.empty() && committed != m_sheet.islands;
    if (validCommit)
    {
      for (auto& island : committed)
      {
        if (island.id == m_moveVertexIslandId)
        {
          auto canonical = mdl::canonicalizeHotspotPolygon(island.vertices);
          if (!mdl::isSimpleHotspotPolygon(canonical))
          {
            validCommit = false;
            break;
          }
          island.vertices = std::move(canonical);
          island.syncBoundsFromVertices();
          break;
        }
      }
    }
    if (validCommit)
    {
      emit islandsCommitted(committed, tr("Move Polygon Vertex"));
    }
    update();
    event->accept();
    return;
  }
}

void HotspotSheetCanvas::keyPressEvent(QKeyEvent* event)
{
  const int step = std::max(1, m_sheet.snap);
  const bool ctrl = event->modifiers().testFlag(Qt::ControlModifier);

  if (event->key() == Qt::Key_Home)
  {
    zoomToFit();
    event->accept();
    return;
  }
  if (
    (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
    && m_drawTool == DrawTool::DrawPolygon && m_draftPolyVertices.size() >= 3u)
  {
    commitDraftPolygon();
    event->accept();
    return;
  }
  if (event->key() == Qt::Key_Escape)
  {
    if (!m_draftPolyVertices.empty())
    {
      m_draftPolyVertices.clear();
      update();
    }
    else if (m_dragMode != DragMode::None)
    {
      cancelActiveDrag();
      update();
    }
    else if (m_drawTool != DrawTool::Select)
    {
      setDrawTool(DrawTool::Select);
    }
    else if (!m_selectedIds.empty())
    {
      m_selectedIds.clear();
      emit selectionChanged(m_selectedIds);
      update();
    }
    event->accept();
    return;
  }
  if (event->key() == Qt::Key_Backspace && !m_draftPolyVertices.empty())
  {
    m_draftPolyVertices.pop_back();
    update();
    event->accept();
    return;
  }
  if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace)
  {
    if (!m_selectedIds.empty())
    {
      emit deleteRequested();
      event->accept();
      return;
    }
  }
  if (ctrl && event->key() == Qt::Key_D)
  {
    if (!m_selectedIds.empty())
    {
      emit duplicateRequested();
      event->accept();
      return;
    }
  }
  if (ctrl && event->key() == Qt::Key_A)
  {
    m_selectedIds.clear();
    for (const auto& island : m_sheet.islands)
    {
      m_selectedIds.insert(island.id);
    }
    emit selectionChanged(m_selectedIds);
    update();
    event->accept();
    return;
  }

  if (!m_selectedIds.empty())
  {
    if (event->key() == Qt::Key_Left)
    {
      emit nudgeRequested(-step, 0, ctrl);
      event->accept();
      return;
    }
    if (event->key() == Qt::Key_Right)
    {
      emit nudgeRequested(step, 0, ctrl);
      event->accept();
      return;
    }
    if (event->key() == Qt::Key_Up)
    {
      emit nudgeRequested(0, -step, ctrl);
      event->accept();
      return;
    }
    if (event->key() == Qt::Key_Down)
    {
      emit nudgeRequested(0, step, ctrl);
      event->accept();
      return;
    }
  }

  QWidget::keyPressEvent(event);
}

void HotspotSheetCanvas::focusOutEvent(QFocusEvent* event)
{
  if (m_dragMode != DragMode::None)
  {
    cancelActiveDrag();
    update();
  }
  QWidget::focusOutEvent(event);
}

void HotspotSheetCanvas::dragEnterEvent(QDragEnterEvent* event)
{
  if (event->mimeData()->hasText() && !event->mimeData()->text().trimmed().isEmpty())
  {
    event->acceptProposedAction();
  }
}

void HotspotSheetCanvas::dropEvent(QDropEvent* event)
{
  if (event->mimeData()->hasText())
  {
    const auto text = event->mimeData()->text().trimmed();
    if (!text.isEmpty())
    {
      if (m_sheet.looseMode)
      {
        if (const auto* hit = hitTestIsland(widgetToTexel(event->position())))
        {
          emit materialDroppedOnIsland(hit->id, text);
          event->acceptProposedAction();
          return;
        }
      }
      emit materialDropped(text);
      event->acceptProposedAction();
    }
  }
}

void HotspotSheetCanvas::showContextMenu(const QPoint& globalPos)
{
  auto menu = QMenu{this};
  if (m_drawTool == DrawTool::DrawPolygon && !m_draftPolyVertices.empty())
  {
    auto* completeAct = menu.addAction(tr("Complete Polygon (Enter)"));
    completeAct->setEnabled(
      m_draftPolyVertices.size() >= 3u
      && mdl::isSimpleHotspotPolygon(mdl::canonicalizeHotspotPolygon(m_draftPolyVertices)));
    connect(completeAct, &QAction::triggered, this, [this]() { commitDraftPolygon(); });

    connect(menu.addAction(tr("Undo Last Vertex (Backspace)")), &QAction::triggered, this, [this]() {
      if (!m_draftPolyVertices.empty())
      {
        m_draftPolyVertices.pop_back();
        update();
      }
    });
    connect(menu.addAction(tr("Cancel Polygon (Esc)")), &QAction::triggered, this, [this]() {
      cancelDraftPolygon();
    });
    menu.exec(globalPos);
    return;
  }

  const bool hasSel = !m_selectedIds.empty();
  bool anyPolySelected = false;
  for (const auto& isl : m_sheet.islands)
  {
    if (m_selectedIds.contains(isl.id) && isl.isPolygon())
    {
      anyPolySelected = true;
      break;
    }
  }

  auto* dupAct = menu.addAction(tr("Duplicate"));
  dupAct->setEnabled(hasSel);
  connect(dupAct, &QAction::triggered, this, &HotspotSheetCanvas::duplicateRequested);

  auto* delAct = menu.addAction(tr("Delete"));
  delAct->setEnabled(hasSel);
  connect(delAct, &QAction::triggered, this, &HotspotSheetCanvas::deleteRequested);

  auto* splitAct = menu.addAction(tr("Split into Rows && Columns..."));
  splitAct->setEnabled(m_selectedIds.size() == 1u && !anyPolySelected);
  connect(splitAct, &QAction::triggered, this, &HotspotSheetCanvas::splitRequested);

  auto* kindMenu = menu.addMenu(tr("Set Kind"));
  kindMenu->setEnabled(hasSel && !anyPolySelected);
  connect(kindMenu->addAction(tr("Island")), &QAction::triggered, this, [this]() {
    emit setKindRequested(mdl::HotspotIslandKind::Island);
  });
  connect(
    kindMenu->addAction(tr("Tiling Trim (Horizontal / U)")),
    &QAction::triggered,
    this,
    [this]() { emit setKindRequested(mdl::HotspotIslandKind::TrimU); });
  connect(
    kindMenu->addAction(tr("Tiling Trim (Vertical / V)")),
    &QAction::triggered,
    this,
    [this]() { emit setKindRequested(mdl::HotspotIslandKind::TrimV); });

  menu.addSeparator();
  connect(menu.addAction(tr("Zoom to Fit")), &QAction::triggered, this, &HotspotSheetCanvas::zoomToFit);

  menu.exec(globalPos);
}

} // namespace tb::ui
