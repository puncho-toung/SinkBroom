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
#include <QColor>
#include <QEventLoop>
#include <QFontMetricsF>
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
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace tb::ui
{
namespace
{

constexpr double Pi = 3.14159265358979323846;
constexpr double TwoPi = 2.0 * Pi;
// 120° South gap centered at 6 o'clock (+pi/2) spans [pi/6, 5*pi/6];
// upper/side arc spans 240° (4*pi/3) clockwise from +150° (5*pi/6) to +30° (pi/6).
// Lowest wedge vertices sit at cy + OuterRadius * sin(30°) = cy + 73px, keeping the
// 6 o'clock Quick Access box completely clear of every wedge across N = 2..8.
constexpr double UpperArcStartRad = 5.0 * Pi / 6.0;
constexpr double UpperArcSpanRad = 4.0 * Pi / 3.0;
constexpr double QuickAccessTopOffset = RadialMenuWidget::OuterRadius * 0.5;
constexpr int HoverSubmenuDelayMs = 90;
constexpr double QuickAccessMinWidth = 220.0;
constexpr double QuickAccessMaxWidth = 248.0;

struct RadialMenuColors
{
  QColor wheelShadow;
  QColor panelShadow;
  QColor sectorFill;
  QColor sectorDisabledFill;
  QColor sectorHoverFill;
  QColor sectorActiveToolFill;
  QColor sectorBorder;
  QColor sectorHoverBorder;
  QColor sectorActiveToolBorder;
  QColor accent;
  QColor text;
  QColor highlightedText;
  QColor disabledText;
  QColor centerFill;
  QColor centerBorder;
  QColor centerText;
  QColor panelFill;
  QColor panelBorder;
  QColor rowHoverFill;
  QColor separator;
  QColor scrollIndicator;
  QColor menuBg;
  QColor menuBorder;
  QColor menuCheckedBg;
  QColor menuSelectedBg;
};

QColor withAlpha(QColor color, const int alpha)
{
  color.setAlpha(std::clamp(alpha, 0, 255));
  return color;
}

QColor blendColor(const QColor& a, const QColor& b, const double t)
{
  const double clamped = std::clamp(t, 0.0, 1.0);
  const auto lerpChannel = [clamped](const int ca, const int cb) {
    return std::clamp(
      static_cast<int>(std::lround(
        static_cast<double>(ca) * (1.0 - clamped) + static_cast<double>(cb) * clamped)),
      0,
      255);
  };
  return QColor{
    lerpChannel(a.red(), b.red()),
    lerpChannel(a.green(), b.green()),
    lerpChannel(a.blue(), b.blue()),
    lerpChannel(a.alpha(), b.alpha())};
}

double relativeLuminance(const QColor& color)
{
  const auto linearize = [](const double channel) {
    return channel <= 0.03928 ? channel / 12.92
                              : std::pow((channel + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * linearize(color.redF()) + 0.7152 * linearize(color.greenF())
         + 0.0722 * linearize(color.blueF());
}

double wcagContrastRatio(const QColor& a, const QColor& b)
{
  const double l1 = relativeLuminance(a);
  const double l2 = relativeLuminance(b);
  return (std::max(l1, l2) + 0.05) / (std::min(l1, l2) + 0.05);
}

RadialMenuColors radialMenuColors(const QPalette& pal)
{
  const QColor window = pal.color(QPalette::Active, QPalette::Window);
  const bool isDark = window.isValid() && window.lightness() < 128;

  const QColor palHighlight = pal.color(QPalette::Active, QPalette::Highlight);
  const QColor palAccent = pal.color(QPalette::Active, QPalette::Accent);

  QColor surface;
  QColor deepSurface;
  QColor borderBase;
  QColor highlight;
  QColor accentBase;
  QColor text;
  QColor highlightedText;
  QColor disabledText;

  if (isDark)
  {
    const QColor base = pal.color(QPalette::Active, QPalette::Base);
    surface = window;
    deepSurface = (base.isValid() && base.lightness() < 128) ? base : window.darker(125);

    const QColor rawText = pal.color(QPalette::Active, QPalette::WindowText);
    text = (rawText.isValid() && rawText.lightness() >= 140)
             ? rawText
             : QColor{240, 240, 240};

    const QColor rawHighlightedText =
      pal.color(QPalette::Active, QPalette::HighlightedText);
    const QColor candidateText =
      rawHighlightedText.isValid() ? rawHighlightedText : QColor{255, 255, 255};

    if (
      palHighlight.isValid() && palHighlight.lightness() > 25
      && wcagContrastRatio(palHighlight, candidateText) >= 4.0)
    {
      highlight = palHighlight;
      highlightedText = candidateText;
    }
    else if (
      palHighlight.isValid() && palHighlight.lightness() > 25
      && wcagContrastRatio(palHighlight, QColor{255, 255, 255}) >= 4.0)
    {
      highlight = palHighlight;
      highlightedText = QColor{255, 255, 255};
    }
    else
    {
      highlight = QColor{56, 124, 236};
      highlightedText = QColor{255, 255, 255};
    }

    const QColor rawDisabled = pal.color(QPalette::Disabled, QPalette::WindowText);
    disabledText = (rawDisabled.isValid() && rawDisabled != text)
                     ? withAlpha(rawDisabled, 215)
                     : withAlpha(text, 130);

    const QColor mid = pal.color(QPalette::Active, QPalette::Mid);
    const bool hasContrastingMid =
      mid.isValid() && mid.lightness() > surface.lightness() + 25;
    borderBase = hasContrastingMid ? mid : blendColor(surface, text, 0.36);

    const bool hasDistinctAccent =
      palAccent.isValid() && palAccent != highlight
      && palAccent.lightness() > surface.lightness() + 35;
    accentBase = hasDistinctAccent ? palAccent : highlight.lighter(125);
  }
  else if (palAccent.isValid() && palAccent.lightness() < 64)
  {
    // Custom light-surface / dark-ink theme (e.g. Ossuary): render the wheel in the
    // theme's own dirty-bone surfaces so un-inverted dark SVG icons stay high-contrast.
    const QColor base = pal.color(QPalette::Active, QPalette::Base);
    surface = window;
    deepSurface = (base.isValid() && base.lightness() >= 128) ? base : window.lighter(106);

    const QColor rawText = pal.color(QPalette::Active, QPalette::WindowText);
    text = (rawText.isValid() && rawText.lightness() < 100) ? rawText : QColor{22, 18, 20};

    const QColor rawHighlightedText =
      pal.color(QPalette::Active, QPalette::HighlightedText);
    const QColor candidateText =
      rawHighlightedText.isValid() ? rawHighlightedText : QColor{240, 232, 216};

    if (
      palHighlight.isValid()
      && wcagContrastRatio(palHighlight, candidateText) >= 4.0)
    {
      highlight = palHighlight;
      highlightedText = candidateText;
    }
    else
    {
      highlight = QColor{133, 31, 40};
      highlightedText = QColor{240, 232, 216};
    }

    const QColor rawDisabled = pal.color(QPalette::Disabled, QPalette::WindowText);
    disabledText = (rawDisabled.isValid() && rawDisabled != text)
                     ? withAlpha(rawDisabled, 215)
                     : withAlpha(text, 145);

    const QColor mid = pal.color(QPalette::Active, QPalette::Mid);
    borderBase = (mid.isValid() && mid.lightness() < surface.lightness() - 35)
                   ? mid
                   : blendColor(surface, text, 0.55);
    accentBase = highlight;
  }
  else
  {
    // Light System theme: keep a crisp dark-slate translucent overlay so the radial menu
    // stays high-contrast and legible over 3D viewports.
    surface = QColor{30, 34, 42};
    deepSurface = QColor{24, 27, 34};
    borderBase = QColor{110, 122, 140};
    text = QColor{235, 239, 245};
    highlightedText = QColor{255, 255, 255};
    disabledText = QColor{150, 158, 170, 135};

    highlight =
      (palHighlight.isValid()
       && wcagContrastRatio(palHighlight, highlightedText) >= 4.0)
        ? palHighlight
        : QColor{56, 124, 236};
    accentBase =
      (palAccent.isValid() && palAccent != highlight && palAccent.lightness() >= 80)
        ? palAccent
        : highlight.lighter(125);
  }

  auto c = RadialMenuColors{};
  c.wheelShadow = withAlpha(deepSurface.darker(260), 100);
  c.panelShadow = withAlpha(deepSurface.darker(280), 120);
  c.sectorFill = withAlpha(surface, 230);
  c.sectorDisabledFill = withAlpha(deepSurface, 192);
  c.sectorHoverFill = withAlpha(highlight, 236);
  c.sectorActiveToolFill = withAlpha(blendColor(surface, highlight, 0.30), 234);
  c.sectorBorder = withAlpha(borderBase, 175);
  c.sectorHoverBorder = withAlpha(accentBase, 238);
  c.sectorActiveToolBorder = withAlpha(accentBase, 225);
  c.accent = accentBase;
  c.text = text;
  c.highlightedText = highlightedText;
  c.disabledText = disabledText;
  c.centerFill = withAlpha(deepSurface, 238);
  c.centerBorder = withAlpha(borderBase, 195);
  c.centerText = withAlpha(text, 215);
  c.panelFill = withAlpha(deepSurface, 242);
  c.panelBorder = withAlpha(borderBase, 200);
  c.rowHoverFill = withAlpha(highlight, 228);
  c.separator = withAlpha(borderBase, 110);
  c.scrollIndicator = withAlpha(accentBase, 210);
  c.menuBg = withAlpha(deepSurface, 242);
  c.menuBorder = withAlpha(borderBase, 200);
  c.menuCheckedBg = withAlpha(highlight, 70);
  c.menuSelectedBg = withAlpha(highlight, 222);
  return c;
}

QString cssRgba(const QColor& color)
{
  return QStringLiteral("rgba(%1, %2, %3, %4)")
    .arg(color.red())
    .arg(color.green())
    .arg(color.blue())
    .arg(color.alpha());
}

QString buildSubmenuStyleSheet(const QPalette& pal)
{
  const auto c = radialMenuColors(pal);
  return QStringLiteral(
           "QMenu {"
           "  background-color: %1;"
           "  color: %2;"
           "  border: 1px solid %3;"
           "  border-radius: 6px;"
           "  padding: 4px 2px;"
           "}"
           "QMenu::item {"
           "  padding: 5px 24px 5px 28px;"
           "  border-radius: 4px;"
           "  margin: 1px 3px;"
           "}"
           "QMenu::icon {"
           "  padding-left: 6px;"
           "}"
           "QMenu::indicator {"
           "  width: 14px;"
           "  height: 14px;"
           "  margin-left: 4px;"
           "}"
           "QMenu::item:checked {"
           "  background-color: %4;"
           "  color: %2;"
           "}"
           "QMenu::item:selected,"
           "QMenu::item:checked:selected {"
           "  background-color: %6;"
           "  color: %5;"
           "}"
           "QMenu::item:disabled {"
           "  color: %7;"
           "}"
           "QMenu::separator {"
           "  height: 1px;"
           "  background: %8;"
           "  margin: 4px 8px;"
           "}")
    .arg(
      cssRgba(c.menuBg),
      cssRgba(c.text),
      cssRgba(c.menuBorder),
      cssRgba(c.menuCheckedBg),
      cssRgba(c.highlightedText),
      cssRgba(c.menuSelectedBg),
      cssRgba(c.disabledText),
      cssRgba(c.separator));
}

} // namespace

RadialMenuWidget::RadialMenuWidget(
  std::vector<RadialMenuSector> sectors, QWidget* parent)
  : RadialMenuWidget{std::move(sectors), std::vector<RadialMenuAction>{}, parent}
{
}

RadialMenuWidget::RadialMenuWidget(
  std::vector<RadialMenuSector> sectors,
  std::vector<RadialMenuAction> quickAccessItems,
  QWidget* parent)
  : QWidget{
      parent,
      Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint}
  , m_sectors{std::move(sectors)}
  , m_quickAccessItems{std::move(quickAccessItems)}
  , m_hoverSubmenuTimer{new QTimer{this}}
{
  setAttribute(Qt::WA_TranslucentBackground, true);
  setMouseTracking(true);
  setFocusPolicy(Qt::StrongFocus);

  m_labelFont = font();
  m_labelFont.setPointSizeF(std::max(8.5, m_labelFont.pointSizeF() * 0.92));
  m_labelFont.setWeight(QFont::DemiBold);

  m_centerFont = font();
  m_centerFont.setPointSizeF(11.0);

  m_qaFont = font();
  m_qaFont.setPointSizeF(std::max(8.5, m_qaFont.pointSizeF() * 0.94));
  m_qaFont.setWeight(QFont::Medium);

  const int wheelDiameter = static_cast<int>(std::ceil(OuterRadius * 2.0)) + Padding * 2;
  int totalWidth = wheelDiameter;
  int totalHeight = wheelDiameter;

  if (!m_quickAccessItems.empty())
  {
    const QFontMetricsF fm{m_qaFont};

    double maxTextWidth = 0.0;
    for (const auto& item : m_quickAccessItems)
    {
      if (!item.isSeparator)
      {
        maxTextWidth = std::max(maxTextWidth, fm.horizontalAdvance(item.label));
      }
    }
    // Left pad (10) + icon (16) + gap (8) + label + checkmark reserve (18) + right pad (10)
    m_quickAccessWidth =
      std::clamp(maxTextWidth + 62.0, QuickAccessMinWidth, QuickAccessMaxWidth);

    m_elidedQuickAccessLabels.resize(m_quickAccessItems.size());
    const double rowWidth = m_quickAccessWidth - 8.0;
    for (size_t i = 0u; i < m_quickAccessItems.size(); ++i)
    {
      const auto& item = m_quickAccessItems[i];
      if (!item.isSeparator)
      {
        const double textLeftOffset = item.icon.isNull() ? 10.0 : 30.0;
        const double textRightInset = item.checked ? 22.0 : 8.0;
        const double availWidth =
          std::max(0.0, rowWidth - textLeftOffset - textRightInset);
        m_elidedQuickAccessLabels[i] =
          fm.elidedText(item.label, Qt::ElideRight, availWidth);
      }
    }

    const double qaBottom =
      Padding + OuterRadius + QuickAccessTopOffset + QuickAccessPanelGap
      + quickAccessPanelHeight();
    totalWidth =
      std::max(wheelDiameter, static_cast<int>(std::ceil(m_quickAccessWidth)) + Padding * 2);
    totalHeight = std::max(wheelDiameter, static_cast<int>(std::ceil(qaBottom)) + Padding);
  }

  setFixedSize(totalWidth, totalHeight);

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
  return QPointF{width() * 0.5, static_cast<double>(Padding) + OuterRadius};
}

double RadialMenuWidget::quickAccessContentHeight() const
{
  if (m_quickAccessItems.empty())
  {
    return 0.0;
  }
  double h = QuickAccessPanelPaddingY * 2.0;
  for (const auto& item : m_quickAccessItems)
  {
    h += item.isSeparator ? QuickAccessSeparatorHeight : QuickAccessRowHeight;
  }
  return h;
}

double RadialMenuWidget::quickAccessPanelHeight() const
{
  const double contentHeight = quickAccessContentHeight();
  if (contentHeight <= 0.0)
  {
    return 0.0;
  }
  const double maxHeight =
    QuickAccessPanelPaddingY * 2.0
    + static_cast<double>(MaxVisibleQuickAccessRows) * QuickAccessRowHeight;
  return std::min(contentHeight, maxHeight);
}

double RadialMenuWidget::quickAccessMaxScroll() const
{
  return std::max(0.0, quickAccessContentHeight() - quickAccessPanelHeight());
}

bool RadialMenuWidget::scrollQuickAccessBy(const double deltaY)
{
  const double maxScroll = quickAccessMaxScroll();
  if (maxScroll <= 0.0)
  {
    return false;
  }
  const double nextScroll = std::clamp(m_quickAccessScrollY + deltaY, 0.0, maxScroll);
  if (std::abs(nextScroll - m_quickAccessScrollY) < 0.01)
  {
    return false;
  }
  m_quickAccessScrollY = nextScroll;
  return true;
}

QRectF RadialMenuWidget::quickAccessRect() const
{
  if (m_quickAccessItems.empty())
  {
    return QRectF{};
  }
  const auto center = wheelCenter();
  const double panelHeight = quickAccessPanelHeight();
  const double top = center.y() + QuickAccessTopOffset + QuickAccessPanelGap;
  const double left = center.x() - m_quickAccessWidth * 0.5;
  return QRectF{left, top, m_quickAccessWidth, panelHeight};
}

int RadialMenuWidget::quickAccessRowAt(const QPointF& pos) const
{
  if (m_quickAccessItems.empty())
  {
    return -1;
  }
  const auto panelRect = quickAccessRect();
  if (!panelRect.contains(pos))
  {
    return -1;
  }
  const double clipTop = panelRect.top() + QuickAccessPanelPaddingY;
  const double clipBottom = panelRect.bottom() - QuickAccessPanelPaddingY;
  if (pos.y() < clipTop || pos.y() >= clipBottom)
  {
    return -1;
  }

  double y = clipTop - m_quickAccessScrollY;
  for (size_t i = 0u; i < m_quickAccessItems.size(); ++i)
  {
    const auto& item = m_quickAccessItems[i];
    const double rowH =
      item.isSeparator ? QuickAccessSeparatorHeight : QuickAccessRowHeight;
    if (pos.y() >= y && pos.y() < y + rowH)
    {
      return item.isSeparator ? -1 : static_cast<int>(i);
    }
    y += rowH;
  }
  return -1;
}

RadialMenuWidget::SectorAngles RadialMenuWidget::sectorAngles(const size_t index) const
{
  const size_t n = std::max<size_t>(1u, m_sectors.size());
  if (m_quickAccessItems.empty())
  {
    const double step = TwoPi / static_cast<double>(n);
    const double start = -Pi * 0.5 - step * 0.5 + static_cast<double>(index) * step;
    return SectorAngles{start, step, start + step * 0.5};
  }

  const double step = UpperArcSpanRad / static_cast<double>(n);
  const double start = UpperArcStartRad + static_cast<double>(index) * step;
  return SectorAngles{start, step, start + step * 0.5};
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
  if (m_quickAccessItems.empty())
  {
    const double step = TwoPi / static_cast<double>(n);
    // Start sector 0 centered at 12 o'clock (-pi/2) going clockwise in Qt screen coords (+Y down).
    double angle = std::atan2(delta.y(), delta.x()) - (-Pi * 0.5 - step * 0.5);
    angle = std::fmod(angle, TwoPi);
    if (angle < 0.0)
    {
      angle += TwoPi;
    }

    return static_cast<int>(std::floor(angle / step)) % static_cast<int>(n);
  }

  // Reserve 120° South gap [pi/6, 5*pi/6]; distribute N wedges clockwise over [5*pi/6, 5*pi/6 + 4*pi/3].
  double angle = std::atan2(delta.y(), delta.x()) - UpperArcStartRad;
  angle = std::fmod(angle, TwoPi);
  if (angle < 0.0)
  {
    angle += TwoPi;
  }
  if (angle >= UpperArcSpanRad)
  {
    return -1;
  }

  const double step = UpperArcSpanRad / static_cast<double>(n);
  return std::min(static_cast<int>(std::floor(angle / step)), static_cast<int>(n) - 1);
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

QPoint RadialMenuWidget::clampedTopLeftForWheelCenter(
  const QPoint& globalCenter,
  const QPointF& wheelCenterOffset,
  const QSize& widgetSize,
  const QRect& availableGeometry)
{
  const int maxX = std::max(
    availableGeometry.left(), availableGeometry.right() - widgetSize.width() + 1);
  const int maxY = std::max(
    availableGeometry.top(), availableGeometry.bottom() - widgetSize.height() + 1);
  const int x = std::clamp(
    globalCenter.x() - static_cast<int>(std::lround(wheelCenterOffset.x())),
    availableGeometry.left(),
    maxX);
  const int y = std::clamp(
    globalCenter.y() - static_cast<int>(std::lround(wheelCenterOffset.y())),
    availableGeometry.top(),
    maxY);
  return QPoint{x, y};
}

void RadialMenuWidget::exec(const QPoint& globalCenter)
{
  if ((m_sectors.empty() && m_quickAccessItems.empty()) || m_eventLoop != nullptr)
  {
    return;
  }

  const auto* screen = QGuiApplication::screenAt(globalCenter);
  if (!screen)
  {
    screen = QGuiApplication::primaryScreen();
  }
  const auto avail = screen ? screen->availableGeometry() : QRect{0, 0, 1920, 1080};

  const auto wc = wheelCenter();
  const auto unclampedTopLeft = QPoint{
    globalCenter.x() - static_cast<int>(std::lround(wc.x())),
    globalCenter.y() - static_cast<int>(std::lround(wc.y()))};
  const auto clampedTopLeft = clampedTopLeftForWheelCenter(globalCenter, wc, size(), avail);
  move(clampedTopLeft);

  m_closing = false;
  m_closeSubmenuPending = false;
  m_quickAccessScrollY = 0.0;
  m_openedShifted = (clampedTopLeft != unclampedTopLeft);
  m_pointerMovedSinceShow = false;
  m_openGlobalPos = globalCenter;
  m_hoveredSector = -1;
  m_hoveredQuickAccess = -1;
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

bool RadialMenuWidget::triggerQuickAccessForTesting(const int index)
{
  if (index < 0 || index >= static_cast<int>(m_quickAccessItems.size()))
  {
    return false;
  }
  const auto& item = m_quickAccessItems[static_cast<size_t>(index)];
  if (item.isSeparator || !item.enabled || !item.callback)
  {
    return false;
  }
  item.callback();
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
    if (!m_pointerMovedSinceShow && (globalPos - m_openGlobalPos).manhattanLength() >= 3)
    {
      m_pointerMovedSinceShow = true;
    }
    if (m_openedShifted && !m_pointerMovedSinceShow)
    {
      return QWidget::eventFilter(watched, event);
    }
    if (isPointInActiveSubmenuTree(globalPos))
    {
      // Cursor entered or moved inside the active submenu: cancel any queued close.
      ++m_submenuGeneration;
      m_closeSubmenuPending = false;
      m_hoverSubmenuTimer->stop();
    }
    else
    {
      const auto localPos = QPointF{mapFromGlobal(globalPos)};
      const int qaIdx = quickAccessRowAt(localPos);
      if (qaIdx >= 0 || quickAccessRect().contains(localPos))
      {
        if (
          m_hoveredQuickAccess != qaIdx || m_hoveredSector != -1
          || (m_activeSubmenu != nullptr && !m_closeSubmenuPending))
        {
          m_hoveredQuickAccess = qaIdx;
          m_hoveredSector = -1;
          m_hoverSubmenuTimer->stop();
          scheduleCloseActiveSubmenu();
          update();
        }
        return QWidget::eventFilter(watched, event);
      }

      if (m_hoveredQuickAccess != -1)
      {
        m_hoveredQuickAccess = -1;
        update();
      }

      const int idx = sectorAt(localPos);
      if (idx == m_activeSubmenuSector)
      {
        ++m_submenuGeneration;
        m_closeSubmenuPending = false;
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
  else if (event->type() == QEvent::Wheel)
  {
    const auto* wheelEv = static_cast<const QWheelEvent*>(event);
    const auto globalPos = wheelEv->globalPosition().toPoint();
    if (!isPointInActiveSubmenuTree(globalPos))
    {
      const auto localPos = QPointF{mapFromGlobal(globalPos)};
      if (quickAccessRect().contains(localPos) && quickAccessMaxScroll() > 0.0)
      {
        const double angleY = static_cast<double>(wheelEv->angleDelta().y());
        const double deltaY =
          angleY != 0.0
            ? (-angleY / 120.0 * QuickAccessRowHeight * 2.0)
            : (-static_cast<double>(wheelEv->pixelDelta().y()));
        if (scrollQuickAccessBy(deltaY))
        {
          m_hoveredQuickAccess = quickAccessRowAt(localPos);
          update();
        }
        return true;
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
      if (m_openedShifted && !m_pointerMovedSinceShow)
      {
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
      const auto localPos = QPointF{mapFromGlobal(globalPos)};
      const int qaIdx = quickAccessRowAt(localPos);
      if (qaIdx >= 0 && qaIdx < static_cast<int>(m_quickAccessItems.size()))
      {
        const auto& item = m_quickAccessItems[static_cast<size_t>(qaIdx)];
        if (item.enabled && item.callback)
        {
          m_pendingCallback = item.callback;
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
        return true;
      }
      if (quickAccessRect().contains(localPos))
      {
        return true;
      }

      const int idx = sectorAt(localPos);
      if (idx >= 0 && idx < static_cast<int>(m_sectors.size()))
      {
        const auto& sector = m_sectors[static_cast<size_t>(idx)];
        if (sector.enabled)
        {
          if (!sector.items.empty())
          {
            m_hoveredSector = idx;
            m_hoveredQuickAccess = -1;
            m_hoverSubmenuTimer->stop();
            update();
            if (idx == m_activeSubmenuSector && m_activeSubmenu && m_activeSubmenu->isVisible())
            {
              ++m_submenuGeneration;
              m_closeSubmenuPending = false;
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

  const auto colors = radialMenuColors(palette());
  const auto center = wheelCenter();
  const size_t n = m_sectors.size();
  const auto qaPanelRect = quickAccessRect();

  if (n > 0u)
  {
    const auto outerRect = QRectF{
      center.x() - OuterRadius,
      center.y() - OuterRadius,
      OuterRadius * 2.0,
      OuterRadius * 2.0};
    const auto innerRect = QRectF{
      center.x() - InnerRadius,
      center.y() - InnerRadius,
      InnerRadius * 2.0,
      InnerRadius * 2.0};

    // Subtle ambient shadow behind the radial wheel
    painter.setPen(Qt::NoPen);
    painter.setBrush(colors.wheelShadow);
    if (m_quickAccessItems.empty())
    {
      painter.drawEllipse(center, OuterRadius + 4.0, OuterRadius + 4.0);
    }
    else
    {
      const double shadowOuter = OuterRadius + 4.0;
      const double shadowInner = std::max(0.0, InnerRadius - 2.0);
      const auto shadowOuterRect = QRectF{
        center.x() - shadowOuter,
        center.y() - shadowOuter,
        shadowOuter * 2.0,
        shadowOuter * 2.0};
      const auto shadowInnerRect = QRectF{
        center.x() - shadowInner,
        center.y() - shadowInner,
        shadowInner * 2.0,
        shadowInner * 2.0};
      const double startQtDeg = -UpperArcStartRad * (180.0 / Pi);
      const double sweepQtDeg = -UpperArcSpanRad * (180.0 / Pi);
      QPainterPath shadowPath;
      shadowPath.arcMoveTo(shadowOuterRect, startQtDeg);
      shadowPath.arcTo(shadowOuterRect, startQtDeg, sweepQtDeg);
      shadowPath.arcTo(shadowInnerRect, startQtDeg + sweepQtDeg, -sweepQtDeg);
      shadowPath.closeSubpath();
      painter.drawPath(shadowPath);
    }

    painter.setFont(m_labelFont);

    for (size_t i = 0u; i < n; ++i)
    {
      const auto& sector = m_sectors[i];
      const bool isHovered =
        static_cast<int>(i) == m_hoveredSector || static_cast<int>(i) == m_activeSubmenuSector;

      const auto angles = sectorAngles(i);
      const double startQtDeg = -angles.startScreenRad * (180.0 / Pi);
      const double sweepQtDeg = -angles.stepRad * (180.0 / Pi);

      QPainterPath path;
      path.arcMoveTo(outerRect, startQtDeg);
      path.arcTo(outerRect, startQtDeg, sweepQtDeg);
      path.arcTo(innerRect, startQtDeg + sweepQtDeg, -sweepQtDeg);
      path.closeSubpath();

      QColor fillColor;
      if (!sector.enabled)
      {
        fillColor = colors.sectorDisabledFill;
      }
      else if (isHovered)
      {
        fillColor = colors.sectorHoverFill;
      }
      else if (sector.hasActiveTool)
      {
        fillColor = colors.sectorActiveToolFill;
      }
      else
      {
        fillColor = colors.sectorFill;
      }

      painter.setBrush(fillColor);
      painter.setPen(QPen{
        sector.hasActiveTool && !isHovered
          ? colors.sectorActiveToolBorder
          : (isHovered ? colors.sectorHoverBorder : colors.sectorBorder),
        (isHovered || sector.hasActiveTool) ? 1.5 : 1.0});
      painter.drawPath(path);

      if (sector.hasActiveTool && sector.enabled)
      {
        const double accentR = InnerRadius + 4.5;
        const auto accentRect = QRectF{
          center.x() - accentR, center.y() - accentR, accentR * 2.0, accentR * 2.0};
        QPainterPath accentArc;
        const double padDeg = std::min(4.0, std::abs(sweepQtDeg) * 0.12);
        accentArc.arcMoveTo(accentRect, startQtDeg - padDeg);
        accentArc.arcTo(accentRect, startQtDeg - padDeg, sweepQtDeg + 2.0 * padDeg);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen{
          isHovered ? withAlpha(colors.highlightedText, 235) : withAlpha(colors.accent, 235),
          2.5,
          Qt::SolidLine,
          Qt::RoundCap});
        painter.drawPath(accentArc);
      }

      // Label + icon positioned along the sector's midpoint radius, clipped to the wedge
      const double midRadius = (InnerRadius + OuterRadius) * 0.52;
      const double labelAngle = angles.midScreenRad;
      const auto labelCenter = QPointF{
        center.x() + std::cos(labelAngle) * midRadius,
        center.y() + std::sin(labelAngle) * midRadius};

      const bool hasIcon = !sector.icon.isNull();
      const bool hasSubmenu = !sector.items.empty();
      const QString text =
        hasSubmenu ? (sector.label + QStringLiteral(" \u25B8")) : sector.label;
      const double chordWidth = 2.0 * midRadius * std::sin(angles.stepRad * 0.5);
      const double textWidth = std::min(82.0, std::max(46.0, chordWidth - 6.0));

      painter.save();
      painter.setClipPath(path);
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
        labelCenter.x() - textWidth * 0.5,
        hasIcon ? labelCenter.y() + 1.0 : labelCenter.y() - 18.0,
        textWidth,
        36.0};
      painter.setPen(
        !sector.enabled
          ? colors.disabledText
          : (isHovered ? colors.highlightedText : colors.text));
      painter.drawText(
        textRect,
        Qt::AlignHCenter | (hasIcon ? Qt::AlignTop : Qt::AlignVCenter) | Qt::TextWordWrap,
        text);
      painter.restore();
    }

    // Center cancel disc
    painter.setBrush(colors.centerFill);
    painter.setPen(QPen{colors.centerBorder, 1.25});
    painter.drawEllipse(center, InnerRadius - 2.0, InnerRadius - 2.0);

    painter.setFont(m_centerFont);
    painter.setPen(colors.centerText);
    painter.drawText(
      QRectF{center.x() - 16.0, center.y() - 16.0, 32.0, 32.0},
      Qt::AlignCenter,
      QStringLiteral("\u00D7"));
  }

  // 6 o'clock Quick Access Dropdown Panel
  if (!qaPanelRect.isNull())
  {
    // Subtle panel shadow
    painter.setPen(Qt::NoPen);
    painter.setBrush(colors.panelShadow);
    painter.drawRoundedRect(qaPanelRect.adjusted(-2.0, -1.0, 2.0, 3.0), 10.0, 10.0);

    // Translucent dark backdrop with subtle accent border
    painter.setBrush(colors.panelFill);
    painter.setPen(QPen{colors.panelBorder, 1.2});
    painter.drawRoundedRect(qaPanelRect, 8.0, 8.0);

    painter.setFont(m_qaFont);

    const auto innerClip = qaPanelRect.adjusted(
      2.0, QuickAccessPanelPaddingY, -2.0, -QuickAccessPanelPaddingY);
    painter.save();
    painter.setClipRect(innerClip);

    double y = innerClip.top() - m_quickAccessScrollY;
    for (size_t i = 0u; i < m_quickAccessItems.size(); ++i)
    {
      const auto& item = m_quickAccessItems[i];
      const double rowH =
        item.isSeparator ? QuickAccessSeparatorHeight : QuickAccessRowHeight;
      if (y + rowH < innerClip.top() || y > innerClip.bottom())
      {
        y += rowH;
        continue;
      }

      if (item.isSeparator)
      {
        const double lineY = y + QuickAccessSeparatorHeight * 0.5;
        painter.setPen(QPen{colors.separator, 1.0});
        painter.drawLine(
          QPointF{qaPanelRect.left() + 10.0, lineY},
          QPointF{qaPanelRect.right() - 10.0, lineY});
        y += QuickAccessSeparatorHeight;
        continue;
      }

      const auto rowRect = QRectF{
        qaPanelRect.left() + 4.0,
        y + 1.0,
        qaPanelRect.width() - 8.0,
        QuickAccessRowHeight - 2.0};
      const bool isHovered = static_cast<int>(i) == m_hoveredQuickAccess && item.enabled;

      if (isHovered)
      {
        painter.setPen(Qt::NoPen);
        painter.setBrush(colors.rowHoverFill);
        painter.drawRoundedRect(rowRect, 5.0, 5.0);
      }

      double textLeft = rowRect.left() + 10.0;
      if (!item.icon.isNull())
      {
        const int iconSize = 15;
        const auto iconRect = QRect{
          static_cast<int>(std::lround(rowRect.left() + 8.0)),
          static_cast<int>(std::lround(rowRect.center().y() - iconSize * 0.5)),
          iconSize,
          iconSize};
        item.icon.paint(
          &painter,
          iconRect,
          Qt::AlignCenter,
          item.enabled ? QIcon::Normal : QIcon::Disabled,
          item.checked ? QIcon::On : QIcon::Off);
        textLeft = rowRect.left() + 30.0;
      }

      const double textRight = item.checked ? (rowRect.right() - 22.0) : (rowRect.right() - 8.0);
      const auto textRect = QRectF{
        textLeft,
        rowRect.top(),
        std::max(0.0, textRight - textLeft),
        rowRect.height()};
      painter.setPen(
        !item.enabled
          ? colors.disabledText
          : (isHovered ? colors.highlightedText : colors.text));
      const QString& elidedLabel =
        i < m_elidedQuickAccessLabels.size() ? m_elidedQuickAccessLabels[i] : item.label;
      painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, elidedLabel);

      if (item.checked)
      {
        const auto checkRect =
          QRectF{rowRect.right() - 20.0, rowRect.top(), 16.0, rowRect.height()};
        painter.setPen(
          !item.enabled
            ? colors.disabledText
            : (isHovered ? colors.highlightedText : colors.accent));
        painter.drawText(checkRect, Qt::AlignCenter, QStringLiteral("\u2713"));
      }

      y += QuickAccessRowHeight;
    }
    painter.restore();

    const double maxScroll = quickAccessMaxScroll();
    if (maxScroll > 0.5)
    {
      painter.setPen(colors.scrollIndicator);
      if (m_quickAccessScrollY > 0.5)
      {
        painter.drawText(
          QRectF{qaPanelRect.left(), qaPanelRect.top(), qaPanelRect.width(), QuickAccessPanelPaddingY + 5.0},
          Qt::AlignHCenter | Qt::AlignTop,
          QStringLiteral("\u25B4"));
      }
      if (m_quickAccessScrollY < maxScroll - 0.5)
      {
        painter.drawText(
          QRectF{
            qaPanelRect.left(),
            qaPanelRect.bottom() - QuickAccessPanelPaddingY - 5.0,
            qaPanelRect.width(),
            QuickAccessPanelPaddingY + 5.0},
          Qt::AlignHCenter | Qt::AlignBottom,
          QStringLiteral("\u25BE"));
      }
    }
  }
}

void RadialMenuWidget::mouseMoveEvent(QMouseEvent* event)
{
  if (m_closing)
  {
    return;
  }

  const auto globalPos = event->globalPosition().toPoint();
  if (!m_pointerMovedSinceShow && (globalPos - m_openGlobalPos).manhattanLength() >= 3)
  {
    m_pointerMovedSinceShow = true;
  }
  if (m_openedShifted && !m_pointerMovedSinceShow)
  {
    QWidget::mouseMoveEvent(event);
    return;
  }

  const auto pos = event->position();
  const int newQaHover = quickAccessRowAt(pos);
  if (newQaHover >= 0 || quickAccessRect().contains(pos))
  {
    if (
      newQaHover != m_hoveredQuickAccess || m_hoveredSector != -1
      || (m_activeSubmenu != nullptr && !m_closeSubmenuPending))
    {
      m_hoveredQuickAccess = newQaHover;
      m_hoveredSector = -1;
      m_hoverSubmenuTimer->stop();
      scheduleCloseActiveSubmenu();
      update();
    }
    QWidget::mouseMoveEvent(event);
    return;
  }

  if (m_hoveredQuickAccess != -1)
  {
    m_hoveredQuickAccess = -1;
    update();
  }

  const int newHover = sectorAt(pos);
  if (newHover == m_activeSubmenuSector && m_activeSubmenu)
  {
    ++m_submenuGeneration;
    m_closeSubmenuPending = false;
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
      const auto delta = pos - wheelCenter();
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

  if (m_openedShifted && !m_pointerMovedSinceShow)
  {
    dismiss();
    return;
  }

  const auto pos = event->position();
  const int qaIdx = quickAccessRowAt(pos);
  if (qaIdx >= 0 && qaIdx < static_cast<int>(m_quickAccessItems.size()))
  {
    const auto& item = m_quickAccessItems[static_cast<size_t>(qaIdx)];
    if (item.enabled && item.callback)
    {
      m_pendingCallback = item.callback;
      dismiss();
    }
    return;
  }

  if (quickAccessRect().contains(pos))
  {
    // Click on separator or padding inside Quick Access box: stay open.
    return;
  }

  const int idx = sectorAt(pos);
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
    m_hoveredQuickAccess = -1;
    m_hoverSubmenuTimer->stop();
    if (idx == m_activeSubmenuSector && m_activeSubmenu && m_activeSubmenu->isVisible())
    {
      ++m_submenuGeneration;
      m_closeSubmenuPending = false;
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

void RadialMenuWidget::wheelEvent(QWheelEvent* event)
{
  if (m_closing)
  {
    return;
  }

  const auto pos = event->position();
  if (quickAccessRect().contains(pos) && quickAccessMaxScroll() > 0.0)
  {
    const double angleY = static_cast<double>(event->angleDelta().y());
    const double deltaY =
      angleY != 0.0
        ? (-angleY / 120.0 * QuickAccessRowHeight * 2.0)
        : (-static_cast<double>(event->pixelDelta().y()));
    if (scrollQuickAccessBy(deltaY))
    {
      m_hoveredQuickAccess = quickAccessRowAt(pos);
      update();
    }
    event->accept();
    return;
  }

  QWidget::wheelEvent(event);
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
  const auto angles =
    sectorAngles(static_cast<size_t>(std::max(0, sectorIndex)));
  const auto center = wheelCenter();
  const auto edgeLocal = QPointF{
    center.x() + std::cos(angles.midScreenRad) * (OuterRadius + 6.0),
    center.y() + std::sin(angles.midScreenRad) * (OuterRadius + 6.0)};
  return mapToGlobal(edgeLocal.toPoint());
}

void RadialMenuWidget::populateQMenu(
  QMenu& menu, const std::vector<RadialMenuAction>& actions)
{
  menu.setStyleSheet(buildSubmenuStyleSheet(palette()));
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
  m_closeSubmenuPending = false;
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

  const auto* screen = QGuiApplication::screenAt(wheelCenterGlobal);
  if (!screen)
  {
    screen = this->screen();
  }
  if (!screen)
  {
    screen = QGuiApplication::primaryScreen();
  }
  if (screen)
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
  m_closeSubmenuPending = false;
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
  if (!expectedMenu || m_closeSubmenuPending)
  {
    return;
  }
  m_closeSubmenuPending = true;
  QMetaObject::invokeMethod(
    this,
    [self = QPointer<RadialMenuWidget>{this}, expectedMenu, expectedGen]() {
      if (!self)
      {
        return;
      }
      if (self->m_submenuGeneration == expectedGen)
      {
        self->m_closeSubmenuPending = false;
      }
      if (
        !self->m_closing && self->m_submenuGeneration == expectedGen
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
