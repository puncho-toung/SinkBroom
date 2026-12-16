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
 along with TrenchBroom.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "ui/GamesPreferencePane.h"

#include <QAction>
#include <QBoxLayout>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QToolButton>
#include <QWidget>

#include "base/PreferenceManager.h"
#include "fs/DiskIO.h"
#include "mdl/GameConfig.h"
#include "mdl/GameManager.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/PrefabLibrary.h"
#include "ui/AppController.h"
#include "ui/BitmapButton.h"
#include "ui/BorderLine.h"
#include "ui/EmptyWidget.h"
#include "ui/FileDialogDefaultDir.h"
#include "ui/FileLogger.h"
#include "ui/FormWithSectionsLayout.h"
#include "ui/GameEngineDialog.h"
#include "ui/GameListBox.h"
#include "ui/GameToolAutoDetect.h"
#include "ui/ImageUtils.h"
#include "ui/MapDocument.h"
#include "ui/MiniToolBarLayout.h"
#include "ui/QPathUtils.h"
#include "ui/SystemPaths.h"
#include "ui/ViewConstants.h"

namespace tb::ui
{

GamesPreferencePane::GamesPreferencePane(
  AppController& appController, MapDocument* document, QWidget* parent)
  : PreferencePane{parent}
  , m_appController{appController}
  , m_document{document}
{
  createGui();
  updateControls();
  m_gameListBox->setFocus();
}

void GamesPreferencePane::createGui()
{
  m_gameListBox = new GameListBox{m_appController};
  m_gameListBox->selectGame(0);
  m_gameListBox->setMinimumHeight(300);

  m_defaultPage = createEmptyWidget(tr("Select a game."));

  m_stackedWidget = new QStackedWidget{};
  m_stackedWidget->addWidget(m_defaultPage);

  auto* showUserConfigDirButton =
    createBitmapButton("Folder.svg", tr("Open custom game configurations folder"));
  connect(
    showUserConfigDirButton,
    &QAbstractButton::clicked,
    this,
    &GamesPreferencePane::showUserConfigDirClicked);

  auto* buttonLayout = createMiniToolBarLayout(showUserConfigDirButton);

  auto* glbLayout = new QVBoxLayout{};
  glbLayout->addWidget(m_gameListBox);
  glbLayout->addWidget(new BorderLine(BorderLine::Direction::Horizontal));
  glbLayout->addLayout(buttonLayout);

  auto* stwLayout = new QVBoxLayout{};
  stwLayout->setContentsMargins(
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::DialogOuterMargin);
  stwLayout->setSpacing(LayoutConstants::WideVMargin);
  stwLayout->addWidget(m_stackedWidget, 1, Qt::AlignTop);

  auto* layout = new QHBoxLayout{};
  layout->setContentsMargins(QMargins{});
  layout->setSpacing(0);
  layout->addLayout(glbLayout);
  layout->addWidget(new BorderLine(BorderLine::Direction::Vertical));
  layout->addSpacing(LayoutConstants::MediumVMargin);
  layout->addLayout(stwLayout, 1);

  createScrollableContent(layout);
  setMinimumWidth(600);

  connect(
    m_gameListBox, &GameListBox::currentGameChanged, this, [&]() { updateControls(); });
}

void GamesPreferencePane::showUserConfigDirClicked()
{
  const auto path = SystemPaths::userGamesDirectory().lexically_normal();

  fs::Disk::createDirectory(path) | kdl::transform([&](auto) {
    const auto url = QUrl::fromLocalFile(pathAsQPath(path));
    QDesktopServices::openUrl(url);
  }) | kdl::transform_error([&](auto e) {
    if (m_document)
    {
      m_document->logger().error() << e.msg;
    }
    else
    {
      FileLogger::instance().error() << e.msg;
    }
  });
}

bool GamesPreferencePane::canResetToDefaults()
{
  return false;
}

void GamesPreferencePane::doResetToDefaults() {}

void GamesPreferencePane::updateControls()
{
  m_gameListBox->updateGameInfos();

  if (const auto* selectedGameInfo = m_gameListBox->selectedGameInfo())
  {
    if (!m_currentGamePage || &m_currentGamePage->gameInfo() != selectedGameInfo)
    {
      // build a new current page
      delete m_currentGamePage;
      m_currentGamePage =
        new GamePreferencePane{m_appController, m_document, *selectedGameInfo};

      m_stackedWidget->addWidget(m_currentGamePage);
      m_stackedWidget->setCurrentWidget(m_currentGamePage);

      connect(
        m_currentGamePage,
        &GamePreferencePane::requestUpdate,
        this,
        &GamesPreferencePane::updateControls);
    }

    m_currentGamePage->updateControls();
  }
  else
  {
    m_stackedWidget->setCurrentWidget(m_defaultPage);
  }
}

bool GamesPreferencePane::validate()
{
  return true;
}

// GamePreferencePane

GamePreferencePane::GamePreferencePane(
  AppController& appController,
  MapDocument* document,
  const mdl::GameInfo& gameInfo,
  QWidget* parent)
  : QWidget{parent}
  , m_appController{appController}
  , m_document{document}
  , m_gameInfo{gameInfo}
{
  createGui();
}

void GamePreferencePane::createGui()
{
  m_gamePathText = new QLineEdit{};
  m_gamePathText->setPlaceholderText(tr("Click on the button to change..."));
  connect(m_gamePathText, &QLineEdit::editingFinished, this, [this]() {
    updateGamePath(m_gamePathText->text());
  });

  auto* validDirectoryIcon = new QAction{m_gamePathText};
  m_gamePathText->addAction(validDirectoryIcon, QLineEdit::TrailingPosition);
  connect(
    m_gamePathText,
    &QLineEdit::textChanged,
    this,
    [validDirectoryIcon](const QString& text) {
      if (text.isEmpty() || QDir{text}.exists())
      {
        validDirectoryIcon->setToolTip("");
        validDirectoryIcon->setIcon(QIcon{});
      }
      else
      {
        validDirectoryIcon->setToolTip(tr("Directory not found"));
        validDirectoryIcon->setIcon(loadSVGIcon("IssueBrowser.svg"));
      }
    });

  auto* chooseGamePathButton = new QPushButton{tr("...")};
  connect(
    chooseGamePathButton,
    &QPushButton::clicked,
    this,
    &GamePreferencePane::chooseGamePathClicked);

  m_prefabPathText = new QLineEdit{};
  m_prefabPathText->setPlaceholderText(tr("Click on the button to change..."));
  m_prefabPathText->setToolTip(
    tr("Your own prefab folder; when set, it replaces the mod's maps/prefabs folder"));
  connect(m_prefabPathText, &QLineEdit::editingFinished, this, [this]() {
    updatePrefabPath(m_prefabPathText->text());
  });

  m_prefabPathIcon = new QAction{m_prefabPathText};
  m_prefabPathIcon->setObjectName("GamePreferencePane_prefabPathIcon");
  m_prefabPathText->addAction(m_prefabPathIcon, QLineEdit::TrailingPosition);
  connect(m_prefabPathText, &QLineEdit::textChanged, this, [this]() {
    updatePrefabPathIcon();
  });

  auto* choosePrefabPathButton = new QPushButton{tr("...")};
  connect(
    choosePrefabPathButton,
    &QPushButton::clicked,
    this,
    &GamePreferencePane::choosePrefabPathClicked);

  m_hotspotPathText = new QLineEdit{};
  m_hotspotPathText->setPlaceholderText(tr("Click on the button to change..."));
  m_hotspotPathText->setToolTip(
    tr("Your own hotspot folder; when set, it replaces the mod's maps/hotspots folder"));
  connect(m_hotspotPathText, &QLineEdit::editingFinished, this, [this]() {
    updateHotspotPath(m_hotspotPathText->text());
  });

  m_hotspotPathIcon = new QAction{m_hotspotPathText};
  m_hotspotPathIcon->setObjectName("GamePreferencePane_hotspotPathIcon");
  m_hotspotPathText->addAction(m_hotspotPathIcon, QLineEdit::TrailingPosition);
  connect(m_hotspotPathText, &QLineEdit::textChanged, this, [this]() {
    updateHotspotPathIcon();
  });

  auto* chooseHotspotPathButton = new QPushButton{tr("...")};
  connect(
    chooseHotspotPathButton,
    &QPushButton::clicked,
    this,
    &GamePreferencePane::chooseHotspotPathClicked);

  auto* configureEnginesButton = new QPushButton{tr("Configure engines...")};
  connect(
    configureEnginesButton,
    &QPushButton::clicked,
    this,
    &GamePreferencePane::configureEnginesClicked);

  auto* gamePathLayout = new QHBoxLayout{};
  gamePathLayout->setContentsMargins(QMargins{});
  gamePathLayout->setSpacing(LayoutConstants::MediumHMargin);
  gamePathLayout->addWidget(m_gamePathText, 1);
  gamePathLayout->addWidget(chooseGamePathButton);

  auto* prefabPathLayout = new QHBoxLayout{};
  prefabPathLayout->setContentsMargins(QMargins{});
  prefabPathLayout->setSpacing(LayoutConstants::MediumHMargin);
  prefabPathLayout->addWidget(m_prefabPathText, 1);
  prefabPathLayout->addWidget(choosePrefabPathButton);

  auto* hotspotPathLayout = new QHBoxLayout{};
  hotspotPathLayout->setContentsMargins(QMargins{});
  hotspotPathLayout->setSpacing(LayoutConstants::MediumHMargin);
  hotspotPathLayout->addWidget(m_hotspotPathText, 1);
  hotspotPathLayout->addWidget(chooseHotspotPathButton);

  auto* layout = new FormWithSectionsLayout{};
  layout->setContentsMargins(0, LayoutConstants::MediumVMargin, 0, 0);
  layout->setVerticalSpacing(2);
  layout->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

  layout->addSection(QString::fromStdString(m_gameInfo.gameConfig.name));
  layout->addRow(tr("Game Path"), gamePathLayout);
  layout->addRow(tr("Prefab Path"), prefabPathLayout);
  layout->addRow(tr("Hotspot Path"), hotspotPathLayout);
  layout->addRow("", configureEnginesButton);

  layout->addSection(tr("Compilation Tools"));

  auto& prefs = PreferenceManager::instance();
  for (const auto& tool : m_gameInfo.gameConfig.compilationTools)
  {
    const auto toolName = tool.name;
    auto& toolPathPref = tool.pathPreference;

    auto* edit = new QLineEdit{};
    edit->setText(pathAsQString(prefs.getPendingValue(tool.pathPreference)));
    if (tool.description)
    {
      edit->setToolTip(QString::fromStdString(*tool.description));
    }
    connect(edit, &QLineEdit::editingFinished, this, [&prefs, &toolPathPref, edit]() {
      prefs.set(toolPathPref, pathFromQString(edit->text()));
    });

    m_toolPathEditors.emplace_back(&tool, edit);

    auto* browseButton = new QPushButton{"..."};
    connect(
      browseButton,
      &QPushButton::clicked,
      this,
      [this, &prefs, &toolPathPref, toolName, edit]() {
        const auto pathStr = QFileDialog::getOpenFileName(
          this,
          tr("%1 Path").arg(QString::fromStdString(toolName)),
          fileDialogDefaultDirectory(FileDialogDir::CompileTool));
        if (!pathStr.isEmpty())
        {
          edit->setText(pathStr);
          prefs.set(toolPathPref, pathFromQString(edit->text()));
          emit requestUpdate();
        }
      });

    auto* rowLayout = new QHBoxLayout{};
    rowLayout->setContentsMargins(QMargins{});
    rowLayout->setSpacing(LayoutConstants::MediumHMargin);
    rowLayout->addWidget(edit, 1);
    rowLayout->addWidget(browseButton);

    layout->addRow(QString::fromStdString(tool.name), rowLayout);
  }

  setLayout(layout);
}

void GamePreferencePane::chooseGamePathClicked()
{
  const auto pathStr = QFileDialog::getExistingDirectory(
    this, tr("Game Path"), fileDialogDefaultDirectory(FileDialogDir::GamePath));
  if (!pathStr.isEmpty())
  {
    updateGamePath(pathStr);
  }
}

void GamePreferencePane::updateGamePath(const QString& str)
{
  updateFileDialogDefaultDirectoryWithDirectory(FileDialogDir::GamePath, str);

  auto& prefs = PreferenceManager::instance();
  const auto gamePath = pathFromQString(str);
  if (!gamePath.empty() && supportsDoom3ToolAutoDetect(m_gameInfo))
  {
    m_appController.markGameToolsAutoDetected(m_gameInfo.gameConfig.name, gamePath);
  }
  prefs.set(m_gameInfo.gamePathPreference, gamePath);
  autoDetectToolPreferences(m_gameInfo, gamePath, prefs);
  emit requestUpdate();
}

void GamePreferencePane::choosePrefabPathClicked()
{
  const auto currentPath =
    PreferenceManager::instance().getPendingValue(m_gameInfo.prefabPathPreference);
  const auto pathStr = QFileDialog::getExistingDirectory(
    this,
    tr("Prefab Path"),
    currentPath.empty() ? fileDialogDefaultDirectory(FileDialogDir::GamePath)
                        : pathAsQString(currentPath));
  if (!pathStr.isEmpty())
  {
    updatePrefabPath(pathStr);
  }
}

void GamePreferencePane::updatePrefabPath(const QString& str)
{
  auto& prefs = PreferenceManager::instance();
  prefs.set(m_gameInfo.prefabPathPreference, pathFromQString(str));
  emit requestUpdate();
}

void GamePreferencePane::updatePrefabPathIcon()
{
  const auto text = m_prefabPathText->text();
  // the library takes a path that is not absolute for no path at all (R8-lib-4)
  const auto problem =
    text.isEmpty() ? QString{}
    : mdl::PrefabLibrary::normalizeUserRoot(pathFromQString(text)).empty()
      ? tr("Not an absolute path; the Prefab Path counts as unset")
    : !QDir{text}.exists() ? tr("Directory not found")
                           : QString{};

  m_prefabPathIcon->setToolTip(problem);
  m_prefabPathIcon->setIcon(
    problem.isEmpty() ? QIcon{} : loadSVGIcon("IssueBrowser.svg"));
}

void GamePreferencePane::chooseHotspotPathClicked()
{
  const auto currentPath =
    PreferenceManager::instance().getPendingValue(m_gameInfo.hotspotPathPreference);
  const auto pathStr = QFileDialog::getExistingDirectory(
    this,
    tr("Hotspot Path"),
    currentPath.empty() ? fileDialogDefaultDirectory(FileDialogDir::GamePath)
                        : pathAsQString(currentPath));
  if (!pathStr.isEmpty())
  {
    updateHotspotPath(pathStr);
  }
}

void GamePreferencePane::updateHotspotPath(const QString& str)
{
  auto& prefs = PreferenceManager::instance();
  prefs.set(m_gameInfo.hotspotPathPreference, pathFromQString(str));
  emit requestUpdate();
}

void GamePreferencePane::updateHotspotPathIcon()
{
  const auto text = m_hotspotPathText->text();
  const auto problem =
    text.isEmpty() ? QString{}
    : mdl::HotspotLibrary::normalizeUserRoot(pathFromQString(text)).empty()
      ? tr("Not an absolute path; the Hotspot Path counts as unset")
    : !QDir{text}.exists() ? tr("Directory not found")
                           : QString{};

  m_hotspotPathIcon->setToolTip(problem);
  m_hotspotPathIcon->setIcon(
    problem.isEmpty() ? QIcon{} : loadSVGIcon("IssueBrowser.svg"));
}

void GamePreferencePane::configureEnginesClicked()
{
  auto& logger = m_document ? m_document->logger() : FileLogger::instance();
  const auto gamePath =
    PreferenceManager::instance().getPendingValue(m_gameInfo.gamePathPreference);
  if (!gamePath.empty() && supportsDoom3ToolAutoDetect(m_gameInfo))
  {
    autoDetectGameEngineProfiles(
      m_appController.gameManager(), m_gameInfo, gamePath, logger);
  }
  auto dialog = GameEngineDialog{m_appController, m_gameInfo, logger, this};
  dialog.exec();
}

const mdl::GameInfo& GamePreferencePane::gameInfo() const
{
  return m_gameInfo;
}

void GamePreferencePane::updateControls()
{
  auto& prefs = PreferenceManager::instance();

  // Refresh tool paths from preferences
  for (const auto& [tool, toolPathEditor] : m_toolPathEditors)
  {
    const auto toolPathBlocker = QSignalBlocker{toolPathEditor};
    const auto& toolPath = prefs.getPendingValue(tool->pathPreference);
    toolPathEditor->setText(pathAsQString(toolPath));
  }

  // Refresh game path
  const auto gamePathBlocker = QSignalBlocker{m_gamePathText};
  const auto gamePath = prefs.getPendingValue(m_gameInfo.gamePathPreference);
  m_gamePathText->setText(pathAsQString(gamePath));

  // Refresh prefab path
  const auto prefabPathBlocker = QSignalBlocker{m_prefabPathText};
  const auto prefabPath = prefs.getPendingValue(m_gameInfo.prefabPathPreference);
  m_prefabPathText->setText(pathAsQString(prefabPath));
  // R8-ui-5: the signal blocker keeps textChanged from doing it
  updatePrefabPathIcon();

  // Refresh hotspot path
  const auto hotspotPathBlocker = QSignalBlocker{m_hotspotPathText};
  const auto hotspotPath = prefs.getPendingValue(m_gameInfo.hotspotPathPreference);
  m_hotspotPathText->setText(pathAsQString(hotspotPath));
  updateHotspotPathIcon();
}

} // namespace tb::ui
