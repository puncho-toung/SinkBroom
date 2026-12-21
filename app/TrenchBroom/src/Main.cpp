/*
 Copyright (C) 2010 Kristian Duske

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
#include <QCommandLineParser>
#include <QEvent>
#include <QFile>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPointF>
#include <QProxyStyle>
#include <QRectF>
#include <QSettings>
#include <QString>
#include <QStyleHints>
#include <QStyleOption>
#include <QSurfaceFormat>
#include <QtGlobal>

#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"
#include "ui/Action.h"
#include "ui/ActionBuilder.h"
#include "ui/ActionExecutionContext.h"
#include "ui/AppController.h"
#include "ui/Contracts.h"
#include "ui/CrashReporter.h"
#include "ui/FileEventFilter.h"
#include "ui/MapWindowManager.h"
#include "ui/QPathUtils.h"
#include "ui/QPreferenceStore.h"
#include "ui/RecentDocuments.h"
#include "ui/SystemPaths.h"

#include <algorithm>
#include <cmath>

using namespace tb;
using namespace tb::ui;

static_assert(
  QT_VERSION >= QT_VERSION_CHECK(6, 8, 0), "TrenchBroom requires Qt 6.8.0 or later");

extern void qt_set_sequence_auto_mnemonic(bool b);

namespace
{

bool loadStyleSheets()
{
  const auto path = SystemPaths::findResourceFile("stylesheets/base.qss");
  if (auto file = QFile{pathAsQPath(path)}; file.exists())
  {
    // closed automatically by destructor
    contract_assert(file.open(QFile::ReadOnly | QFile::Text));
    auto styleSheet = QTextStream{&file}.readAll();

    if (pref(Preferences::Theme) == Preferences::BlackGoldTheme)
    {
      const auto themePath = SystemPaths::findResourceFile("stylesheets/black_gold.qss");
      if (auto themeFile = QFile{pathAsQPath(themePath)}; themeFile.exists())
      {
        contract_assert(themeFile.open(QFile::ReadOnly | QFile::Text));
        styleSheet.append(QChar{'\n'});
        styleSheet.append(QTextStream{&themeFile}.readAll());
      }
    }

    qApp->setStyleSheet(styleSheet);

    return true;
  }
  return false;
}

QPalette darkPalette()
{
  const auto button = QColor{35, 35, 35};
  const auto text = QColor{207, 207, 207};
  const auto highlight = QColor{62, 112, 205};

  // Build an initial palette based on the button color
  auto palette = QPalette{button};

  // Window colors
  palette.setColor(QPalette::Active, QPalette::Window, QColor{50, 50, 50});
  palette.setColor(QPalette::Inactive, QPalette::Window, QColor{40, 40, 40});
  palette.setColor(QPalette::Disabled, QPalette::Window, QColor{50, 50, 50}.darker(200));

  // List box backgrounds, text entry backgrounds, menu backgrounds
  palette.setColor(QPalette::Base, button.darker(130));

  // Button text
  palette.setColor(QPalette::Active, QPalette::ButtonText, text);
  palette.setColor(QPalette::Inactive, QPalette::ButtonText, text);
  palette.setColor(QPalette::Disabled, QPalette::ButtonText, text.darker(200));

  // WindowText is supposed to be against QPalette::Window
  palette.setColor(QPalette::Active, QPalette::WindowText, text);
  palette.setColor(QPalette::Inactive, QPalette::WindowText, text);
  palette.setColor(QPalette::Disabled, QPalette::WindowText, text.darker(200));

  // Menu text, text edit text, table cell text
  palette.setColor(QPalette::Active, QPalette::Text, text.darker(115));
  palette.setColor(QPalette::Inactive, QPalette::Text, text.darker(115));

  // Disabled menu item text color
  palette.setColor(QPalette::Disabled, QPalette::Text, QColor{102, 102, 102});

  // Disabled menu item text shadow
  palette.setColor(QPalette::Disabled, QPalette::Light, button.darker(200));

  // Highlight (selected list box row, selected grid cell background, selected tab text
  palette.setColor(QPalette::Active, QPalette::Highlight, highlight);
  palette.setColor(QPalette::Inactive, QPalette::Highlight, highlight);
  palette.setColor(QPalette::Disabled, QPalette::Highlight, highlight);

  return palette;
}

QPalette blackGoldPalette()
{
  const auto base = QColor{0x1B, 0x0F, 0x10};
  const auto alternateBase = QColor{0x21, 0x13, 0x14};
  const auto windowActive = QColor{0x26, 0x15, 0x16};
  const auto windowInactive = QColor{0x20, 0x12, 0x13};
  const auto windowDisabled = QColor{0x1A, 0x0F, 0x10};
  const auto button = QColor{0x30, 0x1C, 0x1D};
  const auto buttonDisabled = QColor{0x22, 0x14, 0x15};
  const auto textActive = QColor{0xFF, 0xFF, 0xFF};
  const auto textInactive = QColor{0xEB, 0xE6, 0xE2};
  const auto textDisabled = QColor{0x84, 0x76, 0x72};

  auto palette = QPalette{button};

  palette.setColor(QPalette::Base, base);
  palette.setColor(QPalette::AlternateBase, alternateBase);
  palette.setColor(QPalette::ToolTipBase, QColor{0x1E, 0x11, 0x12});
  palette.setColor(QPalette::ToolTipText, textActive);

  palette.setColor(QPalette::Active, QPalette::Window, windowActive);
  palette.setColor(QPalette::Inactive, QPalette::Window, windowInactive);
  palette.setColor(QPalette::Disabled, QPalette::Window, windowDisabled);

  palette.setColor(QPalette::Active, QPalette::Button, button);
  palette.setColor(QPalette::Inactive, QPalette::Button, button);
  palette.setColor(QPalette::Disabled, QPalette::Button, buttonDisabled);

  palette.setColor(QPalette::Active, QPalette::Mid, QColor{0x7E, 0x64, 0x38});
  palette.setColor(QPalette::Inactive, QPalette::Mid, QColor{0x7E, 0x64, 0x38});
  palette.setColor(QPalette::Disabled, QPalette::Mid, QColor{0x4A, 0x3A, 0x24});
  palette.setColor(QPalette::Midlight, QColor{0xA6, 0x86, 0x4A});

  palette.setColor(QPalette::Active, QPalette::Light, QColor{0x60, 0x44, 0x34});
  palette.setColor(QPalette::Inactive, QPalette::Light, QColor{0x60, 0x44, 0x34});
  palette.setColor(QPalette::Disabled, QPalette::Light, QColor{0x1E, 0x12, 0x13});
  palette.setColor(QPalette::Dark, QColor{0x13, 0x0A, 0x0B});
  palette.setColor(QPalette::Shadow, QColor{0x0C, 0x06, 0x07});

  palette.setColor(QPalette::Active, QPalette::Highlight, QColor{0x8A, 0x66, 0x2A});
  palette.setColor(QPalette::Inactive, QPalette::Highlight, QColor{0x6C, 0x50, 0x24});
  palette.setColor(QPalette::Disabled, QPalette::Highlight, QColor{0x4C, 0x38, 0x1C});

  palette.setColor(QPalette::Active, QPalette::Accent, QColor{0xC4, 0x9E, 0x52});
  palette.setColor(QPalette::Inactive, QPalette::Accent, QColor{0x9A, 0x7C, 0x42});
  palette.setColor(QPalette::Disabled, QPalette::Accent, QColor{0x60, 0x4E, 0x2C});

  palette.setColor(QPalette::Link, QColor{0xD6, 0xB4, 0x6C});
  palette.setColor(QPalette::LinkVisited, QColor{0xB0, 0x90, 0x58});
  palette.setColor(QPalette::PlaceholderText, QColor{0x96, 0x86, 0x80});

  for (const auto role :
       {QPalette::WindowText,
        QPalette::Text,
        QPalette::ButtonText,
        QPalette::BrightText,
        QPalette::HighlightedText})
  {
    palette.setColor(QPalette::Active, role, textActive);
    palette.setColor(QPalette::Inactive, role, textInactive);
    palette.setColor(QPalette::Disabled, role, textDisabled);
  }

  return palette;
}

QColor blendColors(const QColor& a, const QColor& b, const double t)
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

QColor toolbarDividerColor(const QPalette& palette)
{
  const auto window = palette.color(QPalette::Window);
  const auto mid = palette.color(QPalette::Mid);
  if (std::abs(mid.lightness() - window.lightness()) >= 35)
  {
    return blendColors(window, mid, 0.82);
  }
  const auto text = palette.color(QPalette::WindowText);
  return blendColors(window, text, 0.38);
}

void loadStyle(QApplication& app)
{
  // We can't use auto mnemonics in TrenchBroom. e.g. by default with Qt, Alt+D opens
  // the "Debug" menu, Alt+S activates the "Show default properties" checkbox in the
  // entity inspector. Flying with Alt held down and pressing WASD is a fundamental
  // behaviour in TB, so we can't have shortcuts randomly activating.
  //
  // Previously were calling `qt_set_sequence_auto_mnemonic(false);` in main(), but it
  // turns out we also need to suppress an Alt press followed by release from focusing
  // the menu bar (https://github.com/TrenchBroom/TrenchBroom/issues/3140), so the
  // following QProxyStyle disables that completely.

  class TrenchBroomProxyStyle : public QProxyStyle
  {
  public:
    explicit TrenchBroomProxyStyle(const QString& key)
      : QProxyStyle{key}
    {
    }

    explicit TrenchBroomProxyStyle(QStyle* style = nullptr)
      : QProxyStyle{style}
    {
    }

    int styleHint(
      StyleHint hint,
      const QStyleOption* option = nullptr,
      const QWidget* widget = nullptr,
      QStyleHintReturn* returnData = nullptr) const override
    {
      return hint == QStyle::SH_MenuBar_AltKeyNavigation
               ? 0
               : QProxyStyle::styleHint(hint, option, widget, returnData);
    }

    int pixelMetric(
      const PixelMetric metric,
      const QStyleOption* option = nullptr,
      const QWidget* widget = nullptr) const override
    {
      if (metric == QStyle::PM_ToolBarSeparatorExtent)
      {
        return 12;
      }
      return QProxyStyle::pixelMetric(metric, option, widget);
    }

    void drawPrimitive(
      const PrimitiveElement element,
      const QStyleOption* option,
      QPainter* painter,
      const QWidget* widget = nullptr) const override
    {
      if (element == QStyle::PE_IndicatorToolBarSeparator && option && painter)
      {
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

      QProxyStyle::drawPrimitive(element, option, painter, widget);
    }
  };

  // Apply either the Fusion style + dark/Black & Gold palette, or the system style
  if (pref(Preferences::Theme) == Preferences::DarkTheme)
  {
    app.setStyle(new TrenchBroomProxyStyle{"Fusion"});
    app.setPalette(darkPalette());
    app.styleHints()->setColorScheme(Qt::ColorScheme::Dark);
  }
  else if (pref(Preferences::Theme) == Preferences::BlackGoldTheme)
  {
    app.setStyle(new TrenchBroomProxyStyle{"Fusion"});
    app.setPalette(blackGoldPalette());
    app.styleHints()->setColorScheme(Qt::ColorScheme::Dark);
  }
  else
  {
    // System
    app.setStyle(new TrenchBroomProxyStyle{});
  }
}

auto createAppController()
{
  return AppController::create() | kdl::if_error([](auto e) {
           const auto msg =
             fmt::format(R"(Game configurations could not be loaded: {})", e.msg);

           QMessageBox::critical(
             nullptr, "TrenchBroom", QString::fromStdString(msg), QMessageBox::Ok);
           QCoreApplication::exit(1);
         })
         | kdl::value();
}


[[maybe_unused]] void populateMainMenu(AppController& appController)
{
  auto* menuBar = new QMenuBar{};
  auto actionMap = std::unordered_map<const Action*, QAction*>{};

  auto menuBuilderResult = populateMenuBar(
    appController.actionManager(), *menuBar, actionMap, [&](const Action& action) {
      auto context = ActionExecutionContext{appController, nullptr, nullptr};
      action.execute(context);
    });

  appController.recentDocuments().addMenu(*menuBuilderResult.recentDocumentsMenu);

  auto context = ActionExecutionContext{appController, nullptr, nullptr};
  for (auto [tbAction, qtAction] : actionMap)
  {
    qtAction->setEnabled(tbAction->enabled(context));
    if (qtAction->isCheckable())
    {
      qtAction->setChecked(tbAction->checked(context));
    }
  }
}

[[maybe_unused]] void installFileEventFilter(AppController& appController)
{
  qApp->installEventFilter(new FileEventFilter{appController, qApp});
}

bool openFiles(AppController& appController, const QStringList& fileNames)
{
  const auto filesToOpen = AppController::useSDI && !fileNames.empty()
                             ? QStringList{fileNames.front()}
                             : fileNames;

  auto anyDocumentOpened = false;
  for (const auto& fileName : filesToOpen)
  {
    const auto path = ui::pathFromQString(fileName);
    if (!path.empty() && appController.openDocument(path))
    {
      anyDocumentOpened = true;
    }
  }

  return anyDocumentOpened;
}

bool parseCommandLineAndOpenFiles(AppController& appController)
{
  auto parser = QCommandLineParser{};
  parser.addOption(QCommandLineOption("portable"));
  parser.addOption(QCommandLineOption("enableDraftReleaseUpdates"));
  parser.process(*qApp);

  if (parser.isSet("enableDraftReleaseUpdates"))
  {
    auto& prefs = PreferenceManager::instance();
    prefs.set(Preferences::EnableDraftReleaseUpdates, true);
    prefs.set(Preferences::IncludeDraftReleaseUpdates, true);
    prefs.saveChanges();
  }

  return openFiles(appController, parser.positionalArguments());
}


} // namespace

int main(int argc, char* argv[])
{
  // Set OpenGL defaults
  // Needs to be done here before QApplication is created
  // (see: https://doc.qt.io/qt-5/qsurfaceformat.html#setDefaultFormat)
  QSurfaceFormat format;
  format.setRenderableType(QSurfaceFormat::OpenGL);
  format.setVersion(2, 1);
  format.setProfile(QSurfaceFormat::CompatibilityProfile);
  format.setDepthBufferSize(24);
  // Best-effort hint; not reliably honored by Qt's Wayland QPA plugin (see
  // RenderView::render() for the fix that doesn't depend on this).
  format.setAlphaBufferSize(0);
  format.setSamples(4);
  QSurfaceFormat::setDefaultFormat(format);

  // Makes all QOpenGLWidget in the application share a single context
  // (default behaviour would be for QOpenGLWidget's in a single top-level window to share
  // a context.) see: http://doc.qt.io/qt-5/qopenglwidget.html#context-sharing
  QApplication::setAttribute(Qt::AA_ShareOpenGLContexts);

  // Set up Hi DPI scaling
  // Enables non-integer scaling (e.g. 150% scaling on Windows)
  QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
    Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);

  // When this flag is enabled, font and palette changes propagate as though the user
  // had manually called the corresponding QWidget methods.
  QGuiApplication::setAttribute(Qt::AA_UseStyleSheetPropagationInWidgetStyles);

  // Don't show icons in menus, they are scaled down and don't look very good.
  QGuiApplication::setAttribute(Qt::AA_DontShowIconsInMenus);

  // Store settings in INI format
  QSettings::setDefaultFormat(QSettings::IniFormat);

  // Workaround bug in Qt's Ctrl+Click = RMB emulation (a macOS feature.)
  // In Qt 5.13.0 / macOS 10.14.6, Ctrl+trackpad click+Drag produces no mouse events at
  // all, but it should produce RMB down/move events. This environment variable disables
  // Qt's emulation so we can implement it ourselves in InputEventRecorder::recordEvent
  qputenv("QT_MAC_DONT_OVERRIDE_CTRL_LMB", "1");

  // Disable Qt OpenGL buglist; since we require desktop OpenGL 2.1 there's no point in
  // having Qt disable it (also we've had reports of some Intel drivers being blocked that
  // actually work with TB.)
  qputenv("QT_OPENGL_BUGLIST", ":/opengl_buglist.json");

  // parse portable arg out manually at first to ensure it's set before any settings load
  if (argc > 1)
  {
    for (int i = 1; i < argc; i++)
    {
      if (strcmp(argv[i], "--portable") == 0)
      {
        SystemPaths::setPortable();
        QSettings::setPath(
          QSettings::IniFormat, QSettings::UserScope, QString("./config"));
      }
    }
  }

  // Needs to be set before creating the preference manager
  QApplication::setApplicationName("TrenchBroom");
  // Needs to be "" otherwise Qt adds this to the paths returned by QStandardPaths
  // which would cause preferences to move from where they were with wx
  QApplication::setOrganizationName("");
  QApplication::setOrganizationDomain("io.github.trenchbroom");

  // QApplication must be created before QPreferenceStore because QPreferenceStore uses
  // QFileSystemWatcher, which requires a QApplication instance
  auto app = QApplication{argc, argv};

  // PreferenceManager is destroyed by TrenchBroomApp::~TrenchBroomApp()
  PreferenceManager::createInstance(
    std::make_unique<QPreferenceStore>(pathAsQString(SystemPaths::preferenceFilePath())));

  // Style sheets must be loaded before creating the app controller, or they won't apply
  // to the welcome window, which the app controller creates
  loadStyleSheets();
  loadStyle(app);

  auto appController = createAppController();
  auto crashReporter = CrashReporter{*appController};
  setContractViolationHandler(crashReporter);

#ifdef __APPLE__
  app.setQuitOnLastWindowClosed(false);
  populateMainMenu(*appController);
  installFileEventFilter(*appController);
#endif

  appController->askForAutoUpdates();
  appController->triggerAutoUpdateCheck();

  if (!parseCommandLineAndOpenFiles(*appController))
  {
    appController->showWelcomeWindow();
  }

  return app.exec();
}
