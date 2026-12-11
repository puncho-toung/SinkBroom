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

#include "ui/HotspotBrowser.h"

#include <QApplication>
#include <QComboBox>
#include <QDesktopServices>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QUrl>
#include <QVBoxLayout>

#include "base/Logger.h"
#include "gl/Material.h"
#include "gl/MaterialManager.h"
#include "img/Image.h"
#include "mdl/GameConfig.h"
#include "mdl/GameFileSystem.h"
#include "mdl/GameInfo.h"
#include "mdl/HotspotAtlasBaker.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/HotspotSheet.h"
#include "mdl/Map.h"
#include "mdl/Map_Hotspots.h"
#include "ui/HotspotEditorRegistry.h"
#include "ui/HotspotUiUtils.h"
#include "ui/MapDocument.h"
#include "ui/QPathUtils.h"
#include "ui/QStyleUtils.h"
#include "ui/ViewConstants.h"

#include "kd/string_compare.h"
#include "kd/string_format.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <functional>

namespace tb::ui
{
namespace
{

constexpr int ThumbSize = 96;
constexpr int RolePathKey = Qt::UserRole + 1;

QImage imgToQImage(const img::Image& img)
{
  return hotspotImgToQImage(img);
}

class HotspotListWidget : public QListWidget
{
public:
  std::function<void()> onBlankClicked;

  explicit HotspotListWidget(QWidget* parent = nullptr)
    : QListWidget{parent}
  {
    setDragEnabled(false);
    setSelectionMode(QAbstractItemView::SingleSelection);
    setViewMode(QListView::IconMode);
    setResizeMode(QListView::Adjust);
    setMovement(QListView::Static);
    setWrapping(true);
    setIconSize(QSize{ThumbSize, ThumbSize});
    setGridSize(QSize{ThumbSize + 24, ThumbSize + 38});
    setSpacing(6);
    setWordWrap(true);
    setContextMenuPolicy(Qt::CustomContextMenu);
  }

protected:
  void mousePressEvent(QMouseEvent* event) override
  {
    if (event && event->button() == Qt::LeftButton && !itemAt(event->pos()))
    {
      clearSelection();
      setCurrentItem(nullptr);
      if (onBlankClicked)
      {
        onBlankClicked();
      }
      event->accept();
      return;
    }
    QListWidget::mousePressEvent(event);
  }
};

bool matchesFilter(const mdl::HotspotEntry& entry, const QString& rawFilter)
{
  const auto filter = rawFilter.trimmed();
  if (filter.isEmpty())
  {
    return true;
  }

  const auto lower = filter.toLower();
  if (lower.startsWith("tag:"))
  {
    const auto wantedTag = lower.mid(4).trimmed().toStdString();
    if (wantedTag.empty())
    {
      return true;
    }
    for (const auto& t : entry.sheet.tags)
    {
      if (kdl::ci::str_contains(t, wantedTag))
      {
        return true;
      }
    }
    for (const auto& isl : entry.sheet.islands)
    {
      if (!isl.tag.empty() && kdl::ci::str_contains(isl.tag, wantedTag))
      {
        return true;
      }
    }
    return false;
  }

  const auto needle = lower.toStdString();
  if (kdl::ci::str_contains(entry.sheet.name, needle)
      || kdl::ci::str_contains(entry.relativePathString, needle))
  {
    return true;
  }
  for (const auto& t : entry.sheet.tags)
  {
    if (kdl::ci::str_contains(t, needle))
    {
      return true;
    }
  }
  for (const auto& mat : mdl::allSheetMaterials(entry.sheet))
  {
    if (kdl::ci::str_contains(mat, needle))
    {
      return true;
    }
  }
  return false;
}

bool matchesCategory(const mdl::HotspotEntry& entry, const QString& category)
{
  if (category.isEmpty() || category == "All")
  {
    return true;
  }
  const auto parentRel = entry.relativePath.parent_path().generic_string();
  const auto catStd = category.toStdString();
  if (catStd == "(Root)")
  {
    return parentRel.empty();
  }
  return parentRel == catStd || parentRel.starts_with(catStd + "/");
}

} // namespace

HotspotBrowser::HotspotBrowser(
  AppController& appController, MapDocument& document, QWidget* parent)
  : QWidget{parent}
  , m_appController{appController}
  , m_document{document}
{
  createGui();
  connectObservers();
  refresh();
}

void HotspotBrowser::createGui()
{
  m_searchBox = new QLineEdit{};
  m_searchBox->setPlaceholderText(tr("Search sheets, material, or tag:..."));
  m_searchBox->setClearButtonEnabled(true);

  m_createButton = new QPushButton{tr("+")};
  m_createButton->setToolTip(tr("Create or open a hotspot sheet in TextureDoc"));
  m_createButton->setFixedWidth(28);

  m_rescanButton = new QPushButton{tr("Rescan")};
  m_rescanButton->setToolTip(tr("Rescan hotspot folders for .hotspot files"));

  auto* topBar = new QHBoxLayout{};
  topBar->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    0);
  topBar->setSpacing(LayoutConstants::NarrowHMargin);
  topBar->addWidget(m_searchBox, 1);
  topBar->addWidget(m_createButton);
  topBar->addWidget(m_rescanButton);

  m_categoryCombo = new QComboBox{};
  m_categoryCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  m_categoryCombo->addItem(tr("All"), QString{"All"});

  auto* secondBar = new QHBoxLayout{};
  secondBar->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    0,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  secondBar->setSpacing(LayoutConstants::NarrowHMargin);
  secondBar->addWidget(new QLabel{tr("Folder:")});
  secondBar->addWidget(m_categoryCombo, 1);

  m_activeSheetBanner = new QWidget{};
  m_activeSheetBanner->setObjectName("HotspotInspector_ActiveHotspotBanner");
  m_activeSheetLabel = new QLabel{};
  setInfoStyle(m_activeSheetLabel);
  m_clearActiveSheetButton = new QPushButton{tr("\u00D7")};
  m_clearActiveSheetButton->setObjectName("HotspotInspector_ClearHotspotButton");
  m_clearActiveSheetButton->setFixedSize(20, 20);
  m_clearActiveSheetButton->setToolTip(tr("Clear selected hotspot sheet preview"));
  auto* bannerLayout = new QHBoxLayout{m_activeSheetBanner};
  bannerLayout->setContentsMargins(
    LayoutConstants::NarrowHMargin, 2, LayoutConstants::NarrowHMargin, 2);
  bannerLayout->setSpacing(LayoutConstants::NarrowHMargin);
  bannerLayout->addWidget(m_activeSheetLabel, 1);
  bannerLayout->addWidget(m_clearActiveSheetButton);
  m_activeSheetBanner->setVisible(false);

  connect(m_clearActiveSheetButton, &QPushButton::clicked, this, [this]() {
    m_document.map().setSelectedHotspotSheetKey({});
  });

  auto* list = new HotspotListWidget{};
  list->setObjectName("HotspotInspector_HotspotList");
  list->onBlankClicked = [this]() { m_document.map().setSelectedHotspotSheetKey({}); };
  m_listWidget = list;

  m_emptyLabel = new QLabel{};
  m_emptyLabel->setObjectName("HotspotInspector_HotspotEmptyLabel");
  m_emptyLabel->setAlignment(Qt::AlignCenter);
  m_emptyLabel->setWordWrap(true);
  setInfoStyle(m_emptyLabel);

  m_stack = new QStackedWidget{};
  m_stack->addWidget(m_listWidget);
  m_stack->addWidget(m_emptyLabel);

  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(LayoutConstants::NarrowVMargin);
  layout->addLayout(topBar);
  layout->addLayout(secondBar);
  layout->addWidget(m_activeSheetBanner);
  layout->addWidget(m_stack, 1);
  setLayout(layout);

  connect(m_searchBox, &QLineEdit::textChanged, this, [this]() { populateList(); });
  connect(
    m_categoryCombo,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    [this]() { populateList(); });
  connect(
    m_createButton, &QPushButton::clicked, this, &HotspotBrowser::createHotspotRequested);
  connect(m_rescanButton, &QPushButton::clicked, this, [this]() {
    m_document.map().hotspotLibrary().rescan();
  });
  connect(m_listWidget, &QListWidget::itemClicked, this, &HotspotBrowser::onItemClicked);
  connect(
    m_listWidget,
    &QWidget::customContextMenuRequested,
    this,
    &HotspotBrowser::onContextMenuRequested);
}

void HotspotBrowser::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([this]() {
    m_thumbCache.clear();
    m_cachedPalette.reset();
    m_paletteLoaded = false;
    refresh();
  });
  m_notifierConnection += m_document.hotspotLibraryDidChangeNotifier.connect([this]() {
    refresh();
  });
  m_notifierConnection += m_document.hotspotSessionDidChangeNotifier.connect([this]() {
    syncSelectionFromSession();
  });
  m_notifierConnection += m_document.materialCollectionsDidChangeNotifier.connect([this]() {
    m_thumbCache.clear();
    m_cachedPalette.reset();
    m_paletteLoaded = false;
    populateList();
  });
}

void HotspotBrowser::selectSheetByKey(const std::string& sheetKey)
{
  m_document.map().setSelectedHotspotSheetKey(sheetKey);
  syncSelectionFromSession();
}

void HotspotBrowser::refresh()
{
  rebuildCategories();
  populateList();
  syncSelectionFromSession();
}

void HotspotBrowser::rebuildCategories()
{
  const auto prevData = m_categoryCombo->currentData().toString();
  const auto blocker = QSignalBlocker{m_categoryCombo};
  m_categoryCombo->clear();
  m_categoryCombo->addItem(tr("All"), QString{"All"});

  const auto& lib = m_document.map().hotspotLibrary();
  bool hasRootFiles = false;
  for (const auto& entry : lib.entries())
  {
    if (entry && entry->isValid() && entry->relativePath.parent_path().empty())
    {
      hasRootFiles = true;
      break;
    }
  }
  if (hasRootFiles)
  {
    m_categoryCombo->addItem(tr("(Root)"), QString{"(Root)"});
  }

  for (const auto& dir : lib.directories())
  {
    const auto rel = QString::fromStdString(dir.generic_string());
    if (!rel.isEmpty())
    {
      m_categoryCombo->addItem(rel, rel);
    }
  }

  const auto idx = m_categoryCombo->findData(prevData);
  m_categoryCombo->setCurrentIndex(idx >= 0 ? idx : 0);
}

void HotspotBrowser::populateList()
{
  const auto blocker = QSignalBlocker{m_listWidget};
  m_listWidget->clear();

  const auto& lib = m_document.map().hotspotLibrary();
  const auto filter = m_searchBox->text();
  const auto category = m_categoryCombo->currentData().toString();

  size_t totalValid = 0u;
  for (const auto& entryPtr : lib.entries())
  {
    if (!entryPtr || !entryPtr->isValid())
    {
      continue;
    }
    ++totalValid;

    if (!matchesCategory(*entryPtr, category) || !matchesFilter(*entryPtr, filter))
    {
      continue;
    }

    const auto& thumb = thumbnailFor(*entryPtr);
    const auto title = !entryPtr->sheet.name.empty()
                         ? QString::fromStdString(entryPtr->sheet.name)
                         : QString::fromStdString(entryPtr->relativePath.stem().string());
    auto* item = new QListWidgetItem{thumb.icon, title};
    item->setData(RolePathKey, QString::fromStdString(entryPtr->pathKey));
    item->setToolTip(buildTooltip(*entryPtr));
    item->setTextAlignment(Qt::AlignHCenter | Qt::AlignTop);
    m_listWidget->addItem(item);
  }

  updateEmptyState(totalValid > 0u);
  syncSelectionFromSession();
}

void HotspotBrowser::updateEmptyState(const bool hasAnyEntries)
{
  if (m_listWidget->count() > 0)
  {
    m_stack->setCurrentWidget(m_listWidget);
    return;
  }

  const auto& lib = m_document.map().hotspotLibrary();
  if (hasAnyEntries)
  {
    m_emptyLabel->setText(tr("No hotspot sheets match the current filter."));
  }
  else if (lib.userRoot().empty())
  {
    m_emptyLabel->setText(tr(
      "No hotspot sheets found. Set a Hotspot Path in Preferences or click + to create "
      "one in TextureDoc."));
  }
  else
  {
    m_emptyLabel->setText(tr(
      "No .hotspot files found in the configured hotspot folders. Click + to create "
      "one."));
  }
  m_stack->setCurrentWidget(m_emptyLabel);
}

void HotspotBrowser::syncSelectionFromSession()
{
  const auto& map = m_document.map();
  const auto& selectedKey = map.selectedHotspotSheetKey();
  const auto blocker = QSignalBlocker{m_listWidget};

  const auto* activeEntry =
    !selectedKey.empty() ? map.hotspotLibrary().entryForKey(selectedKey) : nullptr;
  const bool hasValidActive = activeEntry && activeEntry->isValid();

  if (m_activeSheetBanner && m_activeSheetLabel)
  {
    if (hasValidActive)
    {
      const auto title = !activeEntry->sheet.name.empty()
                           ? QString::fromStdString(activeEntry->sheet.name)
                           : QString::fromStdString(activeEntry->relativePath.stem().string());
      m_activeSheetLabel->setText(tr("Active sheet: %1").arg(title));
      m_activeSheetBanner->setVisible(true);
    }
    else
    {
      m_activeSheetBanner->setVisible(false);
    }
  }

  bool matchedInList = false;
  if (selectedKey.empty())
  {
    m_listWidget->clearSelection();
    m_listWidget->setCurrentItem(nullptr);
  }
  else
  {
    for (int i = 0; i < m_listWidget->count(); ++i)
    {
      auto* item = m_listWidget->item(i);
      if (!item)
      {
        continue;
      }
      const auto key = item->data(RolePathKey).toString().toStdString();
      if (key == selectedKey)
      {
        m_listWidget->setCurrentItem(item);
        if (const auto* entry = map.hotspotLibrary().entryForKey(key))
        {
          item->setToolTip(buildTooltip(*entry));
        }
        matchedInList = true;
        break;
      }
    }
    if (!matchedInList)
    {
      m_listWidget->clearSelection();
      m_listWidget->setCurrentItem(nullptr);
    }
  }
}

const HotspotBrowser::CachedThumb& HotspotBrowser::thumbnailFor(
  const mdl::HotspotEntry& entry)
{
  auto it = m_thumbCache.find(entry.pathKey);
  if (it != m_thumbCache.end() && it->second.hash == entry.hash)
  {
    return it->second;
  }

  constexpr size_t MaxThumbCacheEntries = 256u;
  if (m_thumbCache.size() >= MaxThumbCacheEntries)
  {
    m_thumbCache.clear();
  }

  auto pix = buildThumbnailPixmap(entry);
  auto cached = CachedThumb{entry.hash, QIcon{pix}, pix};
  auto [inserted, _] = m_thumbCache.insert_or_assign(entry.pathKey, std::move(cached));
  return inserted->second;
}

QPixmap HotspotBrowser::buildThumbnailPixmap(const mdl::HotspotEntry& entry) const
{
  QPixmap pix{ThumbSize, ThumbSize};
  pix.fill(QColor{32, 34, 38});

  QPainter painter{&pix};
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

  const auto& map = m_document.map();
  const auto& matCfg = map.gameInfo().gameConfig.materialConfig;
  if (!m_paletteLoaded)
  {
    m_cachedPalette = mdl::loadGamePalette(map.gameFileSystem(), matCfg);
    m_paletteLoaded = true;
  }
  const auto& sheet = entry.sheet;
  const double sw = std::max(1, sheet.imageWidth);
  const double sh = std::max(1, sheet.imageHeight);

  const auto scale = std::min(
    static_cast<double>(ThumbSize - 4) / sw, static_cast<double>(ThumbSize - 4) / sh);
  const double drawW = sw * scale;
  const double drawH = sh * scale;
  const double ox = 0.5 * (ThumbSize - drawW);
  const double oy = 0.5 * (ThumbSize - drawH);
  const auto canvasRect = QRectF{ox, oy, drawW, drawH};
  const auto toThumb = [&](const QPointF& t) {
    return QPointF{ox + t.x() * scale, oy + t.y() * scale};
  };

  painter.fillRect(canvasRect, QColor{45, 48, 54});

  bool drewPerIsland = false;
  if (sheet.looseMode)
  {
    auto imgCache = std::unordered_map<std::string, QImage>{};
    for (const auto& isl : sheet.islands)
    {
      if (isl.sourceMaterial.empty())
      {
        continue;
      }
      auto it = imgCache.find(isl.sourceMaterial);
      if (it == imgCache.end())
      {
        QImage loaded;
        if (const auto* mat = map.materialManager().material(isl.sourceMaterial))
        {
          if (const auto img = mdl::loadMaterialPbrChannelImage(
                *mat, map.gameFileSystem(), "colour", &matCfg, m_cachedPalette))
          {
            loaded = imgToQImage(*img);
          }
        }
        it = imgCache.emplace(isl.sourceMaterial, std::move(loaded)).first;
      }
      if (!it->second.isNull())
      {
        const auto r = QRectF{
          ox + isl.x * scale,
          oy + isl.y * scale,
          std::max(1.0, isl.width * scale),
          std::max(1.0, isl.height * scale)};
        if (isl.isPolygon())
        {
          painter.save();
          QPainterPath clip;
          clip.addPolygon(hotspotIslandToQPolygonF(isl, toThumb));
          clip.closeSubpath();
          painter.setClipPath(clip);
          painter.drawImage(r, it->second);
          painter.restore();
        }
        else
        {
          painter.drawImage(r, it->second);
        }
        drewPerIsland = true;
      }
    }
  }
  if (!drewPerIsland && !sheet.materials.empty())
  {
    if (const auto* mat = map.materialManager().material(sheet.materials.front()))
    {
      if (const auto img = mdl::loadMaterialPbrChannelImage(
            *mat, map.gameFileSystem(), "colour", &matCfg, m_cachedPalette))
      {
        const auto qimg = imgToQImage(*img);
        if (!qimg.isNull())
        {
          painter.drawImage(canvasRect, qimg);
        }
      }
    }
  }

  // Draw island outlines
  painter.setPen(QPen{QColor{210, 215, 225, 190}, 1.0});
  for (const auto& isl : sheet.islands)
  {
    if (isl.isPolygon())
    {
      painter.drawPolygon(hotspotIslandToQPolygonF(isl, toThumb));
    }
    else
    {
      const auto r = QRectF{
        ox + isl.x * scale,
        oy + isl.y * scale,
        std::max(1.0, isl.width * scale),
        std::max(1.0, isl.height * scale)};
      painter.drawRect(r);
    }
  }

  painter.setPen(QPen{QColor{120, 126, 138}, 1.0});
  painter.drawRect(canvasRect);
  return pix;
}

QString HotspotBrowser::buildTooltip(const mdl::HotspotEntry& entry) const
{
  const auto& s = entry.sheet;
  const auto disabledCount =
    m_document.map().hotspotSessionState().disabledIslandCount(entry.pathKey);

  QString tip;
  tip += QString{"<b>%1</b>"}.arg(QString::fromStdString(s.name).toHtmlEscaped());
  tip += QString{"<br>Path: %1"}.arg(
    QString::fromStdString(entry.relativePathString).toHtmlEscaped());
  tip += QString{"<br>Layout: %1 x %2 (%3 regions%4)"}
           .arg(s.imageWidth)
           .arg(s.imageHeight)
           .arg(s.islands.size())
           .arg(disabledCount > 0 ? tr(", %1 disabled this session").arg(disabledCount) : "");
  tip += QString{"<br>Mode: %1"}.arg(s.looseMode ? tr("Loose textures") : tr("Unified atlas"));

  const auto mats = mdl::allSheetMaterials(s);
  if (!mats.empty())
  {
    QStringList matList;
    for (size_t i = 0; i < std::min<size_t>(mats.size(), 4u); ++i)
    {
      matList.push_back(QString::fromStdString(mats[i]).toHtmlEscaped());
    }
    if (mats.size() > 4u)
    {
      matList.push_back(tr("+%1 more").arg(mats.size() - 4u));
    }
    tip += QString{"<br>Materials: %1"}.arg(matList.join(", "));
  }
  if (!s.tags.empty())
  {
    QStringList tagList;
    for (const auto& t : s.tags)
    {
      tagList.push_back(QString::fromStdString(t).toHtmlEscaped());
    }
    tip += QString{"<br>Tags: %1"}.arg(tagList.join(", "));
  }
  if (!s.description.empty())
  {
    tip += QString{"<br>%1"}.arg(QString::fromStdString(s.description).toHtmlEscaped());
  }
  return tip;
}

void HotspotBrowser::onItemClicked(QListWidgetItem* item)
{
  if (!item)
  {
    return;
  }

  const auto key = item->data(RolePathKey).toString().toStdString();
  auto& map = m_document.map();
  const auto* entry = map.hotspotLibrary().entryForKey(key);
  if (!entry || !entry->isValid())
  {
    return;
  }

  // Strictly select and preview the hotspot sheet; clicking never auto-applies.
  map.setSelectedHotspotSheetKey(entry->pathKey);
}

void HotspotBrowser::onContextMenuRequested(const QPoint& pos)
{
  auto* item = m_listWidget->itemAt(pos);
  if (!item)
  {
    return;
  }

  const auto key = item->data(RolePathKey).toString().toStdString();
  const auto* entry = m_document.map().hotspotLibrary().entryForKey(key);
  if (!entry || !entry->isValid())
  {
    return;
  }

  const auto entryCopy = *entry;

  QMenu menu{this};
  auto* editAct = menu.addAction(tr("Edit Sheet in TextureDoc..."));
  connect(editAct, &QAction::triggered, this, [this, path = entryCopy.absolutePath]() {
    emit editHotspotSheetRequested(path);
  });

  auto* dupAct = menu.addAction(tr("Duplicate Sheet"));
  connect(dupAct, &QAction::triggered, this, [this, entryCopy]() {
    duplicateSheet(entryCopy);
  });

  menu.addSeparator();

  auto* revealAct = menu.addAction(tr("Reveal in Folder"));
  connect(revealAct, &QAction::triggered, this, [path = entryCopy.absolutePath]() {
    QDesktopServices::openUrl(QUrl::fromLocalFile(pathAsQString(path.parent_path())));
  });

  auto* deleteAct = menu.addAction(tr("Delete File..."));
  connect(deleteAct, &QAction::triggered, this, [this, entryCopy]() {
    deleteSheet(entryCopy);
  });

  menu.exec(m_listWidget->viewport()->mapToGlobal(pos));
}

void HotspotBrowser::duplicateSheet(const mdl::HotspotEntry& entry)
{
  auto& lib = m_document.map().hotspotLibrary();
  auto copySheet = entry.sheet;
  copySheet.name = entry.sheet.name + " Copy";

  auto opts = mdl::SaveHotspotOptions{};
  opts.name = copySheet.name;
  opts.category = entry.relativePath.parent_path();
  opts.tags = copySheet.tags;
  opts.description = copySheet.description;
  opts.root = entry.root;

  auto res = mdl::saveHotspotSheet(lib, std::move(copySheet), opts);
  if (res.is_error())
  {
    QMessageBox::warning(
      this,
      tr("Duplicate Hotspot Sheet"),
      QString::fromStdString(std::get<Error>(res.error()).msg));
    return;
  }
  lib.rescan();
}

void HotspotBrowser::deleteSheet(const mdl::HotspotEntry& entry)
{
  if (HotspotEditorRegistry::instance().isSheetOpen(entry.absolutePath))
  {
    QMessageBox::warning(
      this,
      tr("Delete Hotspot Sheet"),
      tr("Cannot delete '%1' while it is open in TextureDoc. Close the editor first.")
        .arg(QString::fromStdString(entry.sheet.name)));
    return;
  }

  const auto choice = QMessageBox::question(
    this,
    tr("Delete Hotspot Sheet"),
    tr("Delete hotspot file '%1' from disk?\n\nFaces in maps will keep their current UV "
       "coordinates.")
      .arg(pathAsQString(entry.absolutePath)),
    QMessageBox::Yes | QMessageBox::No,
    QMessageBox::No);
  if (choice != QMessageBox::Yes)
  {
    return;
  }

  std::error_code ec;
  std::filesystem::remove(entry.absolutePath, ec);
  if (ec)
  {
    QMessageBox::warning(
      this,
      tr("Delete Hotspot Sheet"),
      tr("Could not delete '%1': %2")
        .arg(pathAsQString(entry.absolutePath))
        .arg(QString::fromStdString(ec.message())));
    return;
  }
  m_document.map().hotspotLibrary().rescan();
}

} // namespace tb::ui
