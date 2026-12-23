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

#include <QApplication>
#include <QColor>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QFrame>
#include <QGroupBox>
#include <QImage>
#include <QLabel>
#include <QMainWindow>
#include <QPainter>
#include <QPalette>
#include <QPushButton>
#include <QStatusBar>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>
#include <QTabBar>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"
#include "ui/AppControllerFixture.h"
#include "ui/CatchConfig.h"
#include "ui/CollapsibleBlade.h"
#include "ui/PreferenceDialog.h"
#include "ui/QStyleUtils.h"
#include "ui/SinkChromeStyle.h"
#include "ui/Splitter.h"
#include "ui/ThemePalettes.h"
#include "ui/ViewPreferencePane.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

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
  return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

bool isAchromatic(const QColor& c)
{
  return c.red() == c.green() && c.green() == c.blue();
}

bool hasNonZeroPixels(const QImage& image)
{
  for (int y = 0; y < image.height(); ++y)
  {
    const auto* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
    for (int x = 0; x < image.width(); ++x)
    {
      if (qAlpha(row[x]) > 0)
      {
        return true;
      }
    }
  }
  return false;
}

QImage renderWidgetToImage(QWidget& widget)
{
  auto image = QImage{widget.size(), QImage::Format_ARGB32_Premultiplied};
  image.fill(Qt::transparent);
  widget.render(&image);
  return image;
}

class ChromeTestStateGuard
{
public:
  ChromeTestStateGuard()
    : m_origStyleSheet{qApp->styleSheet()}
    , m_origPalette{qApp->palette()}
    , m_origStyleName{qApp->style() ? qApp->style()->name() : QString{}}
    , m_origColorScheme{qApp->styleHints()->colorScheme()}
    , m_origTheme{PreferenceManager::instance().get(Preferences::Theme)}
    , m_origChromeShape{PreferenceManager::instance().get(Preferences::ChromeShape)}
    , m_origPaneOpacity{PreferenceManager::instance().get(Preferences::PaneOpacity)}
    , m_origShadingIntensity{
        PreferenceManager::instance().get(Preferences::ShadingIntensity)}
  {
  }

  ~ChromeTestStateGuard()
  {
    SinkChromeStyle::lockSessionTheme(std::nullopt);

    auto& prefs = PreferenceManager::instance();
    prefs.setAndSave(Preferences::Theme, m_origTheme);
    prefs.setAndSave(Preferences::ChromeShape, m_origChromeShape);
    prefs.setAndSave(Preferences::PaneOpacity, m_origPaneOpacity);
    prefs.setAndSave(Preferences::ShadingIntensity, m_origShadingIntensity);

    qApp->setStyleSheet(QString{});
    qApp->styleHints()->setColorScheme(m_origColorScheme);
    if (auto* restored = QStyleFactory::create(m_origStyleName))
    {
      qApp->setStyle(restored);
    }
    else if (auto* fallback = QStyleFactory::create(QStringLiteral("Fusion")))
    {
      qApp->setStyle(fallback);
    }
    qApp->setPalette(m_origPalette);
    if (!m_origStyleSheet.isEmpty())
    {
      qApp->setStyleSheet(m_origStyleSheet);
    }
    SinkChromeStyle::applyPreferences();
  }

  ChromeTestStateGuard(const ChromeTestStateGuard&) = delete;
  ChromeTestStateGuard& operator=(const ChromeTestStateGuard&) = delete;

private:
  QString m_origStyleSheet;
  QPalette m_origPalette;
  QString m_origStyleName;
  Qt::ColorScheme m_origColorScheme;
  std::string m_origTheme;
  std::string m_origChromeShape;
  int m_origPaneOpacity;
  int m_origShadingIntensity;
};

} // namespace

TEST_CASE("SinkChromeStyle")
{
  const auto guard = ChromeTestStateGuard{};
  auto& prefs = PreferenceManager::instance();

  SECTION("instance() stays non-null after qApp->setStyleSheet wraps style in QStyleSheetStyle")
  {
    auto* chromeStyle = new SinkChromeStyle{QStringLiteral("Fusion")};
    qApp->setStyle(chromeStyle);
    REQUIRE(SinkChromeStyle::instance() == chromeStyle);

    // Setting a stylesheet wraps qApp->style() in Qt's internal QStyleSheetStyle
    qApp->setStyleSheet(QStringLiteral("QLineEdit { border: 1px solid #444444; }"));
    CHECK(qobject_cast<SinkChromeStyle*>(qApp->style()) == nullptr);
    CHECK(SinkChromeStyle::instance() == chromeStyle);

    // Carried-over TrenchBroomProxyStyle invariants
    CHECK(chromeStyle->styleHint(QStyle::SH_MenuBar_AltKeyNavigation) == 0);
    CHECK(chromeStyle->pixelMetric(QStyle::PM_ToolBarSeparatorExtent) == 12);

    // Replacing with a second SinkChromeStyle does not clobber instance() when the old one is deleted
    auto* secondStyle = new SinkChromeStyle{QStringLiteral("Fusion")};
    qApp->setStyle(secondStyle);
    CHECK(SinkChromeStyle::instance() == secondStyle);
  }

  SECTION("specForTheme produces valid specs for all 6 themes and preserves invariants")
  {
    // Royal
    const auto royal =
      SinkChromeStyle::specForTheme(Preferences::RoyalTheme, royalPalette());
    CHECK(royal.id == QStringLiteral("Royal"));
    CHECK(royal.isDark);
    CHECK(royal.substrateBase.red() > royal.substrateBase.green());
    CHECK(royal.substrateBase.red() > royal.substrateBase.blue());
    CHECK(royal.textPrimary == QColor{0xFF, 0xFF, 0xFF});
    CHECK(contrastRatio(royal.textOnActiveBar, royal.activeBar.top.lighter(108)) >= 4.5);

    // Legacy "Black & Gold" canonicalizes to Royal
    const auto legacy =
      SinkChromeStyle::specForTheme(Preferences::LegacyBlackGoldTheme, royalPalette());
    CHECK(legacy.id == QStringLiteral("Royal"));
    CHECK(legacy.substrateBase == royal.substrateBase);

    // Goldnight: strictly neutral achromatic surfaces (R == G == B) + pale champagne gold
    const auto gnPalette = goldnightPalette();
    CHECK(isAchromatic(gnPalette.color(QPalette::Window)));
    CHECK(isAchromatic(gnPalette.color(QPalette::Base)));
    CHECK(isAchromatic(gnPalette.color(QPalette::AlternateBase)));
    CHECK(isAchromatic(gnPalette.color(QPalette::Button)));

    const auto goldnight =
      SinkChromeStyle::specForTheme(Preferences::GoldnightTheme, gnPalette);
    CHECK(goldnight.id == QStringLiteral("Goldnight"));
    CHECK(goldnight.isDark);
    CHECK(isAchromatic(goldnight.substrateBase));
    CHECK(isAchromatic(goldnight.substrateMesh));
    CHECK(isAchromatic(goldnight.paneInterior));
    CHECK(isAchromatic(goldnight.frameBevel.top));
    CHECK(isAchromatic(goldnight.frameBevel.bottom));
    CHECK(isAchromatic(goldnight.buttonRest.top));
    CHECK(isAchromatic(goldnight.buttonRest.bottom));
    CHECK(isAchromatic(goldnight.buttonHover.top));
    CHECK(isAchromatic(goldnight.buttonHover.bottom));
    CHECK(goldnight.borderHover.red() > goldnight.borderHover.blue());
    CHECK(goldnight.textPrimary == QColor{0xFF, 0xFF, 0xFF});

    // Emeralis: deep obsidian-emerald + bright chartreuse active bar with dark WCAG >= 4.5 ink
    const auto emeralis =
      SinkChromeStyle::specForTheme(Preferences::EmeralisTheme, emeralisPalette());
    CHECK(emeralis.id == QStringLiteral("Emeralis"));
    CHECK(emeralis.isDark);
    CHECK(emeralis.substrateBase.green() > emeralis.substrateBase.red());
    CHECK(emeralis.substrateBase.green() > emeralis.substrateBase.blue());
    CHECK(emeralis.activeBar.top.green() > 180);
    CHECK(emeralis.textOnActiveBar.lightness() < 40);
    const auto activeMid =
      SinkChromeStyle::blendColors(emeralis.activeBar.top, emeralis.activeBar.bottom, 0.5);
    CHECK(contrastRatio(emeralis.textOnActiveBar, activeMid) >= 4.5);

    // Ossuary: inverted dirty off-white bone light theme + obsidian ink + crimson active bar
    const auto ossuary =
      SinkChromeStyle::specForTheme(Preferences::OssuaryTheme, ossuaryPalette());
    CHECK(ossuary.id == QStringLiteral("Ossuary"));
    CHECK_FALSE(ossuary.isDark);
    CHECK(ossuary.substrateBase.lightness() > 160);
    CHECK(ossuary.substrateBase.lightness() < 235);
    CHECK(ossuary.substrateBase.red() > ossuary.substrateBase.green());
    CHECK(ossuary.substrateBase.green() > ossuary.substrateBase.blue());
    CHECK(ossuary.paneInterior.lightness() > ossuary.substrateBase.lightness());
    CHECK(ossuary.paneInterior.lightness() < 245);
    CHECK(ossuary.textPrimary.lightness() < 20);
    CHECK(ossuary.rimGlow.lightness() < 40);
    CHECK(ossuary.activeBar.top.red() > ossuary.activeBar.top.green() * 2);
    CHECK(ossuary.activeBar.top.red() > ossuary.activeBar.top.blue() * 2);
    CHECK(ossuary.activeBar.bottom.red() > ossuary.activeBar.bottom.green() * 2);
    CHECK(contrastRatio(ossuary.textPrimary, ossuary.paneInterior) >= 12.0);
    CHECK(contrastRatio(ossuary.textPrimary, ossuary.substrateBase) >= 10.0);
    CHECK(contrastRatio(ossuary.textPrimary, ossuary.frameBevel.bottom) >= 8.0);
    CHECK(contrastRatio(ossuary.textPrimary, ossuary.buttonRest.bottom) >= 8.0);
    CHECK(contrastRatio(ossuary.textMuted, ossuary.paneInterior) >= 9.0);
    CHECK(contrastRatio(ossuary.textMuted, ossuary.frameBevel.bottom) >= 7.0);
    CHECK(contrastRatio(ossuary.textDisabled, ossuary.substrateBase) >= 7.0);
    CHECK(
      contrastRatio(ossuaryPalette().color(QPalette::PlaceholderText), ossuary.paneInterior)
      >= 7.5);
    CHECK(
      contrastRatio(
        ossuaryPalette().color(QPalette::Inactive, QPalette::WindowText),
        ossuaryPalette().color(QPalette::Inactive, QPalette::Window))
      >= 8.5);
    CHECK(
      contrastRatio(
        ossuaryPalette().color(QPalette::Disabled, QPalette::WindowText),
        ossuaryPalette().color(QPalette::Disabled, QPalette::Window))
      >= 6.0);
    CHECK(
      contrastRatio(ossuaryPalette().color(QPalette::Link), ossuary.paneInterior) >= 7.0);
    CHECK(
      contrastRatio(ossuaryPalette().color(QPalette::LinkVisited), ossuary.paneInterior)
      >= 8.0);
    CHECK(
      ossuaryPalette().color(QPalette::Disabled, QPalette::Light)
      == ossuaryPalette().color(QPalette::Disabled, QPalette::Window));
    CHECK(contrastRatio(ossuary.rimGlow, ossuary.paneInterior) >= 4.5);
    CHECK(contrastRatio(ossuary.textOnActiveBar, ossuary.activeBar.top.lighter(108)) >= 4.5);
    // Checked ToolButton light-theme tint must keep dark monochrome icons (#3F3F3F) >= 4.5:1
    const auto ossuaryCheckedFill =
      SinkChromeStyle::blendColors(ossuary.paneInterior, ossuary.activeBar.top, 0.18);
    CHECK(contrastRatio(QColor{0x3F, 0x3F, 0x3F}, ossuaryCheckedFill) >= 4.5);

    // Dark: derived from darkPalette() with valid Accent role
    const auto dkPalette = darkPalette();
    CHECK(dkPalette.color(QPalette::Active, QPalette::Accent).isValid());
    const auto darkSpec =
      SinkChromeStyle::specForTheme(Preferences::DarkTheme, dkPalette);
    CHECK(darkSpec.id == QStringLiteral("Dark"));
    CHECK(darkSpec.isDark);
    CHECK(darkSpec.substrateBase == dkPalette.color(QPalette::Window));

    // System: derives light vs dark cleanly from fallbackPalette
    auto lightPal = QPalette{QColor{232, 232, 232}};
    lightPal.setColor(QPalette::Window, QColor{242, 242, 242});
    lightPal.setColor(QPalette::Base, QColor{255, 255, 255});
    lightPal.setColor(QPalette::WindowText, QColor{20, 20, 20});
    lightPal.setColor(QPalette::Highlight, QColor{0, 120, 215});
    lightPal.setColor(QPalette::HighlightedText, QColor{255, 255, 255});

    const auto systemLight =
      SinkChromeStyle::specForTheme(Preferences::SystemTheme, lightPal);
    CHECK(systemLight.id == QStringLiteral("System"));
    CHECK_FALSE(systemLight.isDark);
    CHECK(systemLight.substrateBase == QColor{242, 242, 242});

    auto darkSysPal = QPalette{QColor{44, 44, 44}};
    darkSysPal.setColor(QPalette::Window, QColor{32, 32, 32});
    darkSysPal.setColor(QPalette::Base, QColor{22, 22, 22});
    darkSysPal.setColor(QPalette::WindowText, QColor{235, 235, 235});
    const auto systemDark =
      SinkChromeStyle::specForTheme(Preferences::SystemTheme, darkSysPal);
    CHECK(systemDark.id == QStringLiteral("System"));
    CHECK(systemDark.isDark);
  }

  SECTION(
    "offscreen rendering across all 6 themes, Standard vs Beveled vs CrescentSpire, and "
    "opacity/shading")
  {
    qApp->setStyle(new SinkChromeStyle{QStringLiteral("Fusion")});
    REQUIRE(SinkChromeStyle::instance() != nullptr);

    const auto themes = std::array<std::string, 6>{
      Preferences::SystemTheme,
      Preferences::DarkTheme,
      Preferences::RoyalTheme,
      Preferences::GoldnightTheme,
      Preferences::EmeralisTheme,
      Preferences::OssuaryTheme,
    };

    for (const auto& theme : themes)
    {
      CAPTURE(theme);
      prefs.setAndSave(Preferences::Theme, theme);
      qApp->setPalette(paletteForTheme(theme));

      // Build representative window containing all proxy-owned chrome widgets
      auto mainWindow = QMainWindow{};
      mainWindow.resize(420, 320);

      // Verify OpenGL-safe backdrop contract: no WA_TranslucentBackground / windowOpacity / QGraphicsEffect
      CHECK_FALSE(mainWindow.testAttribute(Qt::WA_TranslucentBackground));
      CHECK(mainWindow.windowOpacity() == 1.0);
      CHECK(mainWindow.graphicsEffect() == nullptr);

      auto* central = new QWidget{&mainWindow};
      auto* layout = new QVBoxLayout{central};

      auto* groupBox = new QGroupBox{QStringLiteral("Chrome Group"), central};
      auto* groupLayout = new QVBoxLayout{groupBox};
      auto* pushBtn = new QPushButton{QStringLiteral("Apply"), groupBox};
      pushBtn->setDefault(true);
      auto* toggleBtn = new QPushButton{QStringLiteral("Active"), groupBox};
      toggleBtn->setCheckable(true);
      toggleBtn->setChecked(true);
      auto* toolBtn = new QToolButton{groupBox};
      toolBtn->setText(QStringLiteral("Tool"));
      toolBtn->setCheckable(true);
      toolBtn->setChecked(true);
      groupLayout->addWidget(pushBtn);
      groupLayout->addWidget(toggleBtn);
      groupLayout->addWidget(toolBtn);

      auto* tabs = new QTabWidget{central};
      tabs->addTab(new QWidget{}, QStringLiteral("Tab A"));
      tabs->addTab(new QWidget{}, QStringLiteral("Tab B"));

      auto* westTabs = new QTabWidget{central};
      westTabs->setTabPosition(QTabWidget::West);
      westTabs->addTab(new QWidget{}, QStringLiteral("W1"));
      westTabs->addTab(new QWidget{}, QStringLiteral("W2"));

      auto* eastTabs = new QTabWidget{central};
      eastTabs->setTabPosition(QTabWidget::East);
      eastTabs->addTab(new QWidget{}, QStringLiteral("E1"));
      eastTabs->addTab(new QWidget{}, QStringLiteral("E2"));

      auto* splitter = new Splitter{Qt::Horizontal, DrawKnob::Yes, central};
      auto* leftPane = new QFrame{splitter};
      leftPane->setFrameShape(QFrame::StyledPanel);
      auto* rightPane = new QFrame{splitter};
      rightPane->setFrameShape(QFrame::StyledPanel);
      splitter->addWidget(leftPane);
      splitter->addWidget(rightPane);
      REQUIRE(splitter->handle(1) != nullptr);
      CHECK(splitter->handle(1)->sizeHint() == QSize{6, 6});

      layout->addWidget(groupBox);
      layout->addWidget(tabs);
      layout->addWidget(westTabs);
      layout->addWidget(eastTabs);
      layout->addWidget(splitter);
      mainWindow.setCentralWidget(central);

      auto* dock = new QDockWidget{QStringLiteral("Inspector"), &mainWindow};
      dock->setWidget(new QWidget{dock});
      mainWindow.addDockWidget(Qt::RightDockWidgetArea, dock);
      mainWindow.statusBar()->showMessage(QStringLiteral("Ready"));

      // Render Standard
      prefs.setAndSave(Preferences::ChromeShape, Preferences::ChromeShapeStandard);
      prefs.setAndSave(Preferences::PaneOpacity, 95);
      prefs.setAndSave(Preferences::ShadingIntensity, 60);
      SinkChromeStyle::applyPreferences();
      CHECK(SinkChromeStyle::activeShape() == ChromeShape::Standard);
      CHECK(SinkChromeStyle::activePaneOpacity() == 95);
      CHECK(SinkChromeStyle::activeShadingIntensity() == 60);

      const auto standardImg = renderWidgetToImage(mainWindow);
      CHECK(hasNonZeroPixels(standardImg));

      // Render Beveled
      prefs.setAndSave(Preferences::ChromeShape, Preferences::ChromeShapeBeveled);
      prefs.setAndSave(Preferences::PaneOpacity, 70);
      prefs.setAndSave(Preferences::ShadingIntensity, 90);
      SinkChromeStyle::applyPreferences();
      CHECK(SinkChromeStyle::activeShape() == ChromeShape::Beveled);
      CHECK(SinkChromeStyle::activePaneOpacity() == 70);
      CHECK(SinkChromeStyle::activeShadingIntensity() == 90);

      const auto beveledImg = renderWidgetToImage(mainWindow);
      CHECK(hasNonZeroPixels(beveledImg));
      CHECK(standardImg != beveledImg);

      // Render CrescentSpire (merged Crescent Spire + 3 Necro Sigil elements)
      prefs.setAndSave(Preferences::ChromeShape, Preferences::ChromeShapeCrescentSpire);
      prefs.setAndSave(Preferences::PaneOpacity, 70);
      prefs.setAndSave(Preferences::ShadingIntensity, 90);
      SinkChromeStyle::applyPreferences();
      CHECK(SinkChromeStyle::activeShape() == ChromeShape::CrescentSpire);
      CHECK(SinkChromeStyle::activePaneOpacity() == 70);
      CHECK(SinkChromeStyle::activeShadingIntensity() == 90);

      const auto crescentImg = renderWidgetToImage(mainWindow);
      CHECK(hasNonZeroPixels(crescentImg));
      CHECK(beveledImg != crescentImg);
      CHECK(standardImg != crescentImg);

      // Render Left & Right VerticalBladeStrip with identical title under CrescentSpire
      // to verify directional chevron mirroring (not just title differences)
      auto leftBlade = VerticalBladeStrip{QStringLiteral("Pane"), nullptr, BladeEdge::Left};
      leftBlade.resize(24, 160);
      const auto leftBladeImg = renderWidgetToImage(leftBlade);
      CHECK(hasNonZeroPixels(leftBladeImg));

      auto rightBlade =
        VerticalBladeStrip{QStringLiteral("Pane"), nullptr, BladeEdge::Right};
      rightBlade.resize(24, 160);
      const auto rightBladeImg = renderWidgetToImage(rightBlade);
      CHECK(hasNonZeroPixels(rightBladeImg));
      CHECK(leftBladeImg != rightBladeImg);
    }

    // Verify PaneOpacity directly modulates alpha on translucent SurfaceRole::Panel
    prefs.setAndSave(Preferences::Theme, Preferences::EmeralisTheme);
    prefs.setAndSave(Preferences::ChromeShape, Preferences::ChromeShapeBeveled);
    prefs.setAndSave(Preferences::ShadingIntensity, 80);

    const auto renderPanelCenterAlpha = [&](const int opacity) {
      prefs.setAndSave(Preferences::PaneOpacity, opacity);
      SinkChromeStyle::applyPreferences();
      auto img = QImage{120, 80, QImage::Format_ARGB32_Premultiplied};
      img.fill(Qt::transparent);
      auto painter = QPainter{&img};
      SinkChromeStyle::drawSurface(
        painter, QRectF{0.0, 0.0, 120.0, 80.0}, SurfaceRole::Panel, SurfaceState{});
      painter.end();
      return img.pixelColor(60, 40).alpha();
    };

    const int alpha50 = renderPanelCenterAlpha(50);
    const int alpha100 = renderPanelCenterAlpha(100);
    CHECK(alpha50 < alpha100);
    CHECK(alpha50 >= 120);
    CHECK(alpha50 <= 135);
    CHECK(alpha100 == 255);

    // Small, narrow, and odd-size sweep across all 12 roles under Ossuary + CrescentSpire
    prefs.setAndSave(Preferences::Theme, Preferences::OssuaryTheme);
    prefs.setAndSave(Preferences::ChromeShape, Preferences::ChromeShapeCrescentSpire);
    prefs.setAndSave(Preferences::PaneOpacity, 88);
    prefs.setAndSave(Preferences::ShadingIntensity, 75);
    SinkChromeStyle::applyPreferences();

    const auto sweepRoles = std::array<SurfaceRole, 12>{
      SurfaceRole::WindowBackdrop,
      SurfaceRole::Panel,
      SurfaceRole::GroupBox,
      SurfaceRole::Button,
      SurfaceRole::ToolButton,
      SurfaceRole::HeaderBar,
      SurfaceRole::TabActive,
      SurfaceRole::TabInactive,
      SurfaceRole::BladeStrip,
      SurfaceRole::SplitterHandle,
      SurfaceRole::DockTitle,
      SurfaceRole::StatusBar,
    };
    const auto sweepSizes = std::array<QSize, 8>{
      QSize{16, 16},
      QSize{28, 24},
      QSize{36, 22},
      QSize{42, 24},
      QSize{6, 40},
      QSize{40, 6},
      QSize{19, 60},
      QSize{19, 120},
    };
    for (const auto& sz : sweepSizes)
    {
      for (const auto role : sweepRoles)
      {
        CAPTURE(sz.width(), sz.height(), static_cast<int>(role));
        auto img = QImage{sz, QImage::Format_ARGB32_Premultiplied};
        img.fill(Qt::transparent);
        auto painter = QPainter{&img};
        SinkChromeStyle::drawSurface(
          painter,
          QRectF{0.0, 0.0, static_cast<double>(sz.width()), static_cast<double>(sz.height())},
          role,
          SurfaceState{true, true, false, true, false});
        painter.end();
        CHECK(hasNonZeroPixels(img));
      }
    }

    // Cached hit parity + uncached direct draw sanity on interactive roles
    for (const auto role :
         {SurfaceRole::Button,
          SurfaceRole::ToolButton,
          SurfaceRole::TabActive,
          SurfaceRole::DockTitle,
          SurfaceRole::SplitterHandle,
          SurfaceRole::BladeStrip})
    {
      CAPTURE(static_cast<int>(role));
      const int w = role == SurfaceRole::SplitterHandle ? 6 : 120;
      const int h = role == SurfaceRole::BladeStrip ? 100 : 28;
      auto firstImg = QImage{w, h, QImage::Format_ARGB32_Premultiplied};
      firstImg.fill(Qt::transparent);
      {
        auto p = QPainter{&firstImg};
        SinkChromeStyle::drawSurface(
          p,
          QRectF{0.0, 0.0, static_cast<double>(w), static_cast<double>(h)},
          role,
          SurfaceState{true, false, false, true, false});
      }
      auto cachedHitImg = QImage{w, h, QImage::Format_ARGB32_Premultiplied};
      cachedHitImg.fill(Qt::transparent);
      {
        auto p = QPainter{&cachedHitImg};
        SinkChromeStyle::drawSurface(
          p,
          QRectF{0.0, 0.0, static_cast<double>(w), static_cast<double>(h)},
          role,
          SurfaceState{true, false, false, true, false});
      }
      CHECK(hasNonZeroPixels(firstImg));
      CHECK(firstImg == cachedHitImg);
    }
  }

  SECTION("lockSessionTheme prevents live theme preference changes from mutating activeSpec")
  {
    qApp->setStyle(new SinkChromeStyle{QStringLiteral("Fusion")});
    REQUIRE(SinkChromeStyle::instance() != nullptr);

    prefs.setAndSave(Preferences::Theme, Preferences::RoyalTheme);
    SinkChromeStyle::lockSessionTheme(Preferences::RoyalTheme);

    const auto lockedRoyal = SinkChromeStyle::activeSpec(royalPalette());
    CHECK(lockedRoyal.id == QStringLiteral("Royal"));

    // Changing Preferences::Theme while locked must not mutate activeSpec() mid-session
    prefs.setAndSave(Preferences::Theme, Preferences::EmeralisTheme);
    SinkChromeStyle::applyPreferences();
    const auto stillRoyal = SinkChromeStyle::activeSpec(royalPalette());
    CHECK(stillRoyal.id == QStringLiteral("Royal"));
    CHECK(stillRoyal.substrateBase == lockedRoyal.substrateBase);

    // Unlocking restores live preference tracking
    SinkChromeStyle::lockSessionTheme(std::nullopt);
    const auto unlockedEmeralis = SinkChromeStyle::activeSpec(emeralisPalette());
    CHECK(unlockedEmeralis.id == QStringLiteral("Emeralis"));
  }

  SECTION("PreferenceDialog and ViewPreferencePane open and close cleanly under SinkChromeStyle")
  {
    qApp->setStyle(new SinkChromeStyle{QStringLiteral("Fusion")});
    REQUIRE(SinkChromeStyle::instance() != nullptr);

    auto appControllerFixture = AppControllerFixture{};
    {
      auto pane = ViewPreferencePane{};
      pane.resize(640, 480);
      pane.show();
      QApplication::processEvents();
    }

    {
      auto dialog = PreferenceDialog{appControllerFixture.appController(), nullptr};
      dialog.show();
      QApplication::processEvents();

      prefs.set(Preferences::ChromeShape, Preferences::ChromeShapeBeveled);
      prefs.set(Preferences::PaneOpacity, 75);
      prefs.set(Preferences::ShadingIntensity, 80);
      SinkChromeStyle::applyPreferences();
      QApplication::processEvents();

      if (!prefs.saveInstantly())
      {
        auto* buttonBox = dialog.findChild<QDialogButtonBox*>();
        REQUIRE(buttonBox != nullptr);
        auto* cancelButton = buttonBox->button(QDialogButtonBox::Cancel);
        REQUIRE(cancelButton != nullptr);
        cancelButton->click();
        QApplication::processEvents();
        CHECK_FALSE(prefs.hasUnsavedChanges());
      }
    }
    QApplication::processEvents();
  }

  SECTION(
    "Ossuary startup order preserves dark ink on QLabel, QGroupBox, info and error labels "
    "even after Windows Dark color scheme")
  {
    // Simulate Windows 11 Dark Mode being active before custom light theme startup
    qApp->styleHints()->setColorScheme(Qt::ColorScheme::Dark);
    qApp->setStyleSheet(QString{});

    // Apply Main.cpp startup order: setColorScheme -> setStyle -> setPalette -> setStyleSheet
    qApp->styleHints()->setColorScheme(Qt::ColorScheme::Light);
    qApp->setStyle(new SinkChromeStyle{QStringLiteral("Fusion")});
    const auto ossPal = ossuaryPalette();
    qApp->setPalette(ossPal);
    qApp->setStyleSheet(QStringLiteral(
      "QLineEdit { background-color: #DAD2C2; color: #090708; }"
      "QCheckBox { color: #090708; }"));

    prefs.setAndSave(Preferences::Theme, Preferences::OssuaryTheme);
    prefs.setAndSave(Preferences::PaneOpacity, 50);
    prefs.setAndSave(Preferences::ShadingIntensity, 100);
    SinkChromeStyle::applyPreferences();

    auto host = QWidget{};
    auto* layout = new QVBoxLayout{&host};
    auto* label = new QLabel{QStringLiteral("Ossuary Label"), &host};
    auto* infoLabel = new QLabel{QStringLiteral("Ossuary Info"), &host};
    setInfoStyle(infoLabel);
    auto* errorLabel = new QLabel{QStringLiteral("Ossuary Error"), &host};
    setErrorStyle(errorLabel);
    auto* groupBox = new QGroupBox{QStringLiteral("Ossuary Group"), &host};
    layout->addWidget(label);
    layout->addWidget(infoLabel);
    layout->addWidget(errorLabel);
    layout->addWidget(groupBox);
    host.resize(260, 180);
    host.show();
    QApplication::processEvents();

    const auto windowBg = ossPal.color(QPalette::Active, QPalette::Window);
    const auto inactiveBg = ossPal.color(QPalette::Inactive, QPalette::Window);

    CHECK(
      label->palette().color(QPalette::Active, QPalette::WindowText)
      == QColor{0x09, 0x07, 0x08});
    CHECK(
      label->palette().color(QPalette::Inactive, QPalette::WindowText)
      == QColor{0x16, 0x12, 0x13});
    CHECK(
      contrastRatio(
        label->palette().color(QPalette::Active, QPalette::WindowText), windowBg)
      >= 10.0);
    CHECK(
      contrastRatio(
        label->palette().color(QPalette::Inactive, QPalette::WindowText), inactiveBg)
      >= 8.5);
    CHECK(
      contrastRatio(
        groupBox->palette().color(QPalette::Active, QPalette::WindowText), windowBg)
      >= 10.0);
    CHECK(
      contrastRatio(
        infoLabel->palette().color(QPalette::Active, QPalette::WindowText), windowBg)
      >= 7.0);
    CHECK(
      contrastRatio(
        errorLabel->palette().color(QPalette::Active, QPalette::WindowText), windowBg)
      >= 4.5);

    const auto img = renderWidgetToImage(host);
    CHECK(hasNonZeroPixels(img));
  }

  SECTION("drawSurface works cleanly when SinkChromeStyle::instance() is nullptr")
  {
    qApp->setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    REQUIRE(SinkChromeStyle::instance() == nullptr);

    prefs.setAndSave(Preferences::PaneOpacity, 80);
    prefs.setAndSave(Preferences::ShadingIntensity, 75);

    const auto roles = std::array<SurfaceRole, 12>{
      SurfaceRole::WindowBackdrop,
      SurfaceRole::Panel,
      SurfaceRole::GroupBox,
      SurfaceRole::Button,
      SurfaceRole::ToolButton,
      SurfaceRole::HeaderBar,
      SurfaceRole::TabActive,
      SurfaceRole::TabInactive,
      SurfaceRole::BladeStrip,
      SurfaceRole::SplitterHandle,
      SurfaceRole::DockTitle,
      SurfaceRole::StatusBar,
    };

    for (const auto& themeName : {Preferences::EmeralisTheme, Preferences::OssuaryTheme})
    {
      prefs.setAndSave(Preferences::Theme, themeName);
      for (const auto& shapeName :
           {Preferences::ChromeShapeStandard,
            Preferences::ChromeShapeBeveled,
            Preferences::ChromeShapeCrescentSpire})
      {
        prefs.setAndSave(Preferences::ChromeShape, shapeName);
        for (const auto role : roles)
        {
          CAPTURE(themeName, shapeName, static_cast<int>(role));
          auto img = QImage{140, 48, QImage::Format_ARGB32_Premultiplied};
          img.fill(Qt::transparent);
          auto painter = QPainter{&img};
          SinkChromeStyle::drawSurface(
            painter,
            QRectF{0.0, 0.0, 140.0, 48.0},
            role,
            SurfaceState{true, true, false, true, false});
          painter.end();
          CHECK(hasNonZeroPixels(img));
        }
      }
    }
  }
}

} // namespace tb::ui
