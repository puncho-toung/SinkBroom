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

#include "base/Notifier.h"
#include "mdl/EntityBlueprint.h"
#include "mdl/EntityCapabilityCatalog.h"

#include <string>
#include <string_view>
#include <vector>

namespace tb::mdl
{

/**
 * Pure C++20 undo/redo document model for editing a single EntityBlueprint.
 * Emits `didChangeNotifier` on every state change.
 */
class EntityEditorDocument
{
private:
  EntityBlueprint m_blueprint;
  EntityBlueprint m_savedSnapshot;
  std::vector<EntityBlueprint> m_undoStack;
  std::vector<EntityBlueprint> m_redoStack;
  bool m_isNew = false;

public:
  Notifier<> didChangeNotifier;

  EntityEditorDocument() = default;
  explicit EntityEditorDocument(EntityBlueprint blueprint, bool isNew = false);

  const EntityBlueprint& blueprint() const;
  bool modified() const;
  bool isNew() const;
  bool canUndo() const;
  bool canRedo() const;

  void reset(EntityBlueprint blueprint, bool isNew);
  void apply(EntityBlueprint nextBlueprint);
  void setCustomScript(std::string scriptText);
  void regenerateScript(
    const EntityCapabilityCatalog& catalog, std::string_view eol = "\n");

  bool undo();
  bool redo();
  void markSaved();
};

} // namespace tb::mdl
