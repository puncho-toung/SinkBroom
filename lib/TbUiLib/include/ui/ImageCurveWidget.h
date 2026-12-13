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

#include <QWidget>

#include "img/ImageFilters.h"

#include <vector>

namespace tb::ui
{

/**
 * Interactive 2D tone-curve editor widget for Material Assembler per-component filters.
 * Left-click drags an existing control point or adds a new interior point;
 * right-click removes an interior control point.
 */
class ImageCurveWidget : public QWidget
{
  Q_OBJECT
public:
  explicit ImageCurveWidget(QWidget* parent = nullptr);

  const std::vector<img::CurvePoint>& points() const;
  void setPoints(std::vector<img::CurvePoint> points);
  void resetCurve();

signals:
  void curveChanged(const std::vector<img::CurvePoint>& points);
  void curveEditFinished();

protected:
  void paintEvent(QPaintEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;

private:
  QRectF plotRect() const;
  QPointF toWidget(const img::CurvePoint& pt) const;
  img::CurvePoint fromWidget(const QPointF& pos) const;
  int hitTestPoint(const QPointF& pos) const;
  void normalizePoints();

  std::vector<img::CurvePoint> m_points;
  int m_dragIndex = -1;
};

} // namespace tb::ui
