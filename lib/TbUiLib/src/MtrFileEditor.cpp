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

#include "ui/MtrFileEditor.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTextCursor>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QVariant>

#include "base/Error.h"
#include "base/Logger.h"
#include "gl/Material.h"
#include "gl/MaterialManager.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/GameManager.h"
#include "mdl/IdTech4MaterialName.h"
#include "mdl/Map.h"
#include "mdl/Map_Assets.h"
#include "mdl/MaterialAssembler.h"
#include "mdl/MaterialKeywords.h"
#include "ui/AppController.h"
#include "ui/BorderLine.h"
#include "ui/FixedWidthFont.h"
#include "ui/HotspotEditorRegistry.h"
#include "ui/MapDocument.h"
#include "ui/MapWindow.h"
#include "ui/MaterialBrowserScope.h"
#include "ui/MaterialBrowserView.h"
#include "ui/QPathUtils.h"
#include "ui/QStyleUtils.h"
#include "ui/SearchBox.h"
#include "ui/Splitter.h"
#include "ui/TextureDocWindow.h"
#include "ui/ViewConstants.h"

#include "kd/string_compare.h"
#include "kd/string_format.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <unordered_map>
#include <utility>
#include <variant>

namespace tb::ui
{
namespace
{

struct OpenEditorEntry
{
  const MapDocument* document = nullptr;
  std::string canonicalPathKey;
  QPointer<MtrFileEditor> editor;
};

std::vector<OpenEditorEntry>& openEditors()
{
  static auto entries = std::vector<OpenEditorEntry>{};
  return entries;
}

void pruneDeadEditors()
{
  auto& entries = openEditors();
  entries.erase(
    std::remove_if(
      entries.begin(),
      entries.end(),
      [](const auto& entry) { return entry.editor.isNull(); }),
    entries.end());
}

std::string normalizeToLf(const std::string_view text)
{
  auto out = std::string{};
  out.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i)
  {
    if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n')
    {
      continue;
    }
    out.push_back(text[i]);
  }
  return out;
}

bool isIncompleteNumberArg(const std::string_view trimmed)
{
  if (trimmed.empty())
  {
    return false;
  }
  if (trimmed.back() == ',')
  {
    return true;
  }
  const auto sep = trimmed.find_last_of(" \t,");
  const auto lastTok =
    (sep == std::string_view::npos) ? trimmed : trimmed.substr(sep + 1u);
  if (lastTok.empty())
  {
    return true;
  }
  if (
    lastTok == "+" || lastTok == "-" || lastTok == "." || lastTok == "+."
    || lastTok == "-.")
  {
    return true;
  }
  return lastTok.back() == '+' || lastTok.back() == '-';
}

void removeTemporaryComboItems(QComboBox* combo)
{
  if (!combo)
  {
    return;
  }
  for (int idx = combo->count() - 1; idx >= 0; --idx)
  {
    if (combo->itemData(idx, Qt::UserRole).toBool())
    {
      combo->removeItem(idx);
    }
  }
}

QString sanitizeObjectNameSegment(const std::string_view text)
{
  auto out = std::string{};
  out.reserve(text.size());
  for (const char ch : text)
  {
    const auto u = static_cast<unsigned char>(ch);
    if (std::isalnum(u) || ch == '_')
    {
      out.push_back(ch);
    }
    else
    {
      out.push_back('_');
    }
  }
  return QString::fromStdString(out);
}

std::string suggestDuplicateName(
  const std::string_view sourceDeclPath, const std::string_view mtrText)
{
  auto base = std::string{sourceDeclPath};
  // Normalize segments so the suggestion passes validateNewMaterialDeclPath
  auto normalized = std::string{};
  size_t pos = 0;
  while (pos <= base.size())
  {
    const auto slash = base.find('/', pos);
    const auto seg = (slash == std::string::npos)
                       ? std::string_view{base}.substr(pos)
                       : std::string_view{base}.substr(pos, slash - pos);
    const auto clean = mdl::sanitizeMaterialIdentifier(seg);
    if (!clean.empty())
    {
      if (!normalized.empty())
      {
        normalized.push_back('/');
      }
      normalized.append(clean);
    }
    if (slash == std::string::npos)
    {
      break;
    }
    pos = slash + 1;
  }
  if (normalized.empty())
  {
    normalized = "textures/material";
  }

  auto candidate = normalized + "_copy";
  if (!mdl::materialDeclText(mtrText, candidate).has_value())
  {
    return candidate;
  }
  for (int suffix = 2; suffix < 1000; ++suffix)
  {
    candidate = normalized + "_copy_" + std::to_string(suffix);
    if (!mdl::materialDeclText(mtrText, candidate).has_value())
    {
      return candidate;
    }
  }
  return normalized + "_copy";
}

std::string suggestNewMaterialPrefix(const std::string_view currentDeclPath)
{
  if (!currentDeclPath.empty())
  {
    if (const auto slash = currentDeclPath.rfind('/'); slash != std::string_view::npos)
    {
      auto prefix = std::string{};
      size_t pos = 0;
      const auto dirPart = currentDeclPath.substr(0, slash);
      while (pos <= dirPart.size())
      {
        const auto next = dirPart.find('/', pos);
        const auto seg = (next == std::string_view::npos)
                           ? dirPart.substr(pos)
                           : dirPart.substr(pos, next - pos);
        const auto clean = mdl::sanitizeMaterialIdentifier(seg);
        if (!clean.empty())
        {
          if (!prefix.empty())
          {
            prefix.push_back('/');
          }
          prefix.append(clean);
        }
        if (next == std::string_view::npos)
        {
          break;
        }
        pos = next + 1;
      }
      if (!prefix.empty())
      {
        return prefix + "/";
      }
    }
  }
  return "textures/";
}

} // namespace

MtrFileEditor::MtrFileEditor(
  AppController& appController,
  MapDocument& document,
  std::filesystem::path declFile,
  std::filesystem::path diskPath,
  QWidget* parent)
  : QWidget{parent, Qt::Window}
  , m_appController{appController}
  , m_document{document}
  , m_declFile{std::move(declFile)}
  , m_diskPath{std::move(diskPath)}
{
  setObjectName("MtrFileEditor");
  setWindowIconTB(this);
  resize(960, 680);

  m_textSyncTimer = new QTimer{this};
  m_textSyncTimer->setObjectName("MtrFileEditor_TextSyncTimer");
  m_textSyncTimer->setSingleShot(true);
  m_textSyncTimer->setInterval(150);
  connect(m_textSyncTimer, &QTimer::timeout, this, &MtrFileEditor::syncKeywordControlsFromText);

  createGui();
  loadKeywordConfig();
  rebuildKeywordControls();
  connectObservers();
  reloadFileFromDisk();
  updateWindowTitle();

  pruneDeadEditors();
  openEditors().push_back(OpenEditorEntry{
    &m_document, HotspotEditorRegistry::canonicalKey(m_diskPath), this});
}

MtrFileEditor::~MtrFileEditor()
{
  auto& entries = openEditors();
  entries.erase(
    std::remove_if(
      entries.begin(),
      entries.end(),
      [this](const auto& entry) { return entry.editor.data() == this; }),
    entries.end());
}

MtrFileEditor* MtrFileEditor::openOrRaise(
  AppController& appController,
  MapDocument& document,
  const std::filesystem::path& declFile,
  const std::filesystem::path& diskPath,
  QWidget* parentWindow)
{
  pruneDeadEditors();
  const auto key = HotspotEditorRegistry::canonicalKey(diskPath);
  for (const auto& entry : openEditors())
  {
    if (
      entry.document == &document && entry.canonicalPathKey == key && entry.editor
      && !entry.editor->isClosing())
    {
      entry.editor->show();
      entry.editor->raise();
      entry.editor->activateWindow();
      return entry.editor.data();
    }
  }

  auto* editor =
    new MtrFileEditor{appController, document, declFile, diskPath, parentWindow};
  editor->setAttribute(Qt::WA_DeleteOnClose);
  editor->show();
  editor->raise();
  editor->activateWindow();
  return editor;
}

std::vector<MtrFileEditor*> MtrFileEditor::editorsForDocument(const MapDocument* document)
{
  pruneDeadEditors();
  auto result = std::vector<MtrFileEditor*>{};
  for (const auto& entry : openEditors())
  {
    if (entry.document == document && entry.editor)
    {
      result.push_back(entry.editor.data());
    }
  }
  return result;
}

const std::filesystem::path& MtrFileEditor::declFile() const
{
  return m_declFile;
}

const std::filesystem::path& MtrFileEditor::diskPath() const
{
  return m_diskPath;
}

const std::string& MtrFileEditor::currentDeclName() const
{
  return m_currentDeclName;
}

bool MtrFileEditor::isDirty() const
{
  return m_dirty;
}

bool MtrFileEditor::isClosing() const
{
  return m_closing;
}

MaterialBrowserView* MtrFileEditor::browserView() const
{
  return m_view;
}

bool MtrFileEditor::selectMaterial(const gl::Material* material)
{
  if (!material)
  {
    if (!confirmDiscardChanges())
    {
      syncBrowserSelection();
      return false;
    }
    clearEditorSelection();
    return true;
  }

  auto declName = resolveDeclNameForMaterial(*material, m_loadedFileText);
  if (declName.empty() && !m_dirty)
  {
    if (auto diskRes = mdl::readMtrTextFile(m_diskPath); diskRes.is_success())
    {
      m_loadedFileText = std::move(diskRes).value();
      updateDeclSelector();
      declName = resolveDeclNameForMaterial(*material, m_loadedFileText);
    }
  }
  if (declName.empty())
  {
    setStatusMessage(
      tr("Could not find declaration for '%1' in %2.")
        .arg(QString::fromStdString(material->name()))
        .arg(pathAsQString(m_diskPath.filename())),
      true);
    return false;
  }

  return selectDeclByName(declName);
}

bool MtrFileEditor::selectDeclByName(const std::string& declName)
{
  if (
    !m_currentDeclName.empty()
    && mdl::canonicalIdTech4DeclName(m_currentDeclName)
         == mdl::canonicalIdTech4DeclName(declName))
  {
    syncBrowserSelection();
    return true;
  }

  if (!confirmDiscardChanges())
  {
    syncBrowserSelection();
    return false;
  }

  if (!mdl::materialDeclText(m_loadedFileText, declName).has_value())
  {
    // Re-read from disk in case the file changed externally while clean.
    if (auto diskRes = mdl::readMtrTextFile(m_diskPath); diskRes.is_success())
    {
      m_loadedFileText = std::move(diskRes).value();
    }
  }

  if (!mdl::materialDeclText(m_loadedFileText, declName).has_value())
  {
    setStatusMessage(
      tr("Material '%1' was not found in %2.")
        .arg(QString::fromStdString(declName))
        .arg(pathAsQString(m_diskPath.filename())),
      true);
    return false;
  }

  loadDeclIntoEditor(declName);
  syncBrowserSelection();
  return true;
}

bool MtrFileEditor::saveCurrentMaterial(const bool interactive)
{
  if (m_currentDeclName.empty() || !m_textEdit)
  {
    return false;
  }

  if (m_textSyncTimer && m_textSyncTimer->isActive())
  {
    m_textSyncTimer->stop();
    syncKeywordControlsFromText();
  }

  const auto editedText = m_textEdit->toPlainText().toStdString();
  if (auto validRes = mdl::validateEditedMaterialDecl(m_currentDeclName, editedText);
      validRes.is_error())
  {
    setStatusMessage(
      QString::fromStdString(std::get<Error>(validRes.error()).msg), true);
    return false;
  }

  auto diskRes = mdl::readMtrTextFile(m_diskPath);
  if (diskRes.is_error())
  {
    setStatusMessage(
      QString::fromStdString(std::get<Error>(diskRes.error()).msg), true);
    return false;
  }

  if (diskRes.value() != m_loadedFileText)
  {
    setStatusMessage(
      tr("'%1' has changed on disk since it was loaded; reload before saving.")
        .arg(pathAsQString(m_diskPath.filename())),
      true);
    if (interactive)
    {
      const auto choice = QMessageBox::question(
        this,
        tr("File Changed on Disk"),
        tr("'%1' has changed on disk since it was loaded.\n\n"
           "Reload the file from disk? Your unsaved edits to '%2' will be discarded.")
          .arg(pathAsQString(m_diskPath.filename()))
          .arg(QString::fromStdString(m_currentDeclName)),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
      if (choice == QMessageBox::Yes)
      {
        reloadFileFromDisk(m_currentDeclName);
      }
    }
    return false;
  }

  const auto updatedFileText =
    mdl::upsertMaterialDecl(m_loadedFileText, m_currentDeclName, editedText);
  if (auto writeRes = mdl::writeMtrTextFileAtomic(m_diskPath, updatedFileText);
      writeRes.is_error())
  {
    setStatusMessage(
      QString::fromStdString(std::get<Error>(writeRes.error()).msg), true);
    return false;
  }

  m_loadedFileText = updatedFileText;
  if (const auto freshDecl = mdl::materialDeclText(m_loadedFileText, m_currentDeclName))
  {
    m_loadedDeclText = *freshDecl;
    m_loadedDeclTextLf = normalizeToLf(m_loadedDeclText);
  }
  else
  {
    m_loadedDeclText = editedText;
    m_loadedDeclTextLf = normalizeToLf(editedText);
  }

  m_dirty = false;
  syncKeywordControlsFromText();
  updateActionStates();
  updateWindowTitle();
  setStatusMessage(
    tr("Saved '%1' to %2.")
      .arg(QString::fromStdString(m_currentDeclName))
      .arg(pathAsQString(m_diskPath.filename())),
    false);

  mdl::reloadMaterial(m_document.map(), m_diskPath, m_currentDeclName);
  return true;
}

void MtrFileEditor::revertCurrentMaterial()
{
  if (m_currentDeclName.empty())
  {
    return;
  }

  if (auto diskRes = mdl::readMtrTextFile(m_diskPath); diskRes.is_success())
  {
    m_loadedFileText = std::move(diskRes).value();
  }

  if (mdl::materialDeclText(m_loadedFileText, m_currentDeclName).has_value())
  {
    loadDeclIntoEditor(m_currentDeclName);
    setStatusMessage(tr("Reverted to text on disk."), false);
  }
  else
  {
    clearEditorSelection();
    setStatusMessage(
      tr("Material was removed from '%1' on disk.")
        .arg(pathAsQString(m_diskPath.filename())),
      true);
  }
}

bool MtrFileEditor::createNewMaterial(const std::string& newDeclPath)
{
  if (!confirmDiscardChanges())
  {
    return false;
  }

  auto diskRes = mdl::readMtrTextFile(m_diskPath);
  if (diskRes.is_error())
  {
    setStatusMessage(
      QString::fromStdString(std::get<Error>(diskRes.error()).msg), true);
    return false;
  }
  m_loadedFileText = std::move(diskRes).value();

  auto validNameRes = mdl::validateNewMaterialDeclPath(newDeclPath);
  if (validNameRes.is_error())
  {
    setStatusMessage(
      QString::fromStdString(std::get<Error>(validNameRes.error()).msg), true);
    return false;
  }
  const auto cleanName = validNameRes.value();

  auto updatedRes = mdl::addNewMaterialToMtrText(m_loadedFileText, cleanName);
  if (updatedRes.is_error())
  {
    setStatusMessage(
      QString::fromStdString(std::get<Error>(updatedRes.error()).msg), true);
    return false;
  }

  if (auto writeRes = mdl::writeMtrTextFileAtomic(m_diskPath, updatedRes.value());
      writeRes.is_error())
  {
    setStatusMessage(
      QString::fromStdString(std::get<Error>(writeRes.error()).msg), true);
    return false;
  }

  m_loadedFileText = std::move(updatedRes).value();
  loadDeclIntoEditor(cleanName);
  setStatusMessage(
    tr("Created '%1' in %2.")
      .arg(QString::fromStdString(cleanName))
      .arg(pathAsQString(m_diskPath.filename())),
    false);

  mdl::reloadMaterial(m_document.map(), m_diskPath, cleanName);
  return true;
}

bool MtrFileEditor::duplicateCurrentMaterial(const std::string& newDeclPath)
{
  if (m_currentDeclName.empty())
  {
    return false;
  }
  if (!confirmDiscardChanges())
  {
    return false;
  }

  auto diskRes = mdl::readMtrTextFile(m_diskPath);
  if (diskRes.is_error())
  {
    setStatusMessage(
      QString::fromStdString(std::get<Error>(diskRes.error()).msg), true);
    return false;
  }
  m_loadedFileText = std::move(diskRes).value();

  auto validNameRes = mdl::validateNewMaterialDeclPath(newDeclPath);
  if (validNameRes.is_error())
  {
    setStatusMessage(
      QString::fromStdString(std::get<Error>(validNameRes.error()).msg), true);
    return false;
  }
  const auto cleanName = validNameRes.value();

  auto updatedRes =
    mdl::duplicateMaterialInMtrText(m_loadedFileText, m_currentDeclName, cleanName);
  if (updatedRes.is_error())
  {
    setStatusMessage(
      QString::fromStdString(std::get<Error>(updatedRes.error()).msg), true);
    return false;
  }

  if (auto writeRes = mdl::writeMtrTextFileAtomic(m_diskPath, updatedRes.value());
      writeRes.is_error())
  {
    setStatusMessage(
      QString::fromStdString(std::get<Error>(writeRes.error()).msg), true);
    return false;
  }

  m_loadedFileText = std::move(updatedRes).value();
  loadDeclIntoEditor(cleanName);
  setStatusMessage(
    tr("Duplicated to '%1' in %2.")
      .arg(QString::fromStdString(cleanName))
      .arg(pathAsQString(m_diskPath.filename())),
    false);

  mdl::reloadMaterial(m_document.map(), m_diskPath, cleanName);
  return true;
}

bool MtrFileEditor::deleteCurrentMaterial(const bool confirmPrompt)
{
  if (m_currentDeclName.empty())
  {
    return false;
  }

  const auto targetName = m_currentDeclName;
  if (confirmPrompt)
  {
    const auto choice = QMessageBox::question(
      this,
      tr("Delete Material"),
      tr("Delete material '%1' from '%2'?\n\n"
         "Image files on disk will stay untouched. Maps using this material will show it "
         "as missing.")
        .arg(QString::fromStdString(targetName))
        .arg(pathAsQString(m_diskPath.filename())),
      QMessageBox::Yes | QMessageBox::Cancel,
      QMessageBox::Cancel);
    if (choice != QMessageBox::Yes)
    {
      return false;
    }
  }

  auto diskRes = mdl::readMtrTextFile(m_diskPath);
  if (diskRes.is_error())
  {
    setStatusMessage(
      QString::fromStdString(std::get<Error>(diskRes.error()).msg), true);
    return false;
  }
  m_loadedFileText = std::move(diskRes).value();

  auto updatedRes = mdl::deleteMaterialFromMtrText(m_loadedFileText, targetName);
  if (updatedRes.is_error())
  {
    setStatusMessage(
      QString::fromStdString(std::get<Error>(updatedRes.error()).msg), true);
    return false;
  }

  if (auto writeRes = mdl::writeMtrTextFileAtomic(m_diskPath, updatedRes.value());
      writeRes.is_error())
  {
    setStatusMessage(
      QString::fromStdString(std::get<Error>(writeRes.error()).msg), true);
    return false;
  }

  m_loadedFileText = std::move(updatedRes).value();
  clearEditorSelection();

  const auto remaining = mdl::listMaterialDeclNames(m_loadedFileText);
  if (!remaining.empty())
  {
    loadDeclIntoEditor(remaining.front());
  }

  setStatusMessage(
    tr("Deleted '%1' from %2.")
      .arg(QString::fromStdString(targetName))
      .arg(pathAsQString(m_diskPath.filename())),
    false);

  mdl::reloadMaterialCollections(m_document.map());
  return true;
}

bool MtrFileEditor::moveCurrentMaterialToFile(const std::filesystem::path& targetMtrPath)
{
  if (m_currentDeclName.empty())
  {
    return false;
  }
  if (!confirmDiscardChanges())
  {
    return false;
  }

  const auto targetName = m_currentDeclName;
  if (auto moveRes =
        mdl::moveMaterialBetweenMtrFiles(m_diskPath, targetMtrPath, targetName);
      moveRes.is_error())
  {
    setStatusMessage(
      QString::fromStdString(std::get<Error>(moveRes.error()).msg), true);
    return false;
  }

  if (auto diskRes = mdl::readMtrTextFile(m_diskPath); diskRes.is_success())
  {
    m_loadedFileText = std::move(diskRes).value();
  }

  clearEditorSelection();
  const auto remaining = mdl::listMaterialDeclNames(m_loadedFileText);
  if (!remaining.empty())
  {
    loadDeclIntoEditor(remaining.front());
  }

  setStatusMessage(
    tr("Moved '%1' to %2.")
      .arg(QString::fromStdString(targetName))
      .arg(pathAsQString(targetMtrPath.filename())),
    false);

  mdl::reloadMaterial(m_document.map(), targetMtrPath, targetName, m_diskPath);
  return true;
}

void MtrFileEditor::openCurrentInAssembler()
{
  if (m_currentDeclName.empty())
  {
    return;
  }
  if (!confirmDiscardChanges())
  {
    return;
  }

  auto* win =
    HotspotEditorRegistry::instance().activeMaterialAssemblerWindow(&m_document);
  const auto createdNew = (win == nullptr);
  if (createdNew)
  {
    HotspotLibraryController* libCtrl = nullptr;
    for (auto* w = parentWidget(); w != nullptr; w = w->parentWidget())
    {
      if (auto* mapWin = qobject_cast<MapWindow*>(w))
      {
        libCtrl = mapWin->hotspotLibraryController();
        break;
      }
    }
    win = new TextureDocWindow{m_appController, m_document, libCtrl, nullptr};
  }
  else
  {
    win->show();
    win->raise();
    win->activateWindow();
  }

  if (!win->openMaterialInAssembler(m_diskPath, m_currentDeclName))
  {
    if (createdNew)
    {
      delete win;
    }
    return;
  }

  if (createdNew)
  {
    win->show();
    win->raise();
    win->activateWindow();
  }
}

void MtrFileEditor::closeEvent(QCloseEvent* event)
{
  if (m_closing)
  {
    event->accept();
    return;
  }
  if (!m_forceClose && !confirmDiscardChanges())
  {
    event->ignore();
    return;
  }
  m_closing = true;
  event->accept();
}

void MtrFileEditor::createGui()
{
  // ==================== LEFT PANE ====================
  auto* leftPane = new QWidget{};
  leftPane->setObjectName("MtrFileEditor_LeftPane");

  m_searchBox = createSearchBox();
  m_searchBox->setObjectName("MtrFileEditor_SearchBox");
  m_searchBox->setPlaceholderText(tr("Search materials..."));
  connect(m_searchBox, &QLineEdit::textChanged, this, [this](const QString& text) {
    if (m_view)
    {
      m_view->setFilterText(text.toStdString());
    }
  });

  m_scrollBar = new QScrollBar{Qt::Vertical};
  m_scrollBar->setObjectName("MtrFileEditor_ScrollBar");

  m_view = new MaterialBrowserView{
    m_appController, m_scrollBar, m_document, MaterialBrowserScope::All};
  m_view->setObjectName("MtrFileEditor_BrowserView");
  m_view->setDeclFileFilter(m_declFile);
  m_view->setGroup(false);
  m_view->setDndEnabled(false);
  connect(
    m_view,
    &MaterialBrowserView::materialSelected,
    this,
    &MtrFileEditor::onMaterialSelected);

  auto* browserLayout = new QHBoxLayout{};
  browserLayout->setContentsMargins(0, 0, 0, 0);
  browserLayout->setSpacing(0);
  browserLayout->addWidget(m_view, 1);
  browserLayout->addWidget(m_scrollBar, 0);

  m_newButton = new QPushButton{tr("New")};
  m_newButton->setObjectName("MtrFileEditor_NewButton");
  connect(m_newButton, &QAbstractButton::clicked, this, &MtrFileEditor::onNewClicked);

  m_duplicateButton = new QPushButton{tr("Duplicate")};
  m_duplicateButton->setObjectName("MtrFileEditor_DuplicateButton");
  connect(
    m_duplicateButton,
    &QAbstractButton::clicked,
    this,
    &MtrFileEditor::onDuplicateClicked);

  m_deleteButton = new QPushButton{tr("Delete")};
  m_deleteButton->setObjectName("MtrFileEditor_DeleteButton");
  connect(
    m_deleteButton, &QAbstractButton::clicked, this, &MtrFileEditor::onDeleteClicked);

  m_moveButton = new QPushButton{tr("Move to...")};
  m_moveButton->setObjectName("MtrFileEditor_MoveButton");
  connect(m_moveButton, &QAbstractButton::clicked, this, &MtrFileEditor::onMoveClicked);

  m_openAssemblerButton = new QPushButton{tr("Open in Assembler")};
  m_openAssemblerButton->setObjectName("MtrFileEditor_OpenAssemblerButton");
  connect(
    m_openAssemblerButton,
    &QAbstractButton::clicked,
    this,
    &MtrFileEditor::onOpenInAssemblerClicked);

  auto* leftBtnRow1 = new QHBoxLayout{};
  leftBtnRow1->setContentsMargins(0, 0, 0, 0);
  leftBtnRow1->setSpacing(LayoutConstants::NarrowHMargin);
  leftBtnRow1->addWidget(m_newButton);
  leftBtnRow1->addWidget(m_duplicateButton);
  leftBtnRow1->addWidget(m_deleteButton);

  auto* leftBtnRow2 = new QHBoxLayout{};
  leftBtnRow2->setContentsMargins(0, 0, 0, 0);
  leftBtnRow2->setSpacing(LayoutConstants::NarrowHMargin);
  leftBtnRow2->addWidget(m_moveButton);
  leftBtnRow2->addWidget(m_openAssemblerButton);

  auto* leftBtnContainer = new QVBoxLayout{};
  leftBtnContainer->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  leftBtnContainer->setSpacing(LayoutConstants::NarrowVMargin);
  leftBtnContainer->addLayout(leftBtnRow1);
  leftBtnContainer->addLayout(leftBtnRow2);

  auto* searchLayout = new QHBoxLayout{};
  searchLayout->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  searchLayout->setSpacing(0);
  searchLayout->addWidget(m_searchBox);

  auto* leftLayout = new QVBoxLayout{};
  leftLayout->setContentsMargins(0, 0, 0, 0);
  leftLayout->setSpacing(0);
  leftLayout->addLayout(searchLayout, 0);
  leftLayout->addLayout(browserLayout, 1);
  leftLayout->addWidget(new BorderLine{BorderLine::Direction::Horizontal}, 0);
  leftLayout->addLayout(leftBtnContainer, 0);
  leftPane->setLayout(leftLayout);

  // ==================== RIGHT PANE ====================
  auto* rightPane = new QWidget{};
  rightPane->setObjectName("MtrFileEditor_RightPane");

  m_materialNameLabel = new QLabel{tr("No material selected")};
  m_materialNameLabel->setObjectName("MtrFileEditor_MaterialNameLabel");
  m_materialNameLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  setHeaderStyle(m_materialNameLabel);

  m_declCombo = new QComboBox{};
  m_declCombo->setObjectName("MtrFileEditor_DeclCombo");
  m_declCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  m_declCombo->setMinimumContentsLength(20);
  m_declCombo->setToolTip(
    tr("Select any material declaration in this .mtr file, including declarations "
       "outside the browser root"));
  m_declCombo->hide();
  connect(
    m_declCombo,
    QOverload<int>::of(&QComboBox::activated),
    this,
    [this](const int index) {
      if (m_updatingUi || !m_declCombo || index < 0)
      {
        return;
      }
      if (!selectDeclByName(m_declCombo->itemText(index).toStdString()))
      {
        updateDeclSelector();
      }
    });

  m_keywordListButton = new QPushButton{tr("Keyword list...")};
  m_keywordListButton->setObjectName("MtrFileEditor_KeywordListButton");
  m_keywordListButton->setToolTip(
    tr("Show or create the editable MaterialKeywords.cfg file for this game"));
  connect(
    m_keywordListButton,
    &QAbstractButton::clicked,
    this,
    &MtrFileEditor::onKeywordListClicked);

  auto* rightHeaderLayout = new QHBoxLayout{};
  rightHeaderLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::MediumVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::MediumVMargin);
  rightHeaderLayout->setSpacing(LayoutConstants::MediumHMargin);
  rightHeaderLayout->addWidget(m_materialNameLabel, 1);
  rightHeaderLayout->addWidget(m_declCombo, 0);
  rightHeaderLayout->addWidget(m_keywordListButton, 0);

  m_keywordConfigWarningLabel = new QLabel{
    tr("MaterialKeywords.cfg could not be parsed; showing the built-in keyword list.")};
  m_keywordConfigWarningLabel->setObjectName("MtrFileEditor_KeywordConfigWarningLabel");
  m_keywordConfigWarningLabel->setWordWrap(true);
  m_keywordConfigWarningLabel->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::NarrowVMargin);
  setErrorStyle(m_keywordConfigWarningLabel);
  m_keywordConfigWarningLabel->hide();

  m_keywordsScrollArea = new QScrollArea{};
  m_keywordsScrollArea->setObjectName("MtrFileEditor_KeywordsScrollArea");
  m_keywordsScrollArea->setWidgetResizable(true);
  m_keywordsScrollArea->setFrameShape(QFrame::NoFrame);

  m_keywordsContainer = new QWidget{};
  m_keywordsContainer->setObjectName("MtrFileEditor_KeywordsContainer");
  m_keywordsScrollArea->setWidget(m_keywordsContainer);

  m_textEdit = new QPlainTextEdit{};
  m_textEdit->setObjectName("MtrFileEditor_TextEdit");
  m_textEdit->setFont(Fonts::fixedWidthFont());
  m_textEdit->setLineWrapMode(QPlainTextEdit::NoWrap);
  connect(m_textEdit, &QPlainTextEdit::textChanged, this, [this]() {
    if (m_updatingUi || m_currentDeclName.empty())
    {
      return;
    }
    m_dirty = (m_textEdit->toPlainText().toStdString() != m_loadedDeclTextLf);
    clearStatusMessage();
    updateActionStates();
    updateWindowTitle();
    if (m_textSyncTimer)
    {
      m_textSyncTimer->start();
    }
  });

  m_rightSplitter = new Splitter{Qt::Vertical};
  m_rightSplitter->setObjectName("MtrFileEditor_RightSplitter");
  m_rightSplitter->addWidget(m_keywordsScrollArea);
  m_rightSplitter->addWidget(m_textEdit);
  m_rightSplitter->setCollapsible(0, false);
  m_rightSplitter->setCollapsible(1, false);
  m_rightSplitter->setStretchFactor(0, 3);
  m_rightSplitter->setStretchFactor(1, 2);
  m_rightSplitter->setSizes({340, 220});

  m_statusLabel = new QLabel{};
  m_statusLabel->setObjectName("MtrFileEditor_StatusLabel");
  m_statusLabel->setWordWrap(true);
  setInfoStyle(m_statusLabel);

  m_revertButton = new QPushButton{tr("Revert")};
  m_revertButton->setObjectName("MtrFileEditor_RevertButton");
  connect(
    m_revertButton,
    &QAbstractButton::clicked,
    this,
    &MtrFileEditor::revertCurrentMaterial);

  m_saveButton = new QPushButton{tr("Save")};
  m_saveButton->setObjectName("MtrFileEditor_SaveButton");
  connect(m_saveButton, &QAbstractButton::clicked, this, [this]() {
    saveCurrentMaterial(true);
  });

  auto* footerLayout = new QHBoxLayout{};
  footerLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::MediumVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::MediumVMargin);
  footerLayout->setSpacing(LayoutConstants::MediumHMargin);
  footerLayout->addWidget(m_statusLabel, 1);
  footerLayout->addWidget(m_revertButton, 0);
  footerLayout->addWidget(m_saveButton, 0);

  auto* rightLayout = new QVBoxLayout{};
  rightLayout->setContentsMargins(0, 0, 0, 0);
  rightLayout->setSpacing(0);
  rightLayout->addLayout(rightHeaderLayout, 0);
  rightLayout->addWidget(m_keywordConfigWarningLabel, 0);
  rightLayout->addWidget(new BorderLine{BorderLine::Direction::Horizontal}, 0);
  rightLayout->addWidget(m_rightSplitter, 1);
  rightLayout->addWidget(new BorderLine{BorderLine::Direction::Horizontal}, 0);
  rightLayout->addLayout(footerLayout, 0);
  rightPane->setLayout(rightLayout);

  // ==================== OUTER SPLITTER ====================
  m_mainSplitter = new Splitter{Qt::Horizontal};
  m_mainSplitter->setObjectName("MtrFileEditor_Splitter");
  m_mainSplitter->addWidget(leftPane);
  m_mainSplitter->addWidget(rightPane);
  m_mainSplitter->setCollapsible(0, false);
  m_mainSplitter->setCollapsible(1, false);
  m_mainSplitter->setStretchFactor(0, 2);
  m_mainSplitter->setStretchFactor(1, 3);
  m_mainSplitter->setSizes({360, 600});

  auto* outerLayout = new QVBoxLayout{};
  outerLayout->setContentsMargins(0, 0, 0, 0);
  outerLayout->setSpacing(0);
  outerLayout->addWidget(m_mainSplitter, 1);
  setLayout(outerLayout);
}

void MtrFileEditor::connectObservers()
{
  m_notifierConnection += m_document.materialCollectionsWillChangeNotifier.connect([this]() {
    if (m_view)
    {
      m_view->setSelectedMaterial(nullptr);
      m_view->clear();
    }
  });

  m_notifierConnection += m_document.materialCollectionsDidChangeNotifier.connect([this]() {
    if (m_view)
    {
      m_view->invalidate();
    }
    if (!m_dirty)
    {
      if (auto diskRes = mdl::readMtrTextFile(m_diskPath);
          diskRes.is_success() && diskRes.value() != m_loadedFileText)
      {
        const auto preferred = m_currentDeclName.empty()
                                 ? std::nullopt
                                 : std::optional<std::string>{m_currentDeclName};
        reloadFileFromDisk(preferred);
      }
    }
    updateDeclSelector();
    if (m_view)
    {
      syncBrowserSelection();
      m_view->update();
    }
  });

  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([this]() {
    if (m_closing)
    {
      return;
    }
    if (m_dirty && !m_currentDeclName.empty())
    {
      const auto choice = QMessageBox::question(
        this,
        tr("Unsaved Changes"),
        tr("The map was reloaded and '%1' will close.\n\n"
           "Save changes to '%2' before closing?")
          .arg(pathAsQString(m_diskPath.filename()))
          .arg(QString::fromStdString(m_currentDeclName)),
        QMessageBox::Save | QMessageBox::Discard,
        QMessageBox::Save);
      if (choice == QMessageBox::Save && !saveCurrentMaterial(true))
      {
        return;
      }
    }
    m_forceClose = true;
    close();
  });

  m_notifierConnection +=
    m_appController.gameManager().materialKeywordConfigDidChangeNotifier.connect(
      [this](const mdl::GameInfo& info) {
        if (info.gameConfig.name == m_document.map().gameInfo().gameConfig.name)
        {
          loadKeywordConfig();
          rebuildKeywordControls();
          syncKeywordControlsFromText();
        }
      });
}

void MtrFileEditor::loadKeywordConfig()
{
  const auto& docGameInfo = m_document.map().gameInfo();
  const auto* managerInfo =
    m_appController.gameManager().gameInfo(docGameInfo.gameConfig.name);
  const auto& effectiveInfo = managerInfo ? *managerInfo : docGameInfo;

  if (!effectiveInfo.materialKeywordConfig.keywords.empty())
  {
    m_keywords = effectiveInfo.materialKeywordConfig.keywords;
  }
  else
  {
    m_keywords = mdl::defaultMaterialKeywords();
  }

  if (m_keywordConfigWarningLabel)
  {
    m_keywordConfigWarningLabel->setVisible(effectiveInfo.materialKeywordConfigParseFailed);
  }
}

void MtrFileEditor::rebuildKeywordControls()
{
  m_keywordControls.clear();

  auto* newContainer = new QWidget{};
  newContainer->setObjectName("MtrFileEditor_KeywordsContainer");

  auto* containerLayout = new QVBoxLayout{};
  containerLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::MediumVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::MediumVMargin);
  containerLayout->setSpacing(LayoutConstants::MediumVMargin);

  // Collect group names in order of first appearance
  auto groups = std::vector<std::string>{};
  for (const auto& kw : m_keywords)
  {
    if (std::ranges::none_of(groups, [&](const auto& g) {
          return kdl::ci::str_is_equal(g, kw.group);
        }))
    {
      groups.push_back(kw.group);
    }
  }

  for (const auto& groupName : groups)
  {
    auto* groupHeader = new QLabel{QString::fromStdString(groupName)};
    groupHeader->setObjectName(
      "MtrFileEditor_Group_" + sanitizeObjectNameSegment(groupName));
    setEmphasizedStyle(groupHeader);
    containerLayout->addWidget(groupHeader);

    auto* groupBody = new QVBoxLayout{};
    groupBody->setContentsMargins(LayoutConstants::WideHMargin, 0, 0, 0);
    groupBody->setSpacing(LayoutConstants::NarrowVMargin);

    QGridLayout* activeFlagGrid = nullptr;
    int flagCol = 0;
    int flagRow = 0;
    constexpr int flagColumns = 3;

    auto flushFlagGrid = [&]() {
      activeFlagGrid = nullptr;
      flagCol = 0;
      flagRow = 0;
    };

    for (size_t i = 0; i < m_keywords.size(); ++i)
    {
      const auto& kw = m_keywords[i];
      if (!kdl::ci::str_is_equal(kw.group, groupName))
      {
        continue;
      }

      const auto tooltip = QString::fromStdString(kw.description);
      const auto nameSeg = sanitizeObjectNameSegment(kw.name);

      auto* check = new QCheckBox{QString::fromStdString(kw.name)};
      check->setObjectName("MtrFileEditor_KwCheck_" + nameSeg);
      if (!tooltip.isEmpty())
      {
        check->setToolTip(tooltip);
      }

      auto ctrl = KeywordControl{};
      ctrl.keywordIndex = i;
      ctrl.checkBox = check;

      if (kw.kind == mdl::MaterialKeywordKind::Flag)
      {
        if (!activeFlagGrid)
        {
          activeFlagGrid = new QGridLayout{};
          activeFlagGrid->setContentsMargins(0, 0, 0, 0);
          activeFlagGrid->setHorizontalSpacing(LayoutConstants::WideHMargin);
          activeFlagGrid->setVerticalSpacing(LayoutConstants::NarrowVMargin);
          groupBody->addLayout(activeFlagGrid);
        }
        activeFlagGrid->addWidget(check, flagRow, flagCol);
        ++flagCol;
        if (flagCol >= flagColumns)
        {
          flagCol = 0;
          ++flagRow;
        }

        connect(check, &QCheckBox::toggled, this, [this, i](const bool checked) {
          if (m_updatingUi)
          {
            return;
          }
          applyKeywordEdit(i, checked, {});
        });
      }
      else if (
        kw.kind == mdl::MaterialKeywordKind::Choice
        || kw.kind == mdl::MaterialKeywordKind::BareChoice)
      {
        flushFlagGrid();

        auto* combo = new QComboBox{};
        combo->setObjectName("MtrFileEditor_KwCombo_" + nameSeg);
        for (const auto& choice : kw.choices)
        {
          combo->addItem(QString::fromStdString(choice));
        }
        if (!tooltip.isEmpty())
        {
          combo->setToolTip(tooltip);
        }
        combo->setEnabled(false);
        ctrl.comboBox = combo;

        auto* row = new QHBoxLayout{};
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(LayoutConstants::MediumHMargin);
        row->addWidget(check, 0);
        row->addWidget(combo, 1);
        groupBody->addLayout(row);

        connect(
          check, &QCheckBox::toggled, this, [this, i, combo](const bool checked) {
            combo->setEnabled(checked && !m_currentDeclName.empty());
            if (m_updatingUi)
            {
              return;
            }
            const auto arg =
              checked ? combo->currentText().toStdString() : std::string{};
            applyKeywordEdit(i, checked, arg);
          });
        connect(
          combo,
          QOverload<int>::of(&QComboBox::currentIndexChanged),
          this,
          [this, i, check, combo](const int) {
            if (m_updatingUi || !check->isChecked())
            {
              return;
            }
            applyKeywordEdit(i, true, combo->currentText().toStdString());
          });
      }
      else
      {
        flushFlagGrid();

        auto* edit = new QLineEdit{};
        edit->setObjectName("MtrFileEditor_KwEdit_" + nameSeg);
        if (!kw.defaultArg.empty())
        {
          edit->setPlaceholderText(QString::fromStdString(kw.defaultArg));
        }
        if (!tooltip.isEmpty())
        {
          edit->setToolTip(tooltip);
        }
        edit->setEnabled(false);
        ctrl.lineEdit = edit;

        auto* row = new QHBoxLayout{};
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(LayoutConstants::MediumHMargin);
        row->addWidget(check, 0);
        row->addWidget(edit, 1);
        groupBody->addLayout(row);

        connect(
          check, &QCheckBox::toggled, this, [this, i, edit](const bool checked) {
            edit->setEnabled(checked && !m_currentDeclName.empty());
            if (m_updatingUi)
            {
              return;
            }
            auto arg = std::string{};
            if (checked)
            {
              arg = edit->text().trimmed().toStdString();
              if (arg.empty() && !m_keywords[i].defaultArg.empty())
              {
                arg = m_keywords[i].defaultArg;
                const auto blocker = QSignalBlocker{edit};
                edit->setText(QString::fromStdString(arg));
              }
            }
            applyKeywordEdit(i, checked, arg);
          });
        connect(
          edit,
          &QLineEdit::textChanged,
          this,
          [this, i, check](const QString& text) {
            if (m_updatingUi || !check->isChecked() || i >= m_keywords.size())
            {
              return;
            }
            const auto trimmed = text.trimmed().toStdString();
            if (trimmed.empty() && !m_keywords[i].defaultArg.empty())
            {
              return;
            }
            if (
              m_keywords[i].kind == mdl::MaterialKeywordKind::Numbers
              && isIncompleteNumberArg(trimmed))
            {
              return;
            }
            applyKeywordEdit(i, true, trimmed);
          });
        connect(
          edit,
          &QLineEdit::editingFinished,
          this,
          [this, i, check, edit]() {
            if (m_updatingUi || !check->isChecked() || i >= m_keywords.size())
            {
              return;
            }
            const auto trimmed = edit->text().trimmed().toStdString();
            if (trimmed.empty() && !m_keywords[i].defaultArg.empty())
            {
              const auto& defArg = m_keywords[i].defaultArg;
              const auto blocker = QSignalBlocker{edit};
              edit->setText(QString::fromStdString(defArg));
              applyKeywordEdit(i, true, defArg);
              return;
            }
            if (
              m_keywords[i].kind == mdl::MaterialKeywordKind::Numbers
              && isIncompleteNumberArg(trimmed))
            {
              syncKeywordControlsFromText();
            }
          });
      }

      m_keywordControls.push_back(ctrl);
    }

    containerLayout->addLayout(groupBody);
  }

  containerLayout->addStretch(1);
  newContainer->setLayout(containerLayout);

  m_keywordsContainer = newContainer;
  if (m_keywordsScrollArea)
  {
    m_keywordsScrollArea->setWidget(newContainer);
  }
  updateActionStates();
}

void MtrFileEditor::reloadFileFromDisk(const std::optional<std::string>& preferredDecl)
{
  auto readRes = mdl::readMtrTextFile(m_diskPath);
  if (readRes.is_error())
  {
    m_loadedFileText.clear();
    clearEditorSelection();
    setStatusMessage(
      QString::fromStdString(std::get<Error>(readRes.error()).msg), true);
    return;
  }

  m_loadedFileText = std::move(readRes).value();
  clearStatusMessage();

  if (
    preferredDecl.has_value()
    && mdl::materialDeclText(m_loadedFileText, *preferredDecl).has_value())
  {
    loadDeclIntoEditor(*preferredDecl);
    syncBrowserSelection();
    return;
  }

  // Pick the first material displayed in this file's grid, or fall back to the first
  // material declaration in the file.
  if (m_view)
  {
    const auto displayed = m_view->displayedMaterials();
    for (const auto* mat : displayed)
    {
      if (mat)
      {
        const auto name = resolveDeclNameForMaterial(*mat, m_loadedFileText);
        if (!name.empty())
        {
          loadDeclIntoEditor(name);
          syncBrowserSelection();
          return;
        }
      }
    }
  }

  const auto names = mdl::listMaterialDeclNames(m_loadedFileText);
  if (!names.empty())
  {
    loadDeclIntoEditor(names.front());
    syncBrowserSelection();
    return;
  }

  clearEditorSelection();
}

void MtrFileEditor::loadDeclIntoEditor(const std::string& declName)
{
  const auto declTextOpt = mdl::materialDeclText(m_loadedFileText, declName);
  if (!declTextOpt.has_value())
  {
    clearEditorSelection();
    return;
  }

  // Prefer the exact casing of the decl name in the file.
  auto exactName = declName;
  const auto targetCanon = mdl::canonicalIdTech4DeclName(declName);
  for (const auto& name : mdl::listMaterialDeclNames(m_loadedFileText))
  {
    if (mdl::canonicalIdTech4DeclName(name) == targetCanon)
    {
      exactName = name;
      break;
    }
  }

  m_currentDeclName = exactName;
  m_loadedDeclText = *declTextOpt;
  m_loadedDeclTextLf = normalizeToLf(m_loadedDeclText);
  m_dirty = false;

  if (m_textSyncTimer)
  {
    m_textSyncTimer->stop();
  }

  const auto prevUpdating = m_updatingUi;
  m_updatingUi = true;
  if (m_materialNameLabel)
  {
    m_materialNameLabel->setText(QString::fromStdString(m_currentDeclName));
  }
  if (m_textEdit)
  {
    m_textEdit->setPlainText(QString::fromStdString(m_loadedDeclTextLf));
  }
  m_updatingUi = prevUpdating;

  syncKeywordControlsFromText();
  updateDeclSelector();
  updateActionStates();
  updateWindowTitle();
}

void MtrFileEditor::clearEditorSelection()
{
  m_currentDeclName.clear();
  m_loadedDeclText.clear();
  m_loadedDeclTextLf.clear();
  m_dirty = false;

  if (m_textSyncTimer)
  {
    m_textSyncTimer->stop();
  }

  const auto prevUpdating = m_updatingUi;
  m_updatingUi = true;
  if (m_materialNameLabel)
  {
    m_materialNameLabel->setText(tr("No material selected"));
  }
  if (m_textEdit)
  {
    m_textEdit->clear();
  }
  for (const auto& ctrl : m_keywordControls)
  {
    if (ctrl.checkBox)
    {
      ctrl.checkBox->setChecked(false);
    }
    if (ctrl.lineEdit)
    {
      ctrl.lineEdit->clear();
      ctrl.lineEdit->setEnabled(false);
    }
    if (ctrl.comboBox)
    {
      removeTemporaryComboItems(ctrl.comboBox);
      if (ctrl.comboBox->count() > 0)
      {
        ctrl.comboBox->setCurrentIndex(0);
      }
      ctrl.comboBox->setEnabled(false);
    }
  }
  m_updatingUi = prevUpdating;

  if (m_view)
  {
    m_view->setSelectedMaterial(nullptr);
  }
  updateDeclSelector();
  updateActionStates();
  updateWindowTitle();
}

void MtrFileEditor::syncKeywordControlsFromText()
{
  if (!m_textEdit)
  {
    return;
  }

  const auto hasSelection = !m_currentDeclName.empty();
  const auto text = hasSelection ? m_textEdit->toPlainText().toStdString() : std::string{};
  const auto states = hasSelection
                        ? mdl::readMaterialKeywords(text, m_keywords)
                        : std::vector<mdl::MaterialKeywordState>(m_keywords.size());

  const auto prevUpdating = m_updatingUi;
  m_updatingUi = true;
  for (const auto& ctrl : m_keywordControls)
  {
    if (ctrl.keywordIndex >= states.size())
    {
      continue;
    }
    const auto& st = states[ctrl.keywordIndex];
    if (ctrl.checkBox)
    {
      ctrl.checkBox->setChecked(st.present);
    }
    if (ctrl.lineEdit)
    {
      ctrl.lineEdit->setEnabled(hasSelection && st.present);
      if (st.present)
      {
        const auto nextText = QString::fromStdString(st.argText);
        if (ctrl.lineEdit->text() != nextText)
        {
          ctrl.lineEdit->setText(nextText);
        }
      }
      else
      {
        ctrl.lineEdit->clear();
      }
    }
    if (ctrl.comboBox)
    {
      removeTemporaryComboItems(ctrl.comboBox);
      ctrl.comboBox->setEnabled(hasSelection && st.present);
      if (st.present && !st.argText.empty())
      {
        int matchedIdx = -1;
        for (int idx = 0; idx < ctrl.comboBox->count(); ++idx)
        {
          if (kdl::ci::str_is_equal(
                ctrl.comboBox->itemText(idx).toStdString(), st.argText))
          {
            matchedIdx = idx;
            break;
          }
        }
        if (matchedIdx >= 0)
        {
          ctrl.comboBox->setCurrentIndex(matchedIdx);
        }
        else
        {
          ctrl.comboBox->addItem(QString::fromStdString(st.argText), true);
          ctrl.comboBox->setCurrentIndex(ctrl.comboBox->count() - 1);
        }
      }
      else if (ctrl.comboBox->count() > 0)
      {
        ctrl.comboBox->setCurrentIndex(0);
      }
    }
  }
  m_updatingUi = prevUpdating;
}

void MtrFileEditor::applyKeywordEdit(
  const size_t keywordIndex, const bool enabled, const std::string_view argText)
{
  if (m_currentDeclName.empty() || !m_textEdit || keywordIndex >= m_keywords.size())
  {
    return;
  }

  const auto oldQText = m_textEdit->toPlainText();
  const auto currentText = oldQText.toStdString();
  const auto updatedText = mdl::setMaterialKeyword(
    currentText, m_keywords[keywordIndex], enabled, argText, m_keywords);
  if (updatedText == currentText)
  {
    return;
  }

  const auto newQText = QString::fromStdString(updatedText);
  const auto oldLen = oldQText.size();
  const auto newLen = newQText.size();
  const auto minLen = std::min(oldLen, newLen);

  qsizetype prefixLen = 0;
  while (prefixLen < minLen && oldQText[prefixLen] == newQText[prefixLen])
  {
    ++prefixLen;
  }

  qsizetype suffixLen = 0;
  while (suffixLen < (minLen - prefixLen)
         && oldQText[oldLen - 1 - suffixLen] == newQText[newLen - 1 - suffixLen])
  {
    ++suffixLen;
  }

  const auto replaceStart = static_cast<int>(prefixLen);
  const auto replaceEnd = static_cast<int>(oldLen - suffixLen);
  const auto replacement = newQText.mid(prefixLen, newLen - prefixLen - suffixLen);

  const auto prevVScroll =
    m_textEdit->verticalScrollBar() ? m_textEdit->verticalScrollBar()->value() : 0;
  const auto prevHScroll =
    m_textEdit->horizontalScrollBar() ? m_textEdit->horizontalScrollBar()->value() : 0;

  const auto prevUpdating = m_updatingUi;
  m_updatingUi = true;
  auto editCursor = QTextCursor{m_textEdit->document()};
  editCursor.beginEditBlock();
  editCursor.setPosition(replaceStart);
  editCursor.setPosition(replaceEnd, QTextCursor::KeepAnchor);
  editCursor.insertText(replacement);
  editCursor.endEditBlock();
  if (auto* vScroll = m_textEdit->verticalScrollBar())
  {
    vScroll->setValue(prevVScroll);
  }
  if (auto* hScroll = m_textEdit->horizontalScrollBar())
  {
    hScroll->setValue(prevHScroll);
  }
  m_updatingUi = prevUpdating;

  m_dirty = (updatedText != m_loadedDeclTextLf);
  clearStatusMessage();
  updateActionStates();
  updateWindowTitle();
}

bool MtrFileEditor::confirmDiscardChanges()
{
  if (!m_dirty)
  {
    return true;
  }

  const auto choice = QMessageBox::question(
    this,
    tr("Unsaved Changes"),
    tr("Save changes to '%1' before continuing?")
      .arg(QString::fromStdString(m_currentDeclName)),
    QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
    QMessageBox::Save);
  if (choice == QMessageBox::Cancel)
  {
    return false;
  }
  if (choice == QMessageBox::Save)
  {
    return saveCurrentMaterial(true);
  }
  return true;
}

void MtrFileEditor::updateActionStates()
{
  const auto hasSelection = !m_currentDeclName.empty();

  if (m_duplicateButton)
  {
    m_duplicateButton->setEnabled(hasSelection);
  }
  if (m_deleteButton)
  {
    m_deleteButton->setEnabled(hasSelection);
  }
  if (m_moveButton)
  {
    m_moveButton->setEnabled(hasSelection);
  }
  if (m_openAssemblerButton)
  {
    m_openAssemblerButton->setEnabled(hasSelection);
  }
  if (m_textEdit)
  {
    m_textEdit->setEnabled(hasSelection);
  }
  if (m_keywordsContainer)
  {
    m_keywordsContainer->setEnabled(hasSelection);
  }
  if (m_revertButton)
  {
    m_revertButton->setEnabled(hasSelection && m_dirty);
  }
  if (m_saveButton)
  {
    m_saveButton->setEnabled(hasSelection);
  }
}

void MtrFileEditor::updateWindowTitle()
{
  const auto fileLabel = pathAsQString(m_diskPath.filename());
  const auto star = m_dirty ? QString{"*"} : QString{};
  setWindowTitle(tr("Edit %1%2").arg(fileLabel, star));
}

void MtrFileEditor::setStatusMessage(const QString& message, const bool isError)
{
  if (!m_statusLabel)
  {
    return;
  }
  if (isError)
  {
    setErrorStyle(m_statusLabel);
  }
  else
  {
    setInfoStyle(m_statusLabel);
  }
  m_statusLabel->setText(message);
}

void MtrFileEditor::clearStatusMessage()
{
  if (m_statusLabel)
  {
    m_statusLabel->clear();
  }
}

void MtrFileEditor::onMaterialSelected(const gl::Material* material)
{
  selectMaterial(material);
}

void MtrFileEditor::onNewClicked()
{
  if (!confirmDiscardChanges())
  {
    return;
  }

  const auto suggested = suggestNewMaterialPrefix(m_currentDeclName);
  const auto chosen = promptForMaterialName(
    tr("New Material"),
    tr("Enter the new material declaration name (for example, textures/rock/cliff_b):"),
    suggested);
  if (chosen.has_value())
  {
    createNewMaterial(*chosen);
  }
}

void MtrFileEditor::onDuplicateClicked()
{
  if (m_currentDeclName.empty())
  {
    return;
  }
  if (!confirmDiscardChanges())
  {
    return;
  }

  const auto suggested = suggestDuplicateName(m_currentDeclName, m_loadedFileText);
  const auto chosen = promptForMaterialName(
    tr("Duplicate Material"),
    tr("Enter a name for the copy of '%1':")
      .arg(QString::fromStdString(m_currentDeclName)),
    suggested);
  if (chosen.has_value())
  {
    duplicateCurrentMaterial(*chosen);
  }
}

void MtrFileEditor::onDeleteClicked()
{
  deleteCurrentMaterial(true);
}

void MtrFileEditor::onMoveClicked()
{
  if (m_currentDeclName.empty())
  {
    return;
  }
  if (!confirmDiscardChanges())
  {
    return;
  }

  const auto modRoot = resolveModRootForFile();
  const auto allFiles = mdl::listMaterialMtrFiles(modRoot);
  const auto currentFileName = m_diskPath.filename().string();

  auto otherFiles = std::vector<std::string>{};
  for (const auto& f : allFiles)
  {
    if (!kdl::ci::str_is_equal(f, currentFileName))
    {
      otherFiles.push_back(f);
    }
  }

  if (otherFiles.empty())
  {
    QMessageBox::information(
      this,
      tr("Move Material"),
      tr("No other .mtr files were found in '%1'.")
        .arg(pathAsQString(modRoot / "materials")));
    return;
  }

  auto dlg = QDialog{this};
  dlg.setWindowTitle(tr("Move Material to .mtr File"));
  dlg.setModal(true);
  dlg.setMinimumSize(360, 300);

  auto* prompt = new QLabel{
    tr("Choose the destination .mtr file for '%1':")
      .arg(QString::fromStdString(m_currentDeclName)),
    &dlg};
  prompt->setWordWrap(true);

  auto* list = new QListWidget{&dlg};
  list->setObjectName("MtrFileEditor_MoveTargetList");
  for (const auto& f : otherFiles)
  {
    list->addItem(QString::fromStdString(f));
  }
  list->setCurrentRow(0);
  connect(list, &QListWidget::itemDoubleClicked, &dlg, [&](QListWidgetItem*) {
    dlg.accept();
  });

  auto* buttons =
    new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg};
  connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

  auto* dlgLayout = new QVBoxLayout{&dlg};
  dlgLayout->addWidget(prompt);
  dlgLayout->addWidget(list, 1);
  dlgLayout->addWidget(buttons);

  if (dlg.exec() != QDialog::Accepted)
  {
    return;
  }
  const auto* item = list->currentItem();
  if (!item)
  {
    return;
  }

  const auto targetPath = modRoot / "materials" / pathFromQString(item->text());
  moveCurrentMaterialToFile(targetPath);
}

void MtrFileEditor::onOpenInAssemblerClicked()
{
  openCurrentInAssembler();
}

void MtrFileEditor::onKeywordListClicked()
{
  const auto& gameName = m_document.map().gameInfo().gameConfig.name;
  auto pathRes =
    m_appController.gameManager().ensureMaterialKeywordsFile(gameName, m_document.logger());
  if (pathRes.is_error())
  {
    QMessageBox::warning(
      this,
      tr("Keyword List"),
      tr("Could not create or locate MaterialKeywords.cfg:\n%1")
        .arg(QString::fromStdString(std::get<Error>(pathRes.error()).msg)));
    return;
  }

  const auto cfgPath = pathRes.value();

  auto dlg = QDialog{this};
  dlg.setObjectName("MtrFileEditor_KeywordListDialog");
  dlg.setWindowTitle(tr("Material Keyword List"));
  dlg.setModal(true);
  dlg.setMinimumWidth(480);

  auto* intro = new QLabel{
    tr("Material keywords for this game are loaded from the editable text file below. "
       "Edit it to add new engine keywords, then click Reload List."),
    &dlg};
  intro->setWordWrap(true);

  auto* pathEdit = new QLineEdit{pathAsQString(cfgPath), &dlg};
  pathEdit->setObjectName("MtrFileEditor_KeywordListPath");
  pathEdit->setReadOnly(true);

  auto* openFolderBtn = new QPushButton{tr("Open Folder"), &dlg};
  openFolderBtn->setObjectName("MtrFileEditor_KeywordListOpenFolderButton");
  connect(openFolderBtn, &QAbstractButton::clicked, &dlg, [cfgPath]() {
    QDesktopServices::openUrl(QUrl::fromLocalFile(pathAsQPath(cfgPath.parent_path())));
  });

  auto* reloadBtn = new QPushButton{tr("Reload List"), &dlg};
  reloadBtn->setObjectName("MtrFileEditor_KeywordListReloadButton");
  connect(reloadBtn, &QAbstractButton::clicked, &dlg, [this, &dlg, gameName]() {
    auto res = m_appController.gameManager().reloadMaterialKeywordConfig(gameName);
    if (res.is_error())
    {
      QMessageBox::warning(
        &dlg,
        tr("Reload Keyword List Failed"),
        tr("Could not parse MaterialKeywords.cfg; using the built-in keyword list:\n%1")
          .arg(QString::fromStdString(std::get<Error>(res.error()).msg)));
    }
    else
    {
      setStatusMessage(tr("Reloaded keyword list from MaterialKeywords.cfg."), false);
    }
  });

  auto* closeBtn = new QPushButton{tr("Close"), &dlg};
  connect(closeBtn, &QAbstractButton::clicked, &dlg, &QDialog::accept);

  auto* btnRow = new QHBoxLayout{};
  btnRow->addWidget(openFolderBtn);
  btnRow->addWidget(reloadBtn);
  btnRow->addStretch(1);
  btnRow->addWidget(closeBtn);

  auto* dlgLayout = new QVBoxLayout{&dlg};
  dlgLayout->addWidget(intro);
  dlgLayout->addWidget(pathEdit);
  dlgLayout->addLayout(btnRow);

  dlg.exec();
}

std::optional<std::string> MtrFileEditor::promptForMaterialName(
  const QString& title, const QString& prompt, const std::string& initialValue)
{
  auto dlg = QDialog{this};
  dlg.setWindowTitle(title);
  dlg.setModal(true);
  dlg.setMinimumWidth(420);

  auto* promptLabel = new QLabel{prompt, &dlg};
  promptLabel->setWordWrap(true);

  auto* nameEdit = new QLineEdit{QString::fromStdString(initialValue), &dlg};
  nameEdit->setObjectName("MtrFileEditor_MaterialNameInput");

  auto* errorLabel = new QLabel{&dlg};
  errorLabel->setWordWrap(true);
  setErrorStyle(errorLabel);

  auto* buttons =
    new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg};
  auto* okBtn = buttons->button(QDialogButtonBox::Ok);

  const auto validateInput = [&]() {
    const auto raw = nameEdit->text().toStdString();
    auto res = mdl::validateNewMaterialDeclPath(raw);
    if (res.is_error())
    {
      errorLabel->setText(QString::fromStdString(std::get<Error>(res.error()).msg));
      if (okBtn)
      {
        okBtn->setEnabled(false);
      }
      return;
    }
    if (mdl::materialDeclText(m_loadedFileText, res.value()).has_value())
    {
      errorLabel->setText(
        tr("A material named '%1' already exists in this file.")
          .arg(QString::fromStdString(res.value())));
      if (okBtn)
      {
        okBtn->setEnabled(false);
      }
      return;
    }
    errorLabel->clear();
    if (okBtn)
    {
      okBtn->setEnabled(true);
    }
  };

  connect(nameEdit, &QLineEdit::textChanged, &dlg, validateInput);
  connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

  auto* dlgLayout = new QVBoxLayout{&dlg};
  dlgLayout->addWidget(promptLabel);
  dlgLayout->addWidget(nameEdit);
  dlgLayout->addWidget(errorLabel);
  dlgLayout->addWidget(buttons);

  validateInput();
  nameEdit->setFocus();
  nameEdit->setCursorPosition(static_cast<int>(nameEdit->text().size()));

  if (dlg.exec() != QDialog::Accepted)
  {
    return std::nullopt;
  }

  auto validRes = mdl::validateNewMaterialDeclPath(nameEdit->text().toStdString());
  if (validRes.is_error())
  {
    return std::nullopt;
  }
  return validRes.value();
}

std::filesystem::path MtrFileEditor::resolveModRootForFile() const
{
  const auto parent = m_diskPath.parent_path();
  if (
    !parent.empty() && kdl::ci::str_is_equal(parent.filename().string(), "materials")
    && parent.has_parent_path())
  {
    return parent.parent_path();
  }

  const auto& map = m_document.map();
  if (const auto gamePath = map.gamePath(); !gamePath.empty())
  {
    const auto& defaultMod = map.gameInfo().gameConfig.fileSystemConfig.searchPath;
    if (!defaultMod.empty())
    {
      return gamePath / defaultMod;
    }
    return gamePath;
  }
  return parent;
}

std::string MtrFileEditor::resolveDeclNameForMaterial(
  const gl::Material& material, const std::string_view mtrText) const
{
  auto candidates = std::vector<std::string>{};
  if (!material.relativePath().empty())
  {
    candidates.push_back(material.relativePath().generic_string());
  }
  if (!material.name().empty())
  {
    candidates.push_back(material.name());
    const auto& root = m_document.map().gameInfo().gameConfig.materialConfig.root;
    if (!root.empty())
    {
      candidates.push_back((root / material.name()).generic_string());
    }
  }

  const auto declNames = mdl::listMaterialDeclNames(mtrText);
  for (const auto& candidate : candidates)
  {
    const auto canon = mdl::canonicalIdTech4DeclName(candidate);
    for (const auto& declName : declNames)
    {
      if (mdl::canonicalIdTech4DeclName(declName) == canon)
      {
        return declName;
      }
    }
  }
  return {};
}

const gl::Material* MtrFileEditor::findBrowserMaterialForDecl(
  const std::string_view declName) const
{
  if (!m_view || declName.empty())
  {
    return nullptr;
  }

  const auto targetCanon = mdl::canonicalIdTech4DeclName(declName);
  const auto& root = m_document.map().gameInfo().gameConfig.materialConfig.root;
  for (const auto* mat : m_view->displayedMaterials())
  {
    if (!mat)
    {
      continue;
    }
    if (
      !mat->relativePath().empty()
      && mdl::canonicalIdTech4DeclName(mat->relativePath().generic_string()) == targetCanon)
    {
      return mat;
    }
    if (mdl::canonicalIdTech4DeclName(mat->name()) == targetCanon)
    {
      return mat;
    }
    if (
      !root.empty()
      && mdl::canonicalIdTech4DeclName((root / mat->name()).generic_string())
           == targetCanon)
    {
      return mat;
    }
  }
  return nullptr;
}

void MtrFileEditor::syncBrowserSelection()
{
  if (!m_view)
  {
    return;
  }
  m_view->setSelectedMaterial(findBrowserMaterialForDecl(m_currentDeclName));
}

void MtrFileEditor::updateDeclSelector()
{
  if (!m_declCombo)
  {
    return;
  }

  const auto names = mdl::listMaterialDeclNames(m_loadedFileText);
  const auto blocker = QSignalBlocker{m_declCombo};
  m_declCombo->clear();

  const auto targetCanon = mdl::canonicalIdTech4DeclName(m_currentDeclName);
  int selectedIdx = -1;
  const auto& root = m_document.map().gameInfo().gameConfig.materialConfig.root;
  const auto rootPrefix =
    root.empty()
      ? std::string{}
      : (mdl::canonicalIdTech4DeclName(root.generic_string()) + "/");
  const auto searchEmpty = !m_searchBox || m_searchBox->text().isEmpty();
  auto hasUnlistedDecl = false;

  for (size_t i = 0; i < names.size(); ++i)
  {
    const auto& name = names[i];
    m_declCombo->addItem(QString::fromStdString(name));
    const auto canon = mdl::canonicalIdTech4DeclName(name);
    if (!targetCanon.empty() && canon == targetCanon)
    {
      selectedIdx = static_cast<int>(i);
    }
    if (!rootPrefix.empty() && !canon.starts_with(rootPrefix))
    {
      hasUnlistedDecl = true;
    }
    else if (searchEmpty && !findBrowserMaterialForDecl(name))
    {
      hasUnlistedDecl = true;
    }
  }

  if (selectedIdx >= 0)
  {
    m_declCombo->setCurrentIndex(selectedIdx);
  }
  m_declCombo->setVisible(hasUnlistedDecl && !names.empty());
}

} // namespace tb::ui
