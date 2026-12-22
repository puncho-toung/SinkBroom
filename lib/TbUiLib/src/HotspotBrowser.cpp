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
#include <QCoreApplication>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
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
#include <set>

namespace tb::ui
{
namespace
{

constexpr int ThumbSize = 96;
constexpr int MaxDecodedMatThumbDim = 128;
constexpr size_t MaxThumbCacheEntries = 512u;
constexpr size_t MaxMaterialThumbEntries = 128u;
constexpr size_t MaxInFlightThumbJobs = 1u;
constexpr int RolePathKey = Qt::UserRole + 1;

QImage imgToQImage(const img::Image& img)
{
  return hotspotImgToQImage(img);
}

QImage renderHotspotThumbnailImage(
  const mdl::HotspotSheet& sheet,
  const std::unordered_map<std::string, QImage>& materialImages)
{
  QImage out{ThumbSize, ThumbSize, QImage::Format_RGBA8888};
  out.fill(QColor{32, 34, 38});

  QPainter painter{&out};
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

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
    for (const auto& isl : sheet.islands)
    {
      if (isl.sourceMaterial.empty())
      {
        continue;
      }
      const auto matKey = kdl::str_to_lower(isl.sourceMaterial);
      const auto it = materialImages.find(matKey);
      if (it != materialImages.end() && !it->second.isNull())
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
    const auto matKey = kdl::str_to_lower(sheet.materials.front());
    if (const auto it = materialImages.find(matKey);
        it != materialImages.end() && !it->second.isNull())
    {
      painter.drawImage(canvasRect, it->second);
    }
  }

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
  return out;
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
  const auto u8 = entry.relativePath.parent_path().generic_u8string();
  const auto parentRel = std::string{u8.begin(), u8.end()};
  const auto catStd = category.toStdString();
  if (catStd == "(Root)")
  {
    return parentRel.empty();
  }
#ifdef _WIN32
  return kdl::ci::str_is_equal(parentRel, catStd)
         || kdl::ci::str_is_prefix(parentRel, catStd + "/");
#else
  return parentRel == catStd || parentRel.starts_with(catStd + "/");
#endif
}

} // namespace

HotspotBrowser::HotspotBrowser(
  AppController& appController,
  MapDocument& document,
  QWidget* parent,
  const bool startDeferred)
  : QWidget{parent}
  , m_appController{appController}
  , m_document{document}
  , m_thumbPool{std::make_unique<QThreadPool>()}
  , m_thumbDispatchTimer{new QTimer{this}}
  , m_deferred{startDeferred}
  , m_stale{startDeferred}
{
  m_thumbPool->setMaxThreadCount(1);
  m_thumbPool->setThreadPriority(QThread::LowPriority);
  m_thumbDispatchTimer->setSingleShot(true);
  m_thumbDispatchTimer->setInterval(16);
  connect(m_thumbDispatchTimer, &QTimer::timeout, this, &HotspotBrowser::pumpThumbnailQueue);
  createGui();
  connectObservers();
  if (!m_deferred)
  {
    refresh();
  }
}

HotspotBrowser::~HotspotBrowser()
{
  ++m_thumbGeneration;
  if (m_thumbDispatchTimer)
  {
    m_thumbDispatchTimer->stop();
  }
  m_thumbQueue.clear();
  m_pendingThumbHashes.clear();
  if (m_thumbPool)
  {
    m_thumbPool->clear();
    m_thumbPool->waitForDone();
  }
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
  m_rescanButton->setMinimumWidth(0);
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
  m_activeSheetLabel->setMinimumWidth(0);
  m_activeSheetLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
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

void HotspotBrowser::invalidateThumbCaches()
{
  ++m_thumbGeneration;
  if (m_thumbDispatchTimer)
  {
    m_thumbDispatchTimer->stop();
  }
  m_thumbCache.clear();
  m_thumbLru.clear();
  m_materialThumbCache.clear();
  m_materialThumbLru.clear();
  m_pendingThumbHashes.clear();
  m_thumbQueue.clear();
  m_cachedPalette.reset();
  m_paletteLoaded = false;
}

void HotspotBrowser::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([this]() {
    invalidateThumbCaches();
    refresh();
  });
  m_notifierConnection += m_document.hotspotLibraryDidChangeNotifier.connect([this]() {
    refresh();
  });
  m_notifierConnection += m_document.hotspotSessionDidChangeNotifier.connect([this]() {
    if (m_deferred)
    {
      m_stale = true;
      return;
    }
    syncSelectionFromSession();
  });
  m_notifierConnection += m_document.materialCollectionsDidChangeNotifier.connect([this]() {
    invalidateThumbCaches();
    populateList();
  });
}

void HotspotBrowser::selectSheetByKey(const std::string& sheetKey)
{
  m_document.map().setSelectedHotspotSheetKey(sheetKey);
  syncSelectionFromSession();
}

void HotspotBrowser::setDeferred(const bool deferred)
{
  if (m_deferred == deferred)
  {
    return;
  }
  m_deferred = deferred;
  if (m_deferred)
  {
    if (m_thumbDispatchTimer)
    {
      m_thumbDispatchTimer->stop();
    }
    if (!m_thumbQueue.empty())
    {
      m_thumbQueue.clear();
      m_pendingThumbHashes.clear();
      m_stale = true;
    }
  }
  else if (m_stale)
  {
    refresh();
  }
  else
  {
    pumpThumbnailQueue();
  }
}

void HotspotBrowser::refreshIfStale()
{
  if (m_stale && !m_deferred)
  {
    refresh();
  }
}

void HotspotBrowser::refresh()
{
  if (m_deferred)
  {
    m_stale = true;
    return;
  }
  m_stale = false;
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

  auto relativeDirs = std::set<std::string>{};
  const auto roots = lib.roots();
  for (const auto& dir : lib.directories())
  {
    for (const auto& rootDir : roots)
    {
      auto ec = std::error_code{};
      const auto rel = std::filesystem::relative(dir, rootDir, ec);
      if (ec || rel.empty() || rel == "." || rel.is_absolute() || *rel.begin() == "..")
      {
        continue;
      }
      const auto u8 = rel.generic_u8string();
      if (!u8.empty())
      {
        relativeDirs.emplace(u8.begin(), u8.end());
      }
      break;
    }
  }
  for (const auto& relStr : relativeDirs)
  {
    const auto qRel = QString::fromStdString(relStr);
    m_categoryCombo->addItem(qRel, qRel);
  }

  const auto idx = m_categoryCombo->findData(prevData);
  m_categoryCombo->setCurrentIndex(idx >= 0 ? idx : 0);
}

void HotspotBrowser::populateList()
{
  if (m_deferred)
  {
    m_stale = true;
    return;
  }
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
      const auto bannerText = tr("Active sheet: %1").arg(title);
      m_activeSheetLabel->setText(bannerText);
      m_activeSheetLabel->setToolTip(bannerText);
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

void HotspotBrowser::touchMaterialThumbCache(const std::string& lowerMatKey, QImage img)
{
  if (const auto it = m_materialThumbCache.find(lowerMatKey);
      it != m_materialThumbCache.end())
  {
    it->second.image = std::move(img);
    m_materialThumbLru.splice(
      m_materialThumbLru.begin(), m_materialThumbLru, it->second.lruIt);
    return;
  }
  m_materialThumbLru.push_front(lowerMatKey);
  m_materialThumbCache.emplace(
    lowerMatKey, CachedMaterialThumb{std::move(img), m_materialThumbLru.begin()});
  while (m_materialThumbCache.size() > MaxMaterialThumbEntries)
  {
    const auto evictKey = m_materialThumbLru.back();
    m_materialThumbLru.pop_back();
    m_materialThumbCache.erase(evictKey);
  }
}

const HotspotBrowser::CachedThumb& HotspotBrowser::thumbnailFor(
  const mdl::HotspotEntry& entry)
{
  if (const auto it = m_thumbCache.find(entry.pathKey); it != m_thumbCache.end())
  {
    if (it->second.hash == entry.hash)
    {
      m_thumbLru.splice(m_thumbLru.begin(), m_thumbLru, it->second.lruIt);
      if (!it->second.hasTexture)
      {
        enqueueAsyncThumbnail(entry);
      }
      return it->second;
    }
    m_thumbLru.erase(it->second.lruIt);
    m_thumbCache.erase(it);
  }

  auto pix = buildVectorThumbnailPixmap(entry);
  m_thumbLru.push_front(entry.pathKey);
  auto [inserted, _] = m_thumbCache.emplace(
    entry.pathKey, CachedThumb{entry.hash, QIcon{pix}, false, m_thumbLru.begin()});

  while (m_thumbCache.size() > MaxThumbCacheEntries)
  {
    const auto evictKey = m_thumbLru.back();
    m_thumbLru.pop_back();
    if (evictKey != entry.pathKey)
    {
      m_thumbCache.erase(evictKey);
    }
  }

  enqueueAsyncThumbnail(entry);
  return inserted->second;
}

void HotspotBrowser::enqueueAsyncThumbnail(const mdl::HotspotEntry& entry)
{
  if (m_deferred)
  {
    return;
  }
  if (const auto it = m_pendingThumbHashes.find(entry.pathKey);
      it != m_pendingThumbHashes.end() && it->second == entry.hash)
  {
    return;
  }
  m_pendingThumbHashes[entry.pathKey] = entry.hash;
  m_thumbQueue.emplace_back(entry.pathKey, entry.hash);
  if (m_thumbDispatchTimer && !m_thumbDispatchTimer->isActive())
  {
    m_thumbDispatchTimer->start(16);
  }
}

void HotspotBrowser::pumpThumbnailQueue()
{
  if (m_deferred)
  {
    return;
  }

  // Pause thumbnail decoding and icon updates while any mouse button is held (e.g.,
  // camera drag in the main viewport) so GUI-thread icon repaints and disk decode never
  // hitch interactive viewport movement.
  if (QGuiApplication::mouseButtons() != Qt::NoButton)
  {
    if (!m_thumbQueue.empty() && m_thumbDispatchTimer)
    {
      m_thumbDispatchTimer->start(50);
    }
    return;
  }

  const auto& map = m_document.map();
  const auto& lib = map.hotspotLibrary();
  const auto& matCfg = map.gameInfo().gameConfig.materialConfig;

  const auto erasePendingIfMatching = [&](const std::string& key, const std::string& h) {
    if (const auto pit = m_pendingThumbHashes.find(key);
        pit != m_pendingThumbHashes.end() && pit->second == h)
    {
      m_pendingThumbHashes.erase(pit);
    }
  };

  while (m_inFlightThumbJobs < MaxInFlightThumbJobs && !m_thumbQueue.empty())
  {
    auto [pathKey, hash] = std::move(m_thumbQueue.front());
    m_thumbQueue.pop_front();

    const auto pit = m_pendingThumbHashes.find(pathKey);
    if (pit == m_pendingThumbHashes.end() || pit->second != hash)
    {
      continue;
    }

    const auto* entry = lib.entryForKey(pathKey);
    if (!entry || !entry->isValid() || entry->hash != hash)
    {
      erasePendingIfMatching(pathKey, hash);
      continue;
    }

    const auto cacheIt = m_thumbCache.find(pathKey);
    if (cacheIt == m_thumbCache.end() || cacheIt->second.hash != hash || cacheIt->second.hasTexture)
    {
      erasePendingIfMatching(pathKey, hash);
      continue;
    }

    if (!m_paletteLoaded)
    {
      m_cachedPalette = mdl::loadGamePalette(map.gameFileSystem(), matCfg);
      m_paletteLoaded = true;
    }

    const auto& sheet = entry->sheet;
    auto neededMaterials = std::vector<std::string>{};
    auto seenMats = std::unordered_set<std::string>{};
    const auto addMat = [&](const std::string& matName) {
      if (matName.empty())
      {
        return;
      }
      const auto lower = kdl::str_to_lower(matName);
      if (seenMats.insert(lower).second)
      {
        neededMaterials.push_back(matName);
      }
    };
    if (sheet.looseMode)
    {
      for (const auto& isl : sheet.islands)
      {
        addMat(isl.sourceMaterial);
      }
    }
    if (!sheet.materials.empty())
    {
      addMat(sheet.materials.front());
    }

    auto preCachedImages = std::unordered_map<std::string, QImage>{};
    auto pendingFiles =
      std::vector<std::pair<std::string, std::vector<mdl::ResolvedMaterialImageFile>>>{};
    for (const auto& matName : neededMaterials)
    {
      const auto lower = kdl::str_to_lower(matName);
      if (const auto it = m_materialThumbCache.find(lower);
          it != m_materialThumbCache.end())
      {
        m_materialThumbLru.splice(
          m_materialThumbLru.begin(), m_materialThumbLru, it->second.lruIt);
        if (!it->second.image.isNull())
        {
          preCachedImages.emplace(lower, it->second.image);
        }
        continue;
      }
      if (const auto* mat = map.materialManager().material(matName))
      {
        auto resolved = mdl::resolveMaterialPbrChannelFiles(
          *mat, map.gameFileSystem(), "colour", &matCfg);
        if (!resolved.empty())
        {
          pendingFiles.emplace_back(lower, std::move(resolved));
        }
      }
    }

    // If no disk files need decoding, composite immediately from already-cached tiny images.
    if (pendingFiles.empty())
    {
      erasePendingIfMatching(pathKey, hash);
      if (!preCachedImages.empty())
      {
        const auto img = renderHotspotThumbnailImage(sheet, preCachedImages);
        auto icon = QIcon{QPixmap::fromImage(img)};
        cacheIt->second.icon = icon;
        cacheIt->second.hasTexture = true;
        if (m_listWidget)
        {
          const auto qKey = QString::fromStdString(pathKey);
          for (int i = 0; i < m_listWidget->count(); ++i)
          {
            if (auto* item = m_listWidget->item(i);
                item && item->data(RolePathKey).toString() == qKey)
            {
              item->setIcon(icon);
              break;
            }
          }
        }
      }
      else
      {
        cacheIt->second.hasTexture = true;
      }
      continue;
    }

    ++m_inFlightThumbJobs;
    const auto self = QPointer<HotspotBrowser>{this};
    const auto gen = m_thumbGeneration;
    auto sheetCopy = sheet;
    auto paletteCopy = m_cachedPalette;

    m_thumbPool->start(
      [self,
       gen,
       pathKey = std::move(pathKey),
       hash = std::move(hash),
       sheetCopy = std::move(sheetCopy),
       paletteCopy = std::move(paletteCopy),
       preCachedImages = std::move(preCachedImages),
       pendingFiles = std::move(pendingFiles)]() mutable {
        auto newlyDecoded = std::vector<std::pair<std::string, QImage>>{};
        newlyDecoded.reserve(pendingFiles.size());
        for (const auto& [lowerKey, candidates] : pendingFiles)
        {
          auto qimg = QImage{};
          if (
            const auto decoded =
              mdl::decodeFirstResolvedPbrImageFile(candidates, paletteCopy))
          {
            qimg = imgToQImage(*decoded);
            if (
              !qimg.isNull()
              && (qimg.width() > MaxDecodedMatThumbDim
                  || qimg.height() > MaxDecodedMatThumbDim))
            {
              qimg = qimg.scaled(
                MaxDecodedMatThumbDim,
                MaxDecodedMatThumbDim,
                Qt::KeepAspectRatio,
                Qt::SmoothTransformation);
            }
          }
          if (!qimg.isNull())
          {
            preCachedImages.emplace(lowerKey, qimg);
          }
          newlyDecoded.emplace_back(lowerKey, std::move(qimg));
        }

        auto thumbImg = renderHotspotThumbnailImage(sheetCopy, preCachedImages);

        if (auto* app = QCoreApplication::instance())
        {
          QMetaObject::invokeMethod(
            app,
            [self,
             gen,
             pathKey = std::move(pathKey),
             hash = std::move(hash),
             thumbImg = std::move(thumbImg),
             newlyDecoded = std::move(newlyDecoded)]() mutable {
              if (!self)
              {
                return;
              }
              if (self->m_inFlightThumbJobs > 0u)
              {
                --self->m_inFlightThumbJobs;
              }
              if (self->m_thumbGeneration == gen)
              {
                if (const auto pit2 = self->m_pendingThumbHashes.find(pathKey);
                    pit2 != self->m_pendingThumbHashes.end() && pit2->second == hash)
                {
                  self->m_pendingThumbHashes.erase(pit2);
                }
                for (auto& [lowerKey, img] : newlyDecoded)
                {
                  self->touchMaterialThumbCache(lowerKey, std::move(img));
                }
                if (const auto it = self->m_thumbCache.find(pathKey);
                    it != self->m_thumbCache.end() && it->second.hash == hash)
                {
                  auto icon = QIcon{QPixmap::fromImage(thumbImg)};
                  it->second.icon = icon;
                  it->second.hasTexture = true;
                  if (self->m_listWidget)
                  {
                    const auto qKey = QString::fromStdString(pathKey);
                    for (int i = 0; i < self->m_listWidget->count(); ++i)
                    {
                      if (auto* item = self->m_listWidget->item(i);
                          item && item->data(RolePathKey).toString() == qKey)
                      {
                        item->setIcon(icon);
                        break;
                      }
                    }
                  }
                }
              }
              if (
                !self->m_thumbQueue.empty() && self->m_thumbDispatchTimer
                && !self->m_thumbDispatchTimer->isActive())
              {
                self->m_thumbDispatchTimer->start(16);
              }
            },
            Qt::QueuedConnection);
        }
      });
  }
}

QPixmap HotspotBrowser::buildVectorThumbnailPixmap(const mdl::HotspotEntry& entry) const
{
  static const auto emptyImages = std::unordered_map<std::string, QImage>{};
  return QPixmap::fromImage(renderHotspotThumbnailImage(entry.sheet, emptyImages));
}

QString HotspotBrowser::buildTooltip(const mdl::HotspotEntry& entry) const
{
  const auto& s = entry.sheet;
  const auto disabledCount =
    m_document.map().hotspotSessionState().disabledIslandCount(entry.pathKey, entry.sheet);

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
  if (m_document.map().selectedHotspotSheetKey() == entry.pathKey)
  {
    m_document.map().setSelectedHotspotSheetKey({});
  }
  m_document.map().hotspotLibrary().rescan();
}

} // namespace tb::ui
