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

#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QTextEdit>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>
#include <QWidget>

#include "ui/EntityEditorWindow.h"

#include "mdl/EntityBlueprint.h"
#include "ui/AppController.h"
#include "ui/CodeEditor.h"
#include "ui/CollapsibleBlade.h"
#include "ui/EntityCollectionPane.h"
#include "ui/EntityEditorController.h"
#include "ui/EntityEditorDialogs.h"
#include "ui/EntityEditorRegistry.h"
#include "ui/EntityGroupPane.h"
#include "ui/EntityPreviewWidget.h"
#include "ui/EntityScriptWorkspace.h"
#include "ui/EntityValueEditor.h"
#include "ui/MapDocument.h"
#include "ui/QPathUtils.h"
#include "ui/Splitter.h"
#include "ui/ViewConstants.h"
#include "ui/WidgetState.h"

#include <algorithm>

namespace tb::ui
{

EntityEditorWindow::EntityEditorWindow(
  AppController& appController, MapDocument& document, QWidget* parent)
  : QMainWindow{parent}
  , m_appController{appController}
  , m_document{document}
  , m_controller{new EntityEditorController{appController, document, this}}
{
  setObjectName("EntityEditorWindow");
  setAttribute(Qt::WA_DeleteOnClose, true);
  resize(1280, 820);

  createMenusAndToolbar();
  createCentralLayout();
  bindSignals();

  // Sync cached/in-flight asset index state immediately after bindSignals() (P1-10)
  m_valueEditor->setAssetIndexing(m_controller->isAssetIndexing());
  if (auto idx = m_controller->assetIndex())
  {
    m_valueEditor->setAssetIndex(std::move(idx));
  }

  EntityEditorRegistry::instance().registerWindow(this);

  refreshTargetRootCombo();
  m_valueEditor->setCapabilityCatalog(&m_controller->catalog());
  syncCollections();
  syncCurrentCollection();
  syncBlueprint();
  syncGeneratedCode();
  m_previewWidget->setPreviewState(m_controller->previewState());
  updateWindowTitleAndActions();
  updateStatusBar();
}

EntityEditorWindow::~EntityEditorWindow()
{
  EntityEditorRegistry::instance().unregisterWindow(this);
  if (m_valueEditor)
  {
    m_valueEditor->setCapabilityCatalog(nullptr);
  }
  if (m_groupPane)
  {
    m_groupPane->setCollection(nullptr);
  }
  if (m_controller)
  {
    disconnect(m_controller, nullptr, this, nullptr);
  }

  // Delete UI widgets BEFORE m_controller so FocusOut / editingFinished signals on child
  // inputs cannot fire into a destroyed controller (P1-2).
  delete takeCentralWidget();
  m_collectionPane = nullptr;
  m_groupPane = nullptr;
  m_valueEditor = nullptr;
  m_previewWidget = nullptr;
  m_scriptWorkspace = nullptr;
  m_rootSplitter = nullptr;
  m_workSplitter = nullptr;
  m_topSplitter = nullptr;

  delete m_controller;
  m_controller = nullptr;
}

MapDocument& EntityEditorWindow::document() const
{
  return m_document;
}

bool EntityEditorWindow::isClosing() const
{
  return m_isClosing;
}

EntityEditorController* EntityEditorWindow::controller() const
{
  return m_controller;
}

EntityCollectionPane* EntityEditorWindow::collectionPane() const
{
  return m_collectionPane;
}

EntityGroupPane* EntityEditorWindow::groupPane() const
{
  return m_groupPane;
}

EntityValueEditor* EntityEditorWindow::valueEditor() const
{
  return m_valueEditor;
}

CollapsibleBladePane* EntityEditorWindow::previewBladePane() const
{
  return m_previewBladePane;
}

EntityPreviewWidget* EntityEditorWindow::previewWidget() const
{
  return m_previewWidget;
}

EntityScriptWorkspace* EntityEditorWindow::scriptWorkspace() const
{
  return m_scriptWorkspace;
}

void EntityEditorWindow::showEvent(QShowEvent* event)
{
  QMainWindow::showEvent(event);
  if (!m_stateRestored)
  {
    m_stateRestored = true;

    QSettings settings;
    const auto savedColW =
      settings.value("EntityEditorWindow/SavedCollectionWidth", m_savedCollectionWidth).toInt();
    const auto savedGrpW =
      settings.value("EntityEditorWindow/SavedGroupWidth", m_savedGroupWidth).toInt();
    if (savedColW >= EntityCollectionPane::ExpandedMinWidth)
    {
      m_savedCollectionWidth = savedColW;
    }
    if (savedGrpW >= EntityGroupPane::ExpandedMinWidth)
    {
      m_savedGroupWidth = savedGrpW;
    }
    const bool colCollapsed =
      settings.value("EntityEditorWindow/CollectionCollapsed", false).toBool();
    const bool grpCollapsed =
      settings.value("EntityEditorWindow/GroupCollapsed", false).toBool();

    // Restore collapsed state before restoring splitter state without clobbering saved widths
    {
      const auto b1 = QSignalBlocker{m_collectionPane};
      const auto b2 = QSignalBlocker{m_groupPane};
      m_collectionPane->setCollapsed(colCollapsed);
      m_groupPane->setCollapsed(grpCollapsed);
    }

    restoreWidgetGeometry(this);
    restoreWidgetState(m_rootSplitter);
    restoreWidgetState(m_workSplitter);
    restoreWidgetState(m_topSplitter);
    if (m_previewBladePane)
    {
      m_previewBladePane->restoreCollapsedState();
    }

    if (m_rootSplitter && (colCollapsed || grpCollapsed))
    {
      auto sizes = m_rootSplitter->sizes();
      if (sizes.size() >= 3)
      {
        if (colCollapsed)
        {
          const int bladeW = m_collectionPane->collapsedWidth();
          sizes[2] += std::max(0, sizes[0] - bladeW);
          sizes[0] = bladeW;
        }
        if (grpCollapsed)
        {
          const int bladeW = m_groupPane->collapsedWidth();
          sizes[2] += std::max(0, sizes[1] - bladeW);
          sizes[1] = bladeW;
        }
        m_rootSplitter->setSizes(sizes);
      }
    }
  }
}

void EntityEditorWindow::closeEvent(QCloseEvent* event)
{
  commitPendingEdits();
  if (!confirmDiscardIfModified())
  {
    event->ignore();
    return;
  }
  if (m_valueEditor)
  {
    m_valueEditor->closePopups();
  }
  m_isClosing = true;
  if (m_controller)
  {
    m_controller->prepareForClose();
  }

  if (m_stateRestored)
  {
    saveWidgetGeometry(this);
    saveWidgetState(m_rootSplitter);
    saveWidgetState(m_workSplitter);
    if (!m_previewBladePane || !m_previewBladePane->isCollapsed())
    {
      saveWidgetState(m_topSplitter);
    }
    if (m_previewBladePane)
    {
      m_previewBladePane->saveCollapsedState();
    }

    if (m_rootSplitter)
    {
      const auto sizes = m_rootSplitter->sizes();
      if (sizes.size() >= 2)
      {
        if (
          !m_collectionPane->isCollapsed()
          && sizes[0] >= EntityCollectionPane::ExpandedMinWidth)
        {
          m_savedCollectionWidth = sizes[0];
        }
        if (
          !m_groupPane->isCollapsed() && sizes[1] >= EntityGroupPane::ExpandedMinWidth)
        {
          m_savedGroupWidth = sizes[1];
        }
      }
    }
    QSettings settings;
    settings.setValue("EntityEditorWindow/CollectionCollapsed", m_collectionPane->isCollapsed());
    settings.setValue("EntityEditorWindow/GroupCollapsed", m_groupPane->isCollapsed());
    settings.setValue("EntityEditorWindow/SavedCollectionWidth", m_savedCollectionWidth);
    settings.setValue("EntityEditorWindow/SavedGroupWidth", m_savedGroupWidth);
  }

  QMainWindow::closeEvent(event);
}

void EntityEditorWindow::createMenusAndToolbar()
{
  auto* fileMenu = menuBar()->addMenu(tr("&File"));
  auto* newCollectionAction = fileMenu->addAction(tr("New Collection..."));
  auto* newEntityAction = fileMenu->addAction(tr("New Entity..."));
  auto* cloneEntityAction = fileMenu->addAction(tr("Clone from Existing..."));
  fileMenu->addSeparator();

  m_saveAction = fileMenu->addAction(tr("&Save"));
  m_saveAction->setShortcut(QKeySequence::Save);

  m_revertAction = fileMenu->addAction(tr("Revert"));
  fileMenu->addSeparator();

  auto* closeAction = fileMenu->addAction(tr("&Close"));
  closeAction->setShortcut(QKeySequence::Close);

  auto* editMenu = menuBar()->addMenu(tr("&Edit"));
  m_undoAction = editMenu->addAction(tr("&Undo"));
  m_undoAction->setShortcut(QKeySequence::Undo);
  m_redoAction = editMenu->addAction(tr("&Redo"));
  m_redoAction->setShortcut(QKeySequence::Redo);

  auto* viewMenu = menuBar()->addMenu(tr("&View"));
  auto* resetCameraAction = viewMenu->addAction(tr("Reset Preview Camera"));
  m_refreshAssetsAction = viewMenu->addAction(tr("Refresh Assets"));

  m_setActiveAction = new QAction{tr("Set Active for Map"), this};

  auto* toolBar = addToolBar(tr("Entity Editor"));
  toolBar->setObjectName("EntityEditorWindow_ToolBar");
  toolBar->setMovable(false);
  toolBar->setFloatable(false);

  m_targetRootCombo = new QComboBox{toolBar};
  m_targetRootCombo->setObjectName("EntityEditorWindow_TargetRootCombo");
  m_targetRootCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  m_targetRootCombo->setMinimumContentsLength(14);
  m_targetRootCombo->setToolTip(tr("Target mod/user folder for saving custom entities"));

  toolBar->addWidget(new QLabel{tr(" Target root: "), toolBar});
  toolBar->addWidget(m_targetRootCombo);
  toolBar->addSeparator();
  toolBar->addAction(m_saveAction);
  toolBar->addAction(m_revertAction);
  toolBar->addAction(m_setActiveAction);
  toolBar->addAction(m_refreshAssetsAction);

  m_statusInfoLabel = new QLabel{this};
  statusBar()->addPermanentWidget(m_statusInfoLabel, 1);

  connect(newCollectionAction, &QAction::triggered, this, &EntityEditorWindow::onNewCollection);
  connect(newEntityAction, &QAction::triggered, this, &EntityEditorWindow::onNewEntity);
  connect(cloneEntityAction, &QAction::triggered, this, &EntityEditorWindow::onCloneEntity);
  connect(m_saveAction, &QAction::triggered, this, &EntityEditorWindow::onSave);
  connect(m_revertAction, &QAction::triggered, this, [this]() {
    commitPendingEdits();
    m_controller->revertCurrentEntity();
  });
  connect(closeAction, &QAction::triggered, this, &QWidget::close);
  connect(m_undoAction, &QAction::triggered, this, [this]() {
    if (auto* focus = QApplication::focusWidget())
    {
      if (auto* le = qobject_cast<QLineEdit*>(focus);
          le && !le->isReadOnly() && le->isUndoAvailable())
      {
        le->undo();
        return;
      }
      if (auto* pte = qobject_cast<QPlainTextEdit*>(focus);
          pte && !pte->isReadOnly() && pte->document()->isUndoAvailable())
      {
        pte->undo();
        return;
      }
      if (auto* te = qobject_cast<QTextEdit*>(focus);
          te && !te->isReadOnly() && te->document()->isUndoAvailable())
      {
        te->undo();
        return;
      }
      if (auto* sb = qobject_cast<QAbstractSpinBox*>(focus); sb && !sb->isReadOnly())
      {
        if (auto* le = sb->findChild<QLineEdit*>(); le && le->isUndoAvailable())
        {
          le->undo();
          return;
        }
      }
    }
    m_controller->undo();
  });
  connect(m_redoAction, &QAction::triggered, this, [this]() {
    if (auto* focus = QApplication::focusWidget())
    {
      if (auto* le = qobject_cast<QLineEdit*>(focus);
          le && !le->isReadOnly() && le->isRedoAvailable())
      {
        le->redo();
        return;
      }
      if (auto* pte = qobject_cast<QPlainTextEdit*>(focus);
          pte && !pte->isReadOnly() && pte->document()->isRedoAvailable())
      {
        pte->redo();
        return;
      }
      if (auto* te = qobject_cast<QTextEdit*>(focus);
          te && !te->isReadOnly() && te->document()->isRedoAvailable())
      {
        te->redo();
        return;
      }
      if (auto* sb = qobject_cast<QAbstractSpinBox*>(focus); sb && !sb->isReadOnly())
      {
        if (auto* le = sb->findChild<QLineEdit*>(); le && le->isRedoAvailable())
        {
          le->redo();
          return;
        }
      }
    }
    m_controller->redo();
  });
  connect(resetCameraAction, &QAction::triggered, this, [this]() {
    if (m_previewWidget)
    {
      m_previewWidget->resetCamera();
    }
  });
  connect(m_refreshAssetsAction, &QAction::triggered, this, [this]() {
    m_controller->refreshAssets(true);
  });
  connect(m_setActiveAction, &QAction::triggered, this, &EntityEditorWindow::onSetActiveForMap);
  connect(
    m_targetRootCombo,
    QOverload<int>::of(&QComboBox::activated),
    this,
    [this](const int index) {
      const auto pathStr = m_targetRootCombo->itemData(index).toString();
      if (pathStr.isEmpty())
      {
        return;
      }
      const auto targetDir = pathFromQString(pathStr);
      if (targetDir == m_controller->paths().modDir)
      {
        return;
      }
      if (!confirmDiscardIfModified())
      {
        refreshTargetRootCombo();
        return;
      }
      m_controller->setTargetModDir(targetDir);
      refreshTargetRootCombo();
    });
}

void EntityEditorWindow::createCentralLayout()
{
  m_collectionPane = new EntityCollectionPane{this};
  m_groupPane = new EntityGroupPane{this};
  m_valueEditor = new EntityValueEditor{this};

  // Upper-right preview panel wrapped in a right-edge collapsible vertical UI blade
  auto* previewContent = new QWidget{this};
  previewContent->setObjectName("EntityPreviewPanel_Content");
  previewContent->setMinimumSize(160, 160);

  m_previewWidget = new EntityPreviewWidget{m_appController, m_document, previewContent};
  m_previewWidget->setObjectName("EntityEditorWindow_PreviewWidget");

  auto* resetCamButton = new QPushButton{tr("Reset Camera"), previewContent};
  resetCamButton->setObjectName("EntityPreviewPanel_ResetCameraButton");
  resetCamButton->setMinimumWidth(0);
  connect(
    resetCamButton, &QPushButton::clicked, m_previewWidget, &EntityPreviewWidget::resetCamera);

  auto* previewActionBar = new QHBoxLayout{};
  previewActionBar->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    0,
    LayoutConstants::NarrowHMargin,
    0);
  previewActionBar->addStretch(1);
  previewActionBar->addWidget(resetCamButton);

  auto* previewLayout = new QVBoxLayout{previewContent};
  previewLayout->setContentsMargins(0, 0, 0, 0);
  previewLayout->setSpacing(LayoutConstants::NarrowVMargin);
  previewLayout->addLayout(previewActionBar);
  previewLayout->addWidget(m_previewWidget, 1);

  m_previewBladePane = new CollapsibleBladePane{
    tr("3D Preview"), previewContent, BladeEdge::Right, 160, this};
  m_previewBladePane->setObjectName("EntityPreviewPanel");

  m_topSplitter = new Splitter{Qt::Horizontal, this};
  m_topSplitter->setObjectName("EntityEditorTopSplitter");
  m_topSplitter->addWidget(m_valueEditor);
  m_topSplitter->addWidget(m_previewBladePane);
  m_topSplitter->setCollapsible(0, false);
  m_topSplitter->setCollapsible(1, false);
  m_topSplitter->setStretchFactor(0, 3);
  m_topSplitter->setStretchFactor(1, 2);
  m_topSplitter->setSizes({520, 300});
  m_previewBladePane->attachToSplitter(
    m_topSplitter, 1, 0, 300, QStringLiteral("EntityEditorWindow/PreviewCollapsed"));

  m_scriptWorkspace = new EntityScriptWorkspace{this};

  m_workSplitter = new Splitter{Qt::Vertical, this};
  m_workSplitter->setObjectName("EntityEditorWorkSplitter");
  m_workSplitter->addWidget(m_topSplitter);
  m_workSplitter->addWidget(m_scriptWorkspace);
  m_workSplitter->setCollapsible(0, false);
  m_workSplitter->setCollapsible(1, false);
  m_workSplitter->setStretchFactor(0, 3);
  m_workSplitter->setStretchFactor(1, 2);
  m_workSplitter->setSizes({480, 260});

  m_rootSplitter = new Splitter{Qt::Horizontal, this};
  m_rootSplitter->setObjectName("EntityEditorRootSplitter");
  m_rootSplitter->addWidget(m_collectionPane);
  m_rootSplitter->addWidget(m_groupPane);
  m_rootSplitter->addWidget(m_workSplitter);
  m_rootSplitter->setCollapsible(0, false);
  m_rootSplitter->setCollapsible(1, false);
  m_rootSplitter->setCollapsible(2, false);
  m_rootSplitter->setStretchFactor(0, 0);
  m_rootSplitter->setStretchFactor(1, 0);
  m_rootSplitter->setStretchFactor(2, 1);
  m_rootSplitter->setSizes({210, 250, 820});

  setCentralWidget(m_rootSplitter);
}

void EntityEditorWindow::bindSignals()
{
  // Pane 1 -> Controller (queued so modal discard prompts don't re-enter item-view click)
  connect(
    m_collectionPane,
    &EntityCollectionPane::collectionSelected,
    this,
    [this](const QString& pathStr) {
      const auto path = pathFromQString(pathStr);
      if (path == m_controller->currentCollectionPath())
      {
        return;
      }
      if (!confirmDiscardIfModified())
      {
        syncCollections();
        return;
      }
      m_controller->selectCollection(path);
    },
    Qt::QueuedConnection);
  connect(
    m_collectionPane,
    &EntityCollectionPane::newCollectionRequested,
    this,
    &EntityEditorWindow::onNewCollection);
  connect(
    m_collectionPane,
    &EntityCollectionPane::duplicateAsForkRequested,
    this,
    &EntityEditorWindow::onDuplicateAsFork);
  connect(
    m_collectionPane,
    &EntityCollectionPane::setActiveForMapRequested,
    this,
    &EntityEditorWindow::onSetActiveForMap);
  connect(
    m_collectionPane,
    &EntityCollectionPane::collapsedChanged,
    this,
    [this](const bool collapsed) { applyPaneCollapsed(0, collapsed); });

  // Pane 2 -> Controller (queued so modal discard prompts don't re-enter tree click)
  connect(
    m_groupPane,
    &EntityGroupPane::entitySelected,
    this,
    [this](const QString& className) {
      if (className.toStdString() == m_controller->blueprint().name)
      {
        return;
      }
      if (!confirmDiscardIfModified())
      {
        m_groupPane->selectClass(QString::fromStdString(m_controller->blueprint().name));
        return;
      }
      m_controller->selectEntity(className.toStdString());
    },
    Qt::QueuedConnection);
  connect(
    m_groupPane,
    &EntityGroupPane::newEntityRequested,
    this,
    &EntityEditorWindow::onNewEntity);
  connect(
    m_groupPane,
    &EntityGroupPane::cloneEntityRequested,
    this,
    &EntityEditorWindow::onCloneEntity);
  connect(
    m_groupPane,
    &EntityGroupPane::collapsedChanged,
    this,
    [this](const bool collapsed) { applyPaneCollapsed(1, collapsed); });

  // Pane 3 Top -> Controller
  connect(
    m_valueEditor,
    &EntityValueEditor::blueprintEdited,
    this,
    [this](const mdl::EntityBlueprint& next) { m_controller->applyBlueprintEdit(next); });
  connect(
    m_valueEditor,
    &EntityValueEditor::capabilityToggled,
    this,
    [this](const QString& capId, const bool enabled) {
      m_controller->setCapabilityEnabled(capId.toStdString(), enabled);
    });

  // Pane 3 Bottom -> Controller
  connect(
    m_scriptWorkspace,
    &EntityScriptWorkspace::customScriptEdited,
    this,
    [this](const QString& text) { m_controller->setCustomScriptText(text.toStdString()); });
  connect(
    m_scriptWorkspace,
    &EntityScriptWorkspace::enableCustomScriptRequested,
    this,
    [this]() { m_controller->enableCustomScript(); });
  connect(
    m_scriptWorkspace,
    &EntityScriptWorkspace::regenerateFromFieldsRequested,
    this,
    [this]() { m_controller->regenerateScriptFromFields(); });

  // Controller -> Views
  connect(
    m_controller,
    &EntityEditorController::collectionsChanged,
    this,
    &EntityEditorWindow::syncCollections);
  connect(
    m_controller,
    &EntityEditorController::currentCollectionChanged,
    this,
    &EntityEditorWindow::syncCurrentCollection);
  connect(
    m_controller,
    &EntityEditorController::blueprintChanged,
    this,
    &EntityEditorWindow::syncBlueprint);
  connect(
    m_controller,
    &EntityEditorController::generatedCodeChanged,
    this,
    &EntityEditorWindow::syncGeneratedCode);
  connect(
    m_controller,
    &EntityEditorController::previewStateChanged,
    this,
    [this]() { m_previewWidget->setPreviewState(m_controller->previewState()); });
  connect(
    m_controller,
    &EntityEditorController::assetIndexStateChanged,
    this,
    [this](const bool indexing) {
      m_valueEditor->setAssetIndexing(indexing);
      if (!indexing)
      {
        m_valueEditor->setAssetIndex(m_controller->assetIndex());
      }
      updateStatusBar();
    });
  connect(
    m_controller,
    &EntityEditorController::statusMessage,
    this,
    [this](const QString& msg) { statusBar()->showMessage(msg, 5000); });
}

void EntityEditorWindow::refreshTargetRootCombo()
{
  const auto blocker = QSignalBlocker{m_targetRootCombo};
  m_targetRootCombo->clear();
  for (const auto& [label, path] : m_controller->availableTargetRoots())
  {
    m_targetRootCombo->addItem(label, pathAsGenericQString(path));
  }
}

void EntityEditorWindow::syncCollections()
{
  refreshTargetRootCombo();
  m_collectionPane->setCollections(
    m_controller->collectionPaneEntries(), m_controller->currentCollectionPath());
  updateStatusBar();
}

void EntityEditorWindow::syncCurrentCollection()
{
  m_groupPane->setCollection(
    m_controller->currentCollection(),
    QString::fromStdString(m_controller->blueprint().name));
  updateStatusBar();
}

void EntityEditorWindow::syncBlueprint()
{
  if (!m_controller->lastEditWasCustomScriptOnly())
  {
    m_valueEditor->setBlueprint(
      m_controller->blueprint(), m_controller->inheritedProperties());
    m_groupPane->selectClass(QString::fromStdString(m_controller->blueprint().name));
  }
  updateWindowTitleAndActions();
}

void EntityEditorWindow::syncGeneratedCode()
{
  m_scriptWorkspace->setGeneratedCode(
    m_controller->generatedCode(), m_controller->blueprint().script.mode);
  updateStatusBar();
}

void EntityEditorWindow::updateWindowTitleAndActions()
{
  const auto& doc = m_controller->editorDocument();
  const auto name = doc.blueprint().name.empty()
                      ? tr("(untitled)")
                      : QString::fromStdString(doc.blueprint().name);
  const auto star = doc.modified() ? QStringLiteral("*") : QString{};
  setWindowTitle(tr("Entity Editor — %1%2").arg(name, star));

  m_undoAction->setEnabled(doc.canUndo());
  m_redoAction->setEnabled(doc.canRedo());
  m_saveAction->setEnabled(!doc.blueprint().name.empty());
  m_revertAction->setEnabled(doc.modified() && !doc.isNew());
  m_setActiveAction->setEnabled(!m_controller->currentCollectionPath().empty());
}

void EntityEditorWindow::updateStatusBar()
{
  const auto colPath = m_controller->currentCollectionPath().empty()
                         ? tr("No collection")
                         : pathAsQString(m_controller->currentCollectionPath());
  const auto problemCount = m_controller->generatedCode().problems.size();
  const auto assetState =
    m_controller->isAssetIndexing() ? tr("Indexing assets...") : tr("Assets ready");

  m_statusInfoLabel->setText(
    QStringLiteral("%1  |  Problems: %2  |  %3")
      .arg(colPath)
      .arg(problemCount)
      .arg(assetState));
}

void EntityEditorWindow::commitPendingEdits()
{
  if (m_valueEditor)
  {
    m_valueEditor->commitPendingEdits();
  }
  if (m_scriptWorkspace && m_controller)
  {
    if (
      auto* timer = m_scriptWorkspace->findChild<QTimer*>(
        QStringLiteral("EntityScriptWorkspace_DebounceTimer"));
      timer && timer->isActive())
    {
      timer->stop();
      m_controller->setCustomScriptText(
        m_scriptWorkspace->scriptEditor()->toPlainText().toStdString());
    }
  }
}

bool EntityEditorWindow::confirmDiscardIfModified()
{
  commitPendingEdits();
  if (!m_controller->editorDocument().modified())
  {
    return true;
  }
  const auto answer = QMessageBox::question(
    this,
    tr("Unsaved Entity Changes"),
    tr("Discard unsaved changes to '%1'?")
      .arg(QString::fromStdString(m_controller->blueprint().name)),
    QMessageBox::Discard | QMessageBox::Cancel,
    QMessageBox::Cancel);
  return answer == QMessageBox::Discard;
}

void EntityEditorWindow::onNewCollection()
{
  if (!confirmDiscardIfModified())
  {
    return;
  }
  auto dlg = NewCollectionDialog{
    m_controller->discoveredCollections(),
    m_controller->currentCollectionPath(),
    mdl::NewCollectionMode::Overlay,
    this};
  if (dlg.exec() != QDialog::Accepted)
  {
    return;
  }
  const auto res = dlg.result();
  const auto created =
    m_controller->createNewCollection(res.fileName, res.mode, res.sourceCollectionPath);
  if (created.is_error())
  {
    QMessageBox::warning(
      this,
      tr("New Collection"),
      QString::fromStdString(std::get<Error>(created.error()).msg));
    return;
  }
  m_controller->selectCollection(created.value());
}

void EntityEditorWindow::onDuplicateAsFork()
{
  if (!confirmDiscardIfModified())
  {
    return;
  }
  auto dlg = NewCollectionDialog{
    m_controller->discoveredCollections(),
    m_controller->currentCollectionPath(),
    mdl::NewCollectionMode::StandaloneFork,
    this};
  if (dlg.exec() != QDialog::Accepted)
  {
    return;
  }
  const auto res = dlg.result();
  const auto created =
    m_controller->createNewCollection(res.fileName, res.mode, res.sourceCollectionPath);
  if (created.is_error())
  {
    QMessageBox::warning(
      this,
      tr("Duplicate as Fork"),
      QString::fromStdString(std::get<Error>(created.error()).msg));
    return;
  }
  m_controller->selectCollection(created.value());
}

void EntityEditorWindow::onNewEntity()
{
  if (!confirmDiscardIfModified())
  {
    return;
  }
  auto dlg = NewEntityDialog{m_controller->availableClassNames(), this};
  if (dlg.exec() != QDialog::Accepted)
  {
    return;
  }
  const auto res = dlg.result();
  m_controller->createNewEntity(res.name, res.kind, res.baseClass);
}

void EntityEditorWindow::onCloneEntity()
{
  const auto sourceName = m_groupPane->selectedClassName().toStdString();
  if (sourceName.empty() || !confirmDiscardIfModified())
  {
    return;
  }
  auto dlg = CloneEntityDialog{
    sourceName, m_controller->discoveredCollections(), this};
  if (dlg.exec() != QDialog::Accepted)
  {
    return;
  }
  const auto res = dlg.result();
  m_controller->cloneEntity(
    sourceName, res.newName, res.targetCollectionPath, res.copyDefFields);
}

void EntityEditorWindow::onSave()
{
  commitPendingEdits();
  if (const auto nameErr = mdl::validateEntityName(m_controller->blueprint().name))
  {
    QMessageBox::warning(
      this, tr("Save Entity"), QString::fromStdString(*nameErr));
    return;
  }

  auto targetPath = m_controller->currentCollectionPath();
  auto targetOrigin = m_controller->currentCollectionOrigin();

  if (targetPath.empty() || m_controller->isCurrentCollectionReadOnly())
  {
    auto dlg = SaveToUserCollectionDialog{
      targetPath, m_controller->discoveredCollections(), this};
    if (dlg.exec() != QDialog::Accepted)
    {
      return;
    }
    const auto res = dlg.result();
    if (res.createNew)
    {
      const auto created = m_controller->createNewCollection(
        res.newCollectionFileName, res.newCollectionMode, targetPath);
      if (created.is_error())
      {
        QMessageBox::warning(
          this,
          tr("Save Entity"),
          QString::fromStdString(std::get<Error>(created.error()).msg));
        return;
      }
      targetPath = created.value();
      targetOrigin = mdl::CollectionOrigin::User;
    }
    else
    {
      targetPath = res.existingCollectionPath;
      targetOrigin = mdl::CollectionOrigin::User;
    }
  }

  const auto saved = m_controller->saveEntityTo(targetPath, targetOrigin);
  if (saved.is_error())
  {
    QMessageBox::warning(
      this, tr("Save Entity"), QString::fromStdString(std::get<Error>(saved.error()).msg));
  }
}

void EntityEditorWindow::onSetActiveForMap()
{
  if (m_controller->currentCollectionPath().empty())
  {
    return;
  }
  m_controller->setActiveCollectionForMap(
    m_controller->currentCollectionPath(), m_controller->currentCollectionOrigin());
}

void EntityEditorWindow::applyPaneCollapsed(const int paneIndex, const bool collapsed)
{
  if (!m_rootSplitter || (paneIndex != 0 && paneIndex != 1))
  {
    return;
  }
  auto sizes = m_rootSplitter->sizes();
  if (sizes.size() < 3)
  {
    return;
  }

  const int bladeW =
    paneIndex == 0 ? m_collectionPane->collapsedWidth() : m_groupPane->collapsedWidth();
  const int minExpandedW = paneIndex == 0 ? EntityCollectionPane::ExpandedMinWidth
                                          : EntityGroupPane::ExpandedMinWidth;
  int& savedW = paneIndex == 0 ? m_savedCollectionWidth : m_savedGroupWidth;

  if (collapsed)
  {
    if (sizes[paneIndex] >= minExpandedW)
    {
      savedW = sizes[paneIndex];
    }
    const int delta = std::max(0, sizes[paneIndex] - bladeW);
    sizes[paneIndex] = bladeW;
    sizes[2] += delta;
  }
  else
  {
    const int targetW = std::max(savedW, minExpandedW);
    const int needed = std::max(0, targetW - sizes[paneIndex]);
    const int available = std::max(0, sizes[2] - 240);
    const int take = std::min(needed, available);
    sizes[paneIndex] += take;
    sizes[2] -= take;
  }
  m_rootSplitter->setSizes(sizes);
}

} // namespace tb::ui
