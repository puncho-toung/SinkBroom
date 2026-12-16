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

#include "ui/TextureDocWindow.h"

#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QGuiApplication>
#include <QKeySequence>
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QMessageBox>
#include <QMoveEvent>
#include <QPlainTextEdit>
#include <QScreen>
#include <QSettings>
#include <QShowEvent>
#include <QStyle>
#include <QTabWidget>
#include <QTimer>
#include <QUndoStack>

#include "gl/Material.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "mdl/GameConfig.h"
#include "mdl/GameFileSystem.h"
#include "mdl/GameInfo.h"
#include "mdl/HotspotAtlasBaker.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/Map.h"
#include "ui/AppController.h"
#include "ui/HotspotEditorRegistry.h"
#include "ui/HotspotLibraryController.h"
#include "ui/HotspotSheetCanvas.h"
#include "ui/HotspotSheetEditorWidget.h"
#include "ui/MapDocument.h"
#include "ui/MaterialAssemblerPreviewWindow.h"
#include "ui/MaterialAssemblerWidget.h"
#include "ui/WidgetState.h"

#include <cmath>
#include <fstream>
#include <sstream>

namespace tb::ui
{
namespace
{
constexpr const char* PreviewDockedSettingsKey = "MaterialAssembler/PreviewDocked";

struct WindowFrameMargins
{
  int left = 8;
  int top = 36;
  int right = 8;
  int bottom = 8;
};

WindowFrameMargins estimateFrameMargins(const QWidget* win)
{
  auto margins = WindowFrameMargins{};
  if (win)
  {
    if (const auto* st = win->style())
    {
      const int titleH = st->pixelMetric(QStyle::PM_TitleBarHeight, nullptr, win);
      if (titleH > 0)
      {
        margins.top = std::max(36, titleH + 10);
      }
    }
    const QRect fg = win->frameGeometry();
    const QRect cg = win->geometry();
    if (fg.isValid() && cg.isValid() && fg != cg)
    {
      margins.left = std::max(margins.left, cg.left() - fg.left());
      margins.top = std::max(margins.top, cg.top() - fg.top());
      margins.right = std::max(margins.right, fg.right() - cg.right());
      margins.bottom = std::max(margins.bottom, fg.bottom() - cg.bottom());
    }
  }
  return margins;
}

QRect usableClientRectForScreen(const QScreen* scr, const WindowFrameMargins& m)
{
  const QRect avail = scr ? scr->availableGeometry() : QRect{0, 0, 1920, 1080};
  return avail.adjusted(m.left, m.top, -m.right, -m.bottom);
}
} // namespace

TextureDocWindow::TextureDocWindow(
  AppController& appController,
  MapDocument& document,
  HotspotLibraryController* libraryController,
  QWidget* parent)
  : QMainWindow{parent}
  , m_appController{appController}
  , m_document{document}
  , m_libraryController{libraryController}
{
  setObjectName("TextureDocWindow");
  setAttribute(Qt::WA_DeleteOnClose);
  resize(1040, 740);

  m_tabs = new QTabWidget{this};
  m_hotspotEditor =
    new HotspotSheetEditorWidget{m_appController, m_document, m_libraryController, this};
  m_materialAssembler = new MaterialAssemblerWidget{m_appController, m_document, this};
  m_tabs->addTab(m_hotspotEditor, tr("Hotspot Sheet"));
  m_tabs->addTab(m_materialAssembler, tr("Material Assembler"));
  setCentralWidget(m_tabs);

  // Create independent companion preview window (parentless so Windows does not trap Z-order)
  m_assemblerPreviewWindow = new MaterialAssemblerPreviewWindow{};
  m_materialAssembler->setPreviewDockHost(m_assemblerPreviewWindow);

  HotspotEditorRegistry::instance().registerTextureDocWindow(this);

  createMenus();

  connect(m_tabs, &QTabWidget::currentChanged, this, [this](int) {
    updateWindowTitle();
    updateUndoRedoActions();
    updateTabActionStates();
    syncPreviewWindowVisibility();
  });
  connect(
    m_hotspotEditor,
    &HotspotSheetEditorWidget::dirtyStateChanged,
    this,
    [this](bool) { updateWindowTitle(); });
  connect(
    m_hotspotEditor,
    &HotspotSheetEditorWidget::sheetTitleChanged,
    this,
    [this](const QString&) { updateWindowTitle(); });
  connect(
    m_materialAssembler,
    &MaterialAssemblerWidget::dirtyStateChanged,
    this,
    [this](bool) { updateWindowTitle(); });
  connect(
    m_materialAssembler,
    &MaterialAssemblerWidget::materialTitleChanged,
    this,
    [this](const QString&) { updateWindowTitle(); });
  connect(
    m_materialAssembler,
    &MaterialAssemblerWidget::previewDockedChanged,
    this,
    [this](const bool docked) {
      if (m_dockPreviewAction)
      {
        const bool prev = m_dockPreviewAction->blockSignals(true);
        m_dockPreviewAction->setChecked(docked);
        m_dockPreviewAction->blockSignals(prev);
      }
      QSettings{}.setValue(PreviewDockedSettingsKey, docked);
      syncPreviewWindowVisibility();
    });
  connect(
    m_materialAssembler,
    &MaterialAssemblerWidget::fullScreenPreviewRequested,
    this,
    [this]() {
      if (
        !m_materialAssembler->isPreviewDocked() && m_assemblerPreviewWindow
        && m_assemblerPreviewWindow->isVisible())
      {
        m_assemblerPreviewWindow->toggleFullScreenMode();
      }
      else
      {
        if (isFullScreen())
        {
          showNormal();
        }
        else
        {
          showFullScreen();
        }
      }
    });
  connect(
    m_materialAssembler,
    &MaterialAssemblerWidget::createHotspotSheetRequested,
    this,
    [this](const std::string& registeredMaterialName, const double defaultDensity) {
      if (!confirmCloseHotspotEditor())
      {
        return;
      }
      openNewSingleSource(registeredMaterialName, defaultDensity);
      m_tabs->setCurrentWidget(m_hotspotEditor);
      updateWindowTitle();
    });

  connect(
    m_assemblerPreviewWindow,
    &MaterialAssemblerPreviewWindow::redockRequested,
    this,
    [this]() {
      if (m_materialAssembler)
      {
        m_materialAssembler->setPreviewDocked(true);
      }
    });
  connect(
    m_assemblerPreviewWindow,
    &MaterialAssemblerPreviewWindow::toggleDockRequested,
    this,
    [this]() {
      if (m_materialAssembler)
      {
        m_materialAssembler->setPreviewDocked(!m_materialAssembler->isPreviewDocked());
      }
    });
  connect(
    m_assemblerPreviewWindow,
    &MaterialAssemblerPreviewWindow::saveRequested,
    this,
    [this]() {
      if (m_materialAssembler)
      {
        m_materialAssembler->saveMaterial();
      }
    });
  const auto forwardFocusedTextUndo = [](const bool isUndo) -> bool {
    auto* fw = QApplication::focusWidget();
    if (auto* le = qobject_cast<QLineEdit*>(fw))
    {
      if (!le->isReadOnly())
      {
        if (isUndo)
        {
          le->undo();
        }
        else
        {
          le->redo();
        }
        return true;
      }
    }
    if (auto* pte = qobject_cast<QPlainTextEdit*>(fw))
    {
      if (!pte->isReadOnly())
      {
        if (isUndo)
        {
          pte->undo();
        }
        else
        {
          pte->redo();
        }
        return true;
      }
    }
    if (auto* sb = qobject_cast<QAbstractSpinBox*>(fw))
    {
      if (auto* le = sb->findChild<QLineEdit*>())
      {
        if (isUndo)
        {
          le->undo();
        }
        else
        {
          le->redo();
        }
      }
      return true;
    }
    return false;
  };

  connect(
    m_assemblerPreviewWindow,
    &MaterialAssemblerPreviewWindow::undoRequested,
    this,
    [this, forwardFocusedTextUndo]() {
      if (forwardFocusedTextUndo(true))
      {
        return;
      }
      if (m_materialAssembler && m_materialAssembler->undoStack())
      {
        m_materialAssembler->undoStack()->undo();
      }
    });
  connect(
    m_assemblerPreviewWindow,
    &MaterialAssemblerPreviewWindow::redoRequested,
    this,
    [this, forwardFocusedTextUndo]() {
      if (forwardFocusedTextUndo(false))
      {
        return;
      }
      if (m_materialAssembler && m_materialAssembler->undoStack())
      {
        m_materialAssembler->undoStack()->redo();
      }
    });

  connect(
    m_hotspotEditor->undoStack(),
    &QUndoStack::canUndoChanged,
    this,
    [this](bool) { updateUndoRedoActions(); });
  connect(
    m_hotspotEditor->undoStack(),
    &QUndoStack::canRedoChanged,
    this,
    [this](bool) { updateUndoRedoActions(); });
  connect(
    m_materialAssembler->undoStack(),
    &QUndoStack::canUndoChanged,
    this,
    [this](bool) { updateUndoRedoActions(); });
  connect(
    m_materialAssembler->undoStack(),
    &QUndoStack::canRedoChanged,
    this,
    [this](bool) { updateUndoRedoActions(); });

  updateWindowTitle();
  updateUndoRedoActions();
  updateTabActionStates();
}

TextureDocWindow::~TextureDocWindow()
{
  if (m_hotspotEditor)
  {
    m_hotspotEditor->disconnect(this);
    if (auto* stack = m_hotspotEditor->undoStack())
    {
      stack->disconnect(this);
    }
  }
  if (m_materialAssembler)
  {
    m_materialAssembler->disconnect(this);
    if (auto* stack = m_materialAssembler->undoStack())
    {
      stack->disconnect(this);
    }
  }
  HotspotEditorRegistry::instance().unregisterTextureDocWindow(this);
  HotspotEditorRegistry::instance().unregisterWindow(this);
  if (m_assemblerPreviewWindow)
  {
    if (m_materialAssembler && !m_materialAssembler->isPreviewDocked())
    {
      m_assemblerPreviewWindow->detachPane();
    }
    delete m_assemblerPreviewWindow;
    m_assemblerPreviewWindow = nullptr;
  }
}

const MapDocument& TextureDocWindow::document() const
{
  return m_document;
}

QTabWidget* TextureDocWindow::tabWidget() const
{
  return m_tabs;
}

HotspotSheetEditorWidget* TextureDocWindow::hotspotEditor() const
{
  return m_hotspotEditor;
}

MaterialAssemblerWidget* TextureDocWindow::materialAssembler() const
{
  return m_materialAssembler;
}

MaterialAssemblerPreviewWindow* TextureDocWindow::materialAssemblerPreviewWindow() const
{
  return m_assemblerPreviewWindow;
}

bool TextureDocWindow::isMaterialAssemblerTabActive() const
{
  return m_tabs && m_materialAssembler && m_tabs->currentWidget() == m_materialAssembler;
}

bool TextureDocWindow::isClosing() const
{
  return m_closing;
}

void TextureDocWindow::updateTabActionStates()
{
  const bool onHotspotTab = !isMaterialAssemblerTabActive();
  for (auto* act : {
         m_saveAsAction,
         m_bakeAction,
         m_duplicateAction,
         m_deleteAction,
         m_splitAction,
         m_zoomFitAction,
         m_multiSourceAction})
  {
    if (act)
    {
      act->setEnabled(onHotspotTab);
    }
  }
}

bool TextureDocWindow::confirmCloseHotspotEditor()
{
  if (!m_hotspotEditor || !m_hotspotEditor->isDirty())
  {
    return true;
  }
  const auto choice = QMessageBox::question(
    this,
    tr("Unsaved Hotspot Sheet"),
    tr("Save changes to '%1' before closing?")
      .arg(QString::fromStdString(m_hotspotEditor->sheet().name)),
    QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
    QMessageBox::Save);
  if (choice == QMessageBox::Cancel)
  {
    return false;
  }
  if (choice == QMessageBox::Save && !m_hotspotEditor->saveLooseSheet(false))
  {
    return false;
  }
  return true;
}

void TextureDocWindow::createMenus()
{
  auto* fileMenu = menuBar()->addMenu(tr("&File"));
  auto* saveAct = fileMenu->addAction(tr("&Save"));
  saveAct->setShortcut(QKeySequence::Save);
  connect(saveAct, &QAction::triggered, this, [this]() {
    if (isMaterialAssemblerTabActive())
    {
      m_materialAssembler->saveMaterial();
    }
    else
    {
      m_hotspotEditor->saveLooseSheet(false);
    }
  });

  m_saveAsAction = fileMenu->addAction(tr("Save &As..."));
  m_saveAsAction->setShortcut(QKeySequence::SaveAs);
  connect(m_saveAsAction, &QAction::triggered, this, [this]() {
    if (!isMaterialAssemblerTabActive())
    {
      m_hotspotEditor->saveLooseSheet(true);
    }
  });

  m_bakeAction = fileMenu->addAction(tr("&Bake as Unified Atlas..."));
  connect(m_bakeAction, &QAction::triggered, this, [this]() {
    if (!isMaterialAssemblerTabActive())
    {
      m_hotspotEditor->bakeUnifiedAtlas();
    }
  });

  fileMenu->addSeparator();
  auto* closeAct = fileMenu->addAction(tr("&Close"));
  closeAct->setShortcut(QKeySequence::Close);
  connect(closeAct, &QAction::triggered, this, &QWidget::close);

  const auto forwardFocusedTextUndo = [](const bool isUndo) -> bool {
    auto* fw = QApplication::focusWidget();
    if (auto* le = qobject_cast<QLineEdit*>(fw))
    {
      if (!le->isReadOnly())
      {
        if (isUndo)
        {
          le->undo();
        }
        else
        {
          le->redo();
        }
        return true;
      }
    }
    if (auto* pte = qobject_cast<QPlainTextEdit*>(fw))
    {
      if (!pte->isReadOnly())
      {
        if (isUndo)
        {
          pte->undo();
        }
        else
        {
          pte->redo();
        }
        return true;
      }
    }
    if (auto* sb = qobject_cast<QAbstractSpinBox*>(fw))
    {
      if (auto* le = sb->findChild<QLineEdit*>())
      {
        if (isUndo)
        {
          le->undo();
        }
        else
        {
          le->redo();
        }
      }
      return true;
    }
    return false;
  };

  auto* editMenu = menuBar()->addMenu(tr("&Edit"));
  m_undoAction = editMenu->addAction(tr("&Undo"));
  m_undoAction->setShortcut(QKeySequence::Undo);
  connect(m_undoAction, &QAction::triggered, this, [this, forwardFocusedTextUndo]() {
    if (forwardFocusedTextUndo(true))
    {
      return;
    }
    if (isMaterialAssemblerTabActive())
    {
      m_materialAssembler->undoStack()->undo();
    }
    else
    {
      m_hotspotEditor->undoStack()->undo();
    }
  });

  m_redoAction = editMenu->addAction(tr("&Redo"));
  m_redoAction->setShortcut(QKeySequence::Redo);
  connect(m_redoAction, &QAction::triggered, this, [this, forwardFocusedTextUndo]() {
    if (forwardFocusedTextUndo(false))
    {
      return;
    }
    if (isMaterialAssemblerTabActive())
    {
      m_materialAssembler->undoStack()->redo();
    }
    else
    {
      m_hotspotEditor->undoStack()->redo();
    }
  });

  editMenu->addSeparator();
  m_duplicateAction = editMenu->addAction(tr("&Duplicate"));
  m_duplicateAction->setShortcut(QKeySequence{Qt::CTRL | Qt::Key_D});
  m_duplicateAction->setShortcutContext(Qt::WidgetShortcut);
  connect(m_duplicateAction, &QAction::triggered, this, [this]() {
    if (!isMaterialAssemblerTabActive())
    {
      m_hotspotEditor->duplicateSelectedIslands();
    }
  });

  m_deleteAction = editMenu->addAction(tr("De&lete"));
  m_deleteAction->setShortcut(QKeySequence::Delete);
  m_deleteAction->setShortcutContext(Qt::WidgetShortcut);
  connect(m_deleteAction, &QAction::triggered, this, [this]() {
    if (!isMaterialAssemblerTabActive())
    {
      m_hotspotEditor->deleteSelectedIslands();
    }
  });

  m_splitAction = editMenu->addAction(tr("&Split into Rows && Columns..."));
  connect(m_splitAction, &QAction::triggered, this, [this]() {
    if (!isMaterialAssemblerTabActive())
    {
      m_hotspotEditor->splitSelectedIsland();
    }
  });

  auto* viewMenu = menuBar()->addMenu(tr("&View"));
  m_zoomFitAction = viewMenu->addAction(tr("Zoom to &Fit"));
  m_zoomFitAction->setShortcut(QKeySequence{Qt::Key_Home});
  m_zoomFitAction->setShortcutContext(Qt::WidgetShortcut);
  connect(m_zoomFitAction, &QAction::triggered, this, [this]() {
    if (!isMaterialAssemblerTabActive())
    {
      m_hotspotEditor->zoomToFit();
    }
  });

  if (auto* canvas = m_hotspotEditor->canvas())
  {
    canvas->addAction(m_duplicateAction);
    canvas->addAction(m_deleteAction);
    canvas->addAction(m_zoomFitAction);
  }
  if (auto* list = m_hotspotEditor->islandList())
  {
    list->addAction(m_duplicateAction);
    list->addAction(m_deleteAction);
  }

  m_multiSourceAction = viewMenu->addAction(tr("&Multi-Source Material Picker..."));
  connect(m_multiSourceAction, &QAction::triggered, this, [this]() {
    if (!isMaterialAssemblerTabActive())
    {
      m_hotspotEditor->openMultiSourceBrowser();
    }
  });

  viewMenu->addSeparator();
  m_dockPreviewAction = viewMenu->addAction(tr("&Dock Material Preview"));
  m_dockPreviewAction->setCheckable(true);
  m_dockPreviewAction->setChecked(m_materialAssembler->isPreviewDocked());
  m_dockPreviewAction->setShortcut(QKeySequence{Qt::CTRL | Qt::SHIFT | Qt::Key_D});
  connect(m_dockPreviewAction, &QAction::toggled, this, [this](const bool checked) {
    if (m_materialAssembler)
    {
      m_materialAssembler->setPreviewDocked(checked);
    }
  });

  auto* fullScreenAct = viewMenu->addAction(tr("Expand to &Full Screen"));
  fullScreenAct->setShortcut(QKeySequence{Qt::Key_F11});
  connect(fullScreenAct, &QAction::triggered, this, [this]() {
    if (isFullScreen())
    {
      showNormal();
    }
    else
    {
      showFullScreen();
    }
  });
}

void TextureDocWindow::updateUndoRedoActions()
{
  auto* stack =
    isMaterialAssemblerTabActive()
      ? (m_materialAssembler ? m_materialAssembler->undoStack() : nullptr)
      : (m_hotspotEditor ? m_hotspotEditor->undoStack() : nullptr);
  if (m_undoAction)
  {
    m_undoAction->setEnabled(stack && stack->canUndo());
    const auto text = stack ? stack->undoText() : QString{};
    m_undoAction->setText(text.isEmpty() ? tr("&Undo") : tr("&Undo %1").arg(text));
  }
  if (m_redoAction)
  {
    m_redoAction->setEnabled(stack && stack->canRedo());
    const auto text = stack ? stack->redoText() : QString{};
    m_redoAction->setText(text.isEmpty() ? tr("&Redo") : tr("&Redo %1").arg(text));
  }
}

void TextureDocWindow::ensureTitleBarOnScreen(QWidget* win) const
{
  if (!win)
  {
    return;
  }
  auto* scr = win->screen();
  if (!scr)
  {
    scr = QGuiApplication::screenAt(win->frameGeometry().center());
  }
  if (!scr)
  {
    scr = QGuiApplication::primaryScreen();
  }
  if (!scr)
  {
    return;
  }
  const auto margins = estimateFrameMargins(win);
  const QRect clientAvail = usableClientRectForScreen(scr, margins);
  QRect g = win->geometry();
  if (g.top() < clientAvail.top())
  {
    const int clampedH = std::min(g.height(), clientAvail.height());
    g.moveTop(clientAvail.top());
    g.setHeight(clampedH);
    win->setGeometry(g);
  }
}

void TextureDocWindow::positionSideBySide()
{
  auto* scr = screen();
  if (!scr)
  {
    scr = QGuiApplication::primaryScreen();
  }
  if (!scr)
  {
    return;
  }
  const auto margins = estimateFrameMargins(this);
  const QRect clientAvail = usableClientRectForScreen(scr, margins);
  const int gap = margins.left + margins.right;
  const int usableW = std::max(980, clientAvail.width() - gap);
  const int leftW = std::max(440, static_cast<int>(usableW * 0.45));
  const int rightW = std::max(540, usableW - leftW);
  const int h = std::max(480, clientAvail.height());

  m_placingProgrammatically = true;
  setGeometry(clientAvail.left(), clientAvail.top(), leftW, h);
  m_placingProgrammatically = false;
  if (m_assemblerPreviewWindow)
  {
    m_assemblerPreviewWindow->setGeometry(
      clientAvail.left() + leftW + gap, clientAvail.top(), rightW, h);
  }
}

void TextureDocWindow::positionPreviewBesideMain()
{
  if (!m_assemblerPreviewWindow)
  {
    return;
  }
  auto* scr = screen();
  if (!scr)
  {
    scr = QGuiApplication::screenAt(frameGeometry().center());
  }
  if (!scr)
  {
    scr = QGuiApplication::primaryScreen();
  }
  if (!scr)
  {
    return;
  }
  const auto margins = estimateFrameMargins(m_assemblerPreviewWindow);
  const QRect clientAvail = usableClientRectForScreen(scr, margins);
  const QRect mainFrame = frameGeometry();
  const int prefW =
    std::clamp(static_cast<int>(clientAvail.width() * 0.50), 540, clientAvail.width());
  const int prefH = std::clamp(geometry().height(), 480, clientAvail.height());

  int x = mainFrame.right() + margins.left + 8;
  int w = prefW;
  if (x + w > clientAvail.right() + 1)
  {
    // Try fitting to the right if enough space, else try left, else clamp right-aligned
    const int availRight = clientAvail.right() + 1 - x;
    const int availLeft = mainFrame.left() - margins.right - 8 - clientAvail.left();
    if (availRight >= 540)
    {
      w = availRight;
    }
    else if (availLeft >= 540)
    {
      w = std::min(prefW, availLeft);
      x = mainFrame.left() - margins.right - 8 - w;
    }
    else
    {
      w = std::min(prefW, clientAvail.width());
      x = clientAvail.right() + 1 - w;
    }
  }
  x = std::clamp(x, clientAvail.left(), std::max(clientAvail.left(), clientAvail.right() + 1 - w));
  const int y = std::clamp(
    geometry().top(),
    clientAvail.top(),
    std::max(clientAvail.top(), clientAvail.bottom() + 1 - prefH));
  m_assemblerPreviewWindow->setGeometry(x, y, w, prefH);
}

void TextureDocWindow::applyInitialWindowLayout()
{
  if (m_initialLayoutApplied)
  {
    return;
  }
  m_initialLayoutApplied = true;

  QSettings settings;
  const bool hasSavedMainGeo =
    settings.contains(widgetSettingsPath(this, "Geometry"));
  const bool hasSavedPreviewGeo =
    m_assemblerPreviewWindow
    && settings.contains(widgetSettingsPath(m_assemblerPreviewWindow, "Geometry"));
  // Default = false (two independent side-by-side windows)
  const bool savedDocked = settings.value(PreviewDockedSettingsKey, false).toBool();

  if (isMaterialAssemblerTabActive() && !savedDocked)
  {
    m_materialAssembler->setPreviewDocked(false);
    if (hasSavedMainGeo && hasSavedPreviewGeo)
    {
      m_placingProgrammatically = true;
      restoreWidgetGeometry(this);
      ensureTitleBarOnScreen(this);
      m_placingProgrammatically = false;
      m_mainGeometryUserOrSaved = true;
      restoreWidgetGeometry(m_assemblerPreviewWindow);
      ensureTitleBarOnScreen(m_assemblerPreviewWindow);
    }
    else if (hasSavedMainGeo)
    {
      m_placingProgrammatically = true;
      restoreWidgetGeometry(this);
      ensureTitleBarOnScreen(this);
      m_placingProgrammatically = false;
      m_mainGeometryUserOrSaved = true;
      positionPreviewBesideMain();
    }
    else
    {
      positionSideBySide();
    }
    m_previewGeometryPlaced = true;
    m_materialAssembler->restoreSplitterStates();
    syncPreviewWindowVisibility();
    return;
  }

  if (hasSavedMainGeo)
  {
    m_placingProgrammatically = true;
    restoreWidgetGeometry(this);
    ensureTitleBarOnScreen(this);
    m_placingProgrammatically = false;
    m_mainGeometryUserOrSaved = true;
  }
  else
  {
    m_placingProgrammatically = true;
    ensureTitleBarOnScreen(this);
    m_placingProgrammatically = false;
  }
  if (hasSavedPreviewGeo && m_assemblerPreviewWindow)
  {
    restoreWidgetGeometry(m_assemblerPreviewWindow);
    ensureTitleBarOnScreen(m_assemblerPreviewWindow);
    m_previewGeometryPlaced = true;
  }
  if (!savedDocked)
  {
    m_materialAssembler->setPreviewDocked(false);
  }
  m_materialAssembler->restoreSplitterStates();
  syncPreviewWindowVisibility();
}

void TextureDocWindow::syncPreviewWindowVisibility()
{
  if (!m_assemblerPreviewWindow || !m_materialAssembler)
  {
    return;
  }

  if (
    isVisible() && isMaterialAssemblerTabActive()
    && !m_materialAssembler->isPreviewDocked())
  {
    if (!m_previewGeometryPlaced)
    {
      QSettings settings;
      if (settings.contains(widgetSettingsPath(m_assemblerPreviewWindow, "Geometry")))
      {
        restoreWidgetGeometry(m_assemblerPreviewWindow);
        ensureTitleBarOnScreen(m_assemblerPreviewWindow);
      }
      else if (m_mainGeometryUserOrSaved)
      {
        positionPreviewBesideMain();
      }
      else
      {
        positionSideBySide();
      }
      m_previewGeometryPlaced = true;
    }
    if (!m_assemblerPreviewWindow->isVisible())
    {
      m_assemblerPreviewWindow->show();
    }
  }
  else
  {
    if (m_assemblerPreviewWindow->isVisible())
    {
      m_assemblerPreviewWindow->hide();
    }
  }
}

void TextureDocWindow::saveWindowSettings()
{
  if (!m_initialLayoutApplied)
  {
    return;
  }
  saveWidgetGeometry(this);
  if (m_assemblerPreviewWindow && m_previewGeometryPlaced)
  {
    saveWidgetGeometry(m_assemblerPreviewWindow);
  }
  if (m_materialAssembler)
  {
    m_materialAssembler->saveSplitterStates();
    QSettings{}.setValue(PreviewDockedSettingsKey, m_materialAssembler->isPreviewDocked());
  }
}

void TextureDocWindow::openNewSingleSource(
  const std::string& baseMaterialName, const std::optional<double> defaultDensity)
{
  auto sheet = mdl::HotspotSheet{};
  sheet.name = "Untitled";
  sheet.looseMode = false;
  if (defaultDensity.has_value() && *defaultDensity > 0.0)
  {
    sheet.density = *defaultDensity;
  }
  if (!baseMaterialName.empty())
  {
    sheet.materials = {baseMaterialName};
    const auto slash = baseMaterialName.find_last_of("/\\");
    sheet.name = (slash != std::string::npos && slash + 1 < baseMaterialName.size())
                   ? baseMaterialName.substr(slash + 1)
                   : baseMaterialName;
    const auto& map = m_document.map();
    if (const auto* mat = map.materialManager().material(baseMaterialName))
    {
      bool resolvedDims = false;
      if (const auto* tex = mat->texture())
      {
        const auto sz = tex->sizef();
        if (sz.x() > 1.0f && sz.y() > 1.0f)
        {
          sheet.imageWidth = static_cast<int>(std::lround(sz.x()));
          sheet.imageHeight = static_cast<int>(std::lround(sz.y()));
          resolvedDims = true;
        }
      }
      if (!resolvedDims)
      {
        const auto& matCfg = map.gameInfo().gameConfig.materialConfig;
        const auto pal = mdl::loadGamePalette(map.gameFileSystem(), matCfg);
        if (const auto img = mdl::loadMaterialPbrChannelImage(
              *mat, map.gameFileSystem(), "colour", &matCfg, pal);
            img && img->width > 1u && img->height > 1u)
        {
          sheet.imageWidth = static_cast<int>(img->width);
          sheet.imageHeight = static_cast<int>(img->height);
        }
      }
    }
  }
  m_hotspotEditor->loadSheet(sheet, {});
  m_tabs->setCurrentWidget(m_hotspotEditor);
  updateWindowTitle();
  syncPreviewWindowVisibility();
}

void TextureDocWindow::openNewMultiSource(const mdl::HotspotLayoutPreset preset)
{
  auto sheet = mdl::HotspotSheet{};
  sheet.name = "Untitled";
  sheet.looseMode = true;
  const auto dims = mdl::hotspotLayoutDimensions(preset);
  sheet.imageWidth = dims.x();
  sheet.imageHeight = dims.y();
  m_hotspotEditor->loadSheet(sheet, {});
  m_tabs->setCurrentWidget(m_hotspotEditor);
  updateWindowTitle();
  syncPreviewWindowVisibility();
  QTimer::singleShot(0, this, [this]() {
    if (m_hotspotEditor)
    {
      m_hotspotEditor->openMultiSourceBrowser();
    }
  });
}

bool TextureDocWindow::openExistingSheet(const std::filesystem::path& path)
{
  if (HotspotEditorRegistry::instance().isSheetOpen(path, this))
  {
    HotspotEditorRegistry::instance().raiseWindowForSheet(path);
    return false;
  }

  auto in = std::ifstream{path, std::ios::binary};
  if (!in.is_open())
  {
    QMessageBox::warning(
      this, tr("Open Hotspot Sheet"), tr("Could not open hotspot sheet file."));
    return false;
  }
  auto ss = std::ostringstream{};
  ss << in.rdbuf();
  auto parsed = mdl::parseHotspotSheet(ss.str());
  if (parsed.is_error())
  {
    QMessageBox::warning(
      this,
      tr("Open Hotspot Sheet"),
      QString::fromStdString(std::get<Error>(parsed.error()).msg));
    return false;
  }

  HotspotEditorRegistry::instance().registerOpenSheet(path, this);
  m_hotspotEditor->loadSheet(parsed.value(), path);
  m_tabs->setCurrentWidget(m_hotspotEditor);
  updateWindowTitle();
  syncPreviewWindowVisibility();
  return true;
}

void TextureDocWindow::openMaterialAssembler(const bool startNew)
{
  if (startNew && m_materialAssembler)
  {
    m_materialAssembler->resetNewMaterial();
  }
  if (m_tabs && m_materialAssembler)
  {
    m_tabs->setCurrentWidget(m_materialAssembler);
  }
  updateWindowTitle();
  updateUndoRedoActions();
  syncPreviewWindowVisibility();
}

bool TextureDocWindow::openMaterialInAssembler(
  const std::filesystem::path& mtrPath, const std::optional<std::string>& declName)
{
  openMaterialAssembler(false);
  if (!m_materialAssembler)
  {
    return false;
  }
  const auto loaded = m_materialAssembler->loadMaterialFromMtr(mtrPath, declName);
  updateWindowTitle();
  updateUndoRedoActions();
  syncPreviewWindowVisibility();
  return loaded;
}

void TextureDocWindow::importImagesToMaterialAssembler(
  const std::vector<std::filesystem::path>& paths, const bool startNew)
{
  openMaterialAssembler(startNew);
  if (m_materialAssembler && !paths.empty())
  {
    m_materialAssembler->importImageFiles(paths);
  }
}

void TextureDocWindow::updateWindowTitle()
{
  if (m_materialAssembler && m_assemblerPreviewWindow)
  {
    const auto matName = m_materialAssembler->spec().name.empty()
                           ? tr("Untitled Material")
                           : QString::fromStdString(m_materialAssembler->spec().name);
    const auto matStar = m_materialAssembler->isDirty() ? QString{"*"} : QString{};
    m_assemblerPreviewWindow->setWindowTitle(
      tr("%1%2 \u2013 Lit Preview \u2013 TextureDoc").arg(matName, matStar));
  }

  if (isMaterialAssemblerTabActive())
  {
    const auto name = m_materialAssembler->spec().name.empty()
                        ? tr("Untitled Material")
                        : QString::fromStdString(m_materialAssembler->spec().name);
    const auto star = m_materialAssembler->isDirty() ? QString{"*"} : QString{};
    setWindowTitle(tr("%1%2 \u2013 Material Assembler \u2013 TextureDoc").arg(name, star));
    return;
  }

  const auto name = m_hotspotEditor->sheet().name.empty()
                      ? tr("Untitled")
                      : QString::fromStdString(m_hotspotEditor->sheet().name);
  const auto star = m_hotspotEditor->isDirty() ? QString{"*"} : QString{};
  setWindowTitle(tr("%1%2 \u2013 TextureDoc").arg(name, star));
}

void TextureDocWindow::showEvent(QShowEvent* event)
{
  QMainWindow::showEvent(event);
  if (!m_initialLayoutApplied)
  {
    applyInitialWindowLayout();
  }
  else
  {
    syncPreviewWindowVisibility();
  }
}

void TextureDocWindow::moveEvent(QMoveEvent* event)
{
  QMainWindow::moveEvent(event);
  if (m_initialLayoutApplied && !m_placingProgrammatically && isVisible())
  {
    m_mainGeometryUserOrSaved = true;
  }
}

void TextureDocWindow::closeEvent(QCloseEvent* event)
{
  if (m_closing)
  {
    event->accept();
    return;
  }
  if (!confirmCloseHotspotEditor())
  {
    event->ignore();
    return;
  }
  if (m_materialAssembler && !m_materialAssembler->confirmDiscardChanges())
  {
    event->ignore();
    return;
  }

  m_closing = true;
  saveWindowSettings();
  if (m_hotspotEditor)
  {
    m_hotspotEditor->closeMultiSourceBrowser();
  }
  if (m_assemblerPreviewWindow)
  {
    if (m_materialAssembler && !m_materialAssembler->isPreviewDocked())
    {
      m_assemblerPreviewWindow->detachPane();
    }
    delete m_assemblerPreviewWindow;
    m_assemblerPreviewWindow = nullptr;
  }

  // Unregister open sheet keys immediately so reopening/deleting the file won't target a
  // pending-delete window, but keep this window registered in m_textureDocWindows until
  // ~TextureDocWindow() so ~MapWindow() still synchronously deletes it before tearing
  // down m_document.
  HotspotEditorRegistry::instance().unregisterSheetsForWindow(this);
  event->accept();
}

} // namespace tb::ui
