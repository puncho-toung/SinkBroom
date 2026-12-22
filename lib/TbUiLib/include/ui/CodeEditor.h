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

#include <QPlainTextEdit>

class QEvent;
class QPaintEvent;
class QResizeEvent;
class QWidget;

namespace tb::ui
{

enum class SyntaxMode
{
  Plain,
  DoomScript,
  EntityDef,
  Fgd,
};

class CodeSyntaxHighlighter;

class CodeEditor : public QPlainTextEdit
{
  Q_OBJECT
private:
  class LineNumberArea;

  LineNumberArea* m_lineNumberArea = nullptr;
  CodeSyntaxHighlighter* m_highlighter = nullptr;
  SyntaxMode m_syntaxMode = SyntaxMode::Plain;

public:
  explicit CodeEditor(QWidget* parent = nullptr);

  void setSyntaxMode(SyntaxMode mode);
  SyntaxMode syntaxMode() const;

  int lineNumberAreaWidth() const;
  void paintLineNumberArea(QPaintEvent* event);

protected:
  void resizeEvent(QResizeEvent* event) override;
  void changeEvent(QEvent* event) override;

private:
  void updateLineNumberAreaWidth(int newBlockCount);
  void updateLineNumberArea(const QRect& rect, int dy);
};

} // namespace tb::ui
