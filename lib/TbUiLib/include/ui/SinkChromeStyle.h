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

#include <QCache>
#include <QColor>
#include <QPalette>
#include <QPixmap>
#include <QPointF>
#include <QProxyStyle>
#include <QRectF>
#include <QString>

#include "base/NotifierConnection.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

class QObject;
class QPainter;
class QStyle;
class QStyleHintReturn;
class QStyleOption;
class QStyleOptionComplex;
class QWidget;

namespace tb::ui
{

enum class ChromeShape : uint8_t
{
  Standard,
  Beveled,
  CrescentSpire,
};

enum class SurfaceRole
{
  WindowBackdrop,
  Panel,
  GroupBox,
  Button,
  ToolButton,
  HeaderBar,
  TabActive,
  TabInactive,
  BladeStrip,
  SplitterHandle,
  DockTitle,
  StatusBar,
};

struct SurfaceState
{
  bool enabled = true;
  bool hovered = false;
  bool pressed = false;
  bool active = false;
  bool vertical = false;
  bool plain = false;
};

struct GradientStopPair
{
  QColor top;
  QColor bottom;
};

struct ThemeSurfaceSpec
{
  QString id;
  bool isDark = true;
  QColor substrateBase;
  QColor substrateMesh;
  QColor paneInterior;
  GradientStopPair frameBevel;
  GradientStopPair buttonRest;
  GradientStopPair buttonHover;
  GradientStopPair activeBar;
  QColor borderRest;
  QColor borderHover;
  QColor rimGlow;
  QColor textPrimary;
  QColor textMuted;
  QColor textDisabled;
  QColor textOnActiveBar;
};

struct TileCacheKey
{
  uint8_t role = 0;
  uint8_t stateBits = 0;
  uint8_t shape = 0;
  uint8_t opacity = 0;
  uint8_t shading = 0;
  uint8_t colorGroup = 0;
  uint16_t width = 0;
  uint16_t height = 0;
  uint16_t dprBucket = 100;
  size_t themeHash = 0;
  qint64 paletteCacheKey = 0;

  bool operator==(const TileCacheKey&) const = default;
};

struct BackdropTileCacheKey
{
  QRgb meshRgb = 0;
  QRgb rimRgb = 0;
  uint8_t alpha1 = 0;
  uint8_t alpha2 = 0;
  uint16_t dprBucket = 100;

  bool operator==(const BackdropTileCacheKey&) const = default;
};

struct BackdropTileCacheEntry
{
  BackdropTileCacheKey key;
  QPixmap tile;
};

size_t qHash(const TileCacheKey& key, size_t seed = 0) noexcept;

class SinkChromeStyle : public QProxyStyle
{
  Q_OBJECT
public:
  explicit SinkChromeStyle(QStyle* baseStyle = nullptr);
  explicit SinkChromeStyle(const QString& key);
  ~SinkChromeStyle() override;

  static SinkChromeStyle* instance();
  static ThemeSurfaceSpec specForTheme(
    const std::string& themeName, const QPalette& fallbackPalette);
  static ThemeSurfaceSpec activeSpec(const QPalette& fallbackPalette);
  static ChromeShape activeShape();
  static int activePaneOpacity();      // 50..100
  static int activeShadingIntensity(); // 0..100
  static void lockSessionTheme(std::optional<std::string> themeName);
  static void applyPreferences();

  static void drawSurface(
    QPainter& painter,
    const QRectF& rect,
    SurfaceRole role,
    const SurfaceState& state,
    const QWidget* widget = nullptr);

  static void drawBladeExpandGlyph(
    QPainter& painter,
    const QPointF& center,
    double maxWidth,
    bool pointsRight,
    const QColor& color,
    const QPalette& fallbackPalette);

  static QColor blendColors(const QColor& a, const QColor& b, double t);

  int styleHint(
    StyleHint hint,
    const QStyleOption* option = nullptr,
    const QWidget* widget = nullptr,
    QStyleHintReturn* returnData = nullptr) const override;

  int pixelMetric(
    PixelMetric metric,
    const QStyleOption* option = nullptr,
    const QWidget* widget = nullptr) const override;

  QRect subControlRect(
    ComplexControl cc,
    const QStyleOptionComplex* opt,
    SubControl sc,
    const QWidget* widget = nullptr) const override;

  void drawPrimitive(
    PrimitiveElement element,
    const QStyleOption* option,
    QPainter* painter,
    const QWidget* widget = nullptr) const override;

  void drawControl(
    ControlElement element,
    const QStyleOption* option,
    QPainter* painter,
    const QWidget* widget = nullptr) const override;

  void polish(QWidget* widget) override;
  void unpolish(QWidget* widget) override;

private:
  void init();
  void refreshCachedPreferences();

  QObject* m_backdropFilter = nullptr;
  mutable QCache<TileCacheKey, QPixmap> m_tileCache;
  mutable std::vector<BackdropTileCacheEntry> m_backdropTiles;
  ChromeShape m_cachedShape = ChromeShape::Standard;
  int m_cachedPaneOpacity = 90;
  int m_cachedShadingIntensity = 65;
  NotifierConnection m_notifierConnection;
};

} // namespace tb::ui
