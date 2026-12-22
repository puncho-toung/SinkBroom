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

#include <QWidget>

#include "mdl/EntityBlueprint.h"
#include "mdl/EntityCodeGenerator.h"

#include <vector>

class QLabel;
class QListWidget;
class QPushButton;
class QTabWidget;

namespace tb::ui
{
class CodeEditor;

class EntityScriptWorkspace : public QWidget
{
  Q_OBJECT
private:
  QTabWidget* m_tabs = nullptr;
  QLabel* m_modeBadge = nullptr;
  QPushButton* m_enableCustomButton = nullptr;
  QPushButton* m_regenerateButton = nullptr;
  CodeEditor* m_scriptEditor = nullptr;
  CodeEditor* m_defEditor = nullptr;
  CodeEditor* m_fgdEditor = nullptr;
  QListWidget* m_problemsList = nullptr;

  mdl::ScriptMode m_scriptMode = mdl::ScriptMode::Inherit;
  bool m_settingText = false;

public:
  explicit EntityScriptWorkspace(QWidget* parent = nullptr);

  void setGeneratedCode(
    const mdl::GeneratedEntityCode& code, mdl::ScriptMode scriptMode);

  QTabWidget* tabWidget() const;
  CodeEditor* scriptEditor() const;
  CodeEditor* defEditor() const;
  CodeEditor* fgdEditor() const;
  QListWidget* problemsList() const;
  QLabel* modeBadge() const;
  QPushButton* regenerateButton() const;
  QPushButton* enableCustomButton() const;

  void requestRegenerate(bool confirmIfCustom = true);

signals:
  void customScriptEdited(const QString& scriptText);
  void enableCustomScriptRequested();
  void regenerateFromFieldsRequested();

private:
  void updateModeControls();
};

} // namespace tb::ui
