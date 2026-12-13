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

#include "ui/MaterialAssemblerPreviewWindow.h"

#include <QAction>
#include <QCloseEvent>
#include <QKeySequence>
#include <QVBoxLayout>

namespace tb::ui
{

MaterialAssemblerPreviewWindow::MaterialAssemblerPreviewWindow()
  : QWidget{
      nullptr,
      Qt::Window | Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint}
{
  setObjectName("MaterialAssemblerPreviewWindow");
  setWindowTitle(tr("Lit Preview – Material Assembler – TextureDoc"));
  resize(760, 740);

  m_layout = new QVBoxLayout{this};
  m_layout->setContentsMargins(0, 0, 0, 0);
  m_layout->setSpacing(0);
  setLayout(m_layout);

  // Forward key shortcuts while this independent window has focus
  auto* saveAct = new QAction{this};
  saveAct->setShortcut(QKeySequence::Save);
  saveAct->setShortcutContext(Qt::WindowShortcut);
  connect(saveAct, &QAction::triggered, this, &MaterialAssemblerPreviewWindow::saveRequested);
  addAction(saveAct);

  auto* undoAct = new QAction{this};
  undoAct->setShortcut(QKeySequence::Undo);
  undoAct->setShortcutContext(Qt::WindowShortcut);
  connect(undoAct, &QAction::triggered, this, &MaterialAssemblerPreviewWindow::undoRequested);
  addAction(undoAct);

  auto* redoAct = new QAction{this};
  redoAct->setShortcut(QKeySequence::Redo);
  redoAct->setShortcutContext(Qt::WindowShortcut);
  connect(redoAct, &QAction::triggered, this, &MaterialAssemblerPreviewWindow::redoRequested);
  addAction(redoAct);

  auto* dockAct = new QAction{this};
  dockAct->setShortcut(QKeySequence{Qt::CTRL | Qt::SHIFT | Qt::Key_D});
  dockAct->setShortcutContext(Qt::WindowShortcut);
  connect(
    dockAct, &QAction::triggered, this, &MaterialAssemblerPreviewWindow::toggleDockRequested);
  addAction(dockAct);

  auto* fsAct = new QAction{this};
  fsAct->setShortcut(QKeySequence{Qt::Key_F11});
  fsAct->setShortcutContext(Qt::WindowShortcut);
  connect(
    fsAct,
    &QAction::triggered,
    this,
    &MaterialAssemblerPreviewWindow::toggleFullScreenMode);
  addAction(fsAct);
}

MaterialAssemblerPreviewWindow::~MaterialAssemblerPreviewWindow() = default;

void MaterialAssemblerPreviewWindow::attachPane(QWidget* pane)
{
  if (!pane || m_pane == pane)
  {
    return;
  }
  if (m_pane)
  {
    m_layout->removeWidget(m_pane);
  }
  m_pane = pane;
  m_pane->setParent(this);
  m_layout->addWidget(m_pane, 1);
  m_pane->show();
}

QWidget* MaterialAssemblerPreviewWindow::detachPane()
{
  if (!m_pane)
  {
    return nullptr;
  }
  QWidget* pane = m_pane;
  m_layout->removeWidget(pane);
  pane->hide();
  pane->setParent(nullptr);
  m_pane = nullptr;
  return pane;
}

QWidget* MaterialAssemblerPreviewWindow::attachedPane() const
{
  return m_pane;
}

void MaterialAssemblerPreviewWindow::toggleFullScreenMode()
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

void MaterialAssemblerPreviewWindow::closeEvent(QCloseEvent* event)
{
  // Re-dock instead of hiding/destroying so the preview is never lost.
  // Emit redockRequested() BEFORE hide() so setPreviewDocked(true) activates the
  // reparenting guard before hideEvent() runs on the preview widget.
  event->ignore();
  if (isFullScreen())
  {
    showNormal();
  }
  emit redockRequested();
  if (isVisible())
  {
    hide();
  }
}

} // namespace tb::ui
