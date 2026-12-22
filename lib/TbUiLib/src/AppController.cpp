/*
 Copyright (C) 2025 Kristian Duske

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

#include "ui/AppController.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QFileDialog>
#include <QGuiApplication>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions_2_1>
#include <QSurfaceFormat>
#include <QTimer>

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "fs/DiskIO.h"
#include "fs/PathInfo.h"
#include "gl/FontManager.h"
#include "gl/GlManager.h"
#include "gl/ResourceManager.h"
#include "gl/VboManager.h"
#include "mdl/EnvironmentConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/GameManager.h"
#include "mdl/MapHeader.h"
#include "prefs/Preferences.h"
#include "ui/AboutDialog.h"
#include "ui/ActionManager.h"
#include "ui/CrashDialog.h"
#include "ui/EntityEditorRegistry.h"
#include "ui/FileDialogDefaultDir.h"
#include "ui/FileLogger.h"
#include "ui/GameDialog.h"
#include "ui/GameToolAutoDetect.h"
#include "ui/GlFunctions.h"
#include "ui/GlQt.h"
#include "ui/MapDocument.h"
#include "ui/MapWindow.h"
#include "ui/MapWindowManager.h"
#include "ui/PatchCollision.h"
#include "ui/PreferenceDialog.h"
#include "ui/QPathUtils.h"
#include "ui/RecentDocuments.h"
#include "ui/SystemPaths.h"
#include "ui/UpdateConfig.h"
#include "ui/WelcomeWindow.h"
#include "update/QtHttpClient.h"
#include "update/Updater.h"

#include "kd/const_overload.h"
#include "kd/contracts.h"
#include "kd/ranges/contains.h"
#include "kd/ranges/join_with_view.h"
#include "kd/ranges/to.h"
#include "kd/task_manager.h"
#include "kd/unpack.h"

#include <fmt/format.h>
#include <fmt/ostream.h>
#include <fmt/std.h>

#include <chrono>
#include <ranges>
#include <vector>

namespace tb::ui
{
namespace
{

auto createEnvironmentConfig()
{
  return std::make_unique<mdl::EnvironmentConfig>(mdl::EnvironmentConfig{
    .appFolderPath = SystemPaths::appDirectory(),
    .userDataFolderPath = SystemPaths::userDataDirectory(),
    .tempFolderPath = SystemPaths::tempDirectory(),
    .defaultAssetFolderPaths =
      SystemPaths::findResourceDirectories(std::filesystem::path{"defaults"}),
  });
}

auto createGameManager()
{
  using namespace std::string_literals;

  return mdl::initializeGameManager(
           ui::SystemPaths::findResourceDirectories("games"),
           ui::SystemPaths::userGamesDirectory())
         | kdl::transform([](auto gameManager, const auto& warnings) {
             if (!warnings.empty())
             {
               const auto body =
                 warnings
                 | std::views::transform(
                   kdl::unpack([](const auto& path, const auto& warning) {
                     return fmt::format("<b>{}</b><br>{}", path.string(), warning);
                   }))
                 | kdl::views::join_with("<br><br>"s) | kdl::ranges::to<std::string>();

               auto messageBox = QMessageBox{};
               messageBox.setIcon(QMessageBox::Warning);
               messageBox.setStandardButtons(QMessageBox::Ok);
               messageBox.setWindowTitle("TrenchBroom");
               messageBox.setText("Some game configurations could not be loaded.");
               messageBox.setInformativeText(QString::fromStdString(body));

               messageBox.exec();
             }

             return std::make_unique<mdl::GameManager>(std::move(gameManager));
           });
}

auto createMapWindowManager(AppController& appController)
{
  return new MapWindowManager{appController, AppController::useSDI};
}

auto createRecentDocuments(QObject* parent)
{
  auto checkRecentDocument = [](const auto& path) {
    auto ec = std::error_code{};
    return std::filesystem::is_regular_file(path, ec) && !ec;
  };

  return new RecentDocuments{10, std::move(checkRecentDocument), parent};
}

std::optional<std::tuple<std::string, mdl::MapFormat>> detectOrQueryGameAndFormat(
  AppController& appController, const std::filesystem::path& path)
{
  return fs::Disk::withInputStream(path, mdl::readMapHeader)
         | kdl::transform(kdl::unpack(
           [&](auto gameName, auto mapFormat)
             -> std::optional<std::tuple<std::string, mdl::MapFormat>> {
             const auto& gameManager = appController.gameManager();
             const auto gameList = gameManager.gameInfos()
                                   | std::views::transform([](const auto& gameInfo) {
                                       return gameInfo.gameConfig.name;
                                     })
                                   | kdl::ranges::to<std::vector>();

             if (
               gameName == std::nullopt || !kdl::ranges::contains(gameList, *gameName)
               || mapFormat == mdl::MapFormat::Unknown)
             {
               auto queriedGameNameAndMapFormat =
                 GameDialog::showOpenDocumentDialog(appController);
               if (!queriedGameNameAndMapFormat)
               {
                 return std::nullopt;
               }

               std::tie(gameName, mapFormat) = *queriedGameNameAndMapFormat;
             }

             return std::tuple{std::move(*gameName), mapFormat};
           }))
         | kdl::transform_error([](const auto&) { return std::nullopt; }) | kdl::value();
}

} // namespace

AppController::AppController(
  std::unique_ptr<kdl::task_manager> taskManager,
  std::unique_ptr<mdl::EnvironmentConfig> environmentConfig,
  std::unique_ptr<mdl::GameManager> gameManager)
  : m_taskManager{std::move(taskManager)}
  , m_environmentConfig{std::move(environmentConfig)}
  , m_gameManager{std::move(gameManager)}
  , m_glManager{std::make_unique<gl::GlManager>(
      [](const auto& path) { return SystemPaths::findResourceFile(path); })}
  , m_networkManager{new QNetworkAccessManager{this}}
  , m_reloadRecentDocumentsTimer{new QTimer{this}}
  , m_processResourcesTimer{new QTimer{this}}
  , m_httpClient{new upd::QtHttpClient{*m_networkManager}}
  , m_updater{new upd::Updater{*m_httpClient, makeUpdateConfig(), this}}
  , m_mapWindowManager{createMapWindowManager(*this)}
  , m_recentDocuments{createRecentDocuments(this)}
  , m_actionManager{std::make_unique<ActionManager>()}
  , m_welcomeWindow{std::make_unique<WelcomeWindow>(*this)}
  , m_aboutDialog{std::make_unique<AboutDialog>(*this)}
{
  using namespace std::chrono_literals;

  // before any document exists: patches are drawn at the game's subdivisions (a no-op
  // without the lit preview build, which carries the engine's patch code)
  installGamePatchGridProvider();

  autoDetectConfiguredGameTools();
  connectObservers();

  m_reloadRecentDocumentsTimer->start(1s);
  m_processResourcesTimer->start(20ms);
}

Result<std::unique_ptr<AppController>> AppController::create()
{
  return createGameManager() | kdl::transform([&](auto gameManager) {
           auto taskManager =
             std::make_unique<kdl::task_manager>(std::thread::hardware_concurrency());
           auto environmentConfig = createEnvironmentConfig();

           return std::make_unique<AppController>(
             std::move(taskManager),
             std::move(environmentConfig),
             std::move(gameManager));
         });
}

AppController::~AppController()
{
  if (m_reloadRecentDocumentsTimer)
  {
    m_reloadRecentDocumentsTimer->stop();
  }
  if (m_processResourcesTimer)
  {
    m_processResourcesTimer->stop();
  }
  m_aboutDialog.reset();
  m_welcomeWindow.reset();
  EntityEditorRegistry::shutdownWorkerPool();
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  processGlResources(true);
  // the documents are gone; a later AppController (tests) installs it again
  uninstallGamePatchGridProvider();
}

kdl::task_manager& AppController::taskManager()
{
  return *m_taskManager;
}

gl::GlManager& AppController::glManager()
{
  return *m_glManager;
}

const mdl::EnvironmentConfig& AppController::environmentConfig() const
{
  return *m_environmentConfig;
}

mdl::GameManager& AppController::gameManager()
{
  return *m_gameManager;
}

upd::Updater& AppController::updater()
{
  return *m_updater;
}

MapWindowManager& AppController::mapWindowManager()
{
  return *m_mapWindowManager;
}

const RecentDocuments& AppController::recentDocuments() const
{
  return *m_recentDocuments;
}

RecentDocuments& AppController::recentDocuments()
{
  return KDL_CONST_OVERLOAD(recentDocuments());
}

ActionManager& AppController::actionManager()
{
  return *m_actionManager;
}

void AppController::askForAutoUpdates()
{
  if (pref(Preferences::AskForAutoUpdates))
  {
    auto& prefs = PreferenceManager::instance();

    const auto enableAutoCheck =
      QMessageBox::question(
        nullptr,
        "TrenchBroom",
        tr(
          R"(TrenchBroom can check for updates automatically. Would you like to enable this now?)"),
        QMessageBox::Yes | QMessageBox::No)
      == QMessageBox::Yes;

    prefs.set(Preferences::AutoCheckForUpdates, enableAutoCheck);
    prefs.set(Preferences::AskForAutoUpdates, false);
    prefs.saveChanges();
  }
}

void AppController::triggerAutoUpdateCheck()
{
  if (pref(Preferences::AutoCheckForUpdates))
  {
    m_updater->checkForUpdates();
  }
}

bool AppController::newDocument()
{
  const auto gameNameAndMapFormat = GameDialog::showNewDocumentDialog(*this);
  if (!gameNameAndMapFormat)
  {
    return false;
  }

  const auto [gameName, mapFormat] = *gameNameAndMapFormat;
  const auto* gameInfo = gameManager().gameInfo(gameName);
  contract_assert(gameInfo != nullptr);

  return m_mapWindowManager->createDocument(
           *gameInfo, mapFormat, MapDocument::worldBoundsForGame(gameInfo->gameConfig))
         | kdl::transform([&]() {
             m_welcomeWindow->close();
             return true;
           })
         | kdl::transform_error([&](const auto& e) {
             QMessageBox::critical(
               nullptr, "TrenchBroom", e.msg.c_str(), QMessageBox::Ok);
             return false;
           })
         | kdl::value();
}

void AppController::openDocument()
{
  const auto pathStr = QFileDialog::getOpenFileName(
    nullptr,
    tr("Open Map"),
    fileDialogDefaultDirectory(FileDialogDir::Map),
    "Map files (*.map);;Any files (*.*)");

  if (const auto path = pathFromQString(pathStr); !path.empty())
  {
    updateFileDialogDefaultDirectoryWithFilename(FileDialogDir::Map, pathStr);
    openDocument(path);
  }
}

bool AppController::openDocument(const std::filesystem::path& path)
{
  // if std::filesystem::absolute fails, the file won't be found and we'll log it later
  auto ec = std::error_code{};
  auto absPath =
    path.is_absolute() ? path : std::filesystem::absolute(path, ec).lexically_normal();

  const auto checkFileExists = [&]() {
    return fs::Disk::pathInfo(absPath) == fs::PathInfo::File
             ? Result<void>{}
             : Result<void>{Error{fmt::format("{} not found", path)}};
  };

  return checkFileExists() | kdl::or_else([&](const auto& e) {
           m_recentDocuments->removePath(absPath);
           return Result<void>{e};
         })
         | kdl::and_then([&]() {
             const auto gameNameAndMapFormat = detectOrQueryGameAndFormat(*this, absPath);
             if (!gameNameAndMapFormat)
             {
               return Result<bool>{false};
             }

             const auto [gameName, mapFormat] = *gameNameAndMapFormat;
             const auto* gameInfo = gameManager().gameInfo(gameName);
             contract_assert(gameInfo != nullptr);

             return m_mapWindowManager->loadDocumentAsync(
                      *gameInfo,
                      mapFormat,
                      MapDocument::worldBoundsForGame(gameInfo->gameConfig),
                      std::move(absPath))
                    | kdl::transform([&]() {
                        m_welcomeWindow->close();
                        return true;
                      });
           })
         | kdl::transform_error([&](const auto& e) {
             QMessageBox::critical(
               nullptr, "TrenchBroom", e.msg.c_str(), QMessageBox::Ok);
             return false;
           })
         | kdl::value();
}

void AppController::showWelcomeWindow()
{
  m_welcomeWindow->show();
  m_welcomeWindow->raise();
}

void AppController::showManual()
{
  const auto manualPath = SystemPaths::findResourceFile("manual/index.html");
  const auto manualPathUrl = QUrl::fromLocalFile(pathAsQString(manualPath));
  QDesktopServices::openUrl(manualPathUrl);
}

void AppController::showPreferences()
{
  auto* topMapWindow = mapWindowManager().topMapWindow();
  auto* topDocument = topMapWindow ? &topMapWindow->document() : nullptr;

  auto dialog = PreferenceDialog{*this, topDocument};
  dialog.exec();
}

void AppController::showAboutDialog()
{
  m_aboutDialog->show();
  m_aboutDialog->raise();
}

void AppController::debugShowCrashReportDialog()
{
  const auto reportPath = ui::SystemPaths::userDataDirectory() / "crashreport.txt";
  const auto mapPath = ui::SystemPaths::userDataDirectory() / "crashreport.map";
  const auto logPath = ui::SystemPaths::userDataDirectory() / "crashreport.log";

  auto dialog = CrashDialog{"Debug crash", reportPath, mapPath, logPath};
  dialog.exec();
}

void AppController::markGameToolsAutoDetected(
  const std::string& gameName, const std::filesystem::path& gamePath)
{
  m_stagedAutoDetectedGamePaths[gameName] = gamePath;
}

void AppController::clearStagedAutoDetectedGamePaths()
{
  m_stagedAutoDetectedGamePaths.clear();
}

void AppController::autoDetectConfiguredGameTools()
{
  auto& prefs = PreferenceManager::instance();
  const auto gameNames =
    m_gameManager->gameInfos()
    | std::views::transform([](const auto& info) { return info.gameConfig.name; })
    | kdl::ranges::to<std::vector>();

  for (const auto& gameName : gameNames)
  {
    if (const auto* info = m_gameManager->gameInfo(gameName);
        info && supportsDoom3ToolAutoDetect(*info))
    {
      const auto gamePath = prefs.get(info->gamePathPreference);
      if (!gamePath.empty())
      {
        autoDetectGameToolsAndEngines(
          *m_gameManager, *info, gamePath, prefs, FileLogger::instance());
      }
    }
  }
}

void AppController::connectObservers()
{
  connect(
    m_recentDocuments,
    &RecentDocuments::loadDocument,
    this,
    [this](const std::filesystem::path& path) { openDocument(path); });
  connect(
    m_reloadRecentDocumentsTimer,
    &QTimer::timeout,
    m_recentDocuments,
    &RecentDocuments::reload);
  connect(
    m_processResourcesTimer, &QTimer::timeout, this, [this]() { processGlResources(false); });

  m_notifierConnection +=
    PreferenceManager::instance().preferenceDidChangeNotifier.connect(
      [this](const std::filesystem::path& prefPath) {
        for (const auto& gameInfo : m_gameManager->gameInfos())
        {
          if (
            prefPath == gameInfo.gamePathPreference.path
            && supportsDoom3ToolAutoDetect(gameInfo))
          {
            const auto gameName = gameInfo.gameConfig.name;
            const auto committedGamePath =
              PreferenceManager::instance().get(gameInfo.gamePathPreference);
            auto detectTools = true;
            if (const auto it = m_stagedAutoDetectedGamePaths.find(gameName);
                it != m_stagedAutoDetectedGamePaths.end())
            {
              if (it->second == committedGamePath)
              {
                detectTools = false;
              }
              m_stagedAutoDetectedGamePaths.erase(it);
            }
            // Defer past PreferenceManager::saveChanges() iteration over pending values.
            QTimer::singleShot(0, this, [this, gameName, detectTools]() {
              if (const auto* info = m_gameManager->gameInfo(gameName))
              {
                auto& prefs = PreferenceManager::instance();
                const auto gamePath = prefs.get(info->gamePathPreference);
                auto* topWindow = m_mapWindowManager->topMapWindow();
                auto& logger = topWindow ? topWindow->logger()
                                         : static_cast<Logger&>(FileLogger::instance());
                if (detectTools)
                {
                  autoDetectGameToolsAndEngines(
                    *m_gameManager, *info, gamePath, prefs, logger);
                }
                else
                {
                  autoDetectGameEngineProfiles(*m_gameManager, *info, gamePath, logger);
                }
              }
            });
            break;
          }
        }
      });
}

void AppController::processGlResources(const bool force)
{
  using namespace std::chrono_literals;

  if (!m_glManager->initialized())
  {
    return;
  }

  auto& resourceManager = m_glManager->resourceManager();
  auto& vboManager = m_glManager->vboManager();
  auto& fontManager = m_glManager->fontManager();

  const bool needsResourceWork = resourceManager.needsProcessing();
  const bool needsDestroyWork =
    vboManager.hasPendingDestroys() || fontManager.hasPendingDestroys();
  if (!needsResourceWork && !needsDestroyWork)
  {
    return;
  }

  // Never stall active mouse/camera drags with offscreen WGL context switches unless
  // forced (shutdown) or pending GPU frees exceed a safety threshold.
  if (
    !force && QGuiApplication::mouseButtons() != Qt::NoButton
    && vboManager.pendingDestroyCount() <= 256u)
  {
    return;
  }

  auto taskRunner = [&](auto task) { return taskManager().run_task(std::move(task)); };

  auto errorHandler = [&](const auto&, const auto& error) {
    if (auto* topWindow = mapWindowManager().topMapWindow())
    {
      topWindow->logger().error() << error;
    }
  };

  const auto* shareContext = QOpenGLContext::globalShareContext();
  const auto offscreenFormat =
    shareContext != nullptr ? shareContext->format() : QSurfaceFormat::defaultFormat();

  if (!m_offscreenSurface)
  {
    m_offscreenSurface = new QOffscreenSurface{nullptr, this};
    m_offscreenSurface->setFormat(offscreenFormat);
    m_offscreenSurface->create();
  }

  if (!m_glContext)
  {
    m_glContext = new QOpenGLContext{this};
    m_glContext->setFormat(offscreenFormat);
    m_glContext->setShareContext(QOpenGLContext::globalShareContext());
    m_glContext->create();
  }

  contract_assert(m_offscreenSurface != nullptr);
  contract_assert(m_glContext != nullptr);
  m_glContext->makeCurrent(m_offscreenSurface);
  auto& glFunctions = getGlFunctions("AppController::processGlResources", m_glContext);

  auto gl = GlQt{glFunctions};
  auto processContext = tb::gl::ProcessContext{gl, errorHandler};

  if (needsResourceWork)
  {
    resourceManager.process(
      taskRunner,
      processContext,
      force ? std::nullopt : std::optional<std::chrono::milliseconds>{20ms});
  }
  vboManager.destroyPendingVbos(gl);
  fontManager.destroyPendingFonts(gl);

  m_glContext->doneCurrent();
}

} // namespace tb::ui
