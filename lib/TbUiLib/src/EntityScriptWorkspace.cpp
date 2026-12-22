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

#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

#include "ui/EntityScriptWorkspace.h"

#include "ui/CodeEditor.h"
#include "ui/QStyleUtils.h"
#include "ui/ViewConstants.h"

#include <functional>

namespace tb::ui
{
namespace
{

constexpr auto ScriptDebounceTimerName = "EntityScriptWorkspace_DebounceTimer";

class FocusOutFlushFilter : public QObject
{
private:
  std::function<void()> m_onFocusOut;

public:
  FocusOutFlushFilter(std::function<void()> onFocusOut, QObject* parent)
    : QObject{parent}
    , m_onFocusOut{std::move(onFocusOut)}
  {
  }

protected:
  bool eventFilter(QObject* watched, QEvent* event) override
  {
    if (event && event->type() == QEvent::FocusOut && m_onFocusOut)
    {
      m_onFocusOut();
    }
    return QObject::eventFilter(watched, event);
  }
};

QString normalizeQStringLf(QString s)
{
  s.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
  s.replace(QLatin1Char{'\r'}, QLatin1Char{'\n'});
  return s;
}

} // namespace

EntityScriptWorkspace::EntityScriptWorkspace(QWidget* parent)
  : QWidget{parent}
{
  setObjectName("EntityScriptWorkspace");
  setMinimumHeight(140);

  m_tabs = new QTabWidget{this};
  m_tabs->setObjectName("EntityScriptWorkspace_Tabs");

  // Tab 0: DoomScript (.script)
  auto* scriptPage = new QWidget{m_tabs};
  m_modeBadge = new QLabel{tr("Mode: Inherit"), scriptPage};
  m_modeBadge->setObjectName("EntityScriptWorkspace_ModeBadge");
  setEmphasizedStyle(m_modeBadge);

  m_enableCustomButton = new QPushButton{tr("Enable Custom Script"), scriptPage};
  m_enableCustomButton->setObjectName("EntityScriptWorkspace_EnableCustomButton");
  m_enableCustomButton->setMinimumWidth(0);

  m_regenerateButton = new QPushButton{tr("Regenerate from Fields"), scriptPage};
  m_regenerateButton->setObjectName("EntityScriptWorkspace_RegenerateButton");
  m_regenerateButton->setMinimumWidth(0);

  auto* scriptToolbar = new QHBoxLayout{};
  scriptToolbar->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    0);
  scriptToolbar->setSpacing(LayoutConstants::NarrowHMargin);
  scriptToolbar->addWidget(m_modeBadge);
  scriptToolbar->addStretch(1);
  scriptToolbar->addWidget(m_enableCustomButton);
  scriptToolbar->addWidget(m_regenerateButton);

  m_scriptEditor = new CodeEditor{scriptPage};
  m_scriptEditor->setObjectName("EntityScriptWorkspace_ScriptEditor");
  m_scriptEditor->setSyntaxMode(SyntaxMode::DoomScript);

  auto* scriptLayout = new QVBoxLayout{scriptPage};
  scriptLayout->setContentsMargins(0, 0, 0, 0);
  scriptLayout->setSpacing(LayoutConstants::NarrowVMargin);
  scriptLayout->addLayout(scriptToolbar);
  scriptLayout->addWidget(m_scriptEditor, 1);

  // Tab 1: entityDef (.def)
  m_defEditor = new CodeEditor{m_tabs};
  m_defEditor->setObjectName("EntityScriptWorkspace_DefEditor");
  m_defEditor->setSyntaxMode(SyntaxMode::EntityDef);
  m_defEditor->setReadOnly(true);

  // Tab 2: FGD Entry (.fgd)
  m_fgdEditor = new CodeEditor{m_tabs};
  m_fgdEditor->setObjectName("EntityScriptWorkspace_FgdEditor");
  m_fgdEditor->setSyntaxMode(SyntaxMode::Fgd);
  m_fgdEditor->setReadOnly(true);

  // Tab 3: Problems
  m_problemsList = new QListWidget{m_tabs};
  m_problemsList->setObjectName("EntityScriptWorkspace_ProblemsList");

  m_tabs->addTab(scriptPage, tr("DoomScript (.script)"));
  m_tabs->addTab(m_defEditor, tr("entityDef (.def)"));
  m_tabs->addTab(m_fgdEditor, tr("FGD Entry (.fgd)"));
  m_tabs->addTab(m_problemsList, tr("Problems (0)"));

  auto* layout = new QVBoxLayout{this};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->addWidget(m_tabs);

  auto* debounceTimer = new QTimer{this};
  debounceTimer->setObjectName(QString::fromLatin1(ScriptDebounceTimerName));
  debounceTimer->setSingleShot(true);
  debounceTimer->setInterval(200);

  auto flushPendingScriptEdit = [this, debounceTimer]() {
    if (debounceTimer->isActive())
    {
      debounceTimer->stop();
      emit customScriptEdited(m_scriptEditor->toPlainText());
    }
  };

  connect(debounceTimer, &QTimer::timeout, this, [this]() {
    emit customScriptEdited(m_scriptEditor->toPlainText());
  });
  m_scriptEditor->installEventFilter(
    new FocusOutFlushFilter{flushPendingScriptEdit, this});

  connect(m_scriptEditor, &QPlainTextEdit::textChanged, this, [this, debounceTimer]() {
    if (m_settingText)
    {
      return;
    }
    if (m_scriptMode != mdl::ScriptMode::Custom)
    {
      debounceTimer->stop();
      emit customScriptEdited(m_scriptEditor->toPlainText());
    }
    else
    {
      debounceTimer->start();
    }
  });
  connect(
    m_enableCustomButton,
    &QPushButton::clicked,
    this,
    &EntityScriptWorkspace::enableCustomScriptRequested);
  connect(m_regenerateButton, &QPushButton::clicked, this, [this]() {
    requestRegenerate(true);
  });

  updateModeControls();
}

void EntityScriptWorkspace::setGeneratedCode(
  const mdl::GeneratedEntityCode& code, const mdl::ScriptMode scriptMode)
{
  m_scriptMode = scriptMode;
  updateModeControls();

  auto* debounceTimer = findChild<QTimer*>(QString::fromLatin1(ScriptDebounceTimerName));
  const bool preservePendingCustomEdit =
    debounceTimer && debounceTimer->isActive() && scriptMode == mdl::ScriptMode::Custom;

  if (!preservePendingCustomEdit)
  {
    const auto nextScript = normalizeQStringLf(QString::fromStdString(code.script));
    if (m_scriptEditor->toPlainText() != nextScript)
    {
      m_settingText = true;
      const auto cursorPos = m_scriptEditor->textCursor().position();
      m_scriptEditor->setPlainText(nextScript);
      auto cursor = m_scriptEditor->textCursor();
      cursor.setPosition(std::min(cursorPos, static_cast<int>(nextScript.size())));
      m_scriptEditor->setTextCursor(cursor);
      m_settingText = false;
    }
  }

  const auto nextDef = normalizeQStringLf(QString::fromStdString(code.def));
  if (m_defEditor->toPlainText() != nextDef)
  {
    m_defEditor->setPlainText(nextDef);
  }

  const auto nextFgd = normalizeQStringLf(QString::fromStdString(
    code.fgdMeta.empty() ? code.fgdClass : (code.fgdMeta + "\n" + code.fgdClass)));
  if (m_fgdEditor->toPlainText() != nextFgd)
  {
    m_fgdEditor->setPlainText(nextFgd);
  }

  m_problemsList->clear();
  for (const auto& problem : code.problems)
  {
    const auto prefix = problem.severity == mdl::CodeProblemSeverity::Error
                          ? QStringLiteral("[Error]")
                          : QStringLiteral("[Warning]");
    const auto fieldStr = problem.field.empty()
                            ? QString{}
                            : QStringLiteral(" (%1)").arg(QString::fromStdString(problem.field));
    m_problemsList->addItem(
      QStringLiteral("%1%2 %3")
        .arg(prefix, fieldStr, QString::fromStdString(problem.message)));
  }
  m_tabs->setTabText(3, tr("Problems (%1)").arg(code.problems.size()));
}

QTabWidget* EntityScriptWorkspace::tabWidget() const
{
  return m_tabs;
}

CodeEditor* EntityScriptWorkspace::scriptEditor() const
{
  return m_scriptEditor;
}

CodeEditor* EntityScriptWorkspace::defEditor() const
{
  return m_defEditor;
}

CodeEditor* EntityScriptWorkspace::fgdEditor() const
{
  return m_fgdEditor;
}

QListWidget* EntityScriptWorkspace::problemsList() const
{
  return m_problemsList;
}

QLabel* EntityScriptWorkspace::modeBadge() const
{
  return m_modeBadge;
}

QPushButton* EntityScriptWorkspace::regenerateButton() const
{
  return m_regenerateButton;
}

QPushButton* EntityScriptWorkspace::enableCustomButton() const
{
  return m_enableCustomButton;
}

void EntityScriptWorkspace::requestRegenerate(const bool confirmIfCustom)
{
  if (confirmIfCustom && m_scriptMode == mdl::ScriptMode::Custom)
  {
    const auto answer = QMessageBox::question(
      this,
      tr("Regenerate Script"),
      tr("Discard your custom DoomScript edits and regenerate from entity fields and "
         "capabilities?"),
      QMessageBox::Yes | QMessageBox::Cancel,
      QMessageBox::Cancel);
    if (answer != QMessageBox::Yes)
    {
      return;
    }
  }
  if (auto* debounceTimer = findChild<QTimer*>(QString::fromLatin1(ScriptDebounceTimerName)))
  {
    debounceTimer->stop();
  }
  emit regenerateFromFieldsRequested();
}

void EntityScriptWorkspace::updateModeControls()
{
  switch (m_scriptMode)
  {
  case mdl::ScriptMode::Inherit:
    m_modeBadge->setText(tr("Mode: Inherit"));
    m_enableCustomButton->setVisible(true);
    m_regenerateButton->setVisible(false);
    break;
  case mdl::ScriptMode::Generated:
    m_modeBadge->setText(tr("Mode: Generated"));
    m_enableCustomButton->setVisible(false);
    m_regenerateButton->setVisible(true);
    break;
  case mdl::ScriptMode::Custom:
    m_modeBadge->setText(tr("Mode: Custom"));
    m_enableCustomButton->setVisible(false);
    m_regenerateButton->setVisible(true);
    break;
  }
}

} // namespace tb::ui
