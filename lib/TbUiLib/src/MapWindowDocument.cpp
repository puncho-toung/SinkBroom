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
#include <QClipboard>
#include <QFileDialog>
#include <QImage>
#include <QImageReader>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QStatusBar>
#include <QString>

#include "ui/MapWindow.h"
#include "MapWindow_local.h"

#include "base/PreferenceManager.h"
#include "base/SimpleParserStatus.h"
#include "gl/GlManager.h"
#include "gl/PerspectiveCamera.h"
#include "gl/ResourceManager.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceReader.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityNodeBase.h"
#include "mdl/EnvironmentConfig.h"
#include "mdl/ExportOptions.h"
#include "mdl/GameInfo.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Assets.h"
#include "mdl/Map_CopyPaste.h"
#include "mdl/Map_Entities.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_NodeVisibility.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/NodeContents.h"
#include "mdl/NodeReader.h"
#include "mdl/PasteType.h"
#include "mdl/PatchNode.h"
#include "mdl/PrefabFile.h"
#include "mdl/PrefabLibrary.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "ui/AppController.h"
#include "ui/ClipTool.h"
#include "ui/CompilationDialog.h"
#include "ui/EdgeTool.h"
#include "ui/FaceInspector.h"
#include "ui/FaceTool.h"
#include "ui/LaunchGameEngineDialog.h"
#include "ui/MapDocument.h"
#include "ui/MapView3D.h"
#include "ui/MapViewBase.h"
#include "ui/MapViewToolBox.h"
#include "ui/MapWindowManager.h"
#include "ui/ObjExportDialog.h"
#include "ui/PrefabPanel.h"
#include "ui/QPathUtils.h"
#include "ui/QStringUtils.h"
#include "ui/QuickCompileDialog.h"
#include "ui/SidebarManager.h"
#include "ui/SidebarPanel.h"
#include "ui/SwitchableMapViewContainer.h"
#include "ui/VertexTool.h"
#include "ui/ViewUtils.h"
#include "ui/WidgetState.h"

#include "kd/contracts.h"
#include "kd/k.h"
#include "kd/path_utils.h"
#include "kd/ranges/to.h"
#include "kd/vector_utils.h"

#include "vm/vec.h"

#include <fmt/format.h>
#include <fmt/std.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace tb::ui
{
using namespace map_window_detail;

namespace
{

bool widgetOrChildHasFocus(const QWidget* widget)
{
  contract_pre(widget != nullptr);

  const auto* focusWidget = QApplication::focusWidget();
  return widget == focusWidget || widget->isAncestorOf(focusWidget);
}

QString lastCompilationProfileSettingsKey(const std::string& gameName)
{
  return QString::fromLatin1("Compilation/LastProfile/%1")
    .arg(QString::fromStdString(gameName));
}

/**
 * The longer side of a prefab thumbnail at most: the prefab panel's cells show it at up
 * to 128 pixels, and this leaves room for a larger cell or a high-DPI screen.
 */
constexpr auto ThumbnailSize = 256;

/**
 * DD-38: the PNG text key and value that mark a thumbnail as the prefab editor's own,
 * which a later save may replace.
 */
const auto ThumbnailMarkerKey = QString{"Software"};
const auto ThumbnailMarkerValue = QString{"SinkBroom prefab editor"};

/**
 * The one node that the body of a prefab holds, in any layer, or nullptr if it holds
 * none or more than one.
 */
const mdl::Node* singleBodyNode(mdl::WorldNode& worldNode)
{
  auto bodyNodes = std::vector<const mdl::Node*>{};
  for (const auto* layerNode : worldNode.allLayers())
  {
    for (const auto* node : layerNode->children())
    {
      bodyNodes.push_back(node);
    }
  }
  return bodyNodes.size() == 1 ? bodyNodes.front() : nullptr;
}

class PasteBufferedLogger : public Logger
{
public:
  std::vector<std::pair<LogLevel, std::string>> messages;

private:
  void doLog(const LogLevel level, const std::string_view message) override
  {
    messages.emplace_back(level, std::string{message});
  }
};

} // namespace

void MapWindow::beginAsyncLoad(
  const mdl::GameInfo& gameInfo,
  const mdl::MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  std::filesystem::path path,
  const bool closeOnCancelOrError)
{
  if (!closeOnCancelOrError)
  {
    if (const auto saveRes = m_document->map().waitForPendingSaves(); !saveRes)
    {
      QMessageBox::critical(
        this,
        "TrenchBroom",
        QString::fromStdString(fmt::format(
          "Cannot open {}: pending save failed ({})",
          path,
          std::get<Error>(saveRes.error()).msg)),
        QMessageBox::Ok);
      return;
    }
  }

  cancelAsyncLoad(false);
  cancelAsyncPaste();
  if (m_compilationDialog)
  {
    m_compilationDialog->stopCompilation();
  }
  if (m_quickCompileDialog)
  {
    m_quickCompileDialog->stopCompilation();
  }

  m_asyncLoadPath = path;
  m_asyncLoadCloseOnFail = closeOnCancelOrError;
  const auto gen = ++m_asyncLoadGeneration;
  auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
  m_asyncLoadCancel = cancelFlag;

  if (m_mapView)
  {
    m_mapView->hide();
  }
  updateTitle();
  updateActionState();
  updateUndoRedoActions();

  const auto progressToken = beginProgress(
    tr("Opening %1...").arg(pathAsQString(path.filename())),
    true,
    [self = QPointer<MapWindow>{this}]() {
      if (self)
      {
        self->cancelAsyncLoad(true);
      }
    });
  m_asyncLoadProgressToken = progressToken;

  const auto& envConfig = m_appController.environmentConfig();
  const auto gamePath = pref(gameInfo.gamePathPreference);
  auto& taskManager = m_appController.taskManager();
  auto self = QPointer<MapWindow>{this};

  m_asyncLoadThread = std::thread([self,
                                   gen,
                                   progressToken,
                                   &envConfig,
                                   &gameInfo,
                                   gamePath,
                                   mapFormat,
                                   worldBounds,
                                   path = std::move(path),
                                   &taskManager,
                                   cancelFlag]() mutable {
    auto lastPct = std::atomic<int>{-1};
    const auto progress = mdl::MapReadProgress{
      cancelFlag.get(),
      [self, gen, progressToken, &lastPct](const int pct) {
        int prev = lastPct.load(std::memory_order_relaxed);
        while (pct > prev && !lastPct.compare_exchange_weak(prev, pct, std::memory_order_relaxed))
        {
        }
        if (pct > prev && self)
        {
          QMetaObject::invokeMethod(
            self,
            [self, gen, progressToken, pct]() {
              if (self && gen == self->m_asyncLoadGeneration && self->isLoadingDocument())
              {
                self->updateProgress(progressToken, pct);
              }
            },
            Qt::QueuedConnection);
        }
      }};

    Result<mdl::PreparedMapLoad> preparedResult = Error{"Failed to load map"};
    try
    {
      preparedResult = mdl::Map::prepareLoadMap(
        envConfig,
        gameInfo,
        std::move(gamePath),
        mapFormat,
        worldBounds,
        std::move(path),
        taskManager,
        progress);
    }
    catch (const std::exception& e)
    {
      preparedResult = Error{e.what()};
    }
    catch (...)
    {
      preparedResult = Error{"Unknown exception while loading map"};
    }

    if (self)
    {
      auto sharedResult =
        std::make_shared<Result<mdl::PreparedMapLoad>>(std::move(preparedResult));
      QMetaObject::invokeMethod(
        self,
        [self, gen, progressToken, cancelFlag, sharedResult]() {
          if (!self || gen != self->m_asyncLoadGeneration)
          {
            return;
          }
          if (self->m_asyncLoadThread.joinable())
          {
            self->m_asyncLoadThread.join();
          }

          const bool closeOnFail = self->m_asyncLoadCloseOnFail;
          self->m_asyncLoadPath.reset();
          self->m_asyncLoadCloseOnFail = false;
          self->m_asyncLoadCancel.reset();
          self->endProgress(progressToken);

          if (self->m_mapView)
          {
            self->m_mapView->show();
          }
          self->updateActionState();
          self->updateUndoRedoActions();

          if (cancelFlag->load(std::memory_order_relaxed))
          {
            if (closeOnFail)
            {
              if (self->m_appController.mapWindowManager().mapWindows().size() <= 1u)
              {
                self->m_appController.showWelcomeWindow();
              }
              self->close();
            }
            else
            {
              self->updateTitle();
            }
            return;
          }

          if (!sharedResult->is_success())
          {
            QMessageBox::critical(
              self,
              "TrenchBroom",
              QString::fromStdString(std::get<Error>(sharedResult->error()).msg),
              QMessageBox::Ok);
            if (closeOnFail)
            {
              if (self->m_appController.mapWindowManager().mapWindows().size() <= 1u)
              {
                self->m_appController.showWelcomeWindow();
              }
              self->close();
            }
            else
            {
              self->updateTitle();
            }
            return;
          }

          if (self->m_compilationDialog)
          {
            self->m_compilationDialog->stopCompilation();
            self->m_compilationDialog->saveProfile();
          }
          if (self->m_quickCompileDialog)
          {
            self->m_quickCompileDialog->stopCompilation();
            self->m_quickCompileDialog->flushPendingEdits();
          }
          auto map = mdl::Map::finishLoadMap(
            std::move(*sharedResult).value(),
            self->m_appController.taskManager(),
            self->m_appController.glManager().resourceManager(),
            self->m_document->logger());
          self->m_document->installLoadedMap(std::move(map));
        },
        Qt::QueuedConnection);
    }
  });
}

bool MapWindow::isLoadingDocument() const
{
  return m_asyncLoadPath.has_value();
}

const std::optional<std::filesystem::path>& MapWindow::loadingPath() const
{
  return m_asyncLoadPath;
}

void MapWindow::cancelAsyncLoad(const bool closeIfOwned)
{
  if (!m_asyncLoadPath && !m_asyncLoadThread.joinable())
  {
    return;
  }

  const bool shouldClose = closeIfOwned && m_asyncLoadCloseOnFail;
  ++m_asyncLoadGeneration;
  if (m_asyncLoadCancel)
  {
    m_asyncLoadCancel->store(true, std::memory_order_relaxed);
  }
  if (m_asyncLoadThread.joinable())
  {
    m_asyncLoadThread.join();
  }
  m_asyncLoadPath.reset();
  m_asyncLoadCloseOnFail = false;
  m_asyncLoadCancel.reset();
  endProgress(m_asyncLoadProgressToken);
  if (m_mapView)
  {
    m_mapView->show();
  }
  updateTitle();
  updateActionState();
  updateUndoRedoActions();

  if (shouldClose)
  {
    if (m_appController.mapWindowManager().mapWindows().size() <= 1u)
    {
      m_appController.showWelcomeWindow();
    }
    close();
  }
}

void MapWindow::cancelAsyncPaste()
{
  if (!m_asyncPasteCancel && !m_asyncPasteThread.joinable())
  {
    return;
  }

  ++m_asyncPasteGeneration;
  if (m_asyncPasteCancel)
  {
    m_asyncPasteCancel->store(true, std::memory_order_relaxed);
  }
  if (m_asyncPasteThread.joinable())
  {
    m_asyncPasteThread.join();
  }
  m_asyncPasteCancel.reset();
  endProgress(m_asyncPasteProgressToken);
}

bool MapWindow::isPastingDocument() const
{
  return static_cast<bool>(m_asyncPasteCancel);
}

bool MapWindow::isDroppingAutoRepeatKeys() const
{
  return m_dropAutoRepeatKeys;
}

bool MapWindow::saveDocument(const bool waitForCompletion)
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return false;
  }

  auto& map = m_document->map();

  if (map.persistent())
  {
    if (m_prefabEditor)
    {
      // DD-38: an unmodified save writes the file as it was, and no thumbnail
      m_prefabSaveWritesThumbnail = map.modified();
      updatePrefabMetadata();
    }

    if (m_prefabEditor || waitForCompletion)
    {
      const auto startTime = std::chrono::high_resolution_clock::now();
      return map.save() | kdl::transform([&]() {
               const auto endTime = std::chrono::high_resolution_clock::now();

               logger().info() << "Saved " << map.path() << " in "
                               << std::chrono::duration_cast<std::chrono::milliseconds>(
                                    endTime - startTime)
                                    .count()
                               << "ms";
             })
             | kdl::transform_error([&](const auto& e) {
                 QMessageBox::critical(
                   this,
                   "",
                   QString::fromStdString(
                     fmt::format("Error while saving {}: {}", map.path(), e.msg)),
                   QMessageBox::Ok);
               })
             | kdl::is_success();
    }

    return map.saveAsync() | kdl::transform_error([&](const auto& e) {
             QMessageBox::critical(
               this,
               "",
               QString::fromStdString(
                 fmt::format("Error while saving {}: {}", map.path(), e.msg)),
               QMessageBox::Ok);
           })
           | kdl::is_success();
  }
  return saveDocumentAs(waitForCompletion);
}

bool MapWindow::saveDocumentAs(const bool waitForCompletion)
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return false;
  }

  auto& map = m_document->map();

  const auto defaultPath = map.persistent()
                             ? map.path()
                             : m_appController.environmentConfig().userDataFolderPath;

  const auto newFileName = QFileDialog::getSaveFileName(
    this, tr("Save map file"), pathAsQPath(defaultPath), "Map files (*.map)");
  if (newFileName.isEmpty())
  {
    return false;
  }

  const auto path = pathFromQString(newFileName);

  if (m_prefabEditor)
  {
    // a file of another name has no thumbnail of this prefab yet
    m_prefabSaveWritesThumbnail = true;
    updatePrefabMetadata();
  }

  if (m_prefabEditor || waitForCompletion)
  {
    const auto startTime = std::chrono::high_resolution_clock::now();
    return map.saveAs(path) | kdl::transform([&]() {
             const auto endTime = std::chrono::high_resolution_clock::now();

             logger().info() << "Saved " << map.path() << " in "
                             << std::chrono::duration_cast<std::chrono::milliseconds>(
                                  endTime - startTime)
                                  .count()
                             << "ms";
           })
           | kdl::transform_error([&](const auto& e) {
               QMessageBox::critical(
                 this,
                 "",
                 QString::fromStdString(
                   fmt::format("Error while saving {}: {}", path, e.msg)),
                 QMessageBox::Ok);
             })
           | kdl::is_success();
  }

  return map.saveAsAsync(path) | kdl::transform_error([&](const auto& e) {
           QMessageBox::critical(
             this,
             "",
             QString::fromStdString(fmt::format("Error while saving {}: {}", path, e.msg)),
             QMessageBox::Ok);
         })
         | kdl::is_success();
}

void MapWindow::revertDocument()
{
  cancelAsyncLoad(false);
  cancelAsyncPaste();
  auto& map = m_document->map();
  if (
    map.persistent() && confirmRevertDocument()
    && confirmStopRunningCompilesAndFlushDialogs())
  {
    m_document->reload() | kdl::transform_error([&](auto e) {
      logger().error() << "Failed to revert document: " << e.msg;
    });
  }
}

bool MapWindow::exportDocumentAsObj()
{
  if (!m_objExportDialog)
  {
    m_objExportDialog = new ObjExportDialog{this};
  }

  m_objExportDialog->updateExportPath();
  showModelessDialog(m_objExportDialog);
  return true;
}

bool MapWindow::exportDocumentAsMap()
{
  const auto& map = m_document->map();
  const auto& originalPath = map.path();

  const auto newFileName = QFileDialog::getSaveFileName(
    this, tr("Export Map file"), pathAsQPath(originalPath), "Map files (*.map)");
  if (newFileName.isEmpty())
  {
    return false;
  }

  const auto options = mdl::MapExportOptions{
    pathFromQString(newFileName),
    !K(stripTbProperties),
    std::nullopt,
    std::nullopt,
  };
  return exportDocument(options);
}

bool MapWindow::exportDocument(const mdl::ExportOptions& options)
{
  const auto& map = m_document->map();
  const auto exportPath = std::visit([](const auto& o) { return o.exportPath; }, options);

  if (exportPath == map.path())
  {
    QMessageBox::critical(
      this,
      "",
      tr("You can't overwrite the current document.\nPlease choose a different file name "
         "to export "
         "to."));
    return false;
  }

  return map.exportAs(options) | kdl::transform([&]() {
           logger().info() << "Exported " << exportPath;
           return true;
         })
         | kdl::transform_error([&](auto e) {
             logger().error() << "Could not export '" << exportPath << "': " + e.msg;
             QMessageBox::critical(this, "", QString::fromStdString(e.msg));
             return false;
           })
         | kdl::value();
}

/**
 * Returns whether the window should close.
 */
bool MapWindow::confirmOrDiscardChanges()
{
  (void)m_document->map().waitForPendingSaves();
  const auto& map = m_document->map();
  if (!map.modified())
  {
    return true;
  }

  const auto result = QMessageBox::question(
    this,
    "TrenchBroom",
    tr("%1 has been modified. Do you want to save the changes?")
      .arg(pathAsQString(map.filename())),
    QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel);

  if (result == QMessageBox::Yes)
  {
    return saveDocument(true);
  }
  return result == QMessageBox::No;
}

bool MapWindow::confirmStopRunningCompilesAndFlushDialogs()
{
  const auto compileRunning = m_compilationDialog && m_compilationDialog->running();
  const auto quickCompileRunning =
    m_quickCompileDialog && m_quickCompileDialog->running();
  if (compileRunning || quickCompileRunning)
  {
    const auto result = QMessageBox::warning(
      this,
      tr("Warning"),
      tr("Replacing the current document will stop the running compile or bake. Are you "
         "sure?"),
      QMessageBox::Yes | QMessageBox::No,
      QMessageBox::Yes);
    if (result != QMessageBox::Yes)
    {
      return false;
    }
  }

  if (m_compilationDialog)
  {
    m_compilationDialog->stopCompilation();
    m_compilationDialog->saveProfile();
  }
  if (m_quickCompileDialog)
  {
    m_quickCompileDialog->stopCompilation();
    m_quickCompileDialog->flushPendingEdits();
  }
  return true;
}

/**
 * Returns whether the document should be reverted.
 */
bool MapWindow::confirmRevertDocument()
{
  (void)m_document->map().waitForPendingSaves();
  const auto& map = m_document->map();
  if (!map.modified())
  {
    return true;
  }

  auto messageBox = QMessageBox{this};
  messageBox.setWindowTitle("TrenchBroom");
  messageBox.setIcon(QMessageBox::Question);
  messageBox.setText(tr("Revert %1 to %2?")
                       .arg(pathAsQString(map.filename()))
                       .arg(pathAsQString(map.path())));
  messageBox.setInformativeText(
    tr("This will discard all unsaved changes and reload the document from disk."));

  auto* revertButton = messageBox.addButton(tr("Revert"), QMessageBox::DestructiveRole);
  auto* cancelButton = messageBox.addButton(QMessageBox::Cancel);
  messageBox.setDefaultButton(cancelButton);

  messageBox.exec();

  return messageBox.clickedButton() == revertButton;
}

void MapWindow::loadPointFile()
{
  const auto& map = m_document->map();
  const auto path = map.path();
  const auto defaultDir = !path.empty() ? pathAsQPath(path.parent_path()) : QString{};

  const auto fileName = QFileDialog::getOpenFileName(
    this,
    tr("Load Point File"),
    defaultDir,
    "Point files (*.pts *.lin);;Any files (*.*)");

  if (!fileName.isEmpty())
  {
    m_document->loadPointFile(pathFromQString(fileName));
  }
}

void MapWindow::reloadPointFile()
{
  if (canReloadPointFile())
  {
    m_document->reloadPointFile();
  }
}

void MapWindow::unloadPointFile()
{
  if (canUnloadPointFile())
  {
    m_document->unloadPointFile();
  }
}

bool MapWindow::canUnloadPointFile() const
{
  return m_document->isPointFileLoaded();
}

bool MapWindow::canReloadPointFile() const
{
  return m_document->canReloadPointFile();
}

void MapWindow::loadPortalFile()
{
  const auto& map = m_document->map();
  const auto path = map.path();
  const auto defaultDir = !path.empty() ? pathAsQPath(path.parent_path()) : QString{};

  const auto fileName = QFileDialog::getOpenFileName(
    this, tr("Load Portal File"), defaultDir, "Portal files (*.prt);;Any files (*.*)");

  if (!fileName.isEmpty())
  {
    m_document->loadPortalFile(pathFromQString(fileName));
  }
}

void MapWindow::reloadPortalFile()
{
  if (canReloadPortalFile())
  {
    m_document->reloadPortalFile();
  }
}

void MapWindow::unloadPortalFile()
{
  if (canUnloadPortalFile())
  {
    m_document->unloadPortalFile();
  }
}

bool MapWindow::canUnloadPortalFile() const
{
  return m_document->isPortalFileLoaded();
}

bool MapWindow::canReloadPortalFile() const
{
  return m_document->canReloadPortalFile();
}

void MapWindow::reloadMaterialCollections()
{
  mdl::reloadMaterialCollections(m_document->map());
}

void MapWindow::reloadEntityDefinitions()
{
  mdl::reloadEntityDefinitions(m_document->map());
}

bool MapWindow::canReloadMaterialCollections() const
{
  return !m_appController.glManager().resourceManager().needsProcessing();
}

bool MapWindow::canReloadEntityDefinitions() const
{
  return !m_appController.glManager().resourceManager().needsProcessing();
}

void MapWindow::closeDocument()
{
  close();
}

void MapWindow::undo()
{
  if (m_mapView->cancelMouseDrag() || faceInspector()->cancelMouseDrag())
  {
    return;
  }
  if (m_mapView && m_mapView->toolBox().undoTool())
  {
    return;
  }
  if (m_document->map().canUndoCommand())
  {
    if (m_mapView)
    {
      m_mapView->toolBox().clearToolRedoHistory();
    }
    const auto isLarge = m_document->map().worldNode().nodeTree().size() > 16384u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    m_document->map().undoCommand();
  }
}

void MapWindow::redo()
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return;
  }
  if (m_mapView && m_mapView->toolBox().redoTool())
  {
    return;
  }
  if (m_document->map().canRedoCommand())
  {
    const auto isLarge = m_document->map().worldNode().nodeTree().size() > 16384u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    m_document->map().redoCommand();
  }
}

bool MapWindow::canUndo() const
{
  return (m_mapView && m_mapView->toolBox().canUndoTool())
         || m_document->map().canUndoCommand();
}

bool MapWindow::canRedo() const
{
  return (!m_mapView || !m_mapView->toolBox().dragging())
         && ((m_mapView && m_mapView->toolBox().canRedoTool())
             || m_document->map().canRedoCommand());
}

void MapWindow::repeatLastCommands()
{
  m_document->map().repeatCommands();
}

void MapWindow::clearRepeatableCommands()
{
  if (hasRepeatableCommands())
  {
    m_document->map().clearRepeatableCommands();
  }
}

bool MapWindow::hasRepeatableCommands() const
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return false;
  }

  return m_document->map().canRepeatCommands();
}

void MapWindow::flushPendingClipSelectionSwap()
{
  if (
    m_mapView && !m_mapView->toolBox().dragging() && m_mapView->toolBox().clipToolActive()
    && m_mapView->toolBox().clipTool().hasPendingSelectionSwap())
  {
    m_mapView->toolBox().clipTool().flushPendingSelectionSwap();
  }
}

void MapWindow::cutSelection()
{
  if (
    m_mapView && widgetOrChildHasFocus(m_mapView)
    && !(m_mapView->toolBox().clipToolActive()
         && m_mapView->toolBox().clipTool().hasActiveSubOperation()))
  {
    flushPendingClipSelectionSwap();
  }
  if (canCutSelection())
  {
    auto& map = m_document->map();

    copyToClipboard();
    auto transaction = mdl::Transaction{map, "Cut"};
    removeSelectedNodes(map);
    transaction.commit();
  }
}

void MapWindow::copySelection()
{
  if (canCopySelection())
  {
    copyToClipboard();
  }
}

void MapWindow::copyToClipboard()
{
  auto& map = m_document->map();
  const auto& selection = map.selection();
  const auto str = selection.hasNodes()        ? serializeSelectedNodes(map)
                   : selection.hasBrushFaces() ? serializeSelectedBrushFaces(map)
                                               : std::string{};

  auto* clipboard = QApplication::clipboard();
  clipboard->setText(mapStringToUnicode(map.encoding(), str));
}

bool MapWindow::canCutSelection() const
{
  if (
    m_mapView
    && (m_mapView->toolBox().dragging()
        || (m_mapView->toolBox().clipToolActive()
            && m_mapView->toolBox().clipTool().hasActiveSubOperation())))
  {
    return false;
  }

  const auto& map = m_document->map();
  const auto& selection = map.selection();
  return widgetOrChildHasFocus(m_mapView) && selection.hasNodes()
         && !m_mapView->toolBox().anyNodeHandleToolActive();
}

bool MapWindow::canCopySelection() const
{
  const auto& map = m_document->map();
  const auto& selection = map.selection();
  return widgetOrChildHasFocus(m_mapView)
         && (selection.hasNodes() || selection.hasBrushFaces());
}

void MapWindow::pasteAtCursorPosition()
{
  if (canPaste() && !isPastingDocument())
  {
    const auto qtext = QApplication::clipboard()->text();
    if (qtext.size() >= 262144)
    {
      startAsyncPaste(true);
      return;
    }

    auto& map = m_document->map();
    const auto referenceBounds = map.referenceBounds();

    auto transaction = mdl::Transaction{map, "Paste"};
    switch (paste())
    {
    case mdl::PasteType::Node:
      if (const auto bounds = map.selectionBounds())
      {
        // The pasted objects must be hidden to prevent the picking done in
        // pasteObjectsDelta from hitting them
        // (https://github.com/TrenchBroom/TrenchBroom/issues/2755)
        const auto nodes = map.selection().nodes;

        hideNodes(map, nodes);
        const auto delta = m_mapView->pasteObjectsDelta(*bounds, referenceBounds);
        showNodes(map, nodes);
        selectNodes(map, nodes); // Hiding deselected the nodes, so reselect them
        if (!translateSelection(map, delta))
        {
          transaction.cancel();
          break;
        }
      }
      transaction.commit();
      break;
    case mdl::PasteType::BrushFace:
      transaction.commit();
      break;
    case mdl::PasteType::Failed:
      transaction.cancel();
      break;
    }
  }
}

void MapWindow::pasteAtOriginalPosition()
{
  if (canPaste() && !isPastingDocument())
  {
    const auto qtext = QApplication::clipboard()->text();
    if (qtext.size() >= 262144)
    {
      startAsyncPaste(false);
      return;
    }

    paste();
  }
}

mdl::PasteType MapWindow::paste()
{
  auto* clipboard = QApplication::clipboard();
  const auto qtext = clipboard->text();

  if (qtext.isEmpty())
  {
    logger().error() << "Clipboard is empty";
    return mdl::PasteType::Failed;
  }

  auto& map = m_document->map();
  return mdl::paste(map, mapStringFromUnicode(map.encoding(), qtext));
}

bool MapWindow::finishPastedNodes(
  const std::vector<mdl::Node*>& nodes,
  const bool atCursorPosition,
  const vm::bbox3d& referenceBounds)
{
  auto& map = m_document->map();
  auto transaction = mdl::Transaction{map, "Paste"};
  if (!mdl::pasteNodes(map, nodes))
  {
    transaction.cancel();
    return false;
  }

  if (atCursorPosition)
  {
    if (const auto bounds = map.selectionBounds())
    {
      const auto pasted = map.selection().nodes;
      hideNodes(map, pasted);
      const auto delta = m_mapView->pasteObjectsDelta(*bounds, referenceBounds);
      showNodes(map, pasted);
      selectNodes(map, pasted);
      if (!translateSelection(map, delta))
      {
        transaction.cancel();
        return false;
      }
    }
  }
  transaction.commit();
  return true;
}

void MapWindow::startAsyncPaste(const bool atCursorPosition)
{
  if (isLoadingDocument() || isPastingDocument())
  {
    return;
  }

  const auto qtext = QApplication::clipboard()->text();
  if (qtext.isEmpty())
  {
    logger().error() << "Clipboard is empty";
    return;
  }

  cancelAsyncPaste();

  auto& map = m_document->map();
  auto str = mapStringFromUnicode(map.encoding(), qtext);
  const auto mapFormat = map.worldNode().mapFormat();
  const auto worldBounds = map.worldBounds();
  const auto entityPropertyConfig = map.worldNode().entityPropertyConfig();
  const auto referenceBounds = map.referenceBounds();
  auto& taskManager = m_appController.taskManager();

  const auto gen = ++m_asyncPasteGeneration;
  auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
  m_asyncPasteCancel = cancelFlag;

  const auto progressToken =
    beginProgress(tr("Pasting..."), true, [self = QPointer<MapWindow>{this}]() {
      if (self)
      {
        self->cancelAsyncPaste();
      }
    });
  m_asyncPasteProgressToken = progressToken;

  auto self = QPointer<MapWindow>{this};
  m_asyncPasteThread = std::thread([self,
                                    gen,
                                    progressToken,
                                    atCursorPosition,
                                    str = std::move(str),
                                    mapFormat,
                                    worldBounds,
                                    entityPropertyConfig,
                                    referenceBounds,
                                    &taskManager,
                                    cancelFlag]() {
    auto workerLogger = PasteBufferedLogger{};
    auto parserStatus = SimpleParserStatus{workerLogger};
    auto lastPct = std::atomic<int>{-1};
    const auto progress = mdl::MapReadProgress{
      cancelFlag.get(),
      [self, gen, progressToken, &lastPct](const int pct) {
        int prev = lastPct.load(std::memory_order_relaxed);
        while (pct > prev && !lastPct.compare_exchange_weak(prev, pct, std::memory_order_relaxed))
        {
        }
        if (pct > prev && self)
        {
          QMetaObject::invokeMethod(
            self,
            [self, gen, progressToken, pct]() {
              if (self && gen == self->m_asyncPasteGeneration)
              {
                self->updateProgress(progressToken, pct);
              }
            },
            Qt::QueuedConnection);
        }
      }};

    using OwnedNodesResult = Result<std::vector<std::unique_ptr<mdl::Node>>>;
    OwnedNodesResult ownedResult = Error{"Failed to parse clipboard contents"};
    try
    {
      auto readResult = mdl::NodeReader::read(
        str, mapFormat, worldBounds, entityPropertyConfig, parserStatus, taskManager, progress);
      if (readResult.is_success())
      {
        auto rawNodes = std::move(readResult).value();
        std::vector<std::unique_ptr<mdl::Node>> owned;
        owned.reserve(rawNodes.size());
        for (auto* n : rawNodes)
        {
          owned.emplace_back(n);
        }
        ownedResult = std::move(owned);
      }
      else
      {
        ownedResult = std::get<Error>(readResult.error());
      }
    }
    catch (const std::exception& e)
    {
      ownedResult = Error{e.what()};
    }
    catch (...)
    {
      ownedResult = Error{"Unknown exception while parsing clipboard contents"};
    }

    if (self)
    {
      auto sharedNodes = std::make_shared<OwnedNodesResult>(std::move(ownedResult));
      auto sharedLogs =
        std::make_shared<std::vector<std::pair<LogLevel, std::string>>>(
          std::move(workerLogger.messages));

      QMetaObject::invokeMethod(
        self,
        [self,
         gen,
         progressToken,
         atCursorPosition,
         referenceBounds,
         cancelFlag,
         sharedNodes,
         sharedLogs]() {
          if (!self || gen != self->m_asyncPasteGeneration)
          {
            return;
          }
          if (self->m_asyncPasteThread.joinable())
          {
            self->m_asyncPasteThread.join();
          }
          if (cancelFlag->load(std::memory_order_relaxed))
          {
            return;
          }

          self->m_asyncPasteCancel.reset();
          self->endProgress(progressToken);

          for (const auto& [level, msg] : *sharedLogs)
          {
            self->logger().log(level, msg);
          }

          if (self->isLoadingDocument())
          {
            return;
          }

          if (sharedNodes->is_success())
          {
            auto owned = std::move(*sharedNodes).value();
            std::vector<mdl::Node*> rawNodes;
            rawNodes.reserve(owned.size());
            for (auto& ptr : owned)
            {
              rawNodes.push_back(ptr.release());
            }
            const auto busy = MapDocument::ScopedBusy{
              *self->m_document, rawNodes.size() > 4096u};
            self->finishPastedNodes(rawNodes, atCursorPosition, referenceBounds);
          }
          else
          {
            self->logger().error()
              << "Could not parse clipboard contents as nodes: "
              << std::get<Error>(sharedNodes->error()).msg;
          }
        },
        Qt::QueuedConnection);
    }
  });
}

/**
 * This is relatively expensive so only call it when the clipboard changes or e.g. the
 * user tries to paste.
 */
bool MapWindow::canPaste() const
{
  if (
    !widgetOrChildHasFocus(m_mapView) || !m_mapView->isCurrent()
    || m_mapView->toolBox().dragging())
  {
    return false;
  }

  const auto* clipboard = QApplication::clipboard();
  const auto* mimeData = clipboard->mimeData();
  return mimeData && mimeData->hasText();
}

void MapWindow::duplicateSelection()
{
  flushPendingClipSelectionSwap();
  if (canDuplicateSelection())
  {
    const auto isLarge = m_document->map().selection().allBrushes().size() > 4096u;
    const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
    duplicateSelectedNodes(m_document->map());
  }
}

bool MapWindow::canDuplicateSelection() const
{
  if (m_mapView && m_mapView->toolBox().dragging())
  {
    return false;
  }

  const auto& map = m_document->map();
  return map.selection().hasNodes();
}

void MapWindow::deleteSelection()
{
  if (canDeleteSelection())
  {
    auto& toolBox = m_mapView->toolBox();

    if (toolBox.clipToolActive())
    {
      if (toolBox.clipTool().canRemoveLastPoint())
      {
        toolBox.clipTool().removeLastPoint();
        if (!toolBox.clipTool().canRemoveLastPoint())
        {
          m_dropAutoRepeatKeys = true;
        }
        return;
      }
      if (toolBox.clipTool().hasActiveSubOperation())
      {
        toolBox.clipTool().reset();
        m_dropAutoRepeatKeys = true;
        return;
      }
      if (toolBox.clipTool().hasPendingSelectionSwap())
      {
        toolBox.clipTool().flushPendingSelectionSwap();
      }
    }

    if (toolBox.vertexToolActive())
    {
      toolBox.vertexTool().removeSelection();
    }
    else if (toolBox.edgeToolActive())
    {
      toolBox.edgeTool().removeSelection();
    }
    else if (toolBox.faceToolActive())
    {
      toolBox.faceTool().removeSelection();
    }
    else if (!toolBox.dragging() && !toolBox.anyNodeHandleToolActive())
    {
      auto& map = m_document->map();
      const auto isLarge = map.selection().allBrushes().size() > 4096u;
      const auto busy = MapDocument::ScopedBusy{*m_document, isLarge};
      removeSelectedNodes(map);
    }
  }
}

bool MapWindow::canDeleteSelection() const
{
  auto& toolBox = m_mapView->toolBox();
  if (toolBox.dragging())
  {
    return false;
  }

  if (toolBox.clipToolActive())
  {
    return toolBox.clipTool().hasActiveSubOperation()
           || toolBox.clipTool().hasPendingSelectionSwap() || canCutSelection();
  }
  if (toolBox.vertexToolActive())
  {
    return toolBox.vertexTool().canRemoveSelection();
  }
  if (toolBox.edgeToolActive())
  {
    return toolBox.edgeTool().canRemoveSelection();
  }
  if (toolBox.faceToolActive())
  {
    return toolBox.faceTool().canRemoveSelection();
  }
  return canCutSelection();
}

void MapWindow::saveSelectionAsPrefab()
{
  if (canSaveSelectionAsPrefab())
  {
    // the prefab panel reads the saved file into the library
    if (
      auto* prefabPanel =
        dynamic_cast<PrefabPanel*>(m_sidebarManager->panel(PrefabPanel::PanelId)))
    {
      prefabPanel->saveSelectionAsPrefab();
    }
  }
}

bool MapWindow::canSaveSelectionAsPrefab() const
{
  // as the prefab panel's button: a selection and somewhere to save it
  const auto& map = m_document->map();
  const auto& library = map.prefabLibrary();
  return map.selection().hasNodes()
         && (!library.writeRootFor(mdl::PrefabRoot::User).empty()
             || !library.writeRootFor(mdl::PrefabRoot::Mod).empty());
}

void MapWindow::editPrefab(const std::filesystem::path& path)
{
  // PF3: a window of its own on every platform, so this document stays
  m_appController.mapWindowManager().openPrefabEditor(*this, path)
    | kdl::transform_error([&](const auto& e) {
        logger().error() << "Could not open prefab " << path << ": " << e.msg;
        QMessageBox::critical(
          this,
          "TrenchBroom",
          QString::fromStdString(
            fmt::format("Could not open prefab {}: {}", path, e.msg)),
          QMessageBox::Ok);
      });
}

void MapWindow::prefabWasSaved(const std::filesystem::path& path)
{
  if (
    auto* prefabPanel =
      dynamic_cast<PrefabPanel*>(m_sidebarManager->panel(PrefabPanel::PanelId)))
  {
    prefabPanel->prefabWasSaved(path);
  }
}

void MapWindow::setThumbnailGrabberForTesting(ThumbnailGrabber thumbnailGrabber)
{
  m_thumbnailGrabber = std::move(thumbnailGrabber);
}

void MapWindow::showCompileDialog()
{
  if (!m_compilationDialog)
  {
    m_compilationDialog = new CompilationDialog{
      m_appController,
      *m_document,
      [this]() -> const gl::PerspectiveCamera& { return m_mapView->perspectiveCamera(); },
      this};
    connect(
      m_compilationDialog,
      &CompilationDialog::compilationProfileStarted,
      this,
      [this](const std::string& profileName) {
        setLastCompilationProfileName(profileName);
      });
  }

  if (const auto* profile = lastCompilationProfile())
  {
    m_compilationDialog->selectProfile(*profile);
  }
  else
  {
    m_compilationDialog->selectFirstProfile();
  }

  showModelessDialog(m_compilationDialog);
}

void MapWindow::rerunLastCompilation()
{
  if (m_lastCompilationProfileName)
  {
    showCompileDialog();

    if (const auto* profile = lastCompilationProfile())
    {
      m_compilationDialog->selectProfile(*profile);
      m_compilationDialog->runSelectedProfile();
    }
  }
}

bool MapWindow::hasLastCompilationProfile() const
{
  return lastCompilationProfile() != nullptr;
}

const mdl::CompilationProfile* MapWindow::lastCompilationProfile() const
{
  if (m_lastCompilationProfileName)
  {
    const auto& compilationProfiles =
      m_document->map().gameInfo().compilationConfig.profiles;

    if (const auto iLastCompilationProfile = std::ranges::find_if(
          compilationProfiles,
          [&](const auto& profile) {
            return profile.name == *m_lastCompilationProfileName;
          });
        iLastCompilationProfile != compilationProfiles.end())
    {
      return &*iLastCompilationProfile;
    }
  }

  return nullptr;
}

void MapWindow::setLastCompilationProfileName(std::string name)
{
  m_lastCompilationProfileName = std::move(name);

  const auto key =
    lastCompilationProfileSettingsKey(m_document->map().gameInfo().gameConfig.name);

  auto settings = QSettings{};
  settings.setValue(key, QString::fromStdString(*m_lastCompilationProfileName));

  updateRerunAction();
}

void MapWindow::loadLastCompilationProfileName()
{
  const auto key =
    lastCompilationProfileSettingsKey(m_document->map().gameInfo().gameConfig.name);

  const auto settings = QSettings{};
  const auto value = settings.value(key);

  m_lastCompilationProfileName =
    value.isValid() ? std::optional{value.toString().toStdString()} : std::nullopt;

  updateRerunAction();
}

void MapWindow::updateRerunAction()
{
  if (m_rerunAction)
  {
    m_rerunAction->setText(
      m_lastCompilationProfileName
        ? tr("Re-run \"%1\"...")
            .arg(QString::fromStdString(*m_lastCompilationProfileName))
        : tr("Re-run compilation..."));
  }

  updateActionState();
}

bool MapWindow::closeCompileDialog()
{
  if (!m_compilationDialog)
  {
    return true;
  }

  if (m_compilationDialog->close())
  {
    m_compilationDialog->deleteLater();
    m_compilationDialog = nullptr;
    return true;
  }

  return false;
}

QuickCompileDialog& MapWindow::ensureQuickCompileDialog()
{
  if (!m_quickCompileDialog)
  {
    m_quickCompileDialog = new QuickCompileDialog{
      m_appController,
      *m_document,
      [this]() -> const gl::PerspectiveCamera& { return m_mapView->perspectiveCamera(); },
      [this]() { return prepareForQuickCompile(); },
      this};
  }
  return *m_quickCompileDialog;
}

bool MapWindow::prepareForQuickCompile()
{
  if (isLoadingDocument() || isPastingDocument())
  {
    return false;
  }

  if (m_compilationDialog && m_compilationDialog->running())
  {
    QMessageBox::information(
      this,
      tr("Compile already running"),
      tr("A compilation is already running in the Compile dialog. Stop it before "
         "starting Compile and Launch."));
    showModelessDialog(m_compilationDialog);
    return false;
  }

  if (m_quickCompileDialog && m_quickCompileDialog->running())
  {
    showModelessDialog(m_quickCompileDialog);
    return false;
  }

  auto& map = m_document->map();
  if (const auto saveRes = map.waitForPendingSaves(); !saveRes)
  {
    QMessageBox::critical(
      this,
      "TrenchBroom",
      tr("Cannot compile: pending save failed (%1)")
        .arg(QString::fromStdString(std::get<Error>(saveRes.error()).msg)),
      QMessageBox::Ok);
    return false;
  }

  if (!map.persistent())
  {
    if (!saveDocumentAs(true))
    {
      return false;
    }
  }
  else if (map.modified())
  {
    if (!saveDocument(true))
    {
      return false;
    }
  }

  return true;
}

void MapWindow::compileAndLaunch()
{
  if (!prepareForQuickCompile())
  {
    return;
  }

  auto& dialog = ensureQuickCompileDialog();
  showModelessDialog(&dialog);
  dialog.startCompileAndLaunch(false);
}

void MapWindow::showQuickCompileDialog()
{
  auto& dialog = ensureQuickCompileDialog();
  showModelessDialog(&dialog);
}

bool MapWindow::closeQuickCompileDialog()
{
  if (!m_quickCompileDialog)
  {
    return true;
  }

  return m_quickCompileDialog->close();
}

bool MapWindow::isQuickCompileRunning() const
{
  return m_quickCompileDialog && m_quickCompileDialog->running();
}

void MapWindow::showLaunchEngineDialog()
{
  auto dialog = LaunchGameEngineDialog{m_appController, document(), this};
  dialog.exec();
}

bool MapWindow::canCompile() const
{
  const auto& map = m_document->map();
  return map.persistent() && !m_prefabEditor;
}

bool MapWindow::canLaunch() const
{
  const auto& map = m_document->map();
  return map.persistent() && !m_prefabEditor;
}

void MapWindow::updatePrefabMetadata()
{
  // DD-30: _tb_prefab_saved keeps the time of the snapshot, so a save of an unmodified
  // prefab writes the file as it was and adds no undo step
  auto& map = m_document->map();
  if (!map.modified())
  {
    return;
  }

  auto& worldNode = map.worldNode();
  const auto& worldEntity = worldNode.entity();
  const auto* kind = worldEntity.property(mdl::PrefabPropertyKeys::Kind);
  const auto* bodyNode = singleBodyNode(worldNode);

  if (kind && *kind == mdl::PrefabPropertyValues::KindAssembly)
  {
    // R8-app-2: a placement is a copy of the one group, so a node outside it would be
    // lost, and a body of another shape cannot be placed or refreshed at all
    if (!dynamic_cast<const mdl::GroupNode*>(bodyNode))
    {
      warnMalformedPrefabBody(
        tr("Prefab %1 is an assembly, but it no longer holds exactly one group")
          .arg(QString::fromStdString(map.filename())));
    }
    return;
  }

  if (!kind || *kind != mdl::PrefabPropertyValues::KindEntity)
  {
    // only an entity snapshot has a key that an edit can make stale
    return;
  }

  const auto* entityNode = dynamic_cast<const mdl::EntityNode*>(bodyNode);
  if (!entityNode)
  {
    warnMalformedPrefabBody(
      tr("Prefab %1 is an entity snapshot, but it no longer holds exactly one entity")
        .arg(QString::fromStdString(map.filename())));
    return;
  }

  // R1-pf3-11: the class that savePrefab wrote, which a plain save would keep as it was
  const auto& className = entityNode->entity().classname();
  if (const auto* oldClassName = worldEntity.property(mdl::PrefabPropertyKeys::Class);
      oldClassName && *oldClassName == className)
  {
    return;
  }

  auto newWorldEntity = worldEntity;
  newWorldEntity.addOrUpdateProperty(mdl::PrefabPropertyKeys::Class, className);

  auto transaction = mdl::Transaction{map, "Update Prefab Metadata"};
  if (!mdl::updateNodeContents(
        map,
        "Update Prefab Metadata",
        {{&worldNode, mdl::NodeContents{std::move(newWorldEntity)}}}))
  {
    transaction.cancel();
    return;
  }
  transaction.commit();
}

void MapWindow::warnMalformedPrefabBody(const QString& message)
{
  logger().warn() << message.toStdString();
  statusBar()->showMessage(message, 5000);
}

void MapWindow::finishPrefabSave()
{
  if (const auto mapPath = std::exchange(m_pendingPrefabSavePath, std::nullopt))
  {
    // the thumbnail first, so that the library reads it with the file
    if (std::exchange(m_prefabSaveWritesThumbnail, false))
    {
      writePrefabThumbnail(*mapPath);
    }
    m_appController.mapWindowManager().prefabWasSaved(*mapPath);
  }
}

void MapWindow::writePrefabThumbnail(const std::filesystem::path& mapPath)
{
  const auto thumbnailPath = kdl::path_replace_extension(mapPath, ".png");

  // DD-38: a thumbnail that the editor did not write is the user's (C1)
  auto ec = std::error_code{};
  if (std::filesystem::is_regular_file(thumbnailPath, ec))
  {
    auto reader = QImageReader{pathAsQString(thumbnailPath)};
    if (reader.text(ThumbnailMarkerKey) != ThumbnailMarkerValue)
    {
      const auto message =
        tr(
          "Kept thumbnail %1, which the prefab editor did not write; delete it to have "
          "the next save write one")
          .arg(pathAsQString(thumbnailPath.filename()));
      logger().info() << message.toStdString();
      statusBar()->showMessage(message, 5000);
      return;
    }
  }

  auto image = m_thumbnailGrabber ? m_thumbnailGrabber() : grabThumbnail();
  if (image.isNull())
  {
    const auto message = tr("No thumbnail saved: no 3D view is shown");
    logger().info() << message.toStdString();
    statusBar()->showMessage(message, 5000);
    return;
  }

  if (image.width() > ThumbnailSize || image.height() > ThumbnailSize)
  {
    image = image.scaled(
      ThumbnailSize, ThumbnailSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
  }
  image.setText(ThumbnailMarkerKey, ThumbnailMarkerValue);

  // written beside the file and renamed, so that the library never reads half of it;
  // not with WritableFileSystem::createFileAtomic, which writes text (H-PF3-5)
  auto file = QSaveFile{pathAsQString(thumbnailPath)};
  auto error = std::optional<QString>{};
  if (!file.open(QIODevice::WriteOnly))
  {
    error = file.errorString();
  }
  else if (!image.save(&file, "PNG"))
  {
    // R1-pf3-7: the file's error, if writing failed, or else the encoder's, which says
    // nothing
    error =
      file.error() != QFileDevice::NoError ? file.errorString() : tr("PNG encode failed");
    file.cancelWriting();
  }
  else if (!file.commit())
  {
    error = file.errorString();
  }

  if (error)
  {
    const auto message = tr("Could not write thumbnail %1: %2")
                           .arg(pathAsQString(thumbnailPath.filename()), *error);
    logger().error() << message.toStdString();
    statusBar()->showMessage(message, 5000);
    return;
  }
  logger().info() << "Saved thumbnail " << thumbnailPath;
}

QImage MapWindow::grabThumbnail()
{
  // one pane cycles through its views, so the 3D view may be there but not shown
  const auto views = m_mapView->findChildren<MapView3D*>();
  const auto it =
    std::ranges::find_if(views, [](const auto* view) { return view->isVisible(); });
  return it != views.end() ? (*it)->grabFramebuffer() : QImage{};
}

} // namespace tb::ui
