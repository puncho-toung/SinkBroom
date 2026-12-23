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

#include <QColor>
#include <QEvent>
#include <QFontDatabase>
#include <QPainter>
#include <QPalette>
#include <QRegularExpression>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QWidget>

#include "ui/CodeEditor.h"

#include <algorithm>
#include <vector>

namespace tb::ui
{

class CodeSyntaxHighlighter : public QSyntaxHighlighter
{
private:
  struct Rule
  {
    QRegularExpression pattern;
    QTextCharFormat format;
  };

  SyntaxMode m_mode = SyntaxMode::Plain;
  bool m_darkTheme = true;
  std::vector<Rule> m_rules;
  QTextCharFormat m_stringFormat;
  QTextCharFormat m_commentFormat;

public:
  explicit CodeSyntaxHighlighter(QTextDocument* parent)
    : QSyntaxHighlighter{parent}
  {
    rebuildRules();
  }

  void setSyntaxMode(const SyntaxMode mode)
  {
    if (m_mode != mode)
    {
      m_mode = mode;
      rebuildRules();
      rehighlight();
    }
  }

  void setDarkTheme(const bool dark)
  {
    if (m_darkTheme != dark)
    {
      m_darkTheme = dark;
      rebuildRules();
      rehighlight();
    }
  }

protected:
  void highlightBlock(const QString& text) override
  {
    for (const auto& rule : m_rules)
    {
      auto it = rule.pattern.globalMatch(text);
      while (it.hasNext())
      {
        const auto match = it.next();
        setFormat(
          static_cast<int>(match.capturedStart()),
          static_cast<int>(match.capturedLength()),
          rule.format);
      }
    }

    if (m_mode == SyntaxMode::Plain)
    {
      return;
    }

    setCurrentBlockState(0);
    const bool allowEscapes = (m_mode != SyntaxMode::EntityDef);
    bool inBlockComment = (previousBlockState() == 1);
    qsizetype i = 0;
    const qsizetype n = text.size();

    while (i < n)
    {
      if (inBlockComment)
      {
        const auto endPos = text.indexOf(QStringLiteral("*/"), i);
        if (endPos < 0)
        {
          setFormat(static_cast<int>(i), static_cast<int>(n - i), m_commentFormat);
          setCurrentBlockState(1);
          break;
        }
        const auto endAfter = endPos + 2;
        setFormat(static_cast<int>(i), static_cast<int>(endAfter - i), m_commentFormat);
        i = endAfter;
        inBlockComment = false;
      }
      else if (text[i] == QLatin1Char{'"'})
      {
        const auto start = i;
        ++i;
        while (i < n)
        {
          if (allowEscapes && text[i] == QLatin1Char{'\\'} && i + 1 < n)
          {
            i += 2;
            continue;
          }
          if (text[i] == QLatin1Char{'"'})
          {
            ++i;
            break;
          }
          ++i;
        }
        setFormat(static_cast<int>(start), static_cast<int>(i - start), m_stringFormat);
      }
      else if (i + 1 < n && text[i] == QLatin1Char{'/'} && text[i + 1] == QLatin1Char{'/'})
      {
        setFormat(static_cast<int>(i), static_cast<int>(n - i), m_commentFormat);
        break;
      }
      else if (i + 1 < n && text[i] == QLatin1Char{'/'} && text[i + 1] == QLatin1Char{'*'})
      {
        const auto start = i;
        const auto endPos = text.indexOf(QStringLiteral("*/"), i + 2);
        if (endPos < 0)
        {
          setFormat(static_cast<int>(start), static_cast<int>(n - start), m_commentFormat);
          setCurrentBlockState(1);
          break;
        }
        const auto endAfter = endPos + 2;
        setFormat(static_cast<int>(start), static_cast<int>(endAfter - start), m_commentFormat);
        i = endAfter;
      }
      else
      {
        ++i;
      }
    }
  }

private:
  void rebuildRules()
  {
    m_rules.clear();

    const auto keywordColor = m_darkTheme ? QColor{0x7C, 0xB7, 0xFF} : QColor{0x00, 0x3A, 0x8C};
    const auto typeColor = m_darkTheme ? QColor{0x4E, 0xC9, 0xB0} : QColor{0x05, 0x4A, 0x3E};
    const auto directiveColor = m_darkTheme ? QColor{0xC5, 0x86, 0xC0} : QColor{0x6E, 0x16, 0x6E};
    const auto stringColor = m_darkTheme ? QColor{0xCE, 0x91, 0x78} : QColor{0x85, 0x10, 0x10};
    const auto numberColor = m_darkTheme ? QColor{0xB5, 0xCE, 0xA8} : QColor{0x05, 0x4F, 0x35};
    const auto commentColor = m_darkTheme ? QColor{0x6A, 0x99, 0x55} : QColor{0x14, 0x52, 0x14};

    QTextCharFormat keywordFmt;
    keywordFmt.setForeground(keywordColor);
    keywordFmt.setFontWeight(QFont::Bold);

    QTextCharFormat typeFmt;
    typeFmt.setForeground(typeColor);

    QTextCharFormat directiveFmt;
    directiveFmt.setForeground(directiveColor);
    directiveFmt.setFontWeight(QFont::Bold);

    m_stringFormat = QTextCharFormat{};
    m_stringFormat.setForeground(stringColor);

    QTextCharFormat numberFmt;
    numberFmt.setForeground(numberColor);

    m_commentFormat = QTextCharFormat{};
    m_commentFormat.setForeground(commentColor);
    m_commentFormat.setFontItalic(true);

    if (m_mode == SyntaxMode::Plain)
    {
      return;
    }

    if (m_mode == SyntaxMode::DoomScript)
    {
      m_rules.push_back(Rule{
        QRegularExpression{QStringLiteral("^\\s*#\\s*(?:include|define|ifndef|ifdef|endif|undef)\\b")},
        directiveFmt});
      m_rules.push_back(Rule{
        QRegularExpression{QStringLiteral(
          "\\b(?:object|void|float|vector|string|entity|boolean|if|else|while|for|do|return|"
          "break|continue|thread|eachFrame|true|false|self|sys)\\b")},
        keywordFmt});
      m_rules.push_back(Rule{
        QRegularExpression{QStringLiteral("\\b(?:MOVETYPE_[A-Z0-9_]+|ANIMCHANNEL_[A-Z0-9_]+|CONTENTS_[A-Z0-9_]+)\\b")},
        typeFmt});
    }
    else if (m_mode == SyntaxMode::EntityDef)
    {
      m_rules.push_back(Rule{
        QRegularExpression{QStringLiteral("\\b(?:entityDef|model|skin|sound|material|table|particle)\\b")},
        keywordFmt});
    }
    else if (m_mode == SyntaxMode::Fgd)
    {
      m_rules.push_back(Rule{
        QRegularExpression{QStringLiteral("@(?:PointClass|SolidClass|BaseClass|include|mapsize|MaterialExclusion|AutoVisGroup)\\b")},
        directiveFmt});
      m_rules.push_back(Rule{
        QRegularExpression{QStringLiteral("\\b(?:base|color|size|model|studio|iconsprite|decal|halfgridsnap)\\b")},
        keywordFmt});
      m_rules.push_back(Rule{
        QRegularExpression{QStringLiteral("\\b(?:string|integer|float|choices|flags|color255|color1|target_source|target_destination|angle|vecline|origin)\\b")},
        typeFmt});
    }

    m_rules.push_back(Rule{
      QRegularExpression{QStringLiteral("\\b-?(?:0x[0-9a-fA-F]+|\\d+(?:\\.\\d+)?)\\b")},
      numberFmt});
  }
};

class CodeEditor::LineNumberArea : public QWidget
{
private:
  CodeEditor& m_editor;

public:
  explicit LineNumberArea(CodeEditor& editor)
    : QWidget{&editor}
    , m_editor{editor}
  {
  }

  QSize sizeHint() const override
  {
    return QSize{m_editor.lineNumberAreaWidth(), 0};
  }

protected:
  void paintEvent(QPaintEvent* event) override
  {
    m_editor.paintLineNumberArea(event);
  }
};

CodeEditor::CodeEditor(QWidget* parent)
  : QPlainTextEdit{parent}
{
  setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
  setLineWrapMode(QPlainTextEdit::NoWrap);
  setTabStopDistance(fontMetrics().horizontalAdvance(QLatin1Char{' '}) * 4);

  m_lineNumberArea = new LineNumberArea{*this};
  m_highlighter = new CodeSyntaxHighlighter{document()};
  m_highlighter->setDarkTheme(palette().color(QPalette::Base).lightness() < 128);

  connect(
    this,
    &QPlainTextEdit::blockCountChanged,
    this,
    &CodeEditor::updateLineNumberAreaWidth);
  connect(
    this,
    &QPlainTextEdit::updateRequest,
    this,
    &CodeEditor::updateLineNumberArea);

  updateLineNumberAreaWidth(0);
}

void CodeEditor::setSyntaxMode(const SyntaxMode mode)
{
  m_syntaxMode = mode;
  if (m_highlighter)
  {
    m_highlighter->setSyntaxMode(mode);
  }
}

SyntaxMode CodeEditor::syntaxMode() const
{
  return m_syntaxMode;
}

int CodeEditor::lineNumberAreaWidth() const
{
  int digits = 1;
  int maxBlocks = std::max(1, blockCount());
  while (maxBlocks >= 10)
  {
    maxBlocks /= 10;
    ++digits;
  }
  digits = std::max(digits, 3);
  return 10 + fontMetrics().horizontalAdvance(QLatin1Char{'9'}) * digits;
}

void CodeEditor::paintLineNumberArea(QPaintEvent* event)
{
  QPainter painter{m_lineNumberArea};
  const auto bg = palette().color(QPalette::Window);
  const auto fg = palette().color(QPalette::Disabled, QPalette::Text);
  painter.fillRect(event->rect(), bg);

  auto block = firstVisibleBlock();
  int blockNumber = block.blockNumber();
  int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
  int bottom = top + qRound(blockBoundingRect(block).height());

  while (block.isValid() && top <= event->rect().bottom())
  {
    if (block.isVisible() && bottom >= event->rect().top())
    {
      const auto number = QString::number(blockNumber + 1);
      painter.setPen(fg);
      painter.drawText(
        0,
        top,
        m_lineNumberArea->width() - 5,
        fontMetrics().height(),
        Qt::AlignRight | Qt::AlignVCenter,
        number);
    }

    block = block.next();
    top = bottom;
    bottom = top + qRound(blockBoundingRect(block).height());
    ++blockNumber;
  }
}

void CodeEditor::resizeEvent(QResizeEvent* event)
{
  QPlainTextEdit::resizeEvent(event);
  const auto cr = contentsRect();
  m_lineNumberArea->setGeometry(QRect{cr.left(), cr.top(), lineNumberAreaWidth(), cr.height()});
}

void CodeEditor::changeEvent(QEvent* event)
{
  QPlainTextEdit::changeEvent(event);
  if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange))
  {
    if (m_highlighter)
    {
      m_highlighter->setDarkTheme(palette().color(QPalette::Base).lightness() < 128);
    }
    m_lineNumberArea->update();
  }
  else if (event && event->type() == QEvent::FontChange)
  {
    setTabStopDistance(fontMetrics().horizontalAdvance(QLatin1Char{' '}) * 4);
    updateLineNumberAreaWidth(0);
  }
}

void CodeEditor::updateLineNumberAreaWidth(const int /* newBlockCount */)
{
  setViewportMargins(lineNumberAreaWidth(), 0, 0, 0);
}

void CodeEditor::updateLineNumberArea(const QRect& rect, const int dy)
{
  if (dy != 0)
  {
    m_lineNumberArea->scroll(0, dy);
  }
  else
  {
    m_lineNumberArea->update(0, rect.y(), m_lineNumberArea->width(), rect.height());
  }

  if (rect.contains(viewport()->rect()))
  {
    updateLineNumberAreaWidth(0);
  }
}

} // namespace tb::ui
