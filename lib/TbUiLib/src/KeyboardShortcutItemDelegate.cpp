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

#include "ui/KeyboardShortcutItemDelegate.h"

#include <QAbstractProxyModel>
#include <QItemEditorFactory>

#include "ui/KeySequenceEdit.h"
#include "ui/KeyboardShortcutModel.h"

namespace tb::ui
{

KeyboardShortcutItemDelegate::KeyboardShortcutItemDelegate(
  const KeyboardShortcutModel& model, QObject* parent)
  : QStyledItemDelegate{parent}
  , m_model{model}
  , m_editorFactory{std::make_unique<QItemEditorFactory>()}
{
  m_editorFactory->registerEditor(
    QMetaType::Type::QKeySequence, new QStandardItemEditorCreator<KeySequenceEdit>{});
  setItemEditorFactory(m_editorFactory.get());
}

KeyboardShortcutItemDelegate::~KeyboardShortcutItemDelegate() = default;

QWidget* KeyboardShortcutItemDelegate::createEditor(
  QWidget* parent, const QStyleOptionViewItem& option, const QModelIndex& index) const
{
  auto* widget = QStyledItemDelegate::createEditor(parent, option, index);
  if (auto* editor = dynamic_cast<KeySequenceEdit*>(widget))
  {
    const auto maxCountVar = index.data(KeyboardShortcutModel::MaxKeySequenceCountRole);
    size_t maxCount = 4u;
    if (maxCountVar.isValid())
    {
      maxCount = static_cast<size_t>(maxCountVar.toULongLong());
    }
    else if (const auto* proxy = qobject_cast<const QAbstractProxyModel*>(index.model()))
    {
      maxCount = m_model.maxKeySequenceCount(proxy->mapToSource(index));
    }
    else
    {
      maxCount = m_model.maxKeySequenceCount(index);
    }
    editor->setMaxCount(maxCount);

    connect(
      editor,
      &KeySequenceEdit::editingFinished,
      this,
      &KeyboardShortcutItemDelegate::commitAndCloseEditor);
  }
  return widget;
}

void KeyboardShortcutItemDelegate::commitAndCloseEditor()
{
  if (auto* editor = dynamic_cast<KeySequenceEdit*>(sender()))
  {
    emit commitData(editor);
    emit closeEditor(editor);
  }
}

} // namespace tb::ui
