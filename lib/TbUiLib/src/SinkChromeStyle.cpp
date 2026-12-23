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

#include "ui/SinkChromeStyle.h"

#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QEvent>
#include <QFrame>
#include <QGuiApplication>
#include <QHashFunctions>
#include <QIcon>
#include <QLineEdit>
#include <QLinearGradient>
#include <QMainWindow>
#include <QPaintDevice>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPlainTextEdit>
#include <QPointF>
#include <QPolygonF>
#include <QRadialGradient>
#include <QRegion>
#include <QStyleOption>
#include <QStyleOptionButton>
#include <QStyleOptionComplex>
#include <QStyleOptionDockWidget>
#include <QStyleOptionFrame>
#include <QStyleOptionGroupBox>
#include <QStyleOptionHeader>
#include <QStyleOptionTab>
#include <QStyleOptionToolButton>
#include <QTabBar>
#include <QTextEdit>
#include <QTransform>
#include <QWidget>

#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <utility>
#include <vector>

namespace tb::ui
{
namespace
{

SinkChromeStyle* s_instance = nullptr;
std::optional<std::string> s_lockedSessionTheme;

struct SpecCacheKey
{
  std::string theme;
  qint64 paletteCacheKey = 0;
  uint8_t colorGroup = 0;

  bool operator==(const SpecCacheKey&) const = default;
};

std::vector<std::pair<SpecCacheKey, ThemeSurfaceSpec>> s_specCache;

void clearSpecCache()
{
  s_specCache.clear();
}

double relativeLuminance(const QColor& c)
{
  const auto linearize = [](const int channel) {
    const double s = static_cast<double>(channel) / 255.0;
    return s <= 0.03928 ? (s / 12.92) : std::pow((s + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * linearize(c.red()) + 0.7152 * linearize(c.green())
         + 0.0722 * linearize(c.blue());
}

double contrastRatio(const QColor& a, const QColor& b)
{
  const double la = relativeLuminance(a);
  const double lb = relativeLuminance(b);
  const double lighter = std::max(la, lb);
  const double darker = std::min(la, lb);
  return (lighter + 0.05) / (darker + 0.05);
}

QColor withAlpha(QColor c, const int alpha)
{
  c.setAlpha(std::clamp(alpha, 0, 255));
  return c;
}

QColor specularHighlightColor(const ThemeSurfaceSpec& spec)
{
  if (!spec.isDark && spec.rimGlow.lightness() < 96)
  {
    return spec.paneInterior.lighter(108);
  }
  return spec.rimGlow;
}

QColor ornamentColorForFill(const ThemeSurfaceSpec& spec, const QColor& fillTop)
{
  if (contrastRatio(spec.rimGlow, fillTop) < 2.5)
  {
    return spec.textOnActiveBar;
  }
  return spec.rimGlow;
}

QPen ornamentPen(
  const ThemeSurfaceSpec& spec, const QColor& ornamentCol, const double width)
{
  if (ornamentCol.lightness() < 96)
  {
    return QPen{Qt::NoPen};
  }
  auto pen =
    QPen{spec.isDark ? QColor{0, 0, 0, 205} : QColor{0, 0, 0, 84}, width};
  pen.setJoinStyle(Qt::BevelJoin);
  return pen;
}

QColor ornamentFissureColor(const ThemeSurfaceSpec& spec, const QColor& ornamentCol)
{
  if (ornamentCol.lightness() < 96)
  {
    return withAlpha(spec.paneInterior, 240);
  }
  return spec.isDark ? QColor{0, 0, 0, 235} : QColor{15, 15, 15, 132};
}

QColor forgedOuterRimColor(const ThemeSurfaceSpec& spec)
{
  return spec.isDark ? QColor{0, 0, 0, 194} : QColor{18, 14, 15, 76};
}

QColor toolbarDividerColor(const QPalette& palette)
{
  const auto window = palette.color(QPalette::Window);
  const auto mid = palette.color(QPalette::Mid);
  if (std::abs(mid.lightness() - window.lightness()) >= 35)
  {
    return SinkChromeStyle::blendColors(window, mid, 0.82);
  }
  const auto text = palette.color(QPalette::WindowText);
  return SinkChromeStyle::blendColors(window, text, 0.38);
}

ChromeShape readChromeShapePreference()
{
  auto& prefs = PreferenceManager::instance();
  const auto& value = prefs.getPendingValue(Preferences::ChromeShape);
  if (value == Preferences::ChromeShapeBeveled)
  {
    return ChromeShape::Beveled;
  }
  if (value == Preferences::ChromeShapeCrescentSpire)
  {
    return ChromeShape::CrescentSpire;
  }
  return ChromeShape::Standard;
}

int readPaneOpacityPreference()
{
  auto& prefs = PreferenceManager::instance();
  return std::clamp(prefs.getPendingValue(Preferences::PaneOpacity), 50, 100);
}

int readShadingIntensityPreference()
{
  auto& prefs = PreferenceManager::instance();
  return std::clamp(prefs.getPendingValue(Preferences::ShadingIntensity), 0, 100);
}

QRectF snappedRect(const QRectF& rect)
{
  const double left = std::floor(rect.left()) + 0.5;
  const double top = std::floor(rect.top()) + 0.5;
  const double width = std::max(1.0, std::floor(rect.width()) - 1.0);
  const double height = std::max(1.0, std::floor(rect.height()) - 1.0);
  return QRectF{left, top, width, height};
}

double clampedChamfer(const QRectF& r, const double requested)
{
  const double maxChamfer = std::min(r.width(), r.height()) * 0.25;
  if (maxChamfer < 1.5 || requested <= 0.0)
  {
    return 0.0;
  }
  return std::clamp(requested, std::min(2.0, maxChamfer), maxChamfer);
}

QPainterPath chamferedRect(
  const QRectF& rect,
  const double chamferPx,
  const bool topLeft = true,
  const bool topRight = true,
  const bool bottomRight = true,
  const bool bottomLeft = true)
{
  const auto r = snappedRect(rect);
  const double c = clampedChamfer(r, chamferPx);
  const double tl = topLeft ? c : 0.0;
  const double tr = topRight ? c : 0.0;
  const double br = bottomRight ? c : 0.0;
  const double bl = bottomLeft ? c : 0.0;

  auto path = QPainterPath{};
  path.moveTo(r.left() + tl, r.top());
  path.lineTo(r.right() - tr, r.top());
  if (tr > 0.0)
  {
    path.lineTo(r.right(), r.top() + tr);
  }
  path.lineTo(r.right(), r.bottom() - br);
  if (br > 0.0)
  {
    path.lineTo(r.right() - br, r.bottom());
  }
  path.lineTo(r.left() + bl, r.bottom());
  if (bl > 0.0)
  {
    path.lineTo(r.left(), r.bottom() - bl);
  }
  path.lineTo(r.left(), r.top() + tl);
  path.closeSubpath();
  return path;
}

QPainterPath notchedHeaderBar(const QRectF& rect, const double chamferPx)
{
  const auto r = snappedRect(rect);
  const double c = clampedChamfer(r, chamferPx);

  if (r.width() < 48.0 || r.height() < 14.0 || c < 1.5)
  {
    return chamferedRect(rect, chamferPx, true, true, false, false);
  }

  const double notchDrop = std::clamp(r.height() * 0.22, 2.0, 5.0);
  const double shoulderWidth = std::clamp(r.width() * 0.14, 10.0, 28.0);
  const double stepStartX = r.right() - shoulderWidth - notchDrop;
  const double br = std::min(c * 0.5, 3.0);

  if (stepStartX <= r.left() + c + 8.0)
  {
    return chamferedRect(rect, chamferPx, true, true, false, false);
  }

  auto path = QPainterPath{};
  path.moveTo(r.left() + c, r.top());
  path.lineTo(stepStartX, r.top());
  path.lineTo(stepStartX + notchDrop, r.top() + notchDrop);
  path.lineTo(r.right() - std::min(2.0, c * 0.5), r.top() + notchDrop);
  path.lineTo(r.right(), r.top() + notchDrop + std::min(2.0, c * 0.5));
  path.lineTo(r.right(), r.bottom() - br);
  if (br > 0.0)
  {
    path.lineTo(r.right() - br, r.bottom());
  }
  path.lineTo(r.left(), r.bottom());
  path.lineTo(r.left(), r.top() + c);
  path.closeSubpath();
  return path;
}

struct BeveledPanePaths
{
  QPainterPath outer;
  QPainterPath inner;
  QRectF snappedOuter;
  double chamfer = 0.0;
};

BeveledPanePaths beveledPaneFrame(const QRectF& rect, const double chamferPx)
{
  const auto r = snappedRect(rect);
  const double c = clampedChamfer(r, chamferPx);
  auto result = BeveledPanePaths{};
  result.outer = chamferedRect(rect, chamferPx);
  result.snappedOuter = r;
  result.chamfer = c;

  const double inset = 2.0;
  if (r.width() > inset * 2.0 + 4.0 && r.height() > inset * 2.0 + 4.0)
  {
    result.inner = chamferedRect(
      rect.adjusted(inset, inset, -inset, -inset), std::max(0.0, chamferPx - inset));
  }
  else
  {
    result.inner = result.outer;
  }
  return result;
}

QPainterPath crescentRectPath(
  const QRectF& rect,
  const double requestedK,
  const bool flatBottom = false,
  const double waistOverride = -1.0)
{
  const auto r = snappedRect(rect);
  const double k = std::min({requestedK, r.width() * 0.24, r.height() * 0.24});
  const double step = std::max(2.0, k * 0.55);

  if (k < 1.5 || r.width() < k * 3.0 || r.height() < step * 2.5)
  {
    return chamferedRect(rect, requestedK, true, true, !flatBottom, !flatBottom);
  }

  const double waist = waistOverride >= 0.0 ? std::min(waistOverride, r.width() * 0.12)
                                            : std::min(1.5, r.width() * 0.12);

  auto path = QPainterPath{};
  path.moveTo(r.left() + k * 1.4, r.top());
  path.lineTo(r.right() - k * 1.4, r.top());
  path.quadTo(r.right() - step * 0.6, r.top(), r.right(), r.top() + step);
  path.lineTo(r.right() - waist, r.top() + step);
  if (flatBottom)
  {
    path.lineTo(r.right() - waist, r.bottom());
    path.lineTo(r.left() + waist, r.bottom());
  }
  else
  {
    path.lineTo(r.right() - waist, r.bottom() - step);
    path.lineTo(r.right(), r.bottom() - step);
    path.quadTo(r.right() - step * 0.6, r.bottom(), r.right() - k * 1.4, r.bottom());
    path.lineTo(r.left() + k * 1.4, r.bottom());
    path.quadTo(r.left() + step * 0.6, r.bottom(), r.left(), r.bottom() - step);
    path.lineTo(r.left() + waist, r.bottom() - step);
  }
  path.lineTo(r.left() + waist, r.top() + step);
  path.lineTo(r.left(), r.top() + step);
  path.quadTo(r.left() + step * 0.6, r.top(), r.left() + k * 1.4, r.top());
  path.closeSubpath();
  return path;
}

QPainterPath necroPanePath(const QRectF& rect, const double requestedK)
{
  const auto r = snappedRect(rect);
  if (r.width() < 20.0 || r.height() < 20.0)
  {
    return crescentRectPath(rect, requestedK);
  }

  const double k =
    std::min(clampedChamfer(r, requestedK), std::min(r.width(), r.height()) * 0.22);
  if (k < 1.5)
  {
    return chamferedRect(rect, requestedK);
  }

  const double midX = r.center().x();
  const double lead = std::min(k * 1.45, r.width() * 0.5 - 2.0);
  const double spurY = std::min(k * 1.25, std::max(1.0, r.height() * 0.5 - 3.2));
  const double waist = std::min(1.9, r.width() * 0.12);
  constexpr double fissureHalf = 2.4;
  constexpr double fissureDepth = 2.8;
  const bool hasFissure = r.width() >= 96.0 && r.height() >= 36.0;

  auto p = QPainterPath{};
  p.moveTo(r.left() + lead, r.top());
  if (hasFissure)
  {
    p.lineTo(midX - fissureHalf, r.top());
    p.lineTo(midX, r.top() + fissureDepth);
    p.lineTo(midX + fissureHalf, r.top());
  }
  p.lineTo(r.right() - lead, r.top());
  p.quadTo(r.right() - k * 0.55, r.top() + k * 0.35, r.right(), r.top() + spurY);
  p.lineTo(r.right() - waist, r.top() + spurY + 2.8);
  p.lineTo(r.right() - waist, r.bottom() - spurY - 2.8);
  p.lineTo(r.right(), r.bottom() - spurY);
  p.quadTo(r.right() - k * 0.55, r.bottom() - k * 0.35, r.right() - lead, r.bottom());
  if (hasFissure)
  {
    p.lineTo(midX + fissureHalf, r.bottom());
    p.lineTo(midX, r.bottom() - fissureDepth);
    p.lineTo(midX - fissureHalf, r.bottom());
  }
  p.lineTo(r.left() + lead, r.bottom());
  p.quadTo(r.left() + k * 0.55, r.bottom() - k * 0.35, r.left(), r.bottom() - spurY);
  p.lineTo(r.left() + waist, r.bottom() - spurY - 2.8);
  p.lineTo(r.left() + waist, r.top() + spurY + 2.8);
  p.lineTo(r.left(), r.top() + spurY);
  p.quadTo(r.left() + k * 0.55, r.top() + k * 0.35, r.left() + lead, r.top());
  p.closeSubpath();
  return p;
}

QPainterPath necroHeaderCapPath(const QRectF& rect, const bool isTab)
{
  const auto r = snappedRect(rect);
  if (r.width() < 36.0 || r.height() < 14.0)
  {
    return crescentRectPath(rect, 4.0, true);
  }

  const double midX = r.center().x();
  const double drop = std::min(isTab ? 4.2 : 5.2, r.height() * 0.25);
  const double maxWingSpan = r.width() * 0.5 - 7.5;
  const double cleftHalf =
    std::min(isTab ? 6.2 : 7.8, std::max(2.0, maxWingSpan - 4.0));
  const double wingSpan = std::clamp(
    std::min(r.width() * 0.34, isTab ? 34.0 : 78.0), cleftHalf + 4.0, maxWingSpan);
  const double hornPull = std::min(11.0, wingSpan - cleftHalf);
  const double innerPull = std::min(4.5, hornPull * 0.42);
  const double spurDrop = std::min(drop + 4.4, r.height() - 3.0);
  const double spurReturnY = std::min(spurDrop + 2.2, r.height() - 0.5);
  const double cleftFloor = std::min(drop + 2.2, r.height() - 3.0);
  const double fissureTip = std::min(drop + 4.0, r.height() - 1.0);

  auto p = QPainterPath{};
  p.moveTo(r.left(), r.bottom());
  p.lineTo(r.left() + 1.5, r.top() + spurReturnY);
  p.lineTo(r.left(), r.top() + spurDrop);
  p.quadTo(r.left() + 2.2, r.top() + drop + 0.6, r.left() + 7.5, r.top() + drop);
  p.lineTo(midX - wingSpan, r.top() + drop);
  p.quadTo(
    midX - cleftHalf - hornPull,
    r.top() + drop,
    midX - cleftHalf - 2.2,
    r.top() + 1.6);
  p.quadTo(
    midX - cleftHalf - innerPull,
    r.top() + drop + 0.6,
    midX - cleftHalf,
    r.top() + cleftFloor);
  p.lineTo(midX - 1.2, r.top() + cleftFloor);
  p.lineTo(midX, r.top() + fissureTip);
  p.lineTo(midX + 1.2, r.top() + cleftFloor);
  p.lineTo(midX + cleftHalf, r.top() + cleftFloor);
  p.quadTo(
    midX + cleftHalf + innerPull,
    r.top() + drop + 0.6,
    midX + cleftHalf + 2.2,
    r.top() + 1.6);
  p.quadTo(
    midX + cleftHalf + hornPull, r.top() + drop, midX + wingSpan, r.top() + drop);
  p.lineTo(r.right() - 7.5, r.top() + drop);
  p.quadTo(r.right() - 2.2, r.top() + drop + 0.6, r.right(), r.top() + spurDrop);
  p.lineTo(r.right() - 1.5, r.top() + spurReturnY);
  p.lineTo(r.right(), r.bottom());
  p.lineTo(r.left(), r.bottom());
  p.closeSubpath();
  return p;
}

void drawForgedOuterRim(
  QPainter& painter,
  const QRectF& clipRect,
  const QPainterPath& path,
  const ThemeSurfaceSpec& spec,
  const double penWidth)
{
  painter.save();
  painter.setClipRect(clipRect, Qt::IntersectClip);
  auto pen = QPen{forgedOuterRimColor(spec), penWidth};
  pen.setJoinStyle(Qt::BevelJoin);
  painter.setPen(pen);
  painter.setBrush(Qt::NoBrush);
  painter.drawPath(path);
  painter.restore();
}

void drawNecroHeaderCrest(
  QPainter& painter,
  const QRectF& r,
  const bool isTab,
  const ThemeSurfaceSpec& spec,
  const QColor& fillTop)
{
  if (r.width() < 76.0 || r.height() < 22.0)
  {
    return;
  }

  const double baseScale = isTab ? 0.50 : 0.62;
  const double s = std::min(baseScale, (r.height() - 13.0) / 14.0);
  if (s < 0.35)
  {
    return;
  }

  const double midX = r.center().x();
  const double baseY = r.top() + 6.8 * s + 0.5;
  const double wingW = std::min(isTab ? 24.0 : 48.0, r.width() * 0.5 - 10.0 * s);

  const auto ornamentCol = ornamentColorForFill(spec, fillTop);
  const auto fissureCol = ornamentFissureColor(spec, ornamentCol);

  painter.setPen(ornamentPen(spec, ornamentCol, 0.7));
  painter.setBrush(ornamentCol);

  for (const double dir : {-1.0, 1.0})
  {
    auto maskHalf = QPainterPath{};
    maskHalf.moveTo(midX + dir * 0.75 * s, baseY - 6.6 * s);
    maskHalf.cubicTo(
      midX + dir * 5.2 * s,
      baseY - 6.2 * s,
      midX + dir * 6.4 * s,
      baseY - 1.2 * s,
      midX + dir * 4.4 * s,
      baseY + 1.4 * s);
    maskHalf.lineTo(midX + dir * 6.2 * s, baseY + 1.9 * s);
    maskHalf.lineTo(midX + dir * 3.9 * s, baseY + 3.4 * s);
    maskHalf.lineTo(midX + dir * 4.7 * s, baseY + 4.9 * s);
    maskHalf.lineTo(midX + dir * 0.85 * s, baseY + 6.4 * s);
    maskHalf.lineTo(midX + dir * 0.85 * s, baseY + 3.4 * s);
    maskHalf.cubicTo(
      midX + dir * 2.6 * s,
      baseY + 2.4 * s,
      midX + dir * 2.6 * s,
      baseY - 0.2 * s,
      midX + dir * 0.85 * s,
      baseY - 1.0 * s);
    maskHalf.cubicTo(
      midX + dir * 3.6 * s,
      baseY - 1.6 * s,
      midX + dir * 3.6 * s,
      baseY - 5.0 * s,
      midX + dir * 0.75 * s,
      baseY - 5.7 * s);
    maskHalf.closeSubpath();
    painter.drawPath(maskHalf);
  }

  if (wingW > 9.5 * s)
  {
    const auto wingCol =
      withAlpha(ornamentCol, static_cast<int>(std::lround(ornamentCol.alpha() * 0.88)));
    painter.setBrush(wingCol);
    for (const double dir : {-1.0, 1.0})
    {
      auto wing = QPainterPath{};
      wing.moveTo(midX + dir * 8.4 * s, baseY - 2.4 * s);
      wing.quadTo(
        midX + dir * 11.0 * s,
        baseY + 0.5 * s,
        midX + dir * wingW,
        baseY + 0.2 * s);
      wing.quadTo(
        midX + dir * wingW * 0.55,
        baseY - 1.6 * s,
        midX + dir * 8.4 * s,
        baseY - 2.4 * s);
      wing.closeSubpath();
      painter.drawPath(wing);
    }
  }

  painter.setPen(QPen{fissureCol, 1.15 * s});
  painter.setBrush(Qt::NoBrush);
  painter.drawLine(QPointF{midX, baseY - 6.8 * s}, QPointF{midX, baseY + 6.8 * s});
}

void drawNecroGroupBoxFiligree(
  QPainter& painter,
  const QRectF& r,
  const ThemeSurfaceSpec& spec,
  const double shadingT)
{
  if (r.width() < 76.0 || r.height() < 56.0)
  {
    return;
  }

  const double x = r.left();
  const double y = r.top();
  const double right = r.right();
  const double bottom = r.bottom();
  const double midX = r.center().x();

  const int fillAlpha =
    static_cast<int>(std::lround(std::clamp(58.0 + 138.0 * shadingT, 58.0, 196.0)));
  const auto fillCol = withAlpha(spec.rimGlow, fillAlpha);

  // Skip any top bracket or center fang that intersects the QGroupBox title label hole
  // so titles never slice a bracket into an asymmetric stub.
  const auto labelHole = painter.hasClipping()
                           ? QRegion{r.toAlignedRect()}.subtracted(painter.clipRegion())
                           : QRegion{};
  const bool drawUpperLeft =
    !labelHole.intersects(QRectF{x, y, 27.0, 26.0}.toAlignedRect());
  const bool drawUpperRight =
    !labelHole.intersects(QRectF{right - 27.0, y, 27.0, 26.0}.toAlignedRect());
  const bool drawTopFangs =
    !labelHole.intersects(QRectF{midX - 4.0, y, 8.0, 9.0}.toAlignedRect());

  painter.setPen(ornamentPen(spec, spec.rimGlow, 0.7));
  painter.setBrush(fillCol);

  // Upper left embracing barbed-crescent corner bracket with outward lateral thorn barb
  if (drawUpperLeft)
  {
    auto p = QPainterPath{};
    p.moveTo(x + 26.0, y + 3.2);
    p.quadTo(x + 11.0, y + 3.8, x + 3.6, y + 10.0);
    p.lineTo(x + 1.4, y + 11.4);
    p.lineTo(x + 4.2, y + 14.5);
    p.lineTo(x + 4.2, y + 25.0);
    p.quadTo(x + 6.4, y + 13.5, x + 9.2, y + 9.8);
    p.quadTo(x + 14.0, y + 6.4, x + 26.0, y + 3.2);
    p.closeSubpath();
    painter.drawPath(p);
  }

  // Upper right mirrored bracket
  if (drawUpperRight)
  {
    auto p = QPainterPath{};
    p.moveTo(right - 26.0, y + 3.2);
    p.quadTo(right - 11.0, y + 3.8, right - 3.6, y + 10.0);
    p.lineTo(right - 1.4, y + 11.4);
    p.lineTo(right - 4.2, y + 14.5);
    p.lineTo(right - 4.2, y + 25.0);
    p.quadTo(right - 6.4, y + 13.5, right - 9.2, y + 9.8);
    p.quadTo(right - 14.0, y + 6.4, right - 26.0, y + 3.2);
    p.closeSubpath();
    painter.drawPath(p);
  }

  painter.setPen(ornamentPen(spec, spec.rimGlow, 0.65));

  // Lower left inward-curving scythe-hook corner bracket
  {
    auto p = QPainterPath{};
    p.moveTo(x + 4.2, bottom - 22.0);
    p.lineTo(x + 4.2, bottom - 12.0);
    p.lineTo(x + 1.6, bottom - 9.8);
    p.quadTo(x + 7.5, bottom - 4.2, x + 22.0, bottom - 3.5);
    p.quadTo(x + 11.0, bottom - 7.5, x + 7.2, bottom - 13.5);
    p.closeSubpath();
    painter.drawPath(p);
  }

  // Lower right mirrored scythe-hook corner bracket
  {
    auto p = QPainterPath{};
    p.moveTo(right - 4.2, bottom - 22.0);
    p.lineTo(right - 4.2, bottom - 12.0);
    p.lineTo(right - 1.6, bottom - 9.8);
    p.quadTo(right - 7.5, bottom - 4.2, right - 22.0, bottom - 3.5);
    p.quadTo(right - 11.0, bottom - 7.5, right - 7.2, bottom - 13.5);
    p.closeSubpath();
    painter.drawPath(p);
  }

  // Top-center and bottom-center miniature split-fissure twin-tick fangs
  if (r.width() >= 96.0)
  {
    painter.setPen(Qt::NoPen);
    for (const double dir : {-1.0, 1.0})
    {
      if (drawTopFangs)
      {
        auto topFang = QPainterPath{};
        topFang.moveTo(midX + dir * 1.6, y + 1.5);
        topFang.lineTo(midX + dir * 0.8, y + 7.5);
        topFang.lineTo(midX + dir * 2.6, y + 4.2);
        topFang.closeSubpath();
        painter.drawPath(topFang);
      }

      auto botFang = QPainterPath{};
      botFang.moveTo(midX + dir * 1.6, bottom - 1.5);
      botFang.lineTo(midX + dir * 0.8, bottom - 7.5);
      botFang.lineTo(midX + dir * 2.6, bottom - 4.2);
      botFang.closeSubpath();
      painter.drawPath(botFang);
    }
  }
}

void paintCrescentBackdropTileUnit(
  QPainter& p,
  const QColor& meshColor,
  const QColor& rimColor,
  const int alpha1,
  const int alpha2)
{
  p.setRenderHint(QPainter::Antialiasing, true);
  p.setBrush(Qt::NoBrush);

  if (alpha1 > 0)
  {
    auto arcPath = QPainterPath{};
    arcPath.moveTo(0.0, 18.0);
    arcPath.quadTo(12.0, 10.0, 21.0, 15.0);
    arcPath.moveTo(27.0, 15.0);
    arcPath.quadTo(36.0, 10.0, 48.0, 18.0);
    p.setPen(QPen{withAlpha(meshColor, alpha1), 1.0});
    p.drawPath(arcPath);

    p.setPen(QPen{withAlpha(meshColor, alpha1), 0.75});
    p.drawLine(QPointF{20.0, 15.0}, QPointF{20.0, 27.0});
    p.drawLine(QPointF{28.0, 15.0}, QPointF{28.0, 27.0});
  }

  if (alpha2 > 0)
  {
    p.setPen(QPen{withAlpha(rimColor, alpha2), 0.9});
    p.drawLine(QPointF{24.0, 2.0}, QPointF{24.0, 34.0});
  }
}

QPixmap renderCrescentBackdropTilePixmap(
  const QColor& meshColor,
  const QColor& rimColor,
  const int alpha1,
  const int alpha2,
  const double dpr)
{
  constexpr double tileW = 48.0;
  constexpr double tileH = 36.0;
  auto tile = QPixmap{
    std::max(1, static_cast<int>(std::lround(tileW * dpr))),
    std::max(1, static_cast<int>(std::lround(tileH * dpr)))};
  tile.setDevicePixelRatio(dpr);
  tile.fill(Qt::transparent);

  {
    auto tp = QPainter{&tile};
    const auto logicalSize = tile.deviceIndependentSize();
    tp.scale(logicalSize.width() / tileW, logicalSize.height() / tileH);
    paintCrescentBackdropTileUnit(tp, meshColor, rimColor, alpha1, alpha2);
  }
  return tile;
}

QLinearGradient makeShadedGradient(
  const QRectF& r,
  const GradientStopPair& stops,
  const double shadingT,
  const bool horizontalAxis = false,
  const int alpha = 255)
{
  const auto mid = SinkChromeStyle::blendColors(stops.top, stops.bottom, 0.5);
  const auto topColor =
    withAlpha(SinkChromeStyle::blendColors(mid, stops.top, shadingT), alpha);
  const auto bottomColor =
    withAlpha(SinkChromeStyle::blendColors(mid, stops.bottom, shadingT), alpha);

  auto grad = horizontalAxis
                ? QLinearGradient{r.left(), r.top(), r.right(), r.top()}
                : QLinearGradient{r.left(), r.top(), r.left(), r.bottom()};
  grad.setColorAt(0.0, topColor);
  if (shadingT > 0.35)
  {
    const auto satin = withAlpha(
      SinkChromeStyle::blendColors(topColor, bottomColor, 0.42), alpha);
    grad.setColorAt(0.48, satin);
  }
  grad.setColorAt(1.0, bottomColor);
  return grad;
}

void drawTopSpecularLine(
  QPainter& painter,
  const QRectF& r,
  const double leftInset,
  const double rightInset,
  const QColor& sheenColor)
{
  if (sheenColor.alpha() <= 0 || r.width() <= leftInset + rightInset + 2.0)
  {
    return;
  }
  painter.setPen(QPen{sheenColor, 1.0});
  painter.drawLine(
    QPointF{r.left() + leftInset, r.top() + 1.0},
    QPointF{r.right() - rightInset, r.top() + 1.0});
}

void renderSurfaceDirectly(
  QPainter& painter,
  const QRectF& rect,
  const SurfaceRole role,
  const SurfaceState& state,
  const ThemeSurfaceSpec& spec,
  const ChromeShape shape,
  const int paneOpacity,
  const int shadingIntensity,
  std::vector<BackdropTileCacheEntry>* cachedBackdropTiles = nullptr)
{
  if (rect.width() <= 0.5 || rect.height() <= 0.5)
  {
    return;
  }

  const bool isBeveled = (shape == ChromeShape::Beveled);
  const bool isCrescentSpire = (shape == ChromeShape::CrescentSpire);
  const double shadingT = std::clamp(shadingIntensity, 0, 100) / 100.0;
  const int opacityAlpha =
    static_cast<int>(std::lround(255.0 * std::clamp(paneOpacity, 50, 100) / 100.0));
  const auto specularCol = specularHighlightColor(spec);

  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);

  switch (role)
  {
  case SurfaceRole::WindowBackdrop: {
    const auto topCol =
      SinkChromeStyle::blendColors(spec.substrateBase, spec.frameBevel.top, 0.25 * shadingT);
    const auto botCol =
      SinkChromeStyle::blendColors(spec.substrateBase, spec.paneInterior, 0.35 * shadingT);
    auto grad = QLinearGradient{rect.left(), rect.top(), rect.left(), rect.bottom()};
    grad.setColorAt(0.0, topCol);
    grad.setColorAt(1.0, botCol);
    painter.fillRect(rect, grad);

    if (shadingT > 0.05)
    {
      const auto center = QPointF{rect.center().x(), rect.top() + rect.height() * 0.22};
      const double radius = std::max(rect.width(), rect.height()) * 0.85;
      auto vignette = QRadialGradient{center, radius};
      vignette.setColorAt(
        0.0, withAlpha(specularCol, static_cast<int>(std::lround(18.0 * shadingT))));
      vignette.setColorAt(0.55, QColor{0, 0, 0, 0});
      vignette.setColorAt(
        1.0,
        withAlpha(
          spec.isDark ? QColor{0, 0, 0} : spec.borderRest,
          static_cast<int>(std::lround((spec.isDark ? 64.0 : 28.0) * shadingT))));
      painter.fillRect(rect, vignette);
    }

    if (isCrescentSpire || isBeveled || paneOpacity < 100)
    {
      const double translucencyBoost =
        static_cast<double>(100 - std::clamp(paneOpacity, 50, 100)) / 50.0;
      const auto clipBounds =
        painter.hasClipping() ? painter.clipBoundingRect().intersected(rect) : rect;

      if (clipBounds.isValid() && !clipBounds.isEmpty())
      {
        if (isCrescentSpire)
        {
          const double meshStrength =
            std::clamp(0.34 + translucencyBoost * 0.55, 0.0, 1.0)
            * std::max(0.30, shadingT);
          const int a1 = static_cast<int>(std::lround(66.0 * meshStrength));
          const int a2 = static_cast<int>(std::lround(41.0 * meshStrength));
          if (a1 > 2 || a2 > 2)
          {
            constexpr double tileW = 48.0;
            constexpr double tileH = 36.0;
            if (QGuiApplication::instance() != nullptr)
            {
              const double dpr =
                painter.device() ? painter.device()->devicePixelRatioF() : 1.0;
              const auto dprBucket = static_cast<uint16_t>(
                std::clamp(static_cast<int>(std::lround(dpr * 100.0)), 1, 65535));
              const auto tileKey = BackdropTileCacheKey{
                .meshRgb = spec.substrateMesh.rgb(),
                .rimRgb = spec.rimGlow.rgb(),
                .alpha1 = static_cast<uint8_t>(std::clamp(a1, 0, 255)),
                .alpha2 = static_cast<uint8_t>(std::clamp(a2, 0, 255)),
                .dprBucket = dprBucket,
              };

              QPixmap localTile;
              const QPixmap* tilePtr = nullptr;
              if (cachedBackdropTiles)
              {
                for (auto it = cachedBackdropTiles->begin();
                     it != cachedBackdropTiles->end();
                     ++it)
                {
                  if (it->key == tileKey && !it->tile.isNull())
                  {
                    tilePtr = &it->tile;
                    break;
                  }
                }
                if (!tilePtr)
                {
                  if (cachedBackdropTiles->size() >= 4u)
                  {
                    cachedBackdropTiles->erase(cachedBackdropTiles->begin());
                  }
                  cachedBackdropTiles->push_back(BackdropTileCacheEntry{
                    tileKey,
                    renderCrescentBackdropTilePixmap(
                      spec.substrateMesh, spec.rimGlow, a1, a2, dpr)});
                  tilePtr = &cachedBackdropTiles->back().tile;
                }
              }
              else
              {
                localTile = renderCrescentBackdropTilePixmap(
                  spec.substrateMesh, spec.rimGlow, a1, a2, dpr);
                tilePtr = &localTile;
              }

              const auto posMod = [](const double v, const double m) {
                const double rem = std::fmod(v, m);
                return rem < 0.0 ? rem + m : rem;
              };
              const auto tileLogical = tilePtr->deviceIndependentSize();
              const auto tileOffset = QPointF{
                posMod(clipBounds.left() - rect.left(), tileLogical.width()),
                posMod(clipBounds.top() - rect.top(), tileLogical.height()),
              };
              painter.drawTiledPixmap(clipBounds, *tilePtr, tileOffset);
            }
            else
            {
              painter.save();
              painter.setClipRect(clipBounds, Qt::IntersectClip);
              const double xStart =
                rect.left() + std::floor((clipBounds.left() - rect.left()) / tileW) * tileW;
              const double yStart =
                rect.top() + std::floor((clipBounds.top() - rect.top()) / tileH) * tileH;
              for (double y = yStart; y <= clipBounds.bottom(); y += tileH)
              {
                for (double x = xStart; x <= clipBounds.right(); x += tileW)
                {
                  painter.save();
                  painter.translate(x, y);
                  paintCrescentBackdropTileUnit(
                    painter, spec.substrateMesh, spec.rimGlow, a1, a2);
                  painter.restore();
                }
              }
              painter.restore();
            }
          }
        }
        else
        {
          const double meshStrength =
            std::clamp(0.28 + translucencyBoost * 0.55, 0.0, 1.0)
            * std::max(0.25, shadingT);
          const int meshAlpha = static_cast<int>(std::lround(36.0 * meshStrength));
          if (meshAlpha > 2)
          {
            painter.setRenderHint(QPainter::Antialiasing, false);
            painter.setPen(QPen{withAlpha(spec.substrateMesh, meshAlpha), 1.0});
            constexpr double step = 24.0;
            const double xStart = std::floor(clipBounds.left() / step) * step;
            for (double x = xStart; x <= clipBounds.right(); x += step)
            {
              painter.drawLine(
                QPointF{x, clipBounds.top()}, QPointF{x, clipBounds.bottom()});
            }
            const double yStart = std::floor(clipBounds.top() / step) * step;
            for (double y = yStart; y <= clipBounds.bottom(); y += step)
            {
              painter.drawLine(
                QPointF{clipBounds.left(), y}, QPointF{clipBounds.right(), y});
            }
            if (isBeveled)
            {
              const int diagAlpha = std::max(2, meshAlpha / 2);
              painter.setPen(QPen{withAlpha(spec.substrateMesh, diagAlpha), 1.0});
              constexpr double diagStep = 48.0;
              const double h = rect.height();
              const double baseX = rect.left() - h;
              const double minX = clipBounds.left() - (rect.bottom() - clipBounds.top());
              const double maxX =
                clipBounds.right() - (rect.bottom() - clipBounds.bottom());
              const double firstStep =
                std::max(0.0, std::floor((minX - baseX) / diagStep));
              for (double x = baseX + firstStep * diagStep; x <= maxX; x += diagStep)
              {
                painter.drawLine(
                  QPointF{x, rect.bottom()}, QPointF{x + h, rect.top()});
              }
            }
          }
        }
      }
    }
    break;
  }

  case SurfaceRole::Panel:
  case SurfaceRole::GroupBox: {
    const auto r = snappedRect(rect);
    const auto fillStops = GradientStopPair{
      SinkChromeStyle::blendColors(spec.paneInterior, spec.frameBevel.top, 0.34),
      spec.paneInterior,
    };
    const auto fillGrad =
      makeShadedGradient(r, fillStops, shadingT, false, opacityAlpha);

    const auto borderColor = !state.enabled
                               ? SinkChromeStyle::blendColors(
                                   spec.substrateBase, spec.borderRest, 0.45)
                               : ((state.hovered || state.active) ? spec.borderHover
                                                                  : spec.borderRest);

    const auto paintPanelFill = [&](const QPainterPath& fillPath) {
      if (role == SurfaceRole::GroupBox && painter.hasClipping())
      {
        // QCommonStyle::drawComplexControl(CC_GroupBox) punches out SC_GroupBoxLabel
        // from the clip region before calling PE_FrameGroupBox. Temporarily lift that
        // punch-out (bounded by the outer clip rect so QScrollArea viewports stay clipped)
        // while filling the interior background so there is no rectangular hole behind
        // the title, then restore the original clip for borders and bevel lines.
        const auto outerClipBounds = painter.clipBoundingRect();
        painter.save();
        painter.setClipping(false);
        if (outerClipBounds.isValid() && !outerClipBounds.isEmpty())
        {
          painter.setClipRect(outerClipBounds);
          painter.setClipPath(fillPath, Qt::IntersectClip);
          painter.fillPath(fillPath, fillGrad);
        }
        painter.restore();
      }
      else
      {
        painter.fillPath(fillPath, fillGrad);
      }
    };

    if (isCrescentSpire)
    {
      const double k = role == SurfaceRole::GroupBox ? 7.0 : 6.0;
      const bool isNarrowPanel =
        role == SurfaceRole::Panel && (r.width() < 48.0 || r.height() < 48.0);
      const auto outerPath =
        isNarrowPanel
          ? crescentRectPath(
              rect,
              5.0,
              false,
              (state.vertical && r.width() <= 40.0) ? 0.0 : -1.0)
          : necroPanePath(rect, k);

      drawForgedOuterRim(painter, rect, outerPath, spec, 2.8);
      paintPanelFill(outerPath);

      if (!isNarrowPanel && r.width() >= 48.0 && r.height() >= 48.0 && shadingT > 0.08)
      {
        const auto innerPath =
          necroPanePath(rect.adjusted(3.2, 3.2, -3.2, -3.2), std::max(2.0, k - 2.0));
        const int innerAlpha = static_cast<int>(std::lround(54.0 * shadingT + 18.0));
        painter.setPen(QPen{withAlpha(spec.rimGlow, innerAlpha), 0.9});
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(innerPath);
      }

      if (role == SurfaceRole::GroupBox)
      {
        drawNecroGroupBoxFiligree(painter, r, spec, shadingT);
      }

      auto borderPen = QPen{borderColor, 1.1};
      borderPen.setJoinStyle(Qt::MiterJoin);
      painter.setPen(borderPen);
      painter.setBrush(Qt::NoBrush);
      painter.drawPath(outerPath);
    }
    else if (isBeveled)
    {
      const double chamferPx = role == SurfaceRole::GroupBox ? 7.0 : 6.0;
      const auto paths = beveledPaneFrame(rect, chamferPx);
      paintPanelFill(paths.outer);

      if (shadingT > 0.08)
      {
        const int innerAlpha = static_cast<int>(std::lround(42.0 * shadingT));
        painter.setPen(QPen{withAlpha(spec.rimGlow, innerAlpha), 1.0});
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(paths.inner);

        drawTopSpecularLine(
          painter,
          paths.snappedOuter,
          paths.chamfer + 1.0,
          paths.chamfer + 1.0,
          withAlpha(specularCol, static_cast<int>(std::lround(80.0 * shadingT))));
      }

      painter.setPen(QPen{borderColor, 1.0});
      painter.setBrush(Qt::NoBrush);
      painter.drawPath(paths.outer);
    }
    else
    {
      auto path = QPainterPath{};
      path.addRoundedRect(r, 3.0, 3.0);
      paintPanelFill(path);

      if (shadingT > 0.1)
      {
        drawTopSpecularLine(
          painter,
          r,
          3.0,
          3.0,
          withAlpha(specularCol, static_cast<int>(std::lround(46.0 * shadingT))));
      }

      painter.setPen(QPen{borderColor, 1.0});
      painter.setBrush(Qt::NoBrush);
      painter.drawPath(path);
    }
    break;
  }

  case SurfaceRole::Button:
  case SurfaceRole::ToolButton: {
    const auto r = snappedRect(rect);
    const bool isCheckedToolBtn =
      (role == SurfaceRole::ToolButton) && state.enabled && state.active;
    GradientStopPair stops = spec.buttonRest;
    if (!state.enabled)
    {
      const auto disabledCol =
        SinkChromeStyle::blendColors(spec.paneInterior, spec.substrateBase, 0.55);
      stops = {disabledCol, disabledCol};
    }
    else if (isCheckedToolBtn)
    {
      // Keep checked tool buttons lightly tinted on light themes (so dark monochrome
      // icons maintain >= 4.5:1 contrast) and dark-tinted on dark themes (for light icons).
      auto depressedTop =
        spec.isDark
          ? SinkChromeStyle::blendColors(
              spec.buttonHover.bottom, spec.activeBar.bottom, 0.22)
          : SinkChromeStyle::blendColors(spec.paneInterior, spec.activeBar.top, 0.14);
      auto depressedBot =
        spec.isDark
          ? SinkChromeStyle::blendColors(spec.buttonHover.top, spec.activeBar.bottom, 0.28)
          : SinkChromeStyle::blendColors(spec.paneInterior, spec.activeBar.top, 0.18);
      if (state.hovered)
      {
        const auto hoverMix = spec.isDark ? spec.rimGlow : spec.activeBar.top;
        const double hoverAmount = spec.isDark ? 0.08 : 0.05;
        depressedTop = SinkChromeStyle::blendColors(depressedTop, hoverMix, hoverAmount);
        depressedBot = SinkChromeStyle::blendColors(depressedBot, hoverMix, hoverAmount);
      }
      stops = {depressedTop, depressedBot};
    }
    else if (state.active)
    {
      stops = state.hovered
                ? GradientStopPair{
                    spec.activeBar.top.lighter(108), spec.activeBar.bottom.lighter(106)}
                : spec.activeBar;
    }
    else if (state.pressed)
    {
      stops = {
        SinkChromeStyle::blendColors(spec.buttonRest.bottom, QColor{0, 0, 0}, 0.28),
        spec.buttonRest.top,
      };
    }
    else if (state.hovered)
    {
      stops = spec.buttonHover;
    }

    const auto borderColor =
      !state.enabled
        ? SinkChromeStyle::blendColors(spec.substrateBase, spec.borderRest, 0.45)
        : (isCheckedToolBtn
             ? spec.rimGlow
             : ((state.hovered || state.active || state.pressed) ? spec.borderHover
                                                                 : spec.borderRest));

    const auto fillGrad = makeShadedGradient(r, stops, shadingT, false, 255);

    QPainterPath shapePath;
    const double chamferPx =
      role == SurfaceRole::ToolButton ? (isCrescentSpire ? 4.5 : 4.0) : 5.0;
    if (isCrescentSpire)
    {
      shapePath = crescentRectPath(rect, chamferPx, false);
    }
    else if (isBeveled)
    {
      shapePath = chamferedRect(rect, chamferPx);
    }
    else
    {
      shapePath.addRoundedRect(r, 3.0, 3.0);
    }

    painter.fillPath(shapePath, fillGrad);

    const double lineInset =
      isCrescentSpire
        ? std::min({chamferPx, r.width() * 0.24, r.height() * 0.24}) * 1.4 + 0.5
        : (isBeveled ? clampedChamfer(r, chamferPx) + 1.0 : 3.0);

    if (state.enabled && shadingT > 0.08 && !state.pressed && !isCheckedToolBtn)
    {
      const int sheenAlpha = static_cast<int>(
        std::lround((state.active ? 95.0 : (state.hovered ? 85.0 : 52.0)) * shadingT));
      drawTopSpecularLine(
        painter, r, lineInset, lineInset, withAlpha(specularCol, sheenAlpha));
    }

    if (isCheckedToolBtn)
    {
      if (r.width() > lineInset * 2.0 + 2.0)
      {
        painter.setPen(QPen{spec.activeBar.top, 2.0});
        painter.drawLine(
          QPointF{r.left() + lineInset, r.bottom() - 1.5},
          QPointF{r.right() - lineInset, r.bottom() - 1.5});
      }
    }

    const double minInnerGlowExtent = isCrescentSpire ? 8.0 : 6.0;
    if (
      (isBeveled || isCrescentSpire) && state.enabled && (state.hovered || state.active)
      && shadingT > 0.15 && r.width() > minInnerGlowExtent
      && r.height() > minInnerGlowExtent)
    {
      const auto innerGlow =
        isCrescentSpire
          ? crescentRectPath(
              rect.adjusted(1.0, 1.0, -1.0, -1.0), std::max(2.0, chamferPx - 1.0), false)
          : chamferedRect(
              rect.adjusted(1.0, 1.0, -1.0, -1.0), std::max(0.0, chamferPx - 1.0));
      painter.setPen(
        QPen{withAlpha(spec.rimGlow, static_cast<int>(std::lround(72.0 * shadingT))), 1.0});
      painter.setBrush(Qt::NoBrush);
      painter.drawPath(innerGlow);
    }

    auto borderPen = QPen{borderColor, isCheckedToolBtn ? 1.5 : 1.0};
    if (isCrescentSpire)
    {
      borderPen.setJoinStyle(Qt::MiterJoin);
    }
    painter.setPen(borderPen);
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(shapePath);
    break;
  }

  case SurfaceRole::HeaderBar:
  case SurfaceRole::DockTitle: {
    const auto r = snappedRect(rect);
    const auto stops =
      (state.active && role == SurfaceRole::HeaderBar)
        ? spec.activeBar
        : (state.hovered ? spec.buttonHover
                         : (state.active ? GradientStopPair{
                                             SinkChromeStyle::blendColors(
                                               spec.frameBevel.top, spec.buttonHover.top, 0.45),
                                             spec.frameBevel.bottom}
                                         : spec.frameBevel));
    const auto fillGrad = makeShadedGradient(r, stops, shadingT, state.vertical, 255);
    const auto borderColor = !state.enabled
                               ? SinkChromeStyle::blendColors(
                                   spec.substrateBase, spec.borderRest, 0.45)
                               : ((state.hovered || state.active) ? spec.borderHover
                                                                  : spec.borderRest);

    if (isCrescentSpire)
    {
      const bool useCrown =
        (role == SurfaceRole::DockTitle) && !state.vertical && !state.plain;
      const auto path =
        useCrown ? necroHeaderCapPath(rect, false) : crescentRectPath(rect, 4.0, true);

      drawForgedOuterRim(painter, rect, path, spec, 2.6);
      painter.fillPath(path, fillGrad);

      auto borderPen = QPen{borderColor, 1.1};
      borderPen.setJoinStyle(Qt::MiterJoin);
      painter.setPen(borderPen);
      painter.setBrush(Qt::NoBrush);
      painter.drawPath(path);

      if (useCrown)
      {
        drawNecroHeaderCrest(painter, r, false, spec, stops.top);
      }
    }
    else if (isBeveled)
    {
      const auto path = notchedHeaderBar(rect, 6.0);
      painter.fillPath(path, fillGrad);

      if (shadingT > 0.1)
      {
        const int sheenAlpha = static_cast<int>(std::lround(75.0 * shadingT));
        drawTopSpecularLine(
          painter, r, clampedChamfer(r, 6.0) + 1.0, r.width() * 0.25,
          withAlpha(specularCol, sheenAlpha));
      }

      painter.setPen(QPen{borderColor, 1.0});
      painter.setBrush(Qt::NoBrush);
      painter.drawPath(path);
    }
    else
    {
      painter.fillRect(rect, fillGrad);
      if (shadingT > 0.1)
      {
        drawTopSpecularLine(
          painter,
          r,
          1.0,
          1.0,
          withAlpha(specularCol, static_cast<int>(std::lround(45.0 * shadingT))));
      }
      painter.setPen(QPen{borderColor, 1.0});
      painter.drawLine(QPointF{r.left(), r.bottom()}, QPointF{r.right(), r.bottom()});
      if (role == SurfaceRole::HeaderBar)
      {
        painter.setPen(
          QPen{SinkChromeStyle::blendColors(spec.substrateBase, borderColor, 0.65), 1.0});
        painter.drawLine(QPointF{r.right(), r.top()}, QPointF{r.right(), r.bottom()});
      }
    }
    break;
  }

  case SurfaceRole::TabActive:
  case SurfaceRole::TabInactive: {
    const auto r = snappedRect(rect);
    const bool isTabActive = (role == SurfaceRole::TabActive);
    const auto stops =
      isTabActive
        ? spec.buttonHover
        : (state.hovered
             ? GradientStopPair{
                 SinkChromeStyle::blendColors(spec.buttonRest.top, spec.buttonHover.top, 0.55),
                 SinkChromeStyle::blendColors(
                   spec.buttonRest.bottom, spec.buttonHover.bottom, 0.55)}
             : GradientStopPair{
                 SinkChromeStyle::blendColors(spec.paneInterior, spec.buttonRest.top, 0.55),
                 spec.paneInterior});
    const int alpha = isTabActive ? 255 : opacityAlpha;
    const auto fillGrad = makeShadedGradient(r, stops, shadingT, state.vertical, alpha);
    const auto borderColor = !state.enabled
                               ? SinkChromeStyle::blendColors(
                                   spec.substrateBase, spec.borderRest, 0.45)
                               : ((isTabActive || state.hovered) ? spec.borderHover
                                                                 : spec.borderRest);

    QPainterPath path;
    if (isCrescentSpire)
    {
      if (isTabActive && !state.vertical)
      {
        path = necroHeaderCapPath(rect, true);
        drawForgedOuterRim(painter, rect, path, spec, 2.4);
      }
      else
      {
        const double topInset =
          isTabActive ? 0.0 : std::min(4.0, std::max(0.0, rect.height() - 14.0));
        path = crescentRectPath(rect.adjusted(0.0, topInset, 0.0, 0.0), 4.5, true);
      }
    }
    else if (isBeveled)
    {
      path = isTabActive ? notchedHeaderBar(rect, 5.0)
                         : chamferedRect(rect, 4.0, true, true, false, false);
    }
    else
    {
      const double rad = 3.0;
      path.moveTo(r.left(), r.bottom());
      path.lineTo(r.left(), r.top() + rad);
      path.quadTo(r.left(), r.top(), r.left() + rad, r.top());
      path.lineTo(r.right() - rad, r.top());
      path.quadTo(r.right(), r.top(), r.right(), r.top() + rad);
      path.lineTo(r.right(), r.bottom());
      path.closeSubpath();
    }

    painter.fillPath(path, fillGrad);
    auto borderPen = QPen{borderColor, (isCrescentSpire && isTabActive) ? 1.15 : 1.0};
    if (isCrescentSpire)
    {
      borderPen.setJoinStyle(Qt::MiterJoin);
    }
    painter.setPen(borderPen);
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(path);

    if (isCrescentSpire)
    {
      if (isTabActive && state.enabled && !state.vertical)
      {
        drawNecroHeaderCrest(painter, r, true, spec, stops.top);
      }
    }
    else if (isTabActive && state.enabled)
    {
      const double leftInset = isBeveled ? clampedChamfer(r, 5.0) : 2.0;
      const double rightInset = isBeveled ? std::max(4.0, r.width() * 0.22) : 2.0;
      if (r.width() > leftInset + rightInset + 2.0)
      {
        painter.setPen(QPen{spec.rimGlow, 2.0});
        painter.drawLine(
          QPointF{r.left() + leftInset, r.top() + 1.0},
          QPointF{r.right() - rightInset, r.top() + 1.0});
      }
    }
    break;
  }

  case SurfaceRole::BladeStrip: {
    const auto r = snappedRect(rect);
    const auto stops = state.active
                         ? spec.buttonHover
                         : (state.hovered ? spec.buttonHover : spec.frameBevel);
    const auto fillGrad =
      makeShadedGradient(r, stops, shadingT, state.vertical, opacityAlpha);
    const auto borderColor = !state.enabled
                               ? SinkChromeStyle::blendColors(
                                   spec.substrateBase, spec.borderRest, 0.45)
                               : ((state.hovered || state.active) ? spec.borderHover
                                                                  : spec.borderRest);

    QPainterPath path;
    if (isCrescentSpire)
    {
      path = crescentRectPath(rect, 5.0, false);
      drawForgedOuterRim(painter, rect, path, spec, 2.4);
    }
    else if (isBeveled)
    {
      path = chamferedRect(rect, 5.0);
    }
    else
    {
      path.addRect(r);
    }

    painter.fillPath(path, fillGrad);

    if (state.enabled && (state.hovered || state.active) && shadingT > 0.1)
    {
      const int glowAlpha = static_cast<int>(std::lround(80.0 * shadingT));
      painter.setPen(QPen{withAlpha(spec.rimGlow, glowAlpha), 1.5});
      painter.setBrush(Qt::NoBrush);
      painter.drawPath(path);
    }

    auto borderPen = QPen{borderColor, 1.0};
    if (isCrescentSpire)
    {
      borderPen.setJoinStyle(Qt::MiterJoin);
    }
    painter.setPen(borderPen);
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(path);

    if (isCrescentSpire && rect.height() >= 72.0 && r.width() >= 12.0)
    {
      const double cx = r.center().x();
      const double capW = std::min(3.0, r.width() * 0.22);
      const auto capFill = ornamentColorForFill(spec, stops.top);
      painter.setPen(ornamentPen(spec, capFill, 0.6));
      painter.setBrush(capFill);

      auto topCap = QPainterPath{};
      topCap.moveTo(cx, r.top() + 3.5);
      topCap.lineTo(cx + capW, r.top() + 14.5);
      topCap.lineTo(cx, r.top() + 17.5);
      topCap.lineTo(cx - capW, r.top() + 14.5);
      topCap.closeSubpath();
      painter.drawPath(topCap);

      auto botCap = QPainterPath{};
      botCap.moveTo(cx, r.bottom() - 3.5);
      botCap.lineTo(cx + capW, r.bottom() - 14.5);
      botCap.lineTo(cx, r.bottom() - 17.5);
      botCap.lineTo(cx - capW, r.bottom() - 14.5);
      botCap.closeSubpath();
      painter.drawPath(botCap);
    }
    break;
  }

  case SurfaceRole::SplitterHandle: {
    const bool activeVisual = state.hovered || state.pressed;
    const auto channelColor = SinkChromeStyle::blendColors(
      spec.substrateBase, spec.borderRest, activeVisual ? 0.50 : 0.24);
    painter.setPen(Qt::NoPen);
    painter.fillRect(rect, channelColor);

    const bool drawGrip = state.active || activeVisual;
    if (drawGrip)
    {
      const bool isTall = rect.height() >= rect.width();
      const auto knobColor =
        activeVisual
          ? spec.rimGlow
          : SinkChromeStyle::blendColors(spec.borderRest, spec.rimGlow, 0.45 * shadingT);

      if (isCrescentSpire)
      {
        const double majorExtent = isTall ? rect.height() : rect.width();
        const double minorExtent = isTall ? rect.width() : rect.height();
        if (majorExtent >= 14.0 && minorExtent >= 3.0)
        {
          const double halfLen = std::min(24.0, std::max(6.0, majorExtent * 0.5 - 2.0));
          const double lenScale = halfLen / 24.0;
          const double tineOuter = std::min(2.7, minorExtent * 0.5 - 0.3);
          const double tineInner = std::min(1.8, tineOuter - 0.7);
          const double spireHalfW = std::min(1.15, tineInner - 0.45);
          const double drawSpireHalfW =
            spireHalfW >= 0.45 ? spireHalfW : std::max(0.5, minorExtent * 0.24);

          painter.save();
          painter.translate(rect.center());
          if (!isTall)
          {
            painter.rotate(90.0);
          }

          painter.setPen(ornamentPen(spec, knobColor, 0.6));
          painter.setBrush(knobColor);

          auto spire = QPainterPath{};
          spire.moveTo(0.0, -halfLen);
          spire.lineTo(drawSpireHalfW, 0.0);
          spire.lineTo(0.0, halfLen);
          spire.lineTo(-drawSpireHalfW, 0.0);
          spire.closeSubpath();
          painter.drawPath(spire);

          if (spireHalfW >= 0.45 && (tineOuter - tineInner) >= 0.45)
          {
            const auto tineFill =
              withAlpha(knobColor, static_cast<int>(std::lround(knobColor.alpha() * 0.85)));
            painter.setBrush(tineFill);
            const double tineBotInner = tineInner + (tineOuter - tineInner) * 0.55;
            for (const double dir : {-1.0, 1.0})
            {
              auto tine = QPainterPath{};
              tine.moveTo(dir * tineOuter, -11.0 * lenScale);
              tine.lineTo(dir * tineInner, -9.0 * lenScale);
              tine.lineTo(dir * tineBotInner, 14.0 * lenScale);
              tine.lineTo(dir * tineOuter, 14.0 * lenScale);
              tine.closeSubpath();
              painter.drawPath(tine);
            }
          }

          painter.restore();
        }
      }
      else
      {
        auto gripRect = QRectF{};
        if (isTall)
        {
          const double gripH = std::min(40.0, std::max(8.0, rect.height() - 4.0));
          const double gripW = std::max(2.0, rect.width() - 2.0);
          gripRect = QRectF{
            rect.center().x() - gripW * 0.5,
            rect.center().y() - gripH * 0.5,
            gripW,
            gripH,
          };
        }
        else
        {
          const double gripW = std::min(40.0, std::max(8.0, rect.width() - 4.0));
          const double gripH = std::max(2.0, rect.height() - 2.0);
          gripRect = QRectF{
            rect.center().x() - gripW * 0.5,
            rect.center().y() - gripH * 0.5,
            gripW,
            gripH,
          };
        }

        if (isBeveled && gripRect.width() >= 2.0 && gripRect.height() >= 2.0)
        {
          const auto gripPath = chamferedRect(gripRect, 2.0);
          painter.fillPath(gripPath, knobColor);
        }
        else
        {
          painter.fillRect(gripRect, knobColor);
        }
      }
    }
    break;
  }

  case SurfaceRole::StatusBar: {
    const auto r = snappedRect(rect);
    const auto fillGrad =
      makeShadedGradient(r, spec.frameBevel, shadingT * 0.75, false, opacityAlpha);
    painter.fillRect(rect, fillGrad);

    painter.setPen(QPen{spec.borderRest, 1.0});
    painter.drawLine(QPointF{r.left(), r.top()}, QPointF{r.right(), r.top()});

    if (shadingT > 0.1)
    {
      drawTopSpecularLine(
        painter,
        r,
        0.0,
        0.0,
        withAlpha(specularCol, static_cast<int>(std::lround(38.0 * shadingT))));
    }
    break;
  }
  }

  painter.restore();
}

class TranslucentBackdropFilter : public QObject
{
public:
  explicit TranslucentBackdropFilter(QObject* parent = nullptr)
    : QObject{parent}
  {
  }

protected:
  bool eventFilter(QObject* watched, QEvent* event) override
  {
    if (event && event->type() == QEvent::Paint)
    {
      if (auto* widget = qobject_cast<QWidget*>(watched))
      {
        auto painter = QPainter{widget};
        SinkChromeStyle::drawSurface(
          painter,
          QRectF{widget->rect()},
          SurfaceRole::WindowBackdrop,
          SurfaceState{widget->isEnabled(), false, false, widget->isActiveWindow(), false},
          widget);
      }
    }
    return QObject::eventFilter(watched, event);
  }
};

} // namespace

size_t qHash(const TileCacheKey& key, const size_t seed) noexcept
{
  return qHashMulti(
    seed,
    key.role,
    key.stateBits,
    key.shape,
    key.opacity,
    key.shading,
    key.colorGroup,
    key.width,
    key.height,
    key.dprBucket,
    key.themeHash,
    key.paletteCacheKey);
}

SinkChromeStyle::SinkChromeStyle(QStyle* baseStyle)
  : QProxyStyle{baseStyle}
{
  init();
}

SinkChromeStyle::SinkChromeStyle(const QString& key)
  : QProxyStyle{key}
{
  init();
}

SinkChromeStyle::~SinkChromeStyle()
{
  m_tileCache.clear();
  m_backdropTiles.clear();
  clearSpecCache();
  if (s_instance == this)
  {
    s_instance = nullptr;
  }
}

void SinkChromeStyle::init()
{
  s_instance = this;
  m_tileCache.setMaxCost(16 * 1024); // 16 MiB cap in KiB
  m_backdropFilter = new TranslucentBackdropFilter{this};
  refreshCachedPreferences();

  m_notifierConnection +=
    PreferenceManager::instance().preferenceDidChangeNotifier.connect(
      [](const std::filesystem::path& path) {
        if (
          path == Preferences::ChromeShape.path || path == Preferences::PaneOpacity.path
          || path == Preferences::ShadingIntensity.path)
        {
          applyPreferences();
        }
      });
}

void SinkChromeStyle::refreshCachedPreferences()
{
  m_cachedShape = readChromeShapePreference();
  m_cachedPaneOpacity = readPaneOpacityPreference();
  m_cachedShadingIntensity = readShadingIntensityPreference();
}

SinkChromeStyle* SinkChromeStyle::instance()
{
  return s_instance;
}

ThemeSurfaceSpec SinkChromeStyle::specForTheme(
  const std::string& themeName, const QPalette& fallbackPalette)
{
  const auto canonical = Preferences::canonicalThemeName(themeName);

  if (canonical == Preferences::RoyalTheme)
  {
    return ThemeSurfaceSpec{
      .id = QStringLiteral("Royal"),
      .isDark = true,
      .substrateBase = QColor{0x26, 0x15, 0x16},
      .substrateMesh = QColor{0x44, 0x2B, 0x24},
      .paneInterior = QColor{0x1B, 0x0F, 0x10},
      .frameBevel = {QColor{0x3E, 0x24, 0x22}, QColor{0x20, 0x11, 0x12}},
      .buttonRest = {QColor{0x38, 0x21, 0x22}, QColor{0x25, 0x14, 0x15}},
      .buttonHover = {QColor{0x4A, 0x2D, 0x2A}, QColor{0x30, 0x1C, 0x1C}},
      .activeBar = {QColor{0x8A, 0x66, 0x2A}, QColor{0x5E, 0x42, 0x18}},
      .borderRest = QColor{0x7E, 0x64, 0x38},
      .borderHover = QColor{0xC4, 0x9E, 0x52},
      .rimGlow = QColor{0xC4, 0x9E, 0x52},
      .textPrimary = QColor{0xFF, 0xFF, 0xFF},
      .textMuted = QColor{0xD6, 0xCA, 0xC4},
      .textDisabled = QColor{0x84, 0x76, 0x72},
      .textOnActiveBar = QColor{0xFF, 0xFF, 0xFF},
    };
  }

  if (canonical == Preferences::GoldnightTheme)
  {
    // Strictly achromatic neutral black surfaces (R == G == B) + pale champagne-gold bevels
    return ThemeSurfaceSpec{
      .id = QStringLiteral("Goldnight"),
      .isDark = true,
      .substrateBase = QColor{0x12, 0x12, 0x12},
      .substrateMesh = QColor{0x24, 0x24, 0x24},
      .paneInterior = QColor{0x08, 0x08, 0x08},
      .frameBevel = {QColor{0x20, 0x20, 0x20}, QColor{0x0E, 0x0E, 0x0E}},
      .buttonRest = {QColor{0x22, 0x22, 0x22}, QColor{0x12, 0x12, 0x12}},
      .buttonHover = {QColor{0x2E, 0x2E, 0x2E}, QColor{0x1B, 0x1B, 0x1B}},
      .activeBar = {QColor{0x8C, 0x74, 0x3A}, QColor{0x5E, 0x4C, 0x22}},
      .borderRest = QColor{0xA8, 0x91, 0x5C},
      .borderHover = QColor{0xEC, 0xD6, 0x9A},
      .rimGlow = QColor{0xEC, 0xD6, 0x9A},
      .textPrimary = QColor{0xFF, 0xFF, 0xFF},
      .textMuted = QColor{0xD0, 0xD0, 0xD0},
      .textDisabled = QColor{0x76, 0x76, 0x76},
      .textOnActiveBar = QColor{0xFF, 0xFF, 0xFF},
    };
  }

  if (canonical == Preferences::EmeralisTheme)
  {
    return ThemeSurfaceSpec{
      .id = QStringLiteral("Emeralis"),
      .isDark = true,
      .substrateBase = QColor{0x0D, 0x1E, 0x0B},
      .substrateMesh = QColor{0x1C, 0x48, 0x14},
      .paneInterior = QColor{0x06, 0x0E, 0x05},
      .frameBevel = {QColor{0x1C, 0x48, 0x14}, QColor{0x0B, 0x1F, 0x09}},
      .buttonRest = {QColor{0x1D, 0x45, 0x15}, QColor{0x0F, 0x26, 0x0B}},
      .buttonHover = {QColor{0x2A, 0x64, 0x1E}, QColor{0x16, 0x3A, 0x10}},
      .activeBar = {QColor{0xB4, 0xEA, 0x32}, QColor{0x78, 0xBE, 0x1E}},
      .borderRest = QColor{0x37, 0x74, 0x28},
      .borderHover = QColor{0x52, 0xB5, 0x24},
      .rimGlow = QColor{0x74, 0xC9, 0x3B},
      .textPrimary = QColor{0xC5, 0xE0, 0xB4},
      .textMuted = QColor{0x9F, 0xB5, 0x95},
      .textDisabled = QColor{0x58, 0x6B, 0x53},
      .textOnActiveBar = QColor{0x0B, 0x16, 0x07},
    };
  }

  if (canonical == Preferences::OssuaryTheme)
  {
    return ThemeSurfaceSpec{
      .id = QStringLiteral("Ossuary"),
      .isDark = false,
      .substrateBase = QColor{0xCB, 0xC1, 0xAF},
      .substrateMesh = QColor{0x6E, 0x64, 0x58},
      .paneInterior = QColor{0xDA, 0xD2, 0xC2},
      .frameBevel = {QColor{0xD6, 0xCD, 0xBD}, QColor{0xB9, 0xAF, 0x9C}},
      .buttonRest = {QColor{0xD5, 0xCC, 0xBC}, QColor{0xBC, 0xB1, 0x9E}},
      .buttonHover = {QColor{0xC8, 0xBC, 0xAF}, QColor{0xAE, 0xA0, 0x92}},
      .activeBar = {QColor{0x8F, 0x22, 0x2C}, QColor{0x5E, 0x14, 0x1C}},
      .borderRest = QColor{0x4A, 0x42, 0x3D},
      .borderHover = QColor{0x18, 0x14, 0x16},
      .rimGlow = QColor{0x1A, 0x15, 0x17},
      .textPrimary = QColor{0x09, 0x07, 0x08},
      .textMuted = QColor{0x21, 0x1C, 0x1B},
      .textDisabled = QColor{0x2D, 0x27, 0x24},
      .textOnActiveBar = QColor{0xF0, 0xE8, 0xD8},
    };
  }

  // Dark and System: derive cleanly from fallbackPalette so Standard/Beveled,
  // variable shading, and pane translucency work seamlessly across all 5 themes.
  const auto window = fallbackPalette.color(QPalette::Window);
  const auto base = fallbackPalette.color(QPalette::Base);
  const auto button = fallbackPalette.color(QPalette::Button);
  const auto highlight = fallbackPalette.color(QPalette::Highlight);
  const auto mid = fallbackPalette.color(QPalette::Mid);
  const auto accentRaw = fallbackPalette.color(QPalette::Accent);
  const auto windowText = fallbackPalette.color(QPalette::WindowText);
  const auto highlightedText = fallbackPalette.color(QPalette::HighlightedText);
  const auto disabledText = fallbackPalette.color(QPalette::Disabled, QPalette::WindowText);

  const bool isDark = window.lightness() < 128;
  const auto accent =
    (accentRaw.isValid() && std::abs(accentRaw.lightness() - window.lightness()) >= 20)
      ? accentRaw
      : highlight;

  const auto frameBevel =
    isDark
      ? GradientStopPair{
          blendColors(window, windowText, 0.12), blendColors(window, QColor{0, 0, 0}, 0.25)}
      : GradientStopPair{
          blendColors(window, QColor{255, 255, 255}, 0.40),
          blendColors(window, windowText, 0.08)};

  const auto buttonRest =
    isDark
      ? GradientStopPair{
          blendColors(button, windowText, 0.08), blendColors(button, QColor{0, 0, 0}, 0.22)}
      : GradientStopPair{
          blendColors(button, QColor{255, 255, 255}, 0.45),
          blendColors(button, windowText, 0.06)};

  const auto buttonHover =
    isDark
      ? GradientStopPair{
          blendColors(button, accent, 0.24), blendColors(button, QColor{0, 0, 0}, 0.10)}
      : GradientStopPair{
          blendColors(button, accent, 0.16), blendColors(button, accent, 0.08)};

  const auto activeBar = GradientStopPair{
    highlight.lighter(112),
    highlight.darker(115),
  };

  const auto activeMid = blendColors(activeBar.top, activeBar.bottom, 0.5);
  auto textOnActive = highlightedText;
  if (contrastRatio(textOnActive, activeMid) < 4.5)
  {
    const auto white = QColor{0xFF, 0xFF, 0xFF};
    const auto darkInk = QColor{0x10, 0x10, 0x10};
    textOnActive =
      contrastRatio(white, activeMid) >= contrastRatio(darkInk, activeMid) ? white : darkInk;
  }

  const auto borderRest =
    (std::abs(mid.lightness() - window.lightness()) >= 25)
      ? blendColors(window, mid, 0.80)
      : blendColors(window, windowText, isDark ? 0.24 : 0.28);

  const auto rimGlow =
    isDark ? blendColors(accent, QColor{255, 255, 255}, 0.22)
           : blendColors(accent, QColor{255, 255, 255}, 0.15);

  return ThemeSurfaceSpec{
    .id = canonical == Preferences::DarkTheme ? QStringLiteral("Dark")
                                              : QStringLiteral("System"),
    .isDark = isDark,
    .substrateBase = window,
    .substrateMesh = blendColors(window, windowText, isDark ? 0.10 : 0.09),
    .paneInterior = blendColors(base, window, isDark ? 0.35 : 0.25),
    .frameBevel = frameBevel,
    .buttonRest = buttonRest,
    .buttonHover = buttonHover,
    .activeBar = activeBar,
    .borderRest = borderRest,
    .borderHover = accent,
    .rimGlow = rimGlow,
    .textPrimary = windowText,
    .textMuted = blendColors(windowText, window, 0.32),
    .textDisabled = (disabledText.isValid() && disabledText != windowText)
                      ? disabledText
                      : blendColors(windowText, window, 0.55),
    .textOnActiveBar = textOnActive,
  };
}

ThemeSurfaceSpec SinkChromeStyle::activeSpec(const QPalette& fallbackPalette)
{
  const auto theme = s_lockedSessionTheme
                       ? *s_lockedSessionTheme
                       : Preferences::canonicalThemeName(pref(Preferences::Theme));
  const auto palKey = fallbackPalette.cacheKey();
  const auto colorGroup = static_cast<uint8_t>(fallbackPalette.currentColorGroup());

  for (const auto& [key, cached] : s_specCache)
  {
    if (
      key.paletteCacheKey == palKey && key.colorGroup == colorGroup
      && key.theme == theme)
    {
      return cached;
    }
  }

  auto spec = specForTheme(theme, fallbackPalette);
  if (s_specCache.size() >= 16u)
  {
    s_specCache.erase(s_specCache.begin());
  }
  s_specCache.emplace_back(SpecCacheKey{theme, palKey, colorGroup}, spec);
  return spec;
}

ChromeShape SinkChromeStyle::activeShape()
{
  return s_instance ? s_instance->m_cachedShape : readChromeShapePreference();
}

int SinkChromeStyle::activePaneOpacity()
{
  return s_instance ? s_instance->m_cachedPaneOpacity : readPaneOpacityPreference();
}

int SinkChromeStyle::activeShadingIntensity()
{
  return s_instance ? s_instance->m_cachedShadingIntensity
                    : readShadingIntensityPreference();
}

void SinkChromeStyle::lockSessionTheme(std::optional<std::string> themeName)
{
  if (themeName.has_value())
  {
    s_lockedSessionTheme = Preferences::canonicalThemeName(*themeName);
  }
  else
  {
    s_lockedSessionTheme.reset();
  }
  clearSpecCache();
  if (s_instance)
  {
    s_instance->m_tileCache.clear();
    s_instance->m_backdropTiles.clear();
  }
}

void SinkChromeStyle::applyPreferences()
{
  clearSpecCache();
  if (s_instance)
  {
    s_instance->refreshCachedPreferences();
    s_instance->m_tileCache.clear();
    s_instance->m_backdropTiles.clear();
  }

  if (!qApp)
  {
    return;
  }

  for (auto* topLevel : QApplication::topLevelWidgets())
  {
    if (topLevel && topLevel->isVisible())
    {
      topLevel->update();
    }
  }
}

QColor SinkChromeStyle::blendColors(const QColor& a, const QColor& b, const double t)
{
  const auto clamped = std::clamp(t, 0.0, 1.0);
  const auto inv = 1.0 - clamped;
  return QColor{
    static_cast<int>(std::lround(a.red() * inv + b.red() * clamped)),
    static_cast<int>(std::lround(a.green() * inv + b.green() * clamped)),
    static_cast<int>(std::lround(a.blue() * inv + b.blue() * clamped)),
    static_cast<int>(std::lround(a.alpha() * inv + b.alpha() * clamped)),
  };
}

void SinkChromeStyle::drawSurface(
  QPainter& painter,
  const QRectF& rect,
  const SurfaceRole role,
  const SurfaceState& state,
  const QWidget* widget)
{
  if (rect.width() <= 0.5 || rect.height() <= 0.5)
  {
    return;
  }

  const auto palette =
    widget ? widget->palette() : (qApp ? QGuiApplication::palette() : QPalette{});
  const auto spec = activeSpec(palette);
  const auto shape = activeShape();
  const int opacity = activePaneOpacity();
  const int shading = activeShadingIntensity();

  const auto w = static_cast<int>(std::ceil(rect.width()));
  const auto h = static_cast<int>(std::ceil(rect.height()));
  const auto transform = painter.transform();
  const bool pureTranslation = transform.type() <= QTransform::TxTranslate;
  const bool integerOrigin =
    rect.left() == std::floor(rect.left()) && rect.top() == std::floor(rect.top());
  const bool isContainerRole =
    role == SurfaceRole::WindowBackdrop || role == SurfaceRole::Panel
    || role == SurfaceRole::GroupBox || role == SurfaceRole::StatusBar;
  const bool canCache =
    s_instance != nullptr && QGuiApplication::instance() != nullptr && !isContainerRole
    && w > 0 && h > 0 && w <= 512 && h <= 512 && pureTranslation && integerOrigin;

  if (canCache)
  {
    const double dpr = painter.device() ? painter.device()->devicePixelRatioF() : 1.0;
    const int dprKey = std::clamp(static_cast<int>(std::lround(dpr * 100.0)), 1, 65535);
    const uint8_t stateBits = static_cast<uint8_t>(
      (state.enabled ? 1u : 0u) | (state.hovered ? 2u : 0u) | (state.pressed ? 4u : 0u)
      | (state.active ? 8u : 0u) | (state.vertical ? 16u : 0u)
      | (state.plain ? 32u : 0u));
    const auto key = TileCacheKey{
      .role = static_cast<uint8_t>(role),
      .stateBits = stateBits,
      .shape = static_cast<uint8_t>(shape),
      .opacity = static_cast<uint8_t>(opacity),
      .shading = static_cast<uint8_t>(shading),
      .colorGroup = static_cast<uint8_t>(palette.currentColorGroup()),
      .width = static_cast<uint16_t>(w),
      .height = static_cast<uint16_t>(h),
      .dprBucket = static_cast<uint16_t>(dprKey),
      .themeHash = ::qHash(spec.id),
      .paletteCacheKey = palette.cacheKey(),
    };

    if (const auto* cached = s_instance->m_tileCache.object(key))
    {
      painter.drawPixmap(rect.topLeft(), *cached);
      return;
    }

    auto* tile = new QPixmap{
      std::max(1, static_cast<int>(std::ceil(w * dpr))),
      std::max(1, static_cast<int>(std::ceil(h * dpr)))};
    tile->setDevicePixelRatio(dpr);
    tile->fill(Qt::transparent);

    {
      auto tilePainter = QPainter{tile};
      renderSurfaceDirectly(
        tilePainter,
        QRectF{0.0, 0.0, rect.width(), rect.height()},
        role,
        state,
        spec,
        shape,
        opacity,
        shading);
    }

    painter.drawPixmap(rect.topLeft(), *tile);
    const auto costKiB = std::max<qsizetype>(
      1,
      (static_cast<qsizetype>(tile->width()) * static_cast<qsizetype>(tile->height()) * 4)
        / 1024);
    s_instance->m_tileCache.insert(key, tile, costKiB);
    return;
  }

  renderSurfaceDirectly(
    painter,
    rect,
    role,
    state,
    spec,
    shape,
    opacity,
    shading,
    s_instance ? &s_instance->m_backdropTiles : nullptr);
}

void SinkChromeStyle::drawBladeExpandGlyph(
  QPainter& painter,
  const QPointF& center,
  const double maxWidth,
  const bool pointsRight,
  const QColor& color,
  const QPalette& fallbackPalette)
{
  const double s = std::clamp((maxWidth - 2.0) / 13.0, 0.55, 1.15);
  const auto spec = activeSpec(fallbackPalette);

  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.translate(center);
  if (pointsRight)
  {
    painter.scale(-1.0, 1.0);
  }

  painter.setPen(ornamentPen(spec, color, 0.7));
  painter.setBrush(color);

  auto needle = QPainterPath{};
  needle.moveTo(-6.5 * s, 0.0);
  needle.lineTo(4.5 * s, -1.2 * s);
  needle.lineTo(5.5 * s, 0.0);
  needle.lineTo(4.5 * s, 1.2 * s);
  needle.closeSubpath();
  painter.drawPath(needle);

  for (const double dir : {-1.0, 1.0})
  {
    auto horn = QPainterPath{};
    horn.moveTo(4.0 * s, dir * 2.3 * s);
    horn.lineTo(-2.5 * s, dir * 2.6 * s);
    horn.lineTo(-0.5 * s, dir * 4.2 * s);
    horn.quadTo(1.5 * s, dir * 7.5 * s, 5.5 * s, dir * 8.5 * s);
    horn.quadTo(2.5 * s, dir * 5.2 * s, 4.0 * s, dir * 2.3 * s);
    horn.closeSubpath();
    painter.drawPath(horn);
  }

  painter.restore();
}

int SinkChromeStyle::styleHint(
  const StyleHint hint,
  const QStyleOption* option,
  const QWidget* widget,
  QStyleHintReturn* returnData) const
{
  if (hint == QStyle::SH_MenuBar_AltKeyNavigation)
  {
    return 0;
  }
  if (
    hint == QStyle::SH_GroupBox_TextLabelVerticalAlignment
    && activeShape() == ChromeShape::CrescentSpire)
  {
    return static_cast<int>(Qt::AlignTop);
  }
  return QProxyStyle::styleHint(hint, option, widget, returnData);
}

int SinkChromeStyle::pixelMetric(
  const PixelMetric metric, const QStyleOption* option, const QWidget* widget) const
{
  if (metric == QStyle::PM_ToolBarSeparatorExtent)
  {
    return 12;
  }
  return QProxyStyle::pixelMetric(metric, option, widget);
}

QRect SinkChromeStyle::subControlRect(
  const ComplexControl cc,
  const QStyleOptionComplex* opt,
  const SubControl sc,
  const QWidget* widget) const
{
  auto rect = QProxyStyle::subControlRect(cc, opt, sc, widget);
  if (
    cc == QStyle::CC_GroupBox && sc == QStyle::SC_GroupBoxLabel && opt != nullptr
    && activeShape() == ChromeShape::CrescentSpire && opt->rect.width() >= 96
    && !rect.isEmpty())
  {
    const auto* gbOpt = qstyleoption_cast<const QStyleOptionGroupBox*>(opt);
    const bool isLeftAligned =
      !gbOpt || ((gbOpt->textAlignment & (Qt::AlignHCenter | Qt::AlignRight)) == 0);
    if (isLeftAligned && rect.left() < opt->rect.left() + 26)
    {
      const int maxShift =
        std::max(0, opt->rect.right() - 28 - rect.right());
      const int desiredShift = (opt->rect.left() + 26) - rect.left();
      const int shift = std::min(desiredShift, maxShift);
      if (shift > 0)
      {
        rect.translate(shift, 0);
      }
    }
  }
  return rect;
}

void SinkChromeStyle::drawPrimitive(
  const PrimitiveElement element,
  const QStyleOption* option,
  QPainter* painter,
  const QWidget* widget) const
{
  if (!option || !painter)
  {
    QProxyStyle::drawPrimitive(element, option, painter, widget);
    return;
  }

  switch (element)
  {
  case QStyle::PE_IndicatorToolBarSeparator: {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    auto pen = QPen{toolbarDividerColor(option->palette), 2.0};
    pen.setCapStyle(Qt::RoundCap);
    painter->setPen(pen);

    const auto rect = QRectF{option->rect};
    if (option->state & QStyle::State_Horizontal)
    {
      const auto x = rect.center().x();
      const auto inset = std::min(5.0, rect.height() * 0.25);
      painter->drawLine(
        QPointF{x, rect.top() + inset}, QPointF{x, rect.bottom() - inset});
    }
    else
    {
      const auto y = rect.center().y();
      const auto inset = std::min(5.0, rect.width() * 0.25);
      painter->drawLine(
        QPointF{rect.left() + inset, y}, QPointF{rect.right() - inset, y});
    }

    painter->restore();
    return;
  }

  case QStyle::PE_PanelButtonCommand: {
    const auto* btnOpt = qstyleoption_cast<const QStyleOptionButton*>(option);
    const bool isFlat = btnOpt && (btnOpt->features & QStyleOptionButton::Flat);
    const bool enabled = (option->state & QStyle::State_Enabled) != 0;
    const bool hovered = (option->state & QStyle::State_MouseOver) != 0;
    const bool pressed = (option->state & QStyle::State_Sunken) != 0;
    const bool checked = (option->state & QStyle::State_On) != 0;
    const bool isDefault =
      btnOpt && (btnOpt->features & QStyleOptionButton::DefaultButton) && !isFlat;

    if (isFlat && !hovered && !pressed && !checked)
    {
      return;
    }

    drawSurface(
      *painter,
      QRectF{option->rect},
      SurfaceRole::Button,
      SurfaceState{enabled, hovered, pressed, checked || (isDefault && enabled), false},
      widget);
    return;
  }

  case QStyle::PE_PanelButtonTool: {
    if (widget && widget->inherits("tb::ui::BitmapButton"))
    {
      QProxyStyle::drawPrimitive(element, option, painter, widget);
      return;
    }

    const bool isAutoRaise = (option->state & QStyle::State_AutoRaise) != 0;
    const bool enabled = (option->state & QStyle::State_Enabled) != 0;
    const bool hovered = (option->state & QStyle::State_MouseOver) != 0;
    const bool pressed = (option->state & QStyle::State_Sunken) != 0;
    const bool checked = (option->state & QStyle::State_On) != 0;

    if (isAutoRaise && !hovered && !pressed && !checked)
    {
      return;
    }

    drawSurface(
      *painter,
      QRectF{option->rect},
      SurfaceRole::ToolButton,
      SurfaceState{enabled, hovered, pressed, checked, false},
      widget);
    return;
  }

  case QStyle::PE_FrameGroupBox: {
    const bool enabled = (option->state & QStyle::State_Enabled) != 0;
    drawSurface(
      *painter,
      QRectF{option->rect},
      SurfaceRole::GroupBox,
      SurfaceState{enabled, false, false, false, false},
      widget);
    return;
  }

  case QStyle::PE_Frame: {
    const bool hasSinkSurface = widget && widget->property("sinkSurface").isValid();
    bool isContainerPanelFrame = false;
    if (!hasSinkSurface)
    {
      const bool isLeafControl =
        widget
        && (qobject_cast<const QLineEdit*>(widget) != nullptr
            || qobject_cast<const QAbstractSpinBox*>(widget) != nullptr
            || qobject_cast<const QAbstractItemView*>(widget) != nullptr
            || qobject_cast<const QTextEdit*>(widget) != nullptr
            || qobject_cast<const QPlainTextEdit*>(widget) != nullptr
            || qobject_cast<const QComboBox*>(widget) != nullptr);
      if (!isLeafControl)
      {
        if (const auto* frameOpt = qstyleoption_cast<const QStyleOptionFrame*>(option))
        {
          isContainerPanelFrame = frameOpt->frameShape == QFrame::StyledPanel
                                  || frameOpt->frameShape == QFrame::Panel;
        }
      }
    }

    if (hasSinkSurface || isContainerPanelFrame)
    {
      const bool enabled = (option->state & QStyle::State_Enabled) != 0;
      const bool hovered = (option->state & QStyle::State_MouseOver) != 0;
      drawSurface(
        *painter,
        QRectF{option->rect},
        SurfaceRole::Panel,
        SurfaceState{enabled, hovered, false, false, false},
        widget);
      return;
    }
    break;
  }

  case QStyle::PE_FrameDockWidget: {
    const bool enabled = (option->state & QStyle::State_Enabled) != 0;
    drawSurface(
      *painter,
      QRectF{option->rect},
      SurfaceRole::Panel,
      SurfaceState{enabled, false, false, false, false},
      widget);
    return;
  }

  case QStyle::PE_FrameTabWidget: {
    const bool enabled = (option->state & QStyle::State_Enabled) != 0;
    drawSurface(
      *painter,
      QRectF{option->rect},
      SurfaceRole::Panel,
      SurfaceState{enabled, false, false, false, false},
      widget);
    return;
  }

  case QStyle::PE_PanelStatusBar: {
    const bool enabled = (option->state & QStyle::State_Enabled) != 0;
    drawSurface(
      *painter,
      QRectF{option->rect},
      SurfaceRole::StatusBar,
      SurfaceState{enabled, false, false, false, false},
      widget);
    return;
  }

  case QStyle::PE_FrameStatusBarItem: {
    return;
  }

  default:
    break;
  }

  QProxyStyle::drawPrimitive(element, option, painter, widget);
}

void SinkChromeStyle::drawControl(
  const ControlElement element,
  const QStyleOption* option,
  QPainter* painter,
  const QWidget* widget) const
{
  if (!option || !painter)
  {
    QProxyStyle::drawControl(element, option, painter, widget);
    return;
  }

  switch (element)
  {
  case QStyle::CE_PushButtonBevel: {
    drawPrimitive(QStyle::PE_PanelButtonCommand, option, painter, widget);

    if (
      const auto* btnOpt = qstyleoption_cast<const QStyleOptionButton*>(option);
      btnOpt && (btnOpt->features & QStyleOptionButton::HasMenu))
    {
      const bool enabled = (btnOpt->state & QStyle::State_Enabled) != 0;
      const bool isFlat = (btnOpt->features & QStyleOptionButton::Flat) != 0;
      const bool isActive =
        enabled
        && ((btnOpt->state & QStyle::State_On)
            || ((btnOpt->features & QStyleOptionButton::DefaultButton) && !isFlat));
      const auto spec = activeSpec(btnOpt->palette);
      const auto arrowColor =
        !enabled ? spec.textDisabled : (isActive ? spec.textOnActiveBar : spec.textPrimary);

      const auto r = QRectF{btnOpt->rect};
      const double cx = r.right() - 10.0;
      const double cy = r.center().y();
      auto tri = QPolygonF{};
      tri << QPointF{cx - 3.5, cy - 1.5} << QPointF{cx + 3.5, cy - 1.5}
          << QPointF{cx, cy + 2.5};

      painter->save();
      painter->setRenderHint(QPainter::Antialiasing, true);
      painter->setPen(Qt::NoPen);
      painter->setBrush(arrowColor);
      painter->drawPolygon(tri);
      painter->restore();
    }
    return;
  }

  case QStyle::CE_PushButtonLabel: {
    if (const auto* btnOpt = qstyleoption_cast<const QStyleOptionButton*>(option))
    {
      auto opt = *btnOpt;
      const bool enabled = (opt.state & QStyle::State_Enabled) != 0;
      const bool isFlat = (opt.features & QStyleOptionButton::Flat) != 0;
      const bool isActive =
        enabled
        && ((opt.state & QStyle::State_On)
            || ((opt.features & QStyleOptionButton::DefaultButton) && !isFlat));
      const auto spec = activeSpec(opt.palette);
      const auto textColor =
        !enabled ? spec.textDisabled : (isActive ? spec.textOnActiveBar : spec.textPrimary);
      opt.palette.setColor(QPalette::ButtonText, textColor);
      opt.palette.setColor(QPalette::WindowText, textColor);
      opt.palette.setColor(QPalette::Text, textColor);
      opt.palette.setColor(QPalette::HighlightedText, textColor);
      QProxyStyle::drawControl(element, &opt, painter, widget);
      return;
    }
    break;
  }

  case QStyle::CE_ToolButtonLabel: {
    if (const auto* tbOpt = qstyleoption_cast<const QStyleOptionToolButton*>(option))
    {
      auto opt = *tbOpt;
      const bool enabled = (opt.state & QStyle::State_Enabled) != 0;
      const auto spec = activeSpec(opt.palette);
      // Checked tool buttons render with a subtle dark/tinted depressed fill (not bright
      // activeBar), so keep primary ink for sharp contrast on both text and icons.
      const auto textColor = !enabled ? spec.textDisabled : spec.textPrimary;
      opt.palette.setColor(QPalette::ButtonText, textColor);
      opt.palette.setColor(QPalette::WindowText, textColor);
      opt.palette.setColor(QPalette::Text, textColor);
      opt.palette.setColor(QPalette::HighlightedText, textColor);
      QProxyStyle::drawControl(element, &opt, painter, widget);
      return;
    }
    break;
  }

  case QStyle::CE_TabBarTabShape: {
    const auto* tabOpt = qstyleoption_cast<const QStyleOptionTab*>(option);
    const bool enabled = (option->state & QStyle::State_Enabled) != 0;
    const bool hovered = (option->state & QStyle::State_MouseOver) != 0;
    const bool pressed = (option->state & QStyle::State_Sunken) != 0;
    const bool selected = (option->state & QStyle::State_Selected) != 0;
    const bool isBottom =
      tabOpt
      && (tabOpt->shape == QTabBar::RoundedSouth
          || tabOpt->shape == QTabBar::TriangularSouth);
    const bool isWest =
      tabOpt
      && (tabOpt->shape == QTabBar::RoundedWest
          || tabOpt->shape == QTabBar::TriangularWest);
    const bool isEast =
      tabOpt
      && (tabOpt->shape == QTabBar::RoundedEast
          || tabOpt->shape == QTabBar::TriangularEast);

    const auto role = selected ? SurfaceRole::TabActive : SurfaceRole::TabInactive;
    const auto state = SurfaceState{enabled, hovered, pressed, selected, false};

    if (isBottom)
    {
      painter->save();
      const auto rect = QRectF{option->rect};
      painter->translate(0.0, rect.top() + rect.bottom());
      painter->scale(1.0, -1.0);
      drawSurface(*painter, rect, role, state, widget);
      painter->restore();
    }
    else if (isWest || isEast)
    {
      painter->save();
      const auto rect = QRectF{option->rect};
      if (isWest)
      {
        painter->translate(rect.bottomLeft());
        painter->rotate(-90.0);
      }
      else
      {
        painter->translate(rect.topRight());
        painter->rotate(90.0);
      }
      const auto rotatedRect = QRectF{0.0, 0.0, rect.height(), rect.width()};
      drawSurface(*painter, rotatedRect, role, state, widget);
      painter->restore();
    }
    else
    {
      drawSurface(*painter, QRectF{option->rect}, role, state, widget);
    }
    return;
  }

  case QStyle::CE_TabBarTabLabel: {
    if (const auto* tabOpt = qstyleoption_cast<const QStyleOptionTab*>(option))
    {
      auto opt = *tabOpt;
      const bool enabled = (opt.state & QStyle::State_Enabled) != 0;
      const bool selected = (opt.state & QStyle::State_Selected) != 0;
      const bool hovered = (opt.state & QStyle::State_MouseOver) != 0;
      const bool isWest =
        opt.shape == QTabBar::RoundedWest || opt.shape == QTabBar::TriangularWest;
      const bool isEast =
        opt.shape == QTabBar::RoundedEast || opt.shape == QTabBar::TriangularEast;
      const bool isBottom =
        opt.shape == QTabBar::RoundedSouth || opt.shape == QTabBar::TriangularSouth;
      if (activeShape() == ChromeShape::CrescentSpire && !isWest && !isEast)
      {
        if (isBottom)
        {
          opt.rect.adjust(0, 0, 0, -2);
        }
        else
        {
          opt.rect.adjust(0, 2, 0, 0);
        }
      }
      const auto spec = activeSpec(opt.palette);
      const auto textColor =
        !enabled ? spec.textDisabled
                 : ((selected || hovered) ? spec.textPrimary : spec.textMuted);
      opt.palette.setColor(QPalette::WindowText, textColor);
      opt.palette.setColor(QPalette::ButtonText, textColor);
      opt.palette.setColor(QPalette::Text, textColor);
      opt.palette.setColor(QPalette::HighlightedText, textColor);
      QProxyStyle::drawControl(element, &opt, painter, widget);
      return;
    }
    break;
  }

  case QStyle::CE_DockWidgetTitle: {
    if (const auto* dockOpt = qstyleoption_cast<const QStyleOptionDockWidget*>(option))
    {
      const bool enabled = (dockOpt->state & QStyle::State_Enabled) != 0;
      const bool hovered = (dockOpt->state & QStyle::State_MouseOver) != 0;
      const bool active = (dockOpt->state & QStyle::State_Active) != 0;
      const bool vertical = dockOpt->verticalTitleBar;
      const bool isCrescent = activeShape() == ChromeShape::CrescentSpire;

      auto textRect =
        subElementRect(QStyle::SE_DockWidgetTitleBarText, dockOpt, widget);
      if (!textRect.isValid() || textRect.isEmpty())
      {
        textRect = dockOpt->rect.adjusted(6, 0, -6, 0);
      }
      if (isCrescent && !vertical)
      {
        textRect.adjust(0, 2, 0, 0);
      }

      QString elided;
      bool suppressCrest = false;
      if (!dockOpt->title.isEmpty() && !vertical)
      {
        elided = dockOpt->fontMetrics.elidedText(
          dockOpt->title, Qt::ElideRight, std::max(0, textRect.width()));
        if (isCrescent)
        {
          const int textEnd = textRect.left() + dockOpt->fontMetrics.horizontalAdvance(elided);
          suppressCrest = textEnd > dockOpt->rect.center().x() - 8;
        }
      }

      drawSurface(
        *painter,
        QRectF{dockOpt->rect},
        SurfaceRole::DockTitle,
        SurfaceState{enabled, hovered, false, active, vertical, suppressCrest},
        widget);

      if (!dockOpt->title.isEmpty())
      {
        const auto spec = activeSpec(dockOpt->palette);
        painter->save();
        painter->setPen(enabled ? spec.textPrimary : spec.textDisabled);
        if (vertical)
        {
          painter->translate(textRect.center());
          painter->rotate(-90.0);
          const auto rotatedRect = QRect{
            -textRect.height() / 2,
            -textRect.width() / 2,
            textRect.height(),
            textRect.width()};
          const auto verticalElided = dockOpt->fontMetrics.elidedText(
            dockOpt->title, Qt::ElideRight, std::max(0, rotatedRect.width()));
          painter->drawText(rotatedRect, Qt::AlignVCenter | Qt::AlignLeft, verticalElided);
        }
        else
        {
          painter->drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, elided);
        }
        painter->restore();
      }
      return;
    }
    break;
  }

  case QStyle::CE_HeaderSection: {
    const auto* headerOpt = qstyleoption_cast<const QStyleOptionHeader*>(option);
    const bool enabled = (option->state & QStyle::State_Enabled) != 0;
    const bool hovered = (option->state & QStyle::State_MouseOver) != 0;
    const bool pressed = (option->state & QStyle::State_Sunken) != 0;
    const bool active =
      (option->state & QStyle::State_On) != 0
      || (option->state & QStyle::State_Selected) != 0;
    const bool vertical = headerOpt && headerOpt->orientation == Qt::Vertical;

    drawSurface(
      *painter,
      QRectF{option->rect},
      SurfaceRole::HeaderBar,
      SurfaceState{enabled, hovered, pressed, active, vertical},
      widget);
    return;
  }

  case QStyle::CE_HeaderLabel: {
    if (const auto* headerOpt = qstyleoption_cast<const QStyleOptionHeader*>(option))
    {
      auto opt = *headerOpt;
      const bool enabled = (opt.state & QStyle::State_Enabled) != 0;
      const bool active =
        enabled
        && ((opt.state & QStyle::State_On) != 0
            || (opt.state & QStyle::State_Selected) != 0);
      const auto spec = activeSpec(opt.palette);
      const auto textColor =
        !enabled ? spec.textDisabled : (active ? spec.textOnActiveBar : spec.textPrimary);
      opt.palette.setColor(QPalette::ButtonText, textColor);
      opt.palette.setColor(QPalette::WindowText, textColor);
      opt.palette.setColor(QPalette::Text, textColor);
      opt.palette.setColor(QPalette::HighlightedText, textColor);

      const bool isFusionBase =
        baseStyle()
        && baseStyle()->objectName().compare(
             QStringLiteral("fusion"), Qt::CaseInsensitive)
             == 0;
      if (active && !isFusionBase)
      {
        painter->save();
        auto textRect = opt.rect;
        if (!opt.icon.isNull())
        {
          const int iconExtent = pixelMetric(QStyle::PM_SmallIconSize, &opt, widget);
          const auto iconRect = QRect{
            textRect.left() + 4,
            textRect.center().y() - iconExtent / 2,
            iconExtent,
            iconExtent};
          opt.icon.paint(
            painter,
            iconRect,
            Qt::AlignCenter,
            enabled ? QIcon::Normal : QIcon::Disabled);
          textRect.setLeft(iconRect.right() + 4);
        }
        painter->setPen(textColor);
        const int alignment =
          (opt.textAlignment ? static_cast<int>(opt.textAlignment)
                             : static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter))
          | Qt::TextSingleLine;
        const auto elided = opt.fontMetrics.elidedText(
          opt.text, Qt::ElideRight, std::max(0, textRect.width()));
        drawItemText(
          painter,
          textRect,
          alignment,
          opt.palette,
          enabled,
          elided,
          QPalette::ButtonText);
        painter->restore();
        return;
      }

      QProxyStyle::drawControl(element, &opt, painter, widget);
      return;
    }
    break;
  }

  case QStyle::CE_Splitter: {
    const bool enabled = (option->state & QStyle::State_Enabled) != 0;
    const bool hovered = (option->state & QStyle::State_MouseOver) != 0;
    const bool pressed = (option->state & QStyle::State_Sunken) != 0;
    const bool vertical = (option->state & QStyle::State_Horizontal) == 0;

    drawSurface(
      *painter,
      QRectF{option->rect},
      SurfaceRole::SplitterHandle,
      SurfaceState{enabled, hovered, pressed, true, vertical},
      widget);
    return;
  }

  default:
    break;
  }

  QProxyStyle::drawControl(element, option, painter, widget);
}

void SinkChromeStyle::polish(QWidget* widget)
{
  QProxyStyle::polish(widget);

  if (auto* mainWindow = qobject_cast<QMainWindow*>(widget);
      mainWindow && m_backdropFilter)
  {
    mainWindow->removeEventFilter(m_backdropFilter);
    mainWindow->installEventFilter(m_backdropFilter);
  }
}

void SinkChromeStyle::unpolish(QWidget* widget)
{
  if (auto* mainWindow = qobject_cast<QMainWindow*>(widget);
      mainWindow && m_backdropFilter)
  {
    mainWindow->removeEventFilter(m_backdropFilter);
  }

  QProxyStyle::unpolish(widget);
}

} // namespace tb::ui
