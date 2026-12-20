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

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QTimer>
#include <QUndoStack>
#include <QUrl>
#include <QVBoxLayout>

#include "ui/MaterialAssemblerWidget.h"

#include "MaterialAssemblerWidget_local.h"

#include "gl/MaterialManager.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/IdTech4MaterialName.h"
#include "mdl/Map.h"
#include "mdl/Map_Assets.h"
#include "ui/MapDocument.h"
#include "ui/MaterialAssemblerPreviewWidget.h"
#include "ui/MaterialComponentDialog.h"
#include "ui/QPathUtils.h"

#include "kd/string_format.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <string_view>
#include <utility>

namespace tb::ui
{
using namespace material_assembler_detail;

namespace
{

std::string foldWhitespace(const std::string_view text)
{
  auto out = std::string{};
  out.reserve(text.size());
  bool inSpace = true;
  for (const char ch : text)
  {
    if (std::isspace(static_cast<unsigned char>(ch)))
    {
      if (!inSpace)
      {
        out.push_back(' ');
        inSpace = true;
      }
    }
    else
    {
      out.push_back(ch);
      inSpace = false;
    }
  }
  if (!out.empty() && out.back() == ' ')
  {
    out.pop_back();
  }
  return out;
}

std::string writtenDeclKey(
  const std::filesystem::path& mtrPath, const std::string_view declPath)
{
  auto ec = std::error_code{};
  auto normPath = std::filesystem::weakly_canonical(mtrPath, ec);
  if (ec)
  {
    normPath = mtrPath.lexically_normal();
  }
  return kdl::str_to_lower(normPath.generic_string()) + "\n"
         + mdl::canonicalIdTech4DeclName(declPath);
}

bool isDirectlyInDirectory(
  const std::filesystem::path& filePath, const std::filesystem::path& dir)
{
  if (filePath.empty())
  {
    return false;
  }
  const auto normalized = filePath.lexically_normal();
  if (!normalized.has_parent_path())
  {
    return false;
  }
  const auto parent = normalized.parent_path();
  auto ec = std::error_code{};
  if (std::filesystem::equivalent(parent, dir, ec) && !ec)
  {
    return true;
  }

  ec.clear();
  auto absParent = std::filesystem::weakly_canonical(parent, ec);
  if (ec)
  {
    absParent = parent;
    ec.clear();
  }
  auto absDir = std::filesystem::weakly_canonical(dir, ec);
  if (ec)
  {
    absDir = dir.lexically_normal();
  }
  return absParent == absDir;
}

std::vector<std::filesystem::path> extractImageUrls(const QMimeData* mime)
{
  auto result = std::vector<std::filesystem::path>{};
  if (!mime || !mime->hasUrls())
  {
    return result;
  }
  for (const auto& url : mime->urls())
  {
    if (!url.isLocalFile())
    {
      continue;
    }
    const auto path = pathFromQString(url.toLocalFile());
    if (MaterialAssemblerWidget::isSupportedMaterialImagePath(path))
    {
      result.push_back(path);
    }
  }
  return result;
}

} // namespace

void MaterialAssemblerWidget::resetNewMaterial()
{
  m_spec = mdl::MaterialAssemblerSpec{};
  m_spec.defaultDensity = mdl::HotspotDefaultDensity;
  m_images.clearAll();
  m_previewSourceImages.clearAll();
  m_thumbSourceImages.clearAll();
  m_cachedPreviewEffectiveRmao.reset();
  m_undoStack->clear();
  m_undoStack->setClean();
  m_nonUndoableDirty = false;
  bumpFilterMergeEpoch();
  m_lastSavedRegisteredName.clear();
  m_selectedMtrFile.clear();
  m_savedDeclPath.clear();
  if (m_createHotspotBtn)
  {
    m_createHotspotBtn->setEnabled(false);
  }
  m_activeFilterSlot = mdl::MaterialComponentSlot::BaseColor;
  m_activeRmaoChannel = mdl::RmaoChannel::Roughness;
  refreshFolderList();
  syncUiFromSpec();
  updateWorkflowVisibility();
  markPreviewDirty(MaterialAssemblerPreviewWidget::DirtyAll);
  updatePreviewAndMtr();
  updateDirtyState();
  emit materialTitleChanged(tr("Untitled Material"));
}

void MaterialAssemblerWidget::setSlotImage(
  const mdl::MaterialComponentSlot slot,
  img::Image image,
  const std::filesystem::path& sourcePath)
{
  markNonUndoableDirty();
  m_undoStack->clear();
  m_images.setSlotImage(slot, std::move(image));
  syncSlotProxies(slot);
  m_spec.sourcePaths[slotIdx(slot)] = sourcePath;

  if (slot == mdl::MaterialComponentSlot::Displacement && !m_spec.includeDisplacementAlpha)
  {
    m_spec.includeDisplacementAlpha = true;
    if (m_displacementAlphaCheck)
    {
      const bool prev = m_updatingUi;
      m_updatingUi = true;
      m_displacementAlphaCheck->setChecked(true);
      m_updatingUi = prev;
    }
    updateWorkflowVisibility();
  }
  if (
    slot == mdl::MaterialComponentSlot::LegacySpecular
    && m_spec.workflow != mdl::MaterialWorkflowMode::LegacySpecular)
  {
    m_spec.workflow = mdl::MaterialWorkflowMode::LegacySpecular;
    const bool prev = m_updatingUi;
    m_updatingUi = true;
    const int idx =
      m_workflowCombo->findData(static_cast<int>(mdl::MaterialWorkflowMode::LegacySpecular));
    if (idx >= 0)
    {
      m_workflowCombo->setCurrentIndex(idx);
    }
    m_updatingUi = prev;
    updateWorkflowVisibility();
  }

  syncSlotRow(slot);
  syncChannelControlsFromActiveChannel();
  markPreviewDirty(dirtyFlagForSlot(slot) | MaterialAssemblerPreviewWidget::DirtySpec);
  updatePreviewAndMtr();
}

void MaterialAssemblerWidget::clearSlotImage(const mdl::MaterialComponentSlot slot)
{
  markNonUndoableDirty();
  m_undoStack->clear();
  m_images.clearSlot(slot);
  syncSlotProxies(slot);
  m_spec.sourcePaths[slotIdx(slot)].clear();
  m_spec.filters[slotIdx(slot)] = img::ImageFilterParams{};
  if (const auto ch = mdl::rmaoChannelForSlot(slot))
  {
    m_spec.rmaoChannels[rmaoIdx(*ch)] = img::ChannelAdjustParams{};
  }
  syncSlotRow(slot);
  if (m_activeFilterSlot == slot)
  {
    syncFilterControlsFromActiveSlot();
  }
  syncChannelControlsFromActiveChannel();
  markPreviewDirty(dirtyFlagForSlot(slot) | MaterialAssemblerPreviewWidget::DirtySpec);
  updatePreviewAndMtr();
}

void MaterialAssemblerWidget::importImageFiles(
  const std::vector<std::filesystem::path>& paths)
{
  const auto self = QPointer<MaterialAssemblerWidget>{this};
  for (const auto& path : paths)
  {
    if (!self)
    {
      return;
    }
    auto imgRes = mdl::loadImageFromDiskPath(path);
    if (imgRes.is_error())
    {
      QMessageBox::warning(
        this,
        tr("Image Import Failed"),
        QString::fromStdString(std::get<Error>(imgRes.error()).msg));
      if (!self)
      {
        return;
      }
      continue;
    }

    // D-MA-7: ALWAYS prompt "Which PBR component?" — NEVER guess from filename suffix
    const auto chosen =
      MaterialComponentDialog::chooseComponent(path, &imgRes.value(), this);
    if (!self)
    {
      return;
    }
    if (!chosen.has_value())
    {
      continue;
    }

    setSlotImage(*chosen, std::move(imgRes.value()), path);
    selectActiveFilterSlot(*chosen);

    if (m_spec.name.empty() && *chosen == mdl::MaterialComponentSlot::BaseColor)
    {
      m_spec.name = mdl::sanitizeMaterialIdentifier(path.stem().string());
      const bool prev = m_updatingUi;
      m_updatingUi = true;
      m_nameEdit->setText(QString::fromStdString(m_spec.name));
      m_updatingUi = prev;
      updatePreviewAndMtr();
      emit materialTitleChanged(
        m_spec.name.empty() ? tr("Untitled Material") : QString::fromStdString(m_spec.name));
    }
  }
}

bool MaterialAssemblerWidget::saveMaterial()
{
  const auto cleanName = mdl::sanitizeMaterialIdentifier(m_spec.name);
  if (cleanName.empty())
  {
    QMessageBox::warning(
      this, tr("Save Material"), tr("Please enter a valid material name before saving."));
    m_nameEdit->setFocus();
    return false;
  }
  if (!m_images.hasSlot(mdl::MaterialComponentSlot::BaseColor))
  {
    QMessageBox::warning(
      this, tr("Save Material"), tr("Please load a Base Color image before saving."));
    return false;
  }

  const auto modRoot = resolveModRoot();
  auto chosenMtrFile = std::string{};
  const auto rawMtrFile =
    m_mtrFileCombo ? m_mtrFileCombo->currentText().trimmed().toStdString()
                   : m_selectedMtrFile;

  if (rawMtrFile.empty())
  {
    auto dlg = QDialog{this};
    dlg.setWindowTitle(tr("Choose Material File"));
    dlg.setModal(true);
    dlg.setMinimumWidth(360);

    auto* prompt =
      new QLabel{tr("Which .mtr file should hold this material?"), &dlg};
    prompt->setWordWrap(true);

    auto* combo = new QComboBox{&dlg};
    combo->setEditable(true);
    combo->setInsertPolicy(QComboBox::NoInsert);
    for (const auto& mtrFile : mdl::listMaterialMtrFiles(modRoot))
    {
      combo->addItem(QString::fromStdString(mtrFile));
    }
    const auto defaultFile =
      !m_lastSavedMtrFile.empty()
        ? m_lastSavedMtrFile
        : mdl::materialMtrFilename(m_spec.folder, m_spec.name);
    combo->setCurrentText(QString::fromStdString(defaultFile));
    if (auto* le = combo->lineEdit())
    {
      le->selectAll();
    }

    auto* buttons =
      new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg};
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    auto updateOk = [buttons, combo]() {
      if (auto* okBtn = buttons->button(QDialogButtonBox::Ok))
      {
        okBtn->setEnabled(
          !mdl::sanitizeMtrFileName(combo->currentText().toStdString()).empty());
      }
    };
    QObject::connect(combo, &QComboBox::currentTextChanged, &dlg, [updateOk](const QString&) {
      updateOk();
    });
    updateOk();

    auto* dlgLayout = new QVBoxLayout{&dlg};
    dlgLayout->addWidget(prompt);
    dlgLayout->addWidget(combo);
    dlgLayout->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted)
    {
      return false;
    }

    chosenMtrFile = mdl::sanitizeMtrFileName(combo->currentText().toStdString());
    if (chosenMtrFile.empty())
    {
      return false;
    }

    m_selectedMtrFile = chosenMtrFile;
    if (m_mtrFileCombo)
    {
      const bool prev = m_updatingUi;
      m_updatingUi = true;
      m_mtrFileCombo->setCurrentText(QString::fromStdString(chosenMtrFile));
      m_updatingUi = prev;
    }
  }
  else
  {
    chosenMtrFile = mdl::sanitizeMtrFileName(rawMtrFile);
    if (chosenMtrFile.empty())
    {
      QMessageBox::warning(
        this,
        tr("Save Material"),
        tr("Invalid material file name '%1'. Use letters, digits, underscores, or "
           "hyphens without folder separators.")
          .arg(QString::fromStdString(rawMtrFile)));
      if (m_mtrFileCombo)
      {
        m_mtrFileCombo->setFocus();
      }
      return false;
    }
  }

  const auto declPath = mdl::materialDeclPath(m_spec.folder, m_spec.name);
  const auto newDeclText = generatedMtrText();
  const auto matDir = modRoot / "materials";
  const auto targetMtrPath = matDir / chosenMtrFile;
  auto eqEc = std::error_code{};
  const auto sameFile =
    !m_spec.loadedMtrPath.empty()
    && std::filesystem::equivalent(m_spec.loadedMtrPath, targetMtrPath, eqEc) && !eqEc;
  const auto confirmLostLines =
    [this, &declPath](
      const std::string& fileName, const std::vector<std::string>& lostLines) -> bool {
    constexpr size_t maxShownLines = 12u;
    auto linesText = QString{};
    const auto shownCount = std::min(lostLines.size(), maxShownLines);
    for (size_t i = 0; i < shownCount; ++i)
    {
      if (i > 0)
      {
        linesText += "\n";
      }
      linesText += "  " + QString::fromStdString(lostLines[i]);
    }
    if (lostLines.size() > maxShownLines)
    {
      linesText += tr("\n... and %1 more").arg(lostLines.size() - maxShownLines);
    }

    auto box = QMessageBox{this};
    box.setIcon(QMessageBox::Warning);
    box.setWindowTitle(tr("Replace Material Declaration?"));
    box.setText(
      tr("'%1' already holds '%2'. These lines are not kept by the Material "
         "Assembler and will be gone:\n\n%3")
        .arg(QString::fromStdString(fileName))
        .arg(QString::fromStdString(declPath))
        .arg(linesText));
    auto* replaceBtn = box.addButton(tr("Replace"), QMessageBox::AcceptRole);
    auto* cancelBtn = box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(cancelBtn);
    box.exec();
    return box.clickedButton() == replaceBtn;
  };

  auto ec = std::error_code{};
  if (std::filesystem::is_regular_file(targetMtrPath, ec))
  {
    auto in = std::ifstream{targetMtrPath, std::ios::binary};
    if (in.is_open())
    {
      const auto existingText = std::string{
        std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
      if (const auto existingDecl = mdl::materialDeclText(existingText, declPath))
      {
        const auto lostLines = mdl::materialDeclLinesLost(*existingDecl, newDeclText);
        const auto key = writtenDeclKey(targetMtrPath, declPath);
        const auto writtenIt = m_lastWrittenDecls.find(key);
        const auto matchesLastWritten =
          writtenIt != m_lastWrittenDecls.end()
          && foldWhitespace(*existingDecl) == writtenIt->second;

        const auto sameMaterialInSameFile =
          sameFile
          && mdl::canonicalIdTech4DeclName(m_savedDeclPath)
               == mdl::canonicalIdTech4DeclName(declPath);

        if (!lostLines.empty() && !matchesLastWritten)
        {
          if (!confirmLostLines(chosenMtrFile, lostLines))
          {
            return false;
          }
        }
        else if (!sameMaterialInSameFile)
        {
          const auto overwriteChoice = QMessageBox::question(
            this,
            tr("Overwrite Material?"),
            tr("Material '%1' already exists in '%2'.\n\nOverwrite this material "
               "declaration?")
              .arg(QString::fromStdString(declPath))
              .arg(QString::fromStdString(chosenMtrFile)),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
          if (overwriteChoice != QMessageBox::Yes)
          {
            return false;
          }
        }
      }
    }
  }

  ec.clear();
  const auto isMovingSameDecl =
    !m_spec.loadedMtrPath.empty() && !sameFile && !m_spec.loadedDeclPath.empty()
    && mdl::canonicalIdTech4DeclName(m_spec.loadedDeclPath)
         == mdl::canonicalIdTech4DeclName(declPath)
    && isDirectlyInDirectory(m_spec.loadedMtrPath, matDir);
  if (isMovingSameDecl && std::filesystem::is_regular_file(m_spec.loadedMtrPath, ec))
  {
    auto in = std::ifstream{m_spec.loadedMtrPath, std::ios::binary};
    if (in.is_open())
    {
      const auto sourceText = std::string{
        std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
      if (const auto sourceDecl = mdl::materialDeclText(sourceText, declPath))
      {
        const auto lostLines = mdl::materialDeclLinesLost(*sourceDecl, newDeclText);
        const auto key = writtenDeclKey(m_spec.loadedMtrPath, declPath);
        const auto writtenIt = m_lastWrittenDecls.find(key);
        const auto matchesLastWritten =
          writtenIt != m_lastWrittenDecls.end()
          && foldWhitespace(*sourceDecl) == writtenIt->second;

        if (
          !lostLines.empty() && !matchesLastWritten
          && !confirmLostLines(m_spec.loadedMtrPath.filename().string(), lostLines))
        {
          return false;
        }
      }
    }
  }

  if (hasAnyNonIdentityFilters())
  {
    const auto choice = QMessageBox::question(
      this,
      tr("Bake Filter Adjustments?"),
      tr("One or more components have active filter adjustments.\n\n"
         "Saving will bake these adjustments into auto-named output copies "
         "under the mod folder (no adjustment stack is saved). Your original dragged-in "
         "source files remain untouched.\n\n"
         "Continue saving?"),
      QMessageBox::Save | QMessageBox::Cancel,
      QMessageBox::Save);
    if (choice != QMessageBox::Save)
    {
      return false;
    }
  }

  const auto saveRes =
    mdl::saveAssembledMaterial(modRoot, m_spec, m_images, chosenMtrFile);
  if (saveRes.is_error())
  {
    QMessageBox::warning(
      this,
      tr("Save Material Failed"),
      QString::fromStdString(std::get<Error>(saveRes.error()).msg));
    return false;
  }

  const auto& saved = saveRes.value();
  const auto savedFileName = saved.mtrPath.filename().string();
  m_spec.mtrFile = savedFileName;
  m_spec.loadedMtrPath = saved.mtrPath;
  m_spec.loadedDeclPath = saved.declPath;
  m_selectedMtrFile = savedFileName;
  m_lastSavedMtrFile = savedFileName;
  m_savedDeclPath = saved.declPath;
  m_lastWrittenDecls[writtenDeclKey(saved.mtrPath, saved.declPath)] =
    foldWhitespace(newDeclText);
  if (saved.movedFromMtrPath.has_value())
  {
    m_lastWrittenDecls.erase(writtenDeclKey(*saved.movedFromMtrPath, saved.declPath));
  }

  mdl::reloadMaterial(
    m_document.map(), saved.mtrPath, saved.declPath, saved.movedFromMtrPath);

  m_lastSavedRegisteredName = registeredNameForDecl(saved.declPath);
  if (m_createHotspotBtn)
  {
    m_createHotspotBtn->setEnabled(!m_lastSavedRegisteredName.empty());
  }

  m_undoStack->setClean();
  m_nonUndoableDirty = false;
  updateDirtyState();
  refreshFolderList();
  if (m_mtrFileCombo)
  {
    const bool prev = m_updatingUi;
    m_updatingUi = true;
    m_mtrFileCombo->setCurrentText(QString::fromStdString(savedFileName));
    m_updatingUi = prev;
  }
  emit materialSaved(saved.declPath, m_lastSavedRegisteredName);

  auto infoMsg = tr("Saved material '%1'\n.mtr: %2\nImages written: %3")
                   .arg(QString::fromStdString(saved.declPath))
                   .arg(pathAsQString(saved.mtrPath))
                   .arg(saved.writtenImagePaths.size());
  if (saved.movedFromMtrPath.has_value())
  {
    infoMsg += tr("\nMoved from: %1").arg(pathAsQString(*saved.movedFromMtrPath));
  }
  else if (saved.untouchedSourceMtrPath.has_value())
  {
    infoMsg +=
      tr("\nSaved as a new declaration; original file left untouched: %1")
        .arg(pathAsQString(*saved.untouchedSourceMtrPath));
  }
  QMessageBox::information(this, tr("Material Saved"), infoMsg);
  return true;
}

bool MaterialAssemblerWidget::confirmDiscardChanges()
{
  if (!m_dirty)
  {
    return true;
  }
  const auto matName = m_spec.name.empty() ? tr("Untitled Material")
                                           : QString::fromStdString(m_spec.name);
  const auto choice = QMessageBox::question(
    this,
    tr("Unsaved Material"),
    tr("Save changes to material '%1' before continuing?").arg(matName),
    QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
    QMessageBox::Save);
  if (choice == QMessageBox::Cancel)
  {
    return false;
  }
  if (choice == QMessageBox::Save && !saveMaterial())
  {
    return false;
  }
  return true;
}

bool MaterialAssemblerWidget::loadExistingMaterial()
{
  if (!confirmDiscardChanges())
  {
    return false;
  }
  const auto modRoot = resolveModRoot();
  const auto startDir = modRoot / "materials";
  const auto file = QFileDialog::getOpenFileName(
    this,
    tr("Load Existing Material (.mtr)"),
    pathAsQString(std::filesystem::is_directory(startDir) ? startDir : modRoot),
    tr("Doom 3 Material Files (*.mtr);;All Files (*)"));
  if (file.isEmpty())
  {
    return false;
  }

  const auto mtrPath = pathFromQString(file);
  auto chosenDecl = std::optional<std::string>{};
  {
    auto in = std::ifstream{mtrPath, std::ios::binary};
    if (in.is_open())
    {
      const auto mtrText = std::string{
        std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
      const auto declNames = mdl::listMaterialDeclNames(mtrText);
      if (declNames.size() > 1u)
      {
        auto dlg = QDialog{this};
        dlg.setWindowTitle(tr("Choose Material Declaration"));
        dlg.setModal(true);
        dlg.setMinimumSize(380, 320);

        auto* prompt = new QLabel{
          tr("'%1' contains %2 materials. Choose one to load:")
            .arg(pathAsQString(mtrPath.filename()))
            .arg(declNames.size()),
          &dlg};
        prompt->setWordWrap(true);

        auto* list = new QListWidget{&dlg};
        for (const auto& name : declNames)
        {
          list->addItem(QString::fromStdString(name));
        }
        list->setCurrentRow(0);
        QObject::connect(
          list, &QListWidget::itemDoubleClicked, &dlg, [&](QListWidgetItem*) {
            dlg.accept();
          });

        auto* buttons =
          new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg};
        QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

        auto* dlgLayout = new QVBoxLayout{&dlg};
        dlgLayout->addWidget(prompt);
        dlgLayout->addWidget(list, 1);
        dlgLayout->addWidget(buttons);

        if (dlg.exec() != QDialog::Accepted)
        {
          return false;
        }
        if (const auto* item = list->currentItem())
        {
          chosenDecl = item->text().toStdString();
        }
      }
    }
  }

  return loadMaterialFromMtrUnchecked(modRoot, mtrPath, chosenDecl);
}

bool MaterialAssemblerWidget::loadMaterialFromMtr(
  const std::filesystem::path& mtrPath, const std::optional<std::string>& declName)
{
  if (!confirmDiscardChanges())
  {
    return false;
  }
  return loadMaterialFromMtrUnchecked(resolveModRoot(), mtrPath, declName);
}

bool MaterialAssemblerWidget::loadMaterialFromMtrUnchecked(
  const std::filesystem::path& modRoot,
  const std::filesystem::path& mtrPath,
  const std::optional<std::string>& chosenDecl)
{
  auto loadedRes = mdl::loadAssembledMaterialFromMtr(modRoot, mtrPath, chosenDecl);
  if (loadedRes.is_error())
  {
    QMessageBox::warning(
      this,
      tr("Load Material Failed"),
      QString::fromStdString(std::get<Error>(loadedRes.error()).msg));
    return false;
  }

  const auto loadedDeclPath = std::move(loadedRes.value().loadedDeclPath);
  const auto loadedDeclText = std::move(loadedRes.value().loadedDeclText);
  m_spec = std::move(loadedRes.value().spec);
  m_selectedMtrFile = m_spec.mtrFile;
  m_images = std::move(loadedRes.value().images);
  rebuildAllProxies();
  m_cachedPreviewEffectiveRmao.reset();
  m_undoStack->clear();
  m_undoStack->setClean();
  m_nonUndoableDirty = false;
  bumpFilterMergeEpoch();
  m_activeFilterSlot = mdl::MaterialComponentSlot::BaseColor;
  m_activeRmaoChannel = mdl::RmaoChannel::Roughness;
  const auto decl = mdl::materialDeclPath(m_spec.folder, m_spec.name);
  const auto canonicalLoadedDecl = mdl::canonicalIdTech4DeclName(loadedDeclPath);
  m_savedDeclPath = loadedDeclPath;
  const auto candidateRegisteredName = registeredNameForDecl(canonicalLoadedDecl);
  if (
    !candidateRegisteredName.empty()
    && m_document.map().materialManager().material(candidateRegisteredName) != nullptr)
  {
    m_lastSavedRegisteredName = candidateRegisteredName;
  }
  else
  {
    m_lastSavedRegisteredName.clear();
  }
  if (m_createHotspotBtn)
  {
    m_createHotspotBtn->setEnabled(!m_lastSavedRegisteredName.empty());
  }

  if (
    !loadedDeclText.empty()
    && canonicalLoadedDecl == mdl::canonicalIdTech4DeclName(decl)
    && mdl::materialDeclLinesLost(loadedDeclText, generatedMtrText()).empty())
  {
    m_lastWrittenDecls[writtenDeclKey(mtrPath, decl)] = foldWhitespace(loadedDeclText);
  }
  else if (!decl.empty())
  {
    m_lastWrittenDecls.erase(writtenDeclKey(mtrPath, decl));
  }

  refreshFolderList();
  syncUiFromSpec();
  updateWorkflowVisibility();
  markPreviewDirty(MaterialAssemblerPreviewWidget::DirtyAll);
  updatePreviewAndMtr();
  updateDirtyState();
  emit materialTitleChanged(
    m_spec.name.empty() ? tr("Untitled Material") : QString::fromStdString(m_spec.name));

  if (!canonicalLoadedDecl.empty() && !canonicalLoadedDecl.starts_with("textures/"))
  {
    const auto targetDecl = decl.empty() ? std::string{"textures/..."} : decl;
    QMessageBox::information(
      this,
      tr("Material Outside textures/"),
      tr("This material is not under textures/. Saving it here makes a new material "
         "%1; the original stays as it is.")
        .arg(QString::fromStdString(targetDecl)));
  }
  return true;
}

void MaterialAssemblerWidget::dragEnterEvent(QDragEnterEvent* event)
{
  if (!extractImageUrls(event->mimeData()).empty())
  {
    event->acceptProposedAction();
    return;
  }
  QWidget::dragEnterEvent(event);
}

void MaterialAssemblerWidget::dropEvent(QDropEvent* event)
{
  auto paths = extractImageUrls(event->mimeData());
  if (!paths.empty())
  {
    event->acceptProposedAction();
    QTimer::singleShot(
      0,
      this,
      [self = QPointer<MaterialAssemblerWidget>{this}, paths = std::move(paths)]() {
        if (self)
        {
          self->importImageFiles(paths);
        }
      });
    return;
  }
  QWidget::dropEvent(event);
}

} // namespace tb::ui
