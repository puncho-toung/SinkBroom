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

#include "mdl/EntityEditorDocument.h"

#include "mdl/EntityScriptWriter.h"

namespace tb::mdl
{
namespace
{

constexpr size_t MaxUndoStackEntries = 200u;

bool differsOnlyInScript(const EntityBlueprint& a, const EntityBlueprint& b)
{
  return a.kind == b.kind && a.name == b.name && a.bases == b.bases
         && a.description == b.description && a.color == b.color && a.size == b.size
         && a.modelExpression == b.modelExpression
         && a.extraHeaderAttributes == b.extraHeaderAttributes
         && a.properties == b.properties && a.capabilities == b.capabilities
         && a.defOnlyKeyValues == b.defOnlyKeyValues && a.defFile == b.defFile
         && a.scriptFile == b.scriptFile;
}

} // namespace

EntityEditorDocument::EntityEditorDocument(EntityBlueprint blueprint, const bool isNew)
  : m_blueprint{std::move(blueprint)}
  , m_savedSnapshot{m_blueprint}
  , m_isNew{isNew}
{
}

const EntityBlueprint& EntityEditorDocument::blueprint() const
{
  return m_blueprint;
}

bool EntityEditorDocument::modified() const
{
  return m_isNew || !(m_blueprint == m_savedSnapshot);
}

bool EntityEditorDocument::isNew() const
{
  return m_isNew;
}

bool EntityEditorDocument::canUndo() const
{
  return !m_undoStack.empty();
}

bool EntityEditorDocument::canRedo() const
{
  return !m_redoStack.empty();
}

void EntityEditorDocument::reset(EntityBlueprint blueprint, const bool isNew)
{
  m_blueprint = std::move(blueprint);
  m_savedSnapshot = m_blueprint;
  m_undoStack.clear();
  m_redoStack.clear();
  m_isNew = isNew;
  didChangeNotifier();
}

void EntityEditorDocument::apply(EntityBlueprint nextBlueprint)
{
  if (nextBlueprint == m_blueprint)
  {
    return;
  }
  m_undoStack.push_back(std::move(m_blueprint));
  if (m_undoStack.size() > MaxUndoStackEntries)
  {
    m_undoStack.erase(
      m_undoStack.begin(),
      m_undoStack.begin()
        + static_cast<std::ptrdiff_t>(m_undoStack.size() - MaxUndoStackEntries));
  }
  m_blueprint = std::move(nextBlueprint);
  m_redoStack.clear();
  didChangeNotifier();
}

void EntityEditorDocument::setCustomScript(std::string scriptText)
{
  auto next = m_blueprint;
  next.script.mode = ScriptMode::Custom;
  next.script.customText = std::move(scriptText);
  if (next.script.objectName.empty())
  {
    next.script.objectName = next.name;
  }
  if (next == m_blueprint)
  {
    return;
  }

  // Coalesce consecutive custom-script edits into a single undo step
  if (
    m_blueprint.script.mode == ScriptMode::Custom && m_redoStack.empty()
    && !m_undoStack.empty() && differsOnlyInScript(m_undoStack.back(), m_blueprint))
  {
    m_blueprint = std::move(next);
    didChangeNotifier();
    return;
  }

  apply(std::move(next));
}

void EntityEditorDocument::regenerateScript(
  const EntityCapabilityCatalog& catalog, const std::string_view eol)
{
  auto next = m_blueprint;
  next.script.mode = ScriptMode::Generated;
  if (next.script.objectName.empty())
  {
    next.script.objectName = next.name;
  }
  const auto generated = writeMonsterScript(next, catalog, eol);
  next.script.customText = generated.text;
  apply(std::move(next));
}

bool EntityEditorDocument::undo()
{
  if (m_undoStack.empty())
  {
    return false;
  }
  m_redoStack.push_back(std::move(m_blueprint));
  m_blueprint = std::move(m_undoStack.back());
  m_undoStack.pop_back();
  didChangeNotifier();
  return true;
}

bool EntityEditorDocument::redo()
{
  if (m_redoStack.empty())
  {
    return false;
  }
  m_undoStack.push_back(std::move(m_blueprint));
  m_blueprint = std::move(m_redoStack.back());
  m_redoStack.pop_back();
  didChangeNotifier();
  return true;
}

void EntityEditorDocument::markSaved()
{
  m_savedSnapshot = m_blueprint;
  m_isNew = false;
  didChangeNotifier();
}

} // namespace tb::mdl
