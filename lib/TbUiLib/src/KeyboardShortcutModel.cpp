/*
 Copyright (C) 2010 Kristian Duske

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

#include "ui/KeyboardShortcutModel.h"

#include <QBrush>
#include <QGuiApplication>
#include <QKeySequence>
#include <QPalette>

#include "base/Macros.h"
#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"
#include "ui/Action.h"
#include "ui/ActionContext.h"
#include "ui/ActionManager.h"
#include "ui/ActionMenu.h"
#include "ui/KeyboardShortcutUtils.h"
#include "ui/MapDocument.h"
#include "ui/QKeySequenceUtils.h"

#include "kd/contracts.h"
#include "kd/path_utils.h"
#include "kd/ranges/join_with_view.h"
#include "kd/ranges/to.h"

namespace tb::ui
{

KeyboardShortcutModel::KeyboardShortcutModel(
  ActionManager& actionManager, MapDocument* document, QObject* parent)
  : QAbstractTableModel{parent}
  , m_actionManager{actionManager}
  , m_document{document}
{
  initializeActions();
  updateConflicts();
}

void KeyboardShortcutModel::reset()
{
  beginResetModel();
  m_actionCache.reset();
  m_actions.clear();
  m_categories.clear();
  m_displayPaths.clear();

  initializeActions();
  m_conflicts = findConflicts(m_actions);
  endResetModel();
  emit conflictsChanged();
}

int KeyboardShortcutModel::rowCount(const QModelIndex& /* parent */) const
{
  return totalActionCount();
}

int KeyboardShortcutModel::columnCount(const QModelIndex& /* parent */) const
{
  // Shortcut, Alternative, Context, Description
  return 4;
}

QVariant KeyboardShortcutModel::headerData(
  const int section, const Qt::Orientation orientation, const int role) const
{
  if (orientation == Qt::Horizontal && role == Qt::DisplayRole)
  {
    switch (section)
    {
    case 0:
      return QString{"Description"};
    case 1:
      return QString{"Context"};
    case 2:
      return QString{"Shortcut"};
    case 3:
      return QString{"Alternative"};
    }
  }
  return QVariant{};
}

QVariant KeyboardShortcutModel::data(const QModelIndex& index, const int role) const
{
  if (!checkIndex(index))
  {
    return QVariant{};
  }

  if (role == Qt::DisplayRole || role == Qt::EditRole)
  {
    const auto row = static_cast<size_t>(index.row());
    const auto& actionInfo = this->actionInfo(index.row());

    switch (index.column())
    {
    case 0:
      return m_displayPaths[row];
    case 1:
      return QString::fromStdString(actionContextName(actionInfo.actionContext()));
    case 2: {
      auto& prefs = PreferenceManager::instance();
      const auto& keyboardShortcuts =
        prefs.getPendingValue(actionInfo.keyboardShortcutPreference());
      return QVariant::fromValue(
        !keyboardShortcuts.empty() ? toQKeySequence(keyboardShortcuts[0])
                                   : QKeySequence{});
    }
    case 3: {
      auto& prefs = PreferenceManager::instance();
      const auto& keyboardShortcuts =
        prefs.getPendingValue(actionInfo.keyboardShortcutPreference());
      return QVariant::fromValue(
        keyboardShortcuts.size() > 1 ? toQKeySequence(keyboardShortcuts[1])
                                     : QKeySequence{});
    }
    }
  }

  if (role == Qt::ForegroundRole && hasConflicts(index))
  {
    const bool lightBase =
      QGuiApplication::palette().color(QPalette::Base).lightness() >= 128;
    return QBrush{lightBase ? QColor{155, 20, 32} : QColor{Qt::red}};
  }

  if (role == ConflictRole)
  {
    // Encode the row's original position into the sort value so that resorting a single
    // row (e.g. when a conflict is resolved) reinserts it at the correct position instead
    // of just at the end of its group: QSortFilterProxyModel's incremental resort finds
    // the new position via binary search against the current proxy order, which only
    // lands on the correct spot if lessThan() defines a strict total order, i.e. no two
    // rows compare equal.
    return hasConflicts(index) ? index.row() : totalActionCount() + index.row();
  }

  if (role == CategoryRole)
  {
    return static_cast<int>(m_categories[static_cast<size_t>(index.row())]);
  }

  if (role == MaxKeySequenceCountRole)
  {
    return static_cast<qulonglong>(maxKeySequenceCount(index));
  }

  return QVariant{};
}

bool KeyboardShortcutModel::setData(
  const QModelIndex& index, const QVariant& value, const int role)
{
  if (!checkIndex(index) || role != Qt::EditRole)
  {
    return false;
  }

  auto& prefs = PreferenceManager::instance();

  // We take a copy here on purpose in order to set the key further below.
  auto& actionInfo = this->actionInfo(index.row());
  auto keyboardShortcuts = prefs.getPendingValue(actionInfo.keyboardShortcutPreference());
  const auto keySequence = value.value<QKeySequence>();
  if (!isSupportedShortcut(keySequence))
  {
    return false;
  }

  switch (index.column())
  {
  case 2:
    if (keyboardShortcuts.empty())
    {
      keyboardShortcuts.emplace_back();
    }
    keyboardShortcuts[0] = fromQKeySequence(keySequence);
    break;
  case 3:
    if (keyboardShortcuts.empty())
    {
      keyboardShortcuts.emplace_back();
    }
    if (keyboardShortcuts.size() == 1)
    {
      keyboardShortcuts.emplace_back();
    }
    keyboardShortcuts[1] = fromQKeySequence(keySequence);
    break;
  default:
    break;
  }

  prefs.set(actionInfo.keyboardShortcutPreference(), std::move(keyboardShortcuts));

  updateConflicts();

  emit dataChanged(index, index, {Qt::DisplayRole, role});
  return true;
}

Qt::ItemFlags KeyboardShortcutModel::flags(const QModelIndex& index) const
{
  if (!checkIndex(index))
  {
    return Qt::ItemIsEnabled;
  }

  switch (index.column())
  {
  case 2:
  case 3:
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable;
  default:
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable;
  }
}

size_t KeyboardShortcutModel::maxKeySequenceCount(const QModelIndex& index) const
{
  if (checkIndex(index))
  {
    switch (actionInfo(index.row()).type())
    {
    case ActionInfoType::Menu:
    case ActionInfoType::View:
    case ActionInfoType::Tag:
    case ActionInfoType::EntityDefinition:
      return 4;
    case ActionInfoType::Key:
      return 1;
      switchDefault();
    }
  }

  return 0;
}

bool KeyboardShortcutModel::hasConflicts() const
{
  return !m_conflicts.empty();
}

bool KeyboardShortcutModel::hasConflicts(const QModelIndex& index) const
{
  if (!checkIndex(index))
  {
    return false;
  }

  return m_conflicts.count(size_t(index.row())) > 0u;
}

size_t KeyboardShortcutModel::conflictCountForCategory(
  const ShortcutCategory category) const
{
  if (category == ShortcutCategory::All)
  {
    return m_conflicts.size();
  }

  size_t count = 0u;
  for (const auto row : m_conflicts)
  {
    if (row < m_categories.size() && m_categories[row] == category)
    {
      ++count;
    }
  }
  return count;
}

void KeyboardShortcutModel::initializeActions()
{
  initializeMenuActions();
  initializeViewActions();
  initializeKeys();
  if (m_document)
  {
    m_actionCache = std::make_unique<MapDocumentActionCache>(*m_document);

    initializeTagActions();
    initializeEntityDefinitionActions();
  }

  std::ranges::stable_sort(m_actions);

  m_categories.clear();
  m_displayPaths.clear();
  m_categories.reserve(m_actions.size());
  m_displayPaths.reserve(m_actions.size());
  for (const auto& info : m_actions)
  {
    m_categories.push_back(classifyShortcutCategory(info));
    m_displayPaths.push_back(QString::fromStdString(
      info.displayPath() | std::views::transform([](const auto& e) { return e.string(); })
      | kdl::views::join_with(std::string{" » "}) | kdl::ranges::to<std::string>()));
  }
}

void KeyboardShortcutModel::initializeMenuActions()
{
  auto currentPath = std::filesystem::path{};
  m_actionManager.visitMainMenu(kdl::overload(
    [](const MenuSeparator&) {},
    [&](const MenuAction& actionItem) {
      m_actions.emplace_back(
        ActionInfoType::Menu,
        currentPath / kdl::parse_utf8_path(actionItem.action.label()),
        actionItem.action.actionContext(),
        actionItem.action.preference(),
        actionItem.action.shortcutCategory());
    },
    [&](const auto& thisLambda, const Menu& menu) {
      currentPath = currentPath / menu.name;
      menu.visitEntries(thisLambda);
      currentPath = currentPath.parent_path();
    }));
}

void KeyboardShortcutModel::initializeViewActions()
{
  m_actionManager.visitMapViewActions([&](Action& action) {
    m_actions.emplace_back(
      ActionInfoType::View,
      "Map View" / kdl::parse_utf8_path(action.label()),
      action.actionContext(),
      action.preference(),
      action.shortcutCategory());
  });
}

void KeyboardShortcutModel::initializeKeys()
{
  m_actions.emplace_back(
    ActionInfoType::Key,
    std::filesystem::path{"Map View"} / "Fly Forward",
    ActionContext::FlyMode,
    Preferences::CameraFlyForward);
  m_actions.emplace_back(
    ActionInfoType::Key,
    std::filesystem::path{"Map View"} / "Fly Left",
    ActionContext::FlyMode,
    Preferences::CameraFlyLeft);
  m_actions.emplace_back(
    ActionInfoType::Key,
    std::filesystem::path{"Map View"} / "Fly Backward",
    ActionContext::FlyMode,
    Preferences::CameraFlyBackward);
  m_actions.emplace_back(
    ActionInfoType::Key,
    std::filesystem::path{"Map View"} / "Fly Right",
    ActionContext::FlyMode,
    Preferences::CameraFlyRight);
  m_actions.emplace_back(
    ActionInfoType::Key,
    std::filesystem::path{"Map View"} / "Fly Up",
    ActionContext::FlyMode,
    Preferences::CameraFlyUp);
  m_actions.emplace_back(
    ActionInfoType::Key,
    std::filesystem::path{"Map View"} / "Fly Down",
    ActionContext::FlyMode,
    Preferences::CameraFlyDown);
}

void KeyboardShortcutModel::initializeTagActions()
{
  contract_pre(m_actionCache);

  m_actionCache->visitTagActions(m_actionManager, [&](Action& action) {
    m_actions.emplace_back(
      ActionInfoType::Tag,
      "Tags" / kdl::parse_utf8_path(action.label()),
      action.actionContext(),
      action.preference());
  });
}

void KeyboardShortcutModel::initializeEntityDefinitionActions()
{
  contract_pre(m_actionCache);

  m_actionCache->visitEntityDefinitionActions(m_actionManager, [&](Action& action) {
    m_actions.emplace_back(
      ActionInfoType::EntityDefinition,
      "Entity Definitions" / kdl::parse_utf8_path(action.label()),
      action.actionContext(),
      action.preference());
  });
}

void KeyboardShortcutModel::updateConflicts()
{
  auto changedRows = std::exchange(m_conflicts, findConflicts(m_actions));

  // Notify rows that either gained or lost conflict status, so the sort proxy re-queries
  // ConflictRole for them and moves them accordingly.
  changedRows.insert(m_conflicts.begin(), m_conflicts.end());

  for (const auto& row : changedRows)
  {
    const auto leftIndex = createIndex(int(row), 0);
    const auto rightIndex = createIndex(int(row), columnCount({}) - 1);
    emit dataChanged(
      leftIndex, rightIndex, {Qt::DisplayRole, Qt::ForegroundRole, ConflictRole});
  }

  emit conflictsChanged();
}

const ActionInfo& KeyboardShortcutModel::actionInfo(const int index) const
{
  contract_pre(index < totalActionCount());

  return m_actions[static_cast<size_t>(index)];
}

int KeyboardShortcutModel::totalActionCount() const
{
  return static_cast<int>(m_actions.size());
}

bool KeyboardShortcutModel::checkIndex(const QModelIndex& index) const
{
  return index.isValid() && index.column() < 4 && index.row() < totalActionCount();
}

} // namespace tb::ui
