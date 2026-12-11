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

#include <QPointer>
#include <QWidget>

class QCloseEvent;
class QVBoxLayout;

namespace tb::ui
{

/**
 * Independent top-level companion window for the Material Assembler's Lit Preview,
 * Shader Keywords, Generated .mtr preview, and Action Bar.
 *
 * Intentionally parentless (parent = nullptr) so Windows does not force its Z-order above
 * TextureDocWindow, allowing both windows to be independently moved, maximized, or
 * expanded to full screen (F11). Closing the window re-docks the pane back into
 * MaterialAssemblerWidget rather than destroying it.
 */
class MaterialAssemblerPreviewWindow : public QWidget
{
  Q_OBJECT
private:
  QVBoxLayout* m_layout = nullptr;
  QPointer<QWidget> m_pane;

public:
  MaterialAssemblerPreviewWindow();
  ~MaterialAssemblerPreviewWindow() override;

  void attachPane(QWidget* pane);
  QWidget* detachPane();
  QWidget* attachedPane() const;

  void toggleFullScreenMode();

signals:
  void redockRequested();
  void toggleDockRequested();
  void saveRequested();
  void undoRequested();
  void redoRequested();

protected:
  void closeEvent(QCloseEvent* event) override;
};

} // namespace tb::ui
