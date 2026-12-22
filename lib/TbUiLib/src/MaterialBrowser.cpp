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

#include "ui/MaterialBrowser.h"

#include <QAbstractItemView>
#include <QAction>
#include <QColor>
#include <QComboBox>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPalette>
#include <QPoint>
#include <QPushButton>
#include <QScrollBar>
#include <QSize>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <QVariant>
#include <QtGlobal>

#include "base/PreferenceManager.h"
#include "gl/Material.h"
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "mdl/Entity.h"
#include "mdl/EntityProperties.h"
#include "mdl/GameConfig.h"
#include "mdl/GameFileSystem.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "mdl/Map_Assets.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "ui/CollapsibleBlade.h"
#include "ui/MapDocument.h"
#include "ui/MapWindow.h"
#include "ui/MaterialBrowserView.h"
#include "ui/MtrFileEditor.h"
#include "ui/QColorUtils.h"
#include "ui/QPathUtils.h"
#include "ui/SearchBox.h"
#include "ui/Splitter.h"
#include "ui/ViewConstants.h"

#include "kd/ranges/contains.h"
#include "kd/string_compare.h"
#include "kd/string_format.h"
#include "kd/string_utils.h"

#include <algorithm>
#include <system_error>
#include <unordered_map>

// for use in QVariant
Q_DECLARE_METATYPE(tb::ui::MaterialSortOrder)

namespace tb::ui
{
namespace
{

constexpr auto HasDeclFilterRole = Qt::UserRole;
constexpr auto DeclFilePathRole = Qt::UserRole + 1;

class DeclFileItemDelegate : public QStyledItemDelegate
{
public:
  explicit DeclFileItemDelegate(QObject* parent = nullptr)
    : QStyledItemDelegate{parent}
  {
  }

  void paint(
    QPainter* painter,
    const QStyleOptionViewItem& option,
    const QModelIndex& index) const override
  {
    painter->save();

    const auto fontSize = std::max(1, pref(Preferences::BrowserFontSize));
    auto itemFont = option.font;
    itemFont.setPixelSize(fontSize);
    painter->setFont(itemFont);

    const auto groupBgColor = toQColor(pref(Preferences::BrowserGroupBackgroundColor));
    const auto textColor = toQColor(pref(Preferences::BrowserTextColor));

    const auto headingRect = option.rect.adjusted(0, 1, 0, -1);
    painter->fillRect(headingRect, groupBgColor);

    if (option.state.testFlag(QStyle::State_MouseOver))
    {
      painter->fillRect(headingRect, QColor{255, 255, 255, 18});
    }

    const auto textRect = headingRect.adjusted(4, 0, -4, 0);
    const auto text = index.data(Qt::DisplayRole).toString();
    const auto elided =
      painter->fontMetrics().elidedText(text, Qt::ElideMiddle, textRect.width());
    painter->setPen(textColor);
    painter->drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, elided);

    painter->restore();
  }

  QSize sizeHint(
    const QStyleOptionViewItem& option, const QModelIndex& /* index */) const override
  {
    const auto fontSize = std::max(1, pref(Preferences::BrowserFontSize));
    auto itemFont = option.font;
    itemFont.setPixelSize(fontSize);
    const auto fm = QFontMetrics{itemFont};
    const auto rowHeight = std::max(fontSize + 6, fm.height() + 6);
    return QSize{option.rect.width(), rowHeight};
  }
};

} // namespace

bool matchesMaterialFileFilter(
  const std::string_view fileName, const std::string_view filterText)
{
  const auto patterns = kdl::str_split(filterText, " ");
  return std::ranges::all_of(patterns, [&](const auto& pattern) {
    return kdl::ci::str_contains(fileName, pattern);
  });
}

MaterialBrowser::MaterialBrowser(
  AppController& appController,
  MapDocument& document,
  const MaterialBrowserScope scope,
  QWidget* parent)
  : QWidget{parent}
  , m_appController{appController}
  , m_document{document}
  , m_scope{scope}
{
  createGui(appController, scope);
  bindEvents();
  connectObservers();
  reloadWithFileList();
}

const gl::Material* MaterialBrowser::selectedMaterial() const
{
  return m_view->selectedMaterial();
}

void MaterialBrowser::setSelectedMaterial(const gl::Material* selectedMaterial)
{
  m_view->setSelectedMaterial(selectedMaterial);
}

void MaterialBrowser::revealMaterial(const gl::Material* material)
{
  if (material && m_activeDeclFile.has_value())
  {
    if (!kdl::ci::str_is_equal(
          material->declFile().generic_string(), m_activeDeclFile->generic_string()))
    {
      setActiveDeclFile(std::nullopt);
    }
  }
  setFilterText("");
  m_view->revealMaterial(material);
}

void MaterialBrowser::setSortOrder(const MaterialSortOrder sortOrder)
{
  m_view->setSortOrder(sortOrder);
  switch (sortOrder)
  {
  case MaterialSortOrder::Name:
    m_sortOrderChoice->setCurrentIndex(0);
    break;
  case MaterialSortOrder::Usage:
    m_sortOrderChoice->setCurrentIndex(1);
    break;
    switchDefault();
  }
}

void MaterialBrowser::setGroup(const bool group)
{
  m_view->setGroup(group);
  m_groupButton->setChecked(group);
}

void MaterialBrowser::setHideUnused(const bool hideUnused)
{
  m_view->setHideUnused(hideUnused);
  m_usedButton->setChecked(hideUnused);
}

void MaterialBrowser::setFilterText(const std::string& filterText)
{
  m_view->setFilterText(filterText);
  m_filterBox->setText(QString::fromStdString(filterText));
}

void MaterialBrowser::setDndEnabled(const bool enabled)
{
  m_view->setDndEnabled(enabled);
}

CollapsibleBladePane* MaterialBrowser::fileBladePane() const
{
  return m_fileBladePane;
}

/**
 * See EntityBrowser::createGui
 */
void MaterialBrowser::createGui(
  AppController& appController, const MaterialBrowserScope scope)
{
  auto* browserPanel = new QWidget{};
  m_scrollBar = new QScrollBar{Qt::Vertical};

  m_view = new MaterialBrowserView{appController, m_scrollBar, m_document, scope};

  auto* browserPanelSizer = new QHBoxLayout{};
  browserPanelSizer->setContentsMargins(0, 0, 0, 0);
  browserPanelSizer->setSpacing(0);
  browserPanelSizer->addWidget(m_view, 1);
  browserPanelSizer->addWidget(m_scrollBar, 0);
  browserPanel->setLayout(browserPanelSizer);

  m_filePanel = new QWidget{};
  m_filePanel->setObjectName("MaterialBrowser_FilePanel");
  m_filePanel->setMinimumWidth(0);

  m_fileFilterBox = createSearchBox();
  m_fileFilterBox->setObjectName("MaterialBrowser_FileFilterBox");
  m_fileFilterBox->setPlaceholderText(tr("Files..."));
  connect(m_fileFilterBox, &QLineEdit::textChanged, this, [this]() {
    populateFileListWidget();
  });

  m_fileList = new QListWidget{};
  m_fileList->setObjectName("MaterialBrowser_FileList");
  m_fileList->setFrameShape(QFrame::NoFrame);
  m_fileList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  m_fileList->setSelectionMode(QAbstractItemView::SingleSelection);
  m_fileList->setMouseTracking(true);
  m_fileList->setItemDelegate(new DeclFileItemDelegate{m_fileList});
  m_fileList->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(
    m_fileList,
    &QWidget::customContextMenuRequested,
    this,
    &MaterialBrowser::onFileListContextMenu);
  connect(
    m_fileList,
    &QListWidget::itemClicked,
    this,
    &MaterialBrowser::onFileItemActivated);
  connect(
    m_fileList,
    &QListWidget::itemActivated,
    this,
    &MaterialBrowser::onFileItemActivated);

  auto* fileFilterLayout = new QHBoxLayout{};
  fileFilterLayout->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  fileFilterLayout->setSpacing(0);
  fileFilterLayout->addWidget(m_fileFilterBox);

  auto* filePanelLayout = new QVBoxLayout{};
  filePanelLayout->setContentsMargins(0, 0, 0, 0);
  filePanelLayout->setSpacing(0);
  filePanelLayout->addLayout(fileFilterLayout, 0);
  filePanelLayout->addWidget(m_fileList, 1);
  m_filePanel->setLayout(filePanelLayout);

  m_splitter = new Splitter{Qt::Horizontal};
  m_splitter->setObjectName("MaterialBrowser_Splitter");

  m_fileBladePane = new CollapsibleBladePane{
    tr("Folders"), m_filePanel, BladeEdge::Left, 0, m_splitter};
  m_fileBladePane->setObjectName("MaterialBrowser_FileBladePane");

  m_splitter->addWidget(m_fileBladePane);
  m_splitter->addWidget(browserPanel);
  m_splitter->setCollapsible(0, true);
  m_splitter->setCollapsible(1, false);
  m_splitter->setStretchFactor(0, 0);
  m_splitter->setStretchFactor(1, 1);
  m_fileBladePane->attachToSplitter(m_splitter, 0, 1, 180);
  updateFileListStyle();
  updateSplitterForGame(true);

  m_sortOrderChoice = new QComboBox{};
  m_sortOrderChoice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  m_sortOrderChoice->setMinimumContentsLength(5);
  m_sortOrderChoice->addItem(tr("Name"), QVariant::fromValue(MaterialSortOrder::Name));
  m_sortOrderChoice->addItem(tr("Usage"), QVariant::fromValue(MaterialSortOrder::Usage));
  m_sortOrderChoice->setCurrentIndex(0);
  m_sortOrderChoice->setToolTip(tr("Select ordering criterion"));
  connect(
    m_sortOrderChoice, QOverload<int>::of(&QComboBox::activated), this, [&](int index) {
      auto sortOrder =
        static_cast<MaterialSortOrder>(m_sortOrderChoice->itemData(index).toInt());
      m_view->setSortOrder(sortOrder);
    });

  m_groupButton = new QPushButton{tr("Group")};
  m_groupButton->setMinimumWidth(0);
  m_groupButton->setToolTip(tr("Group materials by material collection"));
  m_groupButton->setCheckable(true);
  connect(m_groupButton, &QAbstractButton::clicked, this, [&]() {
    m_view->setGroup(m_groupButton->isChecked());
  });

  m_usedButton = new QPushButton{tr("Used")};
  m_usedButton->setMinimumWidth(0);
  m_usedButton->setToolTip(tr("Only show materials currently in use"));
  m_usedButton->setCheckable(true);
  connect(m_usedButton, &QAbstractButton::clicked, this, [&]() {
    m_view->setHideUnused(m_usedButton->isChecked());
  });

  // like "Used", this lasts for the session only
  m_missingButton = new QPushButton{tr("Hide missing")};
  m_missingButton->setMinimumWidth(0);
  m_missingButton->setToolTip(tr("Hide materials whose preview image was not found"));
  m_missingButton->setCheckable(true);
  connect(m_missingButton, &QAbstractButton::clicked, this, [&]() {
    m_view->setHideMissing(m_missingButton->isChecked());
  });

  m_filterBox = createSearchBox();
  connect(m_filterBox, &QLineEdit::textChanged, this, [&]() {
    m_view->setFilterText(m_filterBox->text().toStdString());
  });

  auto* controlLayout = new QHBoxLayout{};
  controlLayout->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  controlLayout->setSpacing(LayoutConstants::NarrowHMargin);
  controlLayout->addWidget(m_sortOrderChoice);
  controlLayout->addWidget(m_groupButton);
  controlLayout->addWidget(m_usedButton);
  controlLayout->addWidget(m_missingButton);
  controlLayout->addWidget(m_filterBox, 1);

  auto* outerLayout = new QVBoxLayout{};
  outerLayout->setContentsMargins(0, 0, 0, 0);
  outerLayout->setSpacing(0);
  outerLayout->addLayout(controlLayout, 0);
  outerLayout->addWidget(m_splitter, 1);

  setLayout(outerLayout);
}

void MaterialBrowser::bindEvents()
{
  connect(
    m_view,
    &MaterialBrowserView::materialSelected,
    this,
    &MaterialBrowser::materialSelected);
  connect(
    m_view,
    &MaterialBrowserView::materialActivated,
    this,
    &MaterialBrowser::materialActivated);
}

void MaterialBrowser::connectObservers()
{
  m_notifierConnection +=
    m_document.documentWasLoadedNotifier.connect([&] { reloadWithFileList(); });
  m_notifierConnection += m_document.documentDidChangeNotifier.connect([&] {
    if (enabledMaterialCollectionsProp() != m_enabledMaterialCollectionsProp)
    {
      reloadWithFileList();
    }
  });
  m_notifierConnection +=
    m_document.materialCollectionsDidChangeNotifier.connect([&] { reloadWithFileList(); });
  m_notifierConnection += m_document.currentMaterialNameDidChangeNotifier.connect(
    [&] { updateSelectedMaterial(); });

  auto& prefs = PreferenceManager::instance();
  m_notifierConnection +=
    prefs.preferenceDidChangeNotifier.connect([&](const auto& path) {
      if (path == m_document.map().gameInfo().gamePathPreference.path)
      {
        reloadWithFileList();
      }
      else if (path == Preferences::MaterialBrowserIconSize.path)
      {
        reload();
      }
      else if (
        path == Preferences::BrowserFontSize.path
        || path == Preferences::RendererFontPath.path)
      {
        updateFileListStyle();
        reload();
      }
      else
      {
        updateFileListStyle();
        m_view->update();
      }
    });
}

void MaterialBrowser::reload()
{
  if (m_view)
  {
    updateSelectedMaterial();
    m_view->invalidate();
    m_view->update();
  }
}

void MaterialBrowser::reloadWithFileList()
{
  m_enabledMaterialCollectionsProp = enabledMaterialCollectionsProp();
  if (m_view)
  {
    updateSplitterForGame(false);
    rebuildFileList();
    reload();
  }
}

std::optional<std::string> MaterialBrowser::enabledMaterialCollectionsProp() const
{
  if (
    const auto* prop = m_document.map().worldNode().entity().property(
      mdl::EntityPropertyKeys::TbEnabledMaterialCollections))
  {
    return *prop;
  }
  return std::nullopt;
}

void MaterialBrowser::updateSelectedMaterial()
{
  auto& map = m_document.map();

  const auto& materialName = map.currentMaterialName();
  const auto* material = map.materialManager().material(materialName);
  m_view->setSelectedMaterial(material);
}

void MaterialBrowser::rebuildFileList()
{
  const auto& map = m_document.map();
  const auto enabledCollections = mdl::enabledMaterialCollections(map);
  const auto& utilityMaterials = map.gameInfo().gameConfig.materialConfig.utilityMaterials;

  auto rawMaterials = std::vector<const gl::Material*>{};
  for (const auto& collection : map.materialManager().collections())
  {
    if (kdl::ranges::contains(enabledCollections, collection.path()))
    {
      for (const auto& material : collection.materials())
      {
        rawMaterials.push_back(&material);
      }
    }
  }

  const auto scopedMaterials = ui::filterMaterials(
    std::move(rawMaterials), false, false, "", m_scope, utilityMaterials);

  auto countsByKey = std::unordered_map<std::string, DeclFileEntry>{};
  size_t noDeclCount = 0;

  for (const auto* material : scopedMaterials)
  {
    const auto& declFile = material->declFile();
    if (declFile.empty())
    {
      ++noDeclCount;
      continue;
    }

    const auto key = kdl::str_to_lower(declFile.generic_string());
    const auto it = countsByKey
                      .try_emplace(
                        key,
                        DeclFileEntry{
                          .declFile = declFile,
                          .displayName = declFile.filename().string(),
                          .count = 0,
                        })
                      .first;
    ++it->second.count;
  }

  auto entries = std::vector<DeclFileEntry>{};
  entries.reserve(countsByKey.size());
  for (auto& pair : countsByKey)
  {
    entries.push_back(std::move(pair.second));
  }
  std::ranges::sort(entries, [](const auto& lhs, const auto& rhs) {
    const auto cmp = kdl::ci::str_compare(lhs.displayName, rhs.displayName);
    if (cmp != 0)
    {
      return cmp < 0;
    }
    return lhs.declFile.generic_string() < rhs.declFile.generic_string();
  });

  const auto totalCount = scopedMaterials.size();
  const auto listChanged =
    totalCount != m_totalMaterialCount || noDeclCount != m_noDeclFileCount
    || entries != m_fileEntries;

  m_totalMaterialCount = totalCount;
  m_noDeclFileCount = noDeclCount;
  m_fileEntries = std::move(entries);

  auto activeReset = false;
  if (m_activeDeclFile.has_value())
  {
    const auto stillPresent = [&]() {
      if (m_activeDeclFile->empty())
      {
        return !m_fileEntries.empty() && m_noDeclFileCount > 0;
      }
      const auto activePath = m_activeDeclFile->generic_string();
      return std::ranges::any_of(m_fileEntries, [&](const auto& entry) {
        return kdl::ci::str_is_equal(entry.declFile.generic_string(), activePath);
      });
    }();

    if (!stillPresent)
    {
      m_activeDeclFile = std::nullopt;
      m_view->setDeclFileFilter(std::nullopt);
      activeReset = true;
    }
  }

  if (listChanged || activeReset || (m_fileList && m_fileList->count() == 0))
  {
    populateFileListWidget();
  }
}

void MaterialBrowser::populateFileListWidget()
{
  if (!m_fileList)
  {
    return;
  }

  const auto filterText =
    m_fileFilterBox ? m_fileFilterBox->text().toStdString() : std::string{};
  const auto prevScroll = m_fileList->verticalScrollBar()
                            ? m_fileList->verticalScrollBar()->value()
                            : 0;

  m_fileList->clear();

  const auto addRow = [&](
                        const std::string& label,
                        const size_t count,
                        const std::optional<std::filesystem::path>& declFile,
                        const QString& tooltip) {
    const auto active = isActiveDeclFile(declFile);
    const auto prefix = active ? "[-] " : "[+] ";
    const auto text =
      QString::fromStdString(prefix + label + " (" + std::to_string(count) + ")");
    auto* item = new QListWidgetItem{text, m_fileList};
    item->setData(HasDeclFilterRole, declFile.has_value());
    item->setData(
      DeclFilePathRole,
      declFile.has_value() ? pathAsGenericQString(*declFile) : QString{});
    item->setToolTip(tooltip);
    if (active)
    {
      m_fileList->setCurrentItem(item);
    }
  };

  addRow(
    "All materials",
    m_totalMaterialCount,
    std::nullopt,
    tr("Show materials from all files"));

  for (const auto& entry : m_fileEntries)
  {
    if (matchesMaterialFileFilter(entry.displayName, filterText))
    {
      addRow(
        entry.displayName,
        entry.count,
        entry.declFile,
        pathAsGenericQString(entry.declFile));
    }
  }

  if (!m_fileEntries.empty() && m_noDeclFileCount > 0)
  {
    const auto noFileLabel = std::string{"(no .mtr file)"};
    if (matchesMaterialFileFilter(noFileLabel, filterText))
    {
      addRow(
        noFileLabel,
        m_noDeclFileCount,
        std::filesystem::path{},
        tr("Image-only materials not declared in a .mtr file"));
    }
  }

  if (auto* sb = m_fileList->verticalScrollBar())
  {
    sb->setValue(prevScroll);
  }
}

void MaterialBrowser::updateFileListStyle()
{
  if (!m_fileList)
  {
    return;
  }

  const auto bgColor = toQColor(pref(Preferences::BrowserBackgroundColor));
  auto listPalette = m_fileList->palette();
  listPalette.setColor(QPalette::Base, bgColor);
  listPalette.setColor(QPalette::Window, bgColor);
  m_fileList->setPalette(listPalette);
  m_fileList->setAutoFillBackground(true);
  if (auto* vp = m_fileList->viewport())
  {
    vp->setPalette(listPalette);
    vp->setAutoFillBackground(true);
    vp->update();
  }
  m_fileList->doItemsLayout();
}

void MaterialBrowser::updateSplitterForGame(const bool forceInitial)
{
  if (!m_splitter)
  {
    return;
  }

  const auto hasShaderFiles =
    !m_document.map().gameInfo().gameConfig.materialConfig.shaderSearchPath.empty();
  if (!forceInitial && hasShaderFiles == m_hasShaderFiles)
  {
    return;
  }
  m_hasShaderFiles = hasShaderFiles;

  const auto totalWidth = std::max(m_splitter->width(), 500);
  if (hasShaderFiles)
  {
    constexpr auto initialPanelWidth = 180;
    if (m_fileBladePane)
    {
      m_fileBladePane->setHidden(false);
      m_fileBladePane->setCollapsible(true);
      m_fileBladePane->setCollapsed(false);
    }
    m_splitter->setCollapsible(0, false);
    m_splitter->setSizes(
      {initialPanelWidth, std::max(100, totalWidth - initialPanelWidth)});
  }
  else
  {
    if (m_fileBladePane)
    {
      m_fileBladePane->setCollapsible(false);
      m_fileBladePane->setHidden(true);
    }
    m_splitter->setCollapsible(0, true);
    m_splitter->setSizes({0, totalWidth});
  }
}

bool MaterialBrowser::isActiveDeclFile(
  const std::optional<std::filesystem::path>& declFile) const
{
  if (!m_activeDeclFile.has_value() && !declFile.has_value())
  {
    return true;
  }
  if (m_activeDeclFile.has_value() && declFile.has_value())
  {
    return kdl::ci::str_is_equal(
      m_activeDeclFile->generic_string(), declFile->generic_string());
  }
  return false;
}

void MaterialBrowser::setActiveDeclFile(std::optional<std::filesystem::path> declFile)
{
  if (isActiveDeclFile(declFile))
  {
    return;
  }
  m_activeDeclFile = std::move(declFile);
  m_view->setDeclFileFilter(m_activeDeclFile);
  populateFileListWidget();
}

void MaterialBrowser::onFileItemActivated(QListWidgetItem* item)
{
  if (!item)
  {
    return;
  }

  const auto hasFilter = item->data(HasDeclFilterRole).toBool();
  if (!hasFilter)
  {
    setActiveDeclFile(std::nullopt);
  }
  else
  {
    setActiveDeclFile(pathFromQString(item->data(DeclFilePathRole).toString()));
  }
}

void MaterialBrowser::onFileListContextMenu(const QPoint& pos)
{
  if (!m_fileList)
  {
    return;
  }

  const auto* item = m_fileList->itemAt(pos);
  if (!item || !item->data(HasDeclFilterRole).toBool())
  {
    return;
  }

  const auto declPathStr = item->data(DeclFilePathRole).toString();
  if (declPathStr.isEmpty())
  {
    return;
  }

  const auto declFile = pathFromQString(declPathStr);
  auto menu = QMenu{this};
  auto* editAction = menu.addAction(tr("Edit .mtr"));
  editAction->setObjectName("MaterialBrowser_EditMtrAction");
  connect(editAction, &QAction::triggered, this, [this, declFile]() {
    openMtrFileEditor(declFile);
  });
  menu.exec(m_fileList->viewport()->mapToGlobal(pos));
}

void MaterialBrowser::openMtrFileEditor(const std::filesystem::path& declFile)
{
  const auto& map = m_document.map();
  auto diskPath = std::filesystem::path{};
  auto ec = std::error_code{};

  if (const auto absRes = map.gameFileSystem().makeAbsolute(declFile);
      absRes.is_success() && std::filesystem::is_regular_file(absRes.value(), ec))
  {
    diskPath = absRes.value();
  }
  else if (const auto gamePath = map.gamePath(); !gamePath.empty())
  {
    const auto& defaultMod = map.gameInfo().gameConfig.fileSystemConfig.searchPath;
    if (!defaultMod.empty())
    {
      const auto candidate = gamePath / defaultMod / declFile;
      ec.clear();
      if (std::filesystem::is_regular_file(candidate, ec))
      {
        diskPath = candidate;
      }
    }
    if (diskPath.empty())
    {
      const auto candidate = gamePath / declFile;
      ec.clear();
      if (std::filesystem::is_regular_file(candidate, ec))
      {
        diskPath = candidate;
      }
    }
  }

  if (diskPath.empty())
  {
    QMessageBox::information(
      this,
      tr("Edit .mtr"),
      tr("'%1' is not an editable file on disk (it may be inside an archive such as a "
         ".pk4) and cannot be modified directly.")
        .arg(pathAsQString(declFile.filename())));
    return;
  }

  QWidget* ownerWindow = window();
  for (auto* w = static_cast<QWidget*>(this); w != nullptr; w = w->parentWidget())
  {
    if (auto* mapWin = qobject_cast<MapWindow*>(w))
    {
      ownerWindow = mapWin;
      break;
    }
  }

  MtrFileEditor::openOrRaise(
    m_appController, m_document, declFile, diskPath, ownerWindow);
}

} // namespace tb::ui
