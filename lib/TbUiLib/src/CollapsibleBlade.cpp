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

#include <QEnterEvent>
#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QList>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPolygonF>
#include <QRectF>
#include <QSettings>
#include <QSizePolicy>
#include <QSplitter>
#include <QStackedLayout>
#include <QToolButton>
#include <QVBoxLayout>

#include "ui/CollapsibleBlade.h"

#include "ui/QStyleUtils.h"
#include "ui/SinkChromeStyle.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace tb::ui
{

VerticalBladeStrip::VerticalBladeStrip(
  const QString& title, QWidget* parent, const BladeEdge edge)
  : QAbstractButton{parent}
  , m_title{title}
  , m_edge{edge}
{
  setCursor(Qt::PointingHandCursor);
  setFocusPolicy(Qt::StrongFocus);
  setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
  setText(title);
  setAccessibleName(title);
  setToolTip(tr("Expand %1 pane").arg(title));
}

const QString& VerticalBladeStrip::title() const
{
  return m_title;
}

void VerticalBladeStrip::setTitle(const QString& title)
{
  if (m_title != title)
  {
    m_title = title;
    setText(title);
    setAccessibleName(title);
    setToolTip(tr("Expand %1 pane").arg(title));
    update();
  }
}

BladeEdge VerticalBladeStrip::edge() const
{
  return m_edge;
}

void VerticalBladeStrip::setEdge(const BladeEdge edge)
{
  if (m_edge != edge)
  {
    m_edge = edge;
    update();
  }
}

int VerticalBladeStrip::bladeWidth() const
{
  return std::max(14, fontMetrics().height() + 4);
}

QSize VerticalBladeStrip::sizeHint() const
{
  return QSize{bladeWidth(), 120};
}

QSize VerticalBladeStrip::minimumSizeHint() const
{
  return QSize{bladeWidth(), 80};
}

void VerticalBladeStrip::enterEvent(QEnterEvent* event)
{
  m_hovered = true;
  update();
  QAbstractButton::enterEvent(event);
}

void VerticalBladeStrip::leaveEvent(QEvent* event)
{
  m_hovered = false;
  update();
  QAbstractButton::leaveEvent(event);
}

void VerticalBladeStrip::changeEvent(QEvent* event)
{
  QAbstractButton::changeEvent(event);
  if (
    event
    && (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange))
  {
    updateGeometry();
    update();
  }
}

void VerticalBladeStrip::paintEvent(QPaintEvent*)
{
  auto painter = QPainter{this};
  painter.setRenderHint(QPainter::Antialiasing, true);

  tb::ui::SurfaceState state{};
  state.enabled = isEnabled();
  state.hovered = m_hovered;
  state.pressed = isDown();
  state.vertical = true;
  tb::ui::SinkChromeStyle::drawSurface(
    painter, QRectF{rect()}, tb::ui::SurfaceRole::BladeStrip, state, this);

  const auto spec = tb::ui::SinkChromeStyle::activeSpec(palette());
  const auto textCol = isEnabled() ? spec.textPrimary : spec.textDisabled;

  const auto fm = fontMetrics();
  const double cx = static_cast<double>(width()) * 0.5;
  const double cy = static_cast<double>(height()) * 0.5;

  const bool isCrescentSpire =
    tb::ui::SinkChromeStyle::activeShape() == tb::ui::ChromeShape::CrescentSpire;
  const auto hoverGlyphCol =
    (std::abs(spec.rimGlow.lightness() - textCol.lightness()) < 30) ? spec.activeBar.top
                                                                    : spec.rimGlow;
  const auto triCol = (isEnabled() && m_hovered) ? hoverGlyphCol : textCol;
  double glyphHalfH = std::clamp(static_cast<double>(fm.height()) * 0.28, 3.5, 6.0);

  if (isCrescentSpire)
  {
    const double maxGlyphWidth = static_cast<double>(width()) - 4.0;
    const double glyphScale = std::clamp((maxGlyphWidth - 2.0) / 13.0, 0.55, 1.15);
    glyphHalfH = 8.5 * glyphScale;
    tb::ui::SinkChromeStyle::drawBladeExpandGlyph(
      painter,
      QPointF{cx, cy},
      maxGlyphWidth,
      m_edge == BladeEdge::Left,
      triCol,
      palette());
  }
  else
  {
    // Simple centered expand triangle pointing into the workspace
    const double triHalfW = glyphHalfH * 0.65;
    auto tri = QPolygonF{};
    if (m_edge == BladeEdge::Left)
    {
      tri << QPointF{cx - triHalfW, cy - glyphHalfH}
          << QPointF{cx + triHalfW, cy}
          << QPointF{cx - triHalfW, cy + glyphHalfH};
    }
    else
    {
      tri << QPointF{cx + triHalfW, cy - glyphHalfH}
          << QPointF{cx - triHalfW, cy}
          << QPointF{cx + triHalfW, cy + glyphHalfH};
    }

    painter.setPen(Qt::NoPen);
    painter.setBrush(triCol);
    painter.drawPolygon(tri);
  }

  // Vertical rotated pane label in the upper section clear of the centered glyph
  // and (under CrescentSpire) the top diamond spire end-cap
  const double topMargin = (isCrescentSpire && height() >= 72) ? 22.0 : 8.0;
  const double gapAboveTri = isCrescentSpire ? 12.0 : 10.0;
  const double maxLabelSpan = std::floor((cy - glyphHalfH - gapAboveTri) - topMargin);
  if (maxLabelSpan >= static_cast<double>(fm.height()))
  {
    auto labelFont = font();
    labelFont.setBold(true);
    painter.setFont(labelFont);
    const auto boldFm = QFontMetrics{labelFont};
    const auto elided =
      boldFm.elidedText(m_title, Qt::ElideRight, static_cast<int>(maxLabelSpan));
    const double textLen = static_cast<double>(boldFm.horizontalAdvance(elided));
    const double baselineY =
      static_cast<double>(boldFm.ascent()) - static_cast<double>(boldFm.height()) * 0.5;

    painter.save();
    if (m_edge == BladeEdge::Left)
    {
      // Bottom-to-top (-90 deg) cleanly inside [topMargin, topMargin + textLen]
      painter.translate(cx, topMargin + textLen);
      painter.rotate(-90.0);
    }
    else
    {
      // Top-to-bottom (+90 deg) cleanly inside [topMargin, topMargin + textLen]
      painter.translate(cx, topMargin);
      painter.rotate(90.0);
    }
    painter.setPen(textCol);
    painter.drawText(QPointF{0.0, baselineY}, elided);
    painter.restore();
  }
}

CollapsibleBladePane::CollapsibleBladePane(
  const QString& title,
  QWidget* content,
  const BladeEdge edge,
  const int expandedMinWidth,
  QWidget* parent)
  : QWidget{parent}
  , m_title{title}
  , m_edge{edge}
  , m_expandedMinWidth{std::max(0, expandedMinWidth)}
  , m_content{content}
{
  setMinimumWidth(m_expandedMinWidth);

  m_expandedWidget = new QWidget{this};
  m_headerWidget = new QWidget{m_expandedWidget};
  m_titleLabel = new QLabel{title, m_headerWidget};
  setEmphasizedStyle(m_titleLabel);

  m_collapseButton = new QToolButton{m_headerWidget};
  m_collapseButton->setObjectName(QStringLiteral("CollapsibleBladePane_collapseButton"));
  m_collapseButton->setArrowType(
    m_edge == BladeEdge::Left ? Qt::LeftArrow : Qt::RightArrow);
  m_collapseButton->setAutoRaise(true);
  m_collapseButton->setFixedSize(20, 20);
  m_collapseButton->setToolTip(tr("Minimize %1 pane").arg(title));

  auto* headerLayout = new QHBoxLayout{m_headerWidget};
  headerLayout->setContentsMargins(6, 2, 4, 2);
  headerLayout->setSpacing(4);
  if (m_edge == BladeEdge::Left)
  {
    headerLayout->addWidget(m_titleLabel, 1);
    headerLayout->addWidget(m_collapseButton, 0);
  }
  else
  {
    headerLayout->addWidget(m_collapseButton, 0);
    headerLayout->addWidget(m_titleLabel, 1);
  }

  auto* expandedLayout = new QVBoxLayout{m_expandedWidget};
  expandedLayout->setContentsMargins(0, 0, 0, 0);
  expandedLayout->setSpacing(0);
  expandedLayout->addWidget(m_headerWidget, 0);
  if (m_content)
  {
    m_content->setParent(m_expandedWidget);
    expandedLayout->addWidget(m_content, 1);
  }

  m_blade = new VerticalBladeStrip{title, this, m_edge};
  m_blade->setObjectName(QStringLiteral("CollapsibleBladePane_bladeStrip"));

  m_stack = new QStackedLayout{this};
  m_stack->setContentsMargins(0, 0, 0, 0);
  m_stack->addWidget(m_expandedWidget);
  m_stack->addWidget(m_blade);
  m_stack->setCurrentWidget(m_expandedWidget);

  connect(m_collapseButton, &QToolButton::clicked, this, [this]() {
    setCollapsed(true);
  });
  connect(m_blade, &QAbstractButton::clicked, this, [this]() {
    setCollapsed(false);
  });
}

bool CollapsibleBladePane::isCollapsed() const
{
  return m_collapsed;
}

void CollapsibleBladePane::setCollapsed(const bool collapsed)
{
  setCollapsedInternal(collapsed, true);
}

bool CollapsibleBladePane::isCollapsible() const
{
  return m_collapsible;
}

void CollapsibleBladePane::setCollapsible(const bool collapsible)
{
  if (m_collapsible == collapsible)
  {
    return;
  }
  m_collapsible = collapsible;
  if (m_collapseButton)
  {
    m_collapseButton->setEnabled(m_collapsible);
    m_collapseButton->setVisible(m_collapsible);
  }
  if (!m_collapsible && m_collapsed)
  {
    setCollapsedInternal(false, false);
  }
}

BladeEdge CollapsibleBladePane::edge() const
{
  return m_edge;
}

VerticalBladeStrip* CollapsibleBladePane::bladeStrip() const
{
  return m_blade;
}

QToolButton* CollapsibleBladePane::collapseButton() const
{
  return m_collapseButton;
}

QWidget* CollapsibleBladePane::contentWidget() const
{
  return m_content;
}

int CollapsibleBladePane::expandedMinWidth() const
{
  return m_expandedMinWidth;
}

int CollapsibleBladePane::collapsedWidth() const
{
  return m_blade ? m_blade->bladeWidth() : std::max(14, fontMetrics().height() + 4);
}

void CollapsibleBladePane::attachToSplitter(
  QSplitter* splitter,
  const int paneIndex,
  const int neighborIndex,
  const int defaultExpandedWidth,
  const QString& settingsKey)
{
  m_splitter = splitter;
  m_paneIndex = paneIndex;
  m_neighborIndex = neighborIndex;
  m_defaultExpandedWidth = std::max(defaultExpandedWidth, m_expandedMinWidth);
  if (m_savedExpandedWidth <= 0)
  {
    m_savedExpandedWidth = m_defaultExpandedWidth;
  }
  m_settingsKey = settingsKey;
}

void CollapsibleBladePane::restoreCollapsedState()
{
  if (m_settingsKey.isEmpty())
  {
    return;
  }
  const auto settings = QSettings{};
  const auto savedW =
    settings.value(m_settingsKey + QStringLiteral("_ExpandedWidth")).toInt();
  const bool hasSavedW = savedW >= m_expandedMinWidth && savedW > collapsedWidth() + 8;
  if (hasSavedW)
  {
    m_savedExpandedWidth = savedW;
  }
  const bool shouldCollapse = settings.value(m_settingsKey, false).toBool();
  if (shouldCollapse && m_collapsible)
  {
    setCollapsedInternal(true, !hasSavedW);
  }
  else if (!shouldCollapse && m_collapsed)
  {
    setCollapsedInternal(false, false);
  }
}

void CollapsibleBladePane::saveCollapsedState() const
{
  if (m_settingsKey.isEmpty())
  {
    return;
  }
  auto settings = QSettings{};
  settings.setValue(m_settingsKey, m_collapsed);
  int savedW = m_savedExpandedWidth;
  if (!m_collapsed && m_splitter && m_paneIndex >= 0)
  {
    const auto sizes = m_splitter->sizes();
    if (m_paneIndex < static_cast<int>(sizes.size()))
    {
      const int liveW = sizes[m_paneIndex];
      if (liveW >= m_expandedMinWidth && liveW > collapsedWidth() + 8)
      {
        savedW = liveW;
      }
    }
  }
  if (savedW > 0)
  {
    settings.setValue(m_settingsKey + QStringLiteral("_ExpandedWidth"), savedW);
  }
}

void CollapsibleBladePane::changeEvent(QEvent* event)
{
  QWidget::changeEvent(event);
  if (
    event
    && (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange))
  {
    applyCollapsedGeometry();
  }
}

void CollapsibleBladePane::setCollapsedInternal(
  const bool collapsed, const bool recordCurrentWidth)
{
  if (collapsed && !m_collapsible)
  {
    return;
  }
  if (m_collapsed == collapsed)
  {
    return;
  }

  const auto prevSizes = m_splitter ? m_splitter->sizes() : QList<int>{};
  const int bw = collapsedWidth();

  m_collapsed = collapsed;
  if (m_expandedWidget)
  {
    m_expandedWidget->setSizePolicy(
      m_collapsed ? QSizePolicy::Ignored : QSizePolicy::Preferred,
      m_collapsed ? QSizePolicy::Ignored : QSizePolicy::Preferred);
  }
  m_stack->setCurrentWidget(
    m_collapsed ? static_cast<QWidget*>(m_blade) : m_expandedWidget);
  applyCollapsedGeometry();

  if (
    m_splitter && m_paneIndex >= 0 && m_neighborIndex >= 0
    && m_paneIndex < static_cast<int>(prevSizes.size())
    && m_neighborIndex < static_cast<int>(prevSizes.size())
    && m_paneIndex != m_neighborIndex
    && (prevSizes[m_paneIndex] + prevSizes[m_neighborIndex]) > 0)
  {
    auto sizes = prevSizes;
    if (m_collapsed)
    {
      const int currentW = sizes[m_paneIndex];
      if (recordCurrentWidth && currentW > bw + 8)
      {
        m_savedExpandedWidth = currentW;
      }
      const int delta = std::max(0, currentW - bw);
      sizes[m_paneIndex] = bw;
      sizes[m_neighborIndex] += delta;
      m_splitter->setSizes(sizes);
    }
    else
    {
      const int targetW = std::max(
        m_savedExpandedWidth > 0 ? m_savedExpandedWidth : m_defaultExpandedWidth,
        m_expandedMinWidth);
      const int currentW = sizes[m_paneIndex];
      const int needed = std::max(0, targetW - currentW);
      const auto* neighbor = m_splitter->widget(m_neighborIndex);
      const int neighborMin = neighbor ? std::max(0, neighbor->minimumWidth()) : 0;
      const int available = std::max(0, sizes[m_neighborIndex] - neighborMin);
      const int take = std::min(needed, available);
      if (take > 0)
      {
        sizes[m_paneIndex] += take;
        sizes[m_neighborIndex] -= take;
        m_splitter->setSizes(sizes);
      }
    }
  }

  emit collapsedChanged(m_collapsed);
}

void CollapsibleBladePane::applyCollapsedGeometry()
{
  if (m_collapsed)
  {
    const auto w = collapsedWidth();
    setMinimumWidth(w);
    setMaximumWidth(w);
  }
  else
  {
    setMinimumWidth(m_expandedMinWidth);
    setMaximumWidth(QWIDGETSIZE_MAX);
  }
  updateGeometry();
}

} // namespace tb::ui
