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

#include "ui/RadialMenuWidget.h"

#include <QAction>
#include <QApplication>
#include <QEventLoop>
#include <QGuiApplication>
#include <QHideEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QScreen>
#include <QTimer>

#include <algorithm>
#include <cmath>

namespace tb::ui
{
namespace
{

constexpr double Pi = 3.14159265358979323846;
constexpr double TwoPi = 2.0 * Pi;
constexpr int HoverSubmenuDelayMs = 90;

const QString SubmenuStyleSheet = QStringLiteral(
  "QMenu {"
  "  background-color: rgba(28, 31, 37, 242);"
  "  color: #ebeff5;"
  "  border: 1px solid rgba(110, 122, 140, 180);"
  "  border-radius: 6px;"
  "  padding: 4px 2px;"
  "}"
  "QMenu::item {"
  "  padding: 5px 22px 5px 12px;"
  "  border-radius: 4px;"
  "  margin: 1px 3px;"
  "}"
  "QMenu::item:selected {"
  "  background-color: rgba(62, 130, 246, 210);"
  "  color: #ffffff;"
  "}"
  "QMenu::item:disabled {"
  "  color: rgba(160, 168, 180, 120);"
  "}"
  "QMenu::separator {"
  "  height: 1px;"
  "  background: rgba(120, 130, 145, 90);"
  "  margin: 4px 8px;"
  "}");

} // namespace

RadialMenuWidget::RadialMenuWidget(
  std::vector<RadialMenuSector> sectors, QWidget* parent)
  : QWidget{
      parent,
      Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint}
  , m_sectors{std::move(sectors)}
  , m_hoverSubmenuTimer{new QTimer{this}}
{
  setAttribute(Qt::WA_TranslucentBackground, true);
  setMouseTracking(true);
  setFocusPolicy(Qt::StrongFocus);

  const int diameter = static_cast<int>(std::ceil(OuterRadius * 2.0)) + Padding * 2;
  setFixedSize(diameter, diameter);

  m_hoverSubmenuTimer->setSingleShot(true);
  m_hoverSubmenuTimer->setInterval(HoverSubmenuDelayMs);
  connect(
    m_hoverSubmenuTimer,
    &QTimer::timeout,
    this,
    [self = QPointer<RadialMenuWidget>{this}]() {
      if (!self || self->m_closing || !self->isVisible())
      {
        return;
      }
      if (
        self->m_hoveredSector >= 0
        && self->m_hoveredSector < static_cast<int>(self->m_sectors.size())
        && self->m_sectors[static_cast<size_t>(self->m_hoveredSector)].enabled
        && !self->m_sectors[static_cast<size_t>(self->m_hoveredSector)].items.empty()
        && self->m_activeSubmenuSector != self->m_hoveredSector)
      {
        self->openSubmenuForSector(self->m_hoveredSector);
      }
    });
}

RadialMenuWidget::~RadialMenuWidget()
{
  m_closing = true;
  if (m_hoverSubmenuTimer)
  {
    m_hoverSubmenuTimer->stop();
  }
  if (qApp)
  {
    qApp->removeEventFilter(this);
  }
  closeActiveSubmenu();
  if (m_eventLoop && m_eventLoop->isRunning())
  {
    m_eventLoop->quit();
  }
}

QMenu* RadialMenuWidget::activeSubmenu() const
{
  return m_activeSubmenu.data();
}

QPointF RadialMenuWidget::wheelCenter() const
{
  return QPointF{width() * 0.5, height() * 0.5};
}

int RadialMenuWidget::sectorAt(const QPointF& pos) const
{
  if (m_sectors.empty())
  {
    return -1;
  }

  const auto delta = pos - wheelCenter();
  const double dist = std::hypot(delta.x(), delta.y());
  if (dist < InnerRadius || dist > OuterRadius)
  {
    return -1;
  }

  const size_t n = m_sectors.size();
  const double step = TwoPi / static_cast<double>(n);
  // Start sector 0 centered at 12 o'clock (-pi/2) going clockwise in Qt screen coords (+Y down).
  double angle = std::atan2(delta.y(), delta.x()) - (-Pi * 0.5 - step * 0.5);
  angle = std::fmod(angle, TwoPi);
  if (angle < 0.0)
  {
    angle += TwoPi;
  }

  const int idx = static_cast<int>(std::floor(angle / step)) % static_cast<int>(n);
  return idx;
}

QPoint RadialMenuWidget::clampedTopLeftForCenter(
  const QPoint& globalCenter, const QSize& widgetSize, const QRect& availableGeometry)
{
  const int maxX = std::max(
    availableGeometry.left(), availableGeometry.right() - widgetSize.width() + 1);
  const int maxY = std::max(
    availableGeometry.top(), availableGeometry.bottom() - widgetSize.height() + 1);
  const int x = std::clamp(
    globalCenter.x() - widgetSize.width() / 2, availableGeometry.left(), maxX);
  const int y = std::clamp(
    globalCenter.y() - widgetSize.height() / 2, availableGeometry.top(), maxY);
  return QPoint{x, y};
}

void RadialMenuWidget::exec(const QPoint& globalCenter)
{
  if (m_sectors.empty() || m_eventLoop != nullptr)
  {
    return;
  }

  const auto* screen = QGuiApplication::screenAt(globalCenter);
  if (!screen)
  {
    screen = QGuiApplication::primaryScreen();
  }
  const auto avail = screen ? screen->availableGeometry() : QRect{0, 0, 1920, 1080};

  move(clampedTopLeftForCenter(globalCenter, size(), avail));
  m_closing = false;
  m_hoveredSector = -1;
  m_activeSubmenuSector = -1;
  m_pendingCallback = {};

  struct AppFilterGuard
  {
    QPointer<QObject> filter;
    explicit AppFilterGuard(QObject* f)
      : filter{f}
    {
      if (qApp && filter)
      {
        qApp->installEventFilter(filter.data());
      }
    }
    ~AppFilterGuard()
    {
      if (qApp && filter)
      {
        qApp->removeEventFilter(filter.data());
      }
    }
  };

  auto self = QPointer<RadialMenuWidget>{this};
  auto cb = std::function<void()>{};

  {
    const auto filterGuard = AppFilterGuard{this};

    QEventLoop loop;
    m_eventLoop = &loop;
    show();
    raise();
    setFocus(Qt::PopupFocusReason);
    if (!m_closing && isVisible())
    {
      loop.exec();
    }

    if (!self)
    {
      return;
    }

    self->m_eventLoop = nullptr;
    self->m_closing = true;
    if (self->m_hoverSubmenuTimer)
    {
      self->m_hoverSubmenuTimer->stop();
    }
    self->closeActiveSubmenu();
    self->hide();

    cb = std::move(self->m_pendingCallback);
    self->m_pendingCallback = {};
  }

  if (cb)
  {
    cb();
  }
}

bool RadialMenuWidget::triggerSectorForTesting(const int index)
{
  if (index < 0 || index >= static_cast<int>(m_sectors.size()))
  {
    return false;
  }
  const auto& sector = m_sectors[static_cast<size_t>(index)];
  if (!sector.enabled || !sector.callback)
  {
    return false;
  }
  sector.callback();
  return true;
}

void RadialMenuWidget::openSubmenuForTesting(const int sectorIndex)
{
  openSubmenuForSector(sectorIndex);
}

bool RadialMenuWidget::isPointInActiveSubmenuTree(const QPoint& globalPos) const
{
  if (!m_activeSubmenu)
  {
    return false;
  }
  if (m_activeSubmenu->isVisible() && m_activeSubmenu->frameGeometry().contains(globalPos))
  {
    return true;
  }
  for (const auto* childMenu : m_activeSubmenu->findChildren<QMenu*>())
  {
    if (childMenu->isVisible() && childMenu->frameGeometry().contains(globalPos))
    {
      return true;
    }
  }
  return false;
}

bool RadialMenuWidget::eventFilter(QObject* watched, QEvent* event)
{
  if (!watched || !watched->isWidgetType())
  {
    return QWidget::eventFilter(watched, event);
  }

  if (m_closing || !m_activeSubmenu)
  {
    return QWidget::eventFilter(watched, event);
  }

  if (event->type() == QEvent::KeyPress)
  {
    const auto* keyEv = static_cast<const QKeyEvent*>(event);
    if (keyEv->key() == Qt::Key_Escape)
    {
      m_closing = true;
      if (m_hoverSubmenuTimer)
      {
        m_hoverSubmenuTimer->stop();
      }
      QMetaObject::invokeMethod(
        this,
        [self = QPointer<RadialMenuWidget>{this}]() {
          if (self)
          {
            self->finishDismiss();
          }
        },
        Qt::QueuedConnection);
      return true;
    }
  }
  else if (event->type() == QEvent::MouseMove)
  {
    const auto* mouseEv = static_cast<const QMouseEvent*>(event);
    const auto globalPos = mouseEv->globalPosition().toPoint();
    if (isPointInActiveSubmenuTree(globalPos))
    {
      // Cursor entered or moved inside the active submenu: cancel any queued close.
      ++m_submenuGeneration;
      m_hoverSubmenuTimer->stop();
    }
    else
    {
      const auto localPos = QPointF{mapFromGlobal(globalPos)};
      const int idx = sectorAt(localPos);
      if (idx == m_activeSubmenuSector)
      {
        ++m_submenuGeneration;
        m_hoverSubmenuTimer->stop();
      }
      if (idx != m_hoveredSector)
      {
        m_hoveredSector = idx;
        update();
        if (idx >= 0 && idx < static_cast<int>(m_sectors.size()))
        {
          const auto& sector = m_sectors[static_cast<size_t>(idx)];
          if (sector.enabled && !sector.items.empty())
          {
            if (idx != m_activeSubmenuSector)
            {
              m_hoverSubmenuTimer->start();
            }
          }
          else
          {
            m_hoverSubmenuTimer->stop();
            scheduleCloseActiveSubmenu();
          }
        }
        else
        {
          m_hoverSubmenuTimer->stop();
          const auto delta = localPos - wheelCenter();
          if (std::hypot(delta.x(), delta.y()) < InnerRadius)
          {
            scheduleCloseActiveSubmenu();
          }
        }
      }
    }
  }
  else if (event->type() == QEvent::MouseButtonPress)
  {
    const auto* mouseEv = static_cast<const QMouseEvent*>(event);
    const auto btn = mouseEv->button();
    const auto globalPos = mouseEv->globalPosition().toPoint();
    if (!isPointInActiveSubmenuTree(globalPos))
    {
      if (btn != Qt::LeftButton && btn != Qt::RightButton)
      {
        return true;
      }
      const auto localPos = QPointF{mapFromGlobal(globalPos)};
      const int idx = sectorAt(localPos);
      if (idx >= 0 && idx < static_cast<int>(m_sectors.size()))
      {
        const auto& sector = m_sectors[static_cast<size_t>(idx)];
        if (sector.enabled)
        {
          if (!sector.items.empty())
          {
            m_hoveredSector = idx;
            m_hoverSubmenuTimer->stop();
            update();
            if (idx == m_activeSubmenuSector && m_activeSubmenu && m_activeSubmenu->isVisible())
            {
              ++m_submenuGeneration;
              return true;
            }
            const auto expectedGen = m_submenuGeneration;
            QMetaObject::invokeMethod(
              this,
              [self = QPointer<RadialMenuWidget>{this}, idx, expectedGen]() {
                if (
                  self && !self->m_closing && self->isVisible()
                  && self->m_submenuGeneration == expectedGen)
                {
                  self->openSubmenuForSector(idx);
                }
              },
              Qt::QueuedConnection);
          }
          else if (sector.callback)
          {
            m_pendingCallback = sector.callback;
            m_closing = true;
            m_hoverSubmenuTimer->stop();
            QMetaObject::invokeMethod(
              this,
              [self = QPointer<RadialMenuWidget>{this}]() {
                if (self)
                {
                  self->finishDismiss();
                }
              },
              Qt::QueuedConnection);
          }
        }
        return true;
      }

      m_closing = true;
      m_hoverSubmenuTimer->stop();
      QMetaObject::invokeMethod(
        this,
        [self = QPointer<RadialMenuWidget>{this}]() {
          if (self)
          {
            self->finishDismiss();
          }
        },
        Qt::QueuedConnection);
      return true;
    }
  }

  return QWidget::eventFilter(watched, event);
}

void RadialMenuWidget::paintEvent(QPaintEvent*)
{
  QPainter painter{this};
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setRenderHint(QPainter::TextAntialiasing, true);
  painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

  const auto center = wheelCenter();
  const size_t n = m_sectors.size();
  if (n == 0u)
  {
    return;
  }

  const double stepDeg = 360.0 / static_cast<double>(n);
  const double stepRad = TwoPi / static_cast<double>(n);

  const auto outerRect = QRectF{
    center.x() - OuterRadius, center.y() - OuterRadius, OuterRadius * 2.0, OuterRadius * 2.0};
  const auto innerRect = QRectF{
    center.x() - InnerRadius, center.y() - InnerRadius, InnerRadius * 2.0, InnerRadius * 2.0};

  // Subtle ambient shadow ring
  painter.setPen(Qt::NoPen);
  painter.setBrush(QColor{10, 12, 16, 90});
  painter.drawEllipse(center, OuterRadius + 4.0, OuterRadius + 4.0);

  QFont labelFont = font();
  labelFont.setPointSizeF(std::max(8.5, labelFont.pointSizeF() * 0.92));
  labelFont.setWeight(QFont::DemiBold);
  painter.setFont(labelFont);

  for (size_t i = 0u; i < n; ++i)
  {
    const auto& sector = m_sectors[i];
    const bool isHovered =
      static_cast<int>(i) == m_hoveredSector || static_cast<int>(i) == m_activeSubmenuSector;

    // Qt drawArc/arcTo uses counter-clockwise degrees with 0° at 3 o'clock.
    // Sector 0 is centered at 12 o'clock (90°), proceeding clockwise (-stepDeg).
    const double midQtDeg = 90.0 - static_cast<double>(i) * stepDeg;
    const double startQtDeg = midQtDeg + stepDeg * 0.5;
    const double sweepQtDeg = -stepDeg;

    QPainterPath path;
    path.arcMoveTo(outerRect, startQtDeg);
    path.arcTo(outerRect, startQtDeg, sweepQtDeg);
    path.arcTo(innerRect, startQtDeg + sweepQtDeg, -sweepQtDeg);
    path.closeSubpath();

    QColor fillColor;
    if (!sector.enabled)
    {
      fillColor = QColor{26, 29, 34, 185};
    }
    else if (isHovered)
    {
      fillColor = QColor{56, 124, 236, 236};
    }
    else
    {
      fillColor = QColor{30, 34, 42, 224};
    }

    painter.setBrush(fillColor);
    painter.setPen(QPen{QColor{96, 108, 126, isHovered ? 235 : 155}, isHovered ? 1.5 : 1.0});
    painter.drawPath(path);

    // Label + icon positioned along the sector's midpoint radius
    const double midScreenRad = -Pi * 0.5 + static_cast<double>(i) * stepRad;
    const double midRadius = (InnerRadius + OuterRadius) * 0.52;
    const auto labelCenter = QPointF{
      center.x() + std::cos(midScreenRad) * midRadius,
      center.y() + std::sin(midScreenRad) * midRadius};

    const bool hasIcon = !sector.icon.isNull();
    const bool hasSubmenu = !sector.items.empty();
    const QString text = hasSubmenu ? (sector.label + QStringLiteral(" \u25B8")) : sector.label;

    if (hasIcon)
    {
      const int iconSize = 18;
      const auto iconRect = QRect{
        static_cast<int>(std::lround(labelCenter.x() - iconSize * 0.5)),
        static_cast<int>(std::lround(labelCenter.y() - iconSize - 2.0)),
        iconSize,
        iconSize};
      sector.icon.paint(
        &painter, iconRect, Qt::AlignCenter, sector.enabled ? QIcon::Normal : QIcon::Disabled);
    }

    const auto textRect = QRectF{
      labelCenter.x() - 41.0,
      hasIcon ? labelCenter.y() + 1.0 : labelCenter.y() - 18.0,
      82.0,
      36.0};
    painter.setPen(
      !sector.enabled
        ? QColor{150, 158, 170, 120}
        : (isHovered ? QColor{255, 255, 255} : QColor{232, 237, 244}));
    painter.drawText(
      textRect,
      Qt::AlignHCenter | (hasIcon ? Qt::AlignTop : Qt::AlignVCenter) | Qt::TextWordWrap,
      text);
  }

  // Center cancel disc
  painter.setBrush(QColor{22, 25, 31, 236});
  painter.setPen(QPen{QColor{110, 122, 140, 180}, 1.25});
  painter.drawEllipse(center, InnerRadius - 2.0, InnerRadius - 2.0);

  QFont centerFont = font();
  centerFont.setPointSizeF(11.0);
  painter.setFont(centerFont);
  painter.setPen(QColor{185, 194, 208});
  painter.drawText(
    QRectF{center.x() - 16.0, center.y() - 16.0, 32.0, 32.0},
    Qt::AlignCenter,
    QStringLiteral("\u00D7"));
}

void RadialMenuWidget::mouseMoveEvent(QMouseEvent* event)
{
  if (m_closing)
  {
    return;
  }

  const int newHover = sectorAt(event->position());
  if (newHover == m_activeSubmenuSector && m_activeSubmenu)
  {
    ++m_submenuGeneration;
    m_hoverSubmenuTimer->stop();
  }
  if (newHover != m_hoveredSector)
  {
    m_hoveredSector = newHover;
    update();

    if (m_hoveredSector >= 0 && m_hoveredSector < static_cast<int>(m_sectors.size()))
    {
      const auto& sector = m_sectors[static_cast<size_t>(m_hoveredSector)];
      if (sector.enabled && !sector.items.empty())
      {
        if (m_activeSubmenuSector != m_hoveredSector)
        {
          m_hoverSubmenuTimer->start();
        }
      }
      else
      {
        m_hoverSubmenuTimer->stop();
        scheduleCloseActiveSubmenu();
      }
    }
    else
    {
      m_hoverSubmenuTimer->stop();
      const auto delta = event->position() - wheelCenter();
      if (std::hypot(delta.x(), delta.y()) < InnerRadius)
      {
        scheduleCloseActiveSubmenu();
      }
    }
  }
  QWidget::mouseMoveEvent(event);
}

void RadialMenuWidget::mousePressEvent(QMouseEvent* event)
{
  if (m_closing)
  {
    return;
  }

  if (event->button() != Qt::LeftButton && event->button() != Qt::RightButton)
  {
    return;
  }

  if (!rect().contains(event->pos()))
  {
    dismiss();
    return;
  }

  const int idx = sectorAt(event->position());
  if (idx < 0)
  {
    // Center cancel disc or outer transparent margin
    dismiss();
    return;
  }

  const auto& sector = m_sectors[static_cast<size_t>(idx)];
  if (!sector.enabled)
  {
    return;
  }

  if (!sector.items.empty())
  {
    m_hoveredSector = idx;
    m_hoverSubmenuTimer->stop();
    if (idx == m_activeSubmenuSector && m_activeSubmenu && m_activeSubmenu->isVisible())
    {
      ++m_submenuGeneration;
    }
    else
    {
      openSubmenuForSector(idx);
    }
    update();
    return;
  }

  if (sector.callback)
  {
    m_pendingCallback = sector.callback;
    dismiss();
  }
}

void RadialMenuWidget::keyPressEvent(QKeyEvent* event)
{
  if (m_closing)
  {
    return;
  }

  if (event->key() == Qt::Key_Escape)
  {
    dismiss();
    event->accept();
    return;
  }
  QWidget::keyPressEvent(event);
}

void RadialMenuWidget::hideEvent(QHideEvent* event)
{
  QWidget::hideEvent(event);
  if (!m_closing)
  {
    m_closing = true;
    m_hoverSubmenuTimer->stop();
    closeActiveSubmenu();
    if (m_eventLoop && m_eventLoop->isRunning())
    {
      m_eventLoop->quit();
    }
  }
}

QPoint RadialMenuWidget::submenuAnchorGlobalPos(const int sectorIndex) const
{
  const size_t n = m_sectors.size();
  const double stepRad = TwoPi / static_cast<double>(std::max<size_t>(1u, n));
  const double midScreenRad = -Pi * 0.5 + static_cast<double>(sectorIndex) * stepRad;
  const auto center = wheelCenter();
  const auto edgeLocal = QPointF{
    center.x() + std::cos(midScreenRad) * (OuterRadius + 6.0),
    center.y() + std::sin(midScreenRad) * (OuterRadius + 6.0)};
  return mapToGlobal(edgeLocal.toPoint());
}

void RadialMenuWidget::populateQMenu(
  QMenu& menu, const std::vector<RadialMenuAction>& actions)
{
  menu.setStyleSheet(SubmenuStyleSheet);
  for (const auto& item : actions)
  {
    if (item.isSeparator)
    {
      menu.addSeparator();
      continue;
    }

    if (!item.submenu.empty())
    {
      auto* sub = menu.addMenu(item.icon, item.label);
      sub->setEnabled(item.enabled);
      populateQMenu(*sub, item.submenu);
      continue;
    }

    auto* qAct = menu.addAction(item.icon, item.label);
    qAct->setEnabled(item.enabled);
    if (item.checked)
    {
      qAct->setCheckable(true);
      qAct->setChecked(true);
    }
    if (item.callback)
    {
      auto cb = item.callback;
      connect(
        qAct,
        &QAction::triggered,
        this,
        [self = QPointer<RadialMenuWidget>{this}, cb = std::move(cb)]() {
          if (!self || self->m_closing)
          {
            return;
          }
          self->m_pendingCallback = cb;
          self->m_closing = true;
          if (self->m_hoverSubmenuTimer)
          {
            self->m_hoverSubmenuTimer->stop();
          }
          QMetaObject::invokeMethod(
            self.data(),
            [self]() {
              if (self)
              {
                self->finishDismiss();
              }
            },
            Qt::QueuedConnection);
        });
    }
  }
}

void RadialMenuWidget::openSubmenuForSector(const int sectorIndex)
{
  if (m_closing || !isVisible())
  {
    return;
  }

  if (sectorIndex < 0 || sectorIndex >= static_cast<int>(m_sectors.size()))
  {
    return;
  }

  closeActiveSubmenu();

  const auto& sector = m_sectors[static_cast<size_t>(sectorIndex)];
  if (!sector.enabled || sector.items.empty())
  {
    return;
  }

  auto* menu = new QMenu{this};
  populateQMenu(*menu, sector.items);

  ++m_submenuGeneration;
  m_activeSubmenu = menu;
  m_activeSubmenuSector = sectorIndex;

  connect(
    menu,
    &QMenu::aboutToHide,
    this,
    [self = QPointer<RadialMenuWidget>{this}, menuPtr = QPointer<QMenu>{menu}]() {
      if (!self)
      {
        return;
      }
      if (self->m_activeSubmenu == menuPtr)
      {
        self->m_activeSubmenu = nullptr;
        self->m_activeSubmenuSector = -1;
        if (menuPtr)
        {
          menuPtr->disconnect(self.data());
          menuPtr->deleteLater();
        }
        if (!self->m_closing)
        {
          self->update();
        }
      }
    });

  // Compute anchor beside the sector; if on the left half of the wheel, shift left by menu width
  auto anchor = submenuAnchorGlobalPos(sectorIndex);
  const auto menuHint = menu->sizeHint();
  const auto wheelCenterGlobal = mapToGlobal(wheelCenter().toPoint());
  if (anchor.x() < wheelCenterGlobal.x() - 12)
  {
    anchor.setX(anchor.x() - menuHint.width());
  }
  anchor.setY(anchor.y() - menuHint.height() / 4);

  if (const auto* screen = QGuiApplication::screenAt(anchor))
  {
    const auto avail = screen->availableGeometry();
    const int maxX = std::max(avail.left(), avail.right() - menuHint.width() + 1);
    const int maxY = std::max(avail.top(), avail.bottom() - menuHint.height() + 1);
    anchor.setX(std::clamp(anchor.x(), avail.left(), maxX));
    anchor.setY(std::clamp(anchor.y(), avail.top(), maxY));
  }

  menu->popup(anchor);
}

void RadialMenuWidget::closeActiveSubmenu()
{
  ++m_submenuGeneration;
  if (m_activeSubmenu)
  {
    const auto menu = m_activeSubmenu;
    m_activeSubmenu = nullptr;
    m_activeSubmenuSector = -1;
    menu->disconnect(this);
    for (auto* childMenu : menu->findChildren<QMenu*>())
    {
      childMenu->disconnect(this);
      childMenu->hide();
    }
    for (auto* act : menu->findChildren<QAction*>())
    {
      act->disconnect(this);
    }
    menu->hide();
    menu->deleteLater();
    if (!m_closing)
    {
      update();
    }
  }
}

void RadialMenuWidget::scheduleCloseActiveSubmenu()
{
  const auto expectedMenu = m_activeSubmenu;
  const auto expectedGen = m_submenuGeneration;
  if (!expectedMenu)
  {
    return;
  }
  QMetaObject::invokeMethod(
    this,
    [self = QPointer<RadialMenuWidget>{this}, expectedMenu, expectedGen]() {
      if (
        self && !self->m_closing && self->m_submenuGeneration == expectedGen
        && self->m_activeSubmenu == expectedMenu
        && !self->isPointInActiveSubmenuTree(QCursor::pos())
        && self->m_hoveredSector != self->m_activeSubmenuSector)
      {
        self->closeActiveSubmenu();
      }
    },
    Qt::QueuedConnection);
}

void RadialMenuWidget::finishDismiss()
{
  m_closing = true;
  if (m_hoverSubmenuTimer)
  {
    m_hoverSubmenuTimer->stop();
  }
  closeActiveSubmenu();
  hide();
  if (m_eventLoop && m_eventLoop->isRunning())
  {
    m_eventLoop->quit();
  }
}

void RadialMenuWidget::dismiss()
{
  finishDismiss();
}

} // namespace tb::ui
