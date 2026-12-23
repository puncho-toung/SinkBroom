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
#include <QCommandLineParser>
#include <QEvent>
#include <QFile>
#include <QMenuBar>
#include <QMessageBox>
#include <QSettings>
#include <QString>
#include <QStyleHints>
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
#include "ui/SinkChromeStyle.h"
#include "ui/SystemPaths.h"
#include "ui/ThemePalettes.h"

#include "kd/invoke.h"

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

    const auto theme = Preferences::canonicalThemeName(pref(Preferences::Theme));
    auto themeSheet = std::string_view{};
    if (theme == Preferences::RoyalTheme)
    {
      themeSheet = "stylesheets/royal.qss";
    }
    else if (theme == Preferences::GoldnightTheme)
    {
      themeSheet = "stylesheets/goldnight.qss";
    }
    else if (theme == Preferences::EmeralisTheme)
    {
      themeSheet = "stylesheets/emeralis.qss";
    }
    else if (theme == Preferences::OssuaryTheme)
    {
      themeSheet = "stylesheets/ossuary.qss";
    }

    if (!themeSheet.empty())
    {
      const auto themePath = SystemPaths::findResourceFile(themeSheet);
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

void loadStyle(QApplication& app)
{
  // Apply SinkChromeStyle over Fusion for custom themes, or over the native
  // system style for System theme. SinkChromeStyle suppresses Alt menu-bar navigation
  // and paints variable-shaded / beveled / crescent-spire chrome across all 6 themes.
  const auto theme = Preferences::canonicalThemeName(pref(Preferences::Theme));
  if (Preferences::isCustomTheme(theme))
  {
    app.styleHints()->setColorScheme(
      Preferences::isCustomDarkTheme(theme) ? Qt::ColorScheme::Dark
                                            : Qt::ColorScheme::Light);
    app.setStyle(new SinkChromeStyle{QStringLiteral("Fusion")});
    app.setPalette(paletteForTheme(theme));
  }
  else
  {
    // System
    app.setStyle(new SinkChromeStyle{});
  }
  SinkChromeStyle::lockSessionTheme(theme);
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

  // Ensure PreferenceManager (and its QPreferenceStoreDelegate / QFileSystemWatcher)
  // is destroyed and flushed before QApplication tears down.
  PreferenceManager::createInstance(
    std::make_unique<QPreferenceStore>(pathAsQString(SystemPaths::preferenceFilePath())));
  const auto destroyPreferenceManager =
    kdl::invoke_later{[]() { PreferenceManager::destroyInstance(); }};

  // Load the style (color scheme, SinkChromeStyle, palette) before style sheets so
  // QStyleSheetStyle wraps SinkChromeStyle directly with the theme's final ColorScheme
  // and palette active, before creating the app controller / welcome window.
  loadStyle(app);
  loadStyleSheets();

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
