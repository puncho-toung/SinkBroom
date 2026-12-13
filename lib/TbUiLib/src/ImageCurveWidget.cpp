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

#include "ui/ImageCurveWidget.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace tb::ui
{

ImageCurveWidget::ImageCurveWidget(QWidget* parent)
  : QWidget{parent}
  , m_points{{0.0f, 0.0f}, {1.0f, 1.0f}}
{
  setMinimumSize(140, 120);
  setMaximumHeight(150);
  setToolTip(tr(
    "Tone curve: left-click to add or drag points, right-click an interior point to delete."));
}

const std::vector<img::CurvePoint>& ImageCurveWidget::points() const
{
  return m_points;
}

void ImageCurveWidget::setPoints(std::vector<img::CurvePoint> points)
{
  m_points = std::move(points);
  normalizePoints();
  update();
}

void ImageCurveWidget::resetCurve()
{
  m_points = {{0.0f, 0.0f}, {1.0f, 1.0f}};
  m_dragIndex = -1;
  update();
  emit curveChanged(m_points);
}

QRectF ImageCurveWidget::plotRect() const
{
  return QRectF{rect()}.adjusted(8.0, 8.0, -8.0, -8.0);
}

QPointF ImageCurveWidget::toWidget(const img::CurvePoint& pt) const
{
  const auto r = plotRect();
  return QPointF{
    r.left() + static_cast<qreal>(pt.x) * r.width(),
    r.bottom() - static_cast<qreal>(pt.y) * r.height(),
  };
}

img::CurvePoint ImageCurveWidget::fromWidget(const QPointF& pos) const
{
  const auto r = plotRect();
  const float x = r.width() > 1.0
                    ? static_cast<float>((pos.x() - r.left()) / r.width())
                    : 0.0f;
  const float y = r.height() > 1.0
                    ? static_cast<float>((r.bottom() - pos.y()) / r.height())
                    : 0.0f;
  return img::CurvePoint{std::clamp(x, 0.0f, 1.0f), std::clamp(y, 0.0f, 1.0f)};
}

int ImageCurveWidget::hitTestPoint(const QPointF& pos) const
{
  int bestIdx = -1;
  qreal bestDist2 = 10.0 * 10.0;
  for (size_t i = 0; i < m_points.size(); ++i)
  {
    const auto p = toWidget(m_points[i]);
    const qreal dx = p.x() - pos.x();
    const qreal dy = p.y() - pos.y();
    const qreal d2 = dx * dx + dy * dy;
    if (d2 <= bestDist2)
    {
      bestDist2 = d2;
      bestIdx = static_cast<int>(i);
    }
  }
  return bestIdx;
}

void ImageCurveWidget::normalizePoints()
{
  if (m_points.size() < 2)
  {
    m_points = {{0.0f, 0.0f}, {1.0f, 1.0f}};
    return;
  }
  for (auto& p : m_points)
  {
    p.x = std::clamp(p.x, 0.0f, 1.0f);
    p.y = std::clamp(p.y, 0.0f, 1.0f);
  }
  std::sort(
    m_points.begin(),
    m_points.end(),
    [](const img::CurvePoint& a, const img::CurvePoint& b) { return a.x < b.x; });
  m_points.front().x = 0.0f;
  m_points.back().x = 1.0f;
}

void ImageCurveWidget::paintEvent(QPaintEvent*)
{
  QPainter painter{this};
  painter.setRenderHint(QPainter::Antialiasing, true);

  const auto r = plotRect();
  painter.fillRect(rect(), QColor{28, 30, 35});
  painter.fillRect(r, QColor{20, 22, 26});

  // 4x4 grid
  painter.setPen(QPen{QColor{52, 56, 66}, 1.0});
  for (int i = 1; i < 4; ++i)
  {
    const qreal t = static_cast<qreal>(i) * 0.25;
    painter.drawLine(QPointF{r.left() + t * r.width(), r.top()}, QPointF{r.left() + t * r.width(), r.bottom()});
    painter.drawLine(QPointF{r.left(), r.top() + t * r.height()}, QPointF{r.right(), r.top() + t * r.height()});
  }

  // Identity diagonal
  painter.setPen(QPen{QColor{75, 82, 96}, 1.0, Qt::DashLine});
  painter.drawLine(r.bottomLeft(), r.topRight());

  // Plot monotonic curve from LUT
  const auto lut = img::buildToneCurveLut(m_points);
  QPainterPath path;
  for (size_t i = 0; i < 256; ++i)
  {
    const auto wp = toWidget(img::CurvePoint{static_cast<float>(i) / 255.0f, lut[i]});
    if (i == 0)
    {
      path.moveTo(wp);
    }
    else
    {
      path.lineTo(wp);
    }
  }
  painter.setPen(QPen{QColor{90, 195, 255}, 2.0});
  painter.drawPath(path);

  // Border
  painter.setPen(QPen{QColor{88, 94, 108}, 1.0});
  painter.drawRect(r);

  // Control points
  for (size_t i = 0; i < m_points.size(); ++i)
  {
    const auto wp = toWidget(m_points[i]);
    const bool active = (static_cast<int>(i) == m_dragIndex);
    painter.setBrush(active ? QColor{255, 210, 80} : QColor{235, 240, 248});
    painter.setPen(QPen{QColor{20, 22, 26}, 1.5});
    painter.drawEllipse(wp, active ? 5.0 : 4.0, active ? 5.0 : 4.0);
  }
}

void ImageCurveWidget::mousePressEvent(QMouseEvent* event)
{
  const int hit = hitTestPoint(event->position());
  if (event->button() == Qt::RightButton)
  {
    // Delete interior point only (keep endpoints)
    if (hit > 0 && hit + 1 < static_cast<int>(m_points.size()))
    {
      m_points.erase(m_points.begin() + hit);
      m_dragIndex = -1;
      update();
      emit curveChanged(m_points);
      emit curveEditFinished();
    }
    event->accept();
    return;
  }

  if (event->button() == Qt::LeftButton)
  {
    if (hit >= 0)
    {
      m_dragIndex = hit;
    }
    else if (m_points.size() < 12)
    {
      auto pt = fromWidget(event->position());
      pt.x = std::clamp(pt.x, 0.02f, 0.98f);
      const auto insertIt = std::upper_bound(
        m_points.begin() + 1,
        m_points.end() - 1,
        pt.x,
        [](const float x, const img::CurvePoint& p) { return x < p.x; });
      const auto idx = static_cast<int>(std::distance(m_points.begin(), insertIt));
      m_points.insert(insertIt, pt);
      m_dragIndex = idx;
      emit curveChanged(m_points);
    }
    update();
    event->accept();
    return;
  }

  QWidget::mousePressEvent(event);
}

void ImageCurveWidget::mouseMoveEvent(QMouseEvent* event)
{
  if (m_dragIndex >= 0 && m_dragIndex < static_cast<int>(m_points.size()))
  {
    auto pt = fromWidget(event->position());
    if (m_dragIndex == 0)
    {
      pt.x = 0.0f;
    }
    else if (m_dragIndex + 1 == static_cast<int>(m_points.size()))
    {
      pt.x = 1.0f;
    }
    else
    {
      const float prevX = m_points[static_cast<size_t>(m_dragIndex - 1)].x;
      const float nextX = m_points[static_cast<size_t>(m_dragIndex + 1)].x;
      const float span = std::max(0.0f, nextX - prevX);
      const float margin = std::min(0.02f, span * 0.25f);
      const float lo = prevX + margin;
      const float hi = nextX - margin;
      pt.x = (lo <= hi) ? std::clamp(pt.x, lo, hi) : 0.5f * (prevX + nextX);
    }
    m_points[static_cast<size_t>(m_dragIndex)] = pt;
    update();
    emit curveChanged(m_points);
    event->accept();
    return;
  }
  QWidget::mouseMoveEvent(event);
}

void ImageCurveWidget::mouseReleaseEvent(QMouseEvent* event)
{
  if (event->button() == Qt::LeftButton && m_dragIndex >= 0)
  {
    m_dragIndex = -1;
    update();
    emit curveEditFinished();
    event->accept();
    return;
  }
  QWidget::mouseReleaseEvent(event);
}

} // namespace tb::ui
