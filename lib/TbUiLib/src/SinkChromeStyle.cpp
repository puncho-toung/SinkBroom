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
#include <QStyleOption>
#include <QStyleOptionButton>
#include <QStyleOptionDockWidget>
#include <QStyleOptionFrame>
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
  return value == Preferences::ChromeShapeBeveled ? ChromeShape::Beveled
                                                  : ChromeShape::Standard;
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
  const int shadingIntensity)
{
  if (rect.width() <= 0.5 || rect.height() <= 0.5)
  {
    return;
  }

  const bool isBeveled = (shape == ChromeShape::Beveled);
  const double shadingT = std::clamp(shadingIntensity, 0, 100) / 100.0;
  const int opacityAlpha =
    static_cast<int>(std::lround(255.0 * std::clamp(paneOpacity, 50, 100) / 100.0));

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
        0.0, withAlpha(spec.rimGlow, static_cast<int>(std::lround(18.0 * shadingT))));
      vignette.setColorAt(0.55, QColor{0, 0, 0, 0});
      vignette.setColorAt(
        1.0,
        withAlpha(
          spec.isDark ? QColor{0, 0, 0} : spec.borderRest,
          static_cast<int>(std::lround((spec.isDark ? 64.0 : 28.0) * shadingT))));
      painter.fillRect(rect, vignette);
    }

    if (isBeveled || paneOpacity < 100)
    {
      const double translucencyBoost =
        static_cast<double>(100 - std::clamp(paneOpacity, 50, 100)) / 50.0;
      const double meshStrength =
        std::clamp(0.28 + translucencyBoost * 0.55, 0.0, 1.0) * std::max(0.25, shadingT);
      const int meshAlpha = static_cast<int>(std::lround(36.0 * meshStrength));
      if (meshAlpha > 2)
      {
        const auto clipBounds =
          painter.hasClipping() ? painter.clipBoundingRect().intersected(rect) : rect;
        if (clipBounds.isValid() && !clipBounds.isEmpty())
        {
          painter.setRenderHint(QPainter::Antialiasing, false);
          painter.setPen(QPen{withAlpha(spec.substrateMesh, meshAlpha), 1.0});
          constexpr double step = 24.0;
          const double xStart = std::floor(clipBounds.left() / step) * step;
          for (double x = xStart; x <= clipBounds.right(); x += step)
          {
            painter.drawLine(QPointF{x, clipBounds.top()}, QPointF{x, clipBounds.bottom()});
          }
          const double yStart = std::floor(clipBounds.top() / step) * step;
          for (double y = yStart; y <= clipBounds.bottom(); y += step)
          {
            painter.drawLine(QPointF{clipBounds.left(), y}, QPointF{clipBounds.right(), y});
          }
          if (isBeveled)
          {
            const int diagAlpha = std::max(2, meshAlpha / 2);
            painter.setPen(QPen{withAlpha(spec.substrateMesh, diagAlpha), 1.0});
            constexpr double diagStep = 48.0;
            const double h = rect.height();
            const double baseX = rect.left() - h;
            const double minX = clipBounds.left() - (rect.bottom() - clipBounds.top());
            const double maxX = clipBounds.right() - (rect.bottom() - clipBounds.bottom());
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

    if (isBeveled)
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
          withAlpha(spec.rimGlow, static_cast<int>(std::lround(80.0 * shadingT))));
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
          withAlpha(spec.rimGlow, static_cast<int>(std::lround(46.0 * shadingT))));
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
      // Keep checked tool buttons dark/tinted rather than filling with bright activeBar
      // so light monochrome toolbar icons maintain >= 4.5:1 contrast across all themes.
      auto depressedTop =
        SinkChromeStyle::blendColors(spec.buttonHover.bottom, spec.activeBar.bottom, 0.22);
      auto depressedBot =
        SinkChromeStyle::blendColors(spec.buttonHover.top, spec.activeBar.bottom, 0.28);
      if (state.hovered)
      {
        depressedTop = SinkChromeStyle::blendColors(depressedTop, spec.rimGlow, 0.08);
        depressedBot = SinkChromeStyle::blendColors(depressedBot, spec.rimGlow, 0.08);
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
    const double chamferPx = role == SurfaceRole::ToolButton ? 4.0 : 5.0;
    if (isBeveled)
    {
      shapePath = chamferedRect(rect, chamferPx);
    }
    else
    {
      shapePath.addRoundedRect(r, 3.0, 3.0);
    }

    painter.fillPath(shapePath, fillGrad);

    if (state.enabled && shadingT > 0.08 && !state.pressed && !isCheckedToolBtn)
    {
      const double inset = isBeveled ? clampedChamfer(r, chamferPx) + 1.0 : 3.0;
      const int sheenAlpha = static_cast<int>(
        std::lround((state.active ? 95.0 : (state.hovered ? 85.0 : 52.0)) * shadingT));
      drawTopSpecularLine(
        painter, r, inset, inset, withAlpha(spec.rimGlow, sheenAlpha));
    }

    if (isCheckedToolBtn)
    {
      const double inset = isBeveled ? clampedChamfer(r, chamferPx) + 1.0 : 3.0;
      if (r.width() > inset * 2.0 + 2.0)
      {
        painter.setPen(QPen{spec.activeBar.top, 2.0});
        painter.drawLine(
          QPointF{r.left() + inset, r.bottom() - 1.5},
          QPointF{r.right() - inset, r.bottom() - 1.5});
      }
    }

    if (
      isBeveled && state.enabled && (state.hovered || state.active) && shadingT > 0.15
      && r.width() > 6.0 && r.height() > 6.0)
    {
      const auto innerGlow =
        chamferedRect(rect.adjusted(1.0, 1.0, -1.0, -1.0), std::max(0.0, chamferPx - 1.0));
      painter.setPen(
        QPen{withAlpha(spec.rimGlow, static_cast<int>(std::lround(72.0 * shadingT))), 1.0});
      painter.setBrush(Qt::NoBrush);
      painter.drawPath(innerGlow);
    }

    painter.setPen(QPen{borderColor, isCheckedToolBtn ? 1.5 : 1.0});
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

    if (isBeveled)
    {
      const auto path = notchedHeaderBar(rect, 6.0);
      painter.fillPath(path, fillGrad);

      if (shadingT > 0.1)
      {
        const int sheenAlpha = static_cast<int>(std::lround(75.0 * shadingT));
        drawTopSpecularLine(
          painter, r, clampedChamfer(r, 6.0) + 1.0, r.width() * 0.25,
          withAlpha(spec.rimGlow, sheenAlpha));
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
          withAlpha(spec.rimGlow, static_cast<int>(std::lround(45.0 * shadingT))));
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
    if (isBeveled)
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
    painter.setPen(QPen{borderColor, 1.0});
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(path);

    if (isTabActive && state.enabled)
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
    if (isBeveled)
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

    painter.setPen(QPen{borderColor, 1.0});
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(path);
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
        withAlpha(spec.rimGlow, static_cast<int>(std::lround(38.0 * shadingT))));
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
  }
}

void SinkChromeStyle::applyPreferences()
{
  clearSpecCache();
  if (s_instance)
  {
    s_instance->refreshCachedPreferences();
    s_instance->m_tileCache.clear();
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
      | (state.active ? 8u : 0u) | (state.vertical ? 16u : 0u));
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

  renderSurfaceDirectly(painter, rect, role, state, spec, shape, opacity, shading);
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
      painter->translate(rect.center());
      painter->rotate(isWest ? -90.0 : 90.0);
      const auto rotatedRect = QRectF{
        -rect.height() * 0.5, -rect.width() * 0.5, rect.height(), rect.width()};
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

      drawSurface(
        *painter,
        QRectF{dockOpt->rect},
        SurfaceRole::DockTitle,
        SurfaceState{enabled, hovered, false, active, vertical},
        widget);

      if (!dockOpt->title.isEmpty())
      {
        const auto spec = activeSpec(dockOpt->palette);
        auto textRect =
          subElementRect(QStyle::SE_DockWidgetTitleBarText, dockOpt, widget);
        if (!textRect.isValid() || textRect.isEmpty())
        {
          textRect = dockOpt->rect.adjusted(6, 0, -6, 0);
        }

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
          const auto elided = dockOpt->fontMetrics.elidedText(
            dockOpt->title, Qt::ElideRight, std::max(0, rotatedRect.width()));
          painter->drawText(rotatedRect, Qt::AlignVCenter | Qt::AlignLeft, elided);
        }
        else
        {
          const auto elided = dockOpt->fontMetrics.elidedText(
            dockOpt->title, Qt::ElideRight, std::max(0, textRect.width()));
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
