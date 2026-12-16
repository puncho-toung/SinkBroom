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

#include <QDialog>

#include "base/NotifierConnection.h"
#include "mdl/QuickCompileConfig.h"
#include "ui/CompilationRun.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>

class QCloseEvent;
class QKeyEvent;
class QPoint;
class QTimer;
class QWidget;

namespace tb
{
namespace gl
{
class PerspectiveCamera;
} // namespace gl

namespace ui
{
class AppController;
class MapDocument;

class QuickCompileDialog : public QDialog
{
  Q_OBJECT
public:
  using CameraProviderFn = std::function<const gl::PerspectiveCamera&()>;
  using PrepareForRunFn = std::function<bool()>;

private:
  struct Controls;

  AppController& m_appController;
  MapDocument& m_document;
  CameraProviderFn m_cameraProvider;
  PrepareForRunFn m_prepareForRun;

  std::unique_ptr<Controls> m_controls;
  QTimer* m_spinSaveTimer = nullptr;
  mdl::QuickCompileConfig m_config;
  std::string m_loadedGameName;
  CompilationRun m_run;
  std::optional<mdl::QuickCompileLaunchCommand> m_pendingLaunch;
  bool m_updatingControls = false;
  bool m_committing = false;
  bool m_stopRequested = false;

  NotifierConnection m_notifierConnection;

public:
  explicit QuickCompileDialog(
    AppController& appController,
    MapDocument& document,
    CameraProviderFn cameraProvider,
    PrepareForRunFn prepareForRun = {},
    QWidget* parent = nullptr);
  ~QuickCompileDialog() override;

  bool running() const;
  void startCompileAndLaunch(bool runPrepareCallback = true);
  void stopCompilation();
  void flushPendingEdits();
  void reloadForDocument();

signals:
  void runStarted();
  void runEnded(bool succeeded);

private:
  void createGui();
  QWidget* createMapCompileTab();
  QWidget* createAasTab();
  QWidget* createAcousticsTab();
  QWidget* createLightingBakesTab();
  QWidget* createLaunchTab();

  void connectControls();
  void connectObservers();

  void loadFromGameInfo();
  void syncControlsFromConfig();
  void updateEngineProfileCombo();
  void updateEnabledStates();
  void updateWarningBanner();
  void updateRunButtons();
  void ensureOutputVisible();

  void commitPendingControlEdits();
  void saveConfig();
  void executeCompileAndLaunch();
  bool launchEngine(const mdl::QuickCompileLaunchCommand& command);

  void keyPressEvent(QKeyEvent* event) override;
  void closeEvent(QCloseEvent* event) override;

private slots:
  void compilationStarted();
  void compilationEnded();
  void showOutputContextMenu(const QPoint& pos);
};

} // namespace ui
} // namespace tb
