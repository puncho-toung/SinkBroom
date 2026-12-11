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

#include "ui/HotspotInspector.h"

#include <QApplication>
#include <QCheckBox>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include "base/PreferenceManager.h"
#include "gl/Material.h"
#include "gl/MaterialManager.h"
#include "img/Image.h"
#include "mdl/BezierPatch.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/GameConfig.h"
#include "mdl/GameFileSystem.h"
#include "mdl/GameInfo.h"
#include "mdl/HotspotAtlasBaker.h"
#include "mdl/HotspotFitter.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/HotspotSheet.h"
#include "mdl/Map.h"
#include "mdl/Map_Hotspots.h"
#include "mdl/Map_Selection.h"
#include "mdl/Palette.h"
#include "mdl/PatchNode.h"
#include "prefs/Preferences.h"
#include "ui/BorderLine.h"
#include "ui/HotspotBrowser.h"
#include "ui/HotspotUiUtils.h"
#include "ui/MapDocument.h"
#include "ui/QStyleUtils.h"
#include "ui/SidebarPanels.h"
#include "ui/Splitter.h"
#include "ui/TitledPanel.h"
#include "ui/ViewConstants.h"
#include "ui/WidgetState.h"

#include "kd/set_temp.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <unordered_map>

namespace tb::ui
{
namespace
{

QImage imgToQImage(const img::Image& img)
{
  return hotspotImgToQImage(img);
}

} // namespace

class HotspotRegionPreviewWidget : public QWidget
{
public:
  enum class HitZone
  {
    None,
    CenterDot,
    RegionBody,
  };

  struct HitResult
  {
    HitZone zone = HitZone::None;
    std::optional<uint32_t> islandId;
  };

  std::function<void(std::optional<uint32_t>)> onSelectedRegionChanged;

private:
  MapDocument& m_document;
  std::optional<uint32_t> m_hoveredIslandId;
  HitZone m_hoverZone = HitZone::None;
  std::optional<uint32_t> m_selectedIslandId;

  std::string m_cachedKey;
  std::string m_cachedHash;
  QPixmap m_cachedBackground;
  std::optional<mdl::Palette> m_cachedPalette;
  bool m_paletteLoaded = false;

public:
  explicit HotspotRegionPreviewWidget(MapDocument& document, QWidget* parent = nullptr)
    : QWidget{parent}
    , m_document{document}
  {
    setObjectName("HotspotInspector_RegionPreview");
    setMouseTracking(true);
    setMinimumHeight(180);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  }

  void invalidateCache()
  {
    m_cachedKey.clear();
    m_cachedHash.clear();
    m_cachedBackground = QPixmap{};
    m_cachedPalette.reset();
    m_paletteLoaded = false;
    m_hoveredIslandId.reset();
    m_hoverZone = HitZone::None;
    m_selectedIslandId.reset();
    update();
  }

  void refresh()
  {
    const auto* entry = activeEntry();
    if (!entry || entry->pathKey != m_cachedKey || entry->hash != m_cachedHash)
    {
      m_hoveredIslandId.reset();
      m_hoverZone = HitZone::None;
      if (
        !entry
        || (m_selectedIslandId.has_value()
            && std::ranges::none_of(entry->sheet.islands, [this](const auto& isl) {
                 return isl.id == *m_selectedIslandId;
               })))
      {
        m_selectedIslandId.reset();
      }
    }
    update();
  }

  std::optional<uint32_t> hoveredIslandId() const { return m_hoveredIslandId; }
  std::optional<uint32_t> selectedIslandId() const { return m_selectedIslandId; }

  void setSelectedIslandId(std::optional<uint32_t> islandId)
  {
    if (m_selectedIslandId != islandId)
    {
      m_selectedIslandId = islandId;
      if (onSelectedRegionChanged)
      {
        onSelectedRegionChanged(m_selectedIslandId);
      }
      update();
    }
  }

protected:
  void paintEvent(QPaintEvent*) override
  {
    QPainter painter{this};
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    painter.fillRect(rect(), QColor{34, 36, 40});

    const auto* entry = activeEntry();
    if (!entry)
    {
      painter.setPen(QColor{165, 170, 180});
      painter.drawText(
        rect().adjusted(12, 12, -12, -12),
        Qt::AlignCenter | Qt::TextWordWrap,
        tr("Select a hotspot sheet below to preview its UV regions.\n"
           "Click inside a region to select it for Random Rotation, or click its center "
           "dot to toggle it ON (green) / OFF (red) for this session."));
      return;
    }

    const auto sheetRect = computeSheetRect(*entry);
    if (!sheetRect.isValid() || sheetRect.width() < 2.0 || sheetRect.height() < 2.0)
    {
      return;
    }

    ensureBackgroundCached(*entry);
    painter.fillRect(sheetRect, QColor{45, 48, 54});
    if (!m_cachedBackground.isNull())
    {
      painter.drawPixmap(sheetRect, m_cachedBackground, QRectF{m_cachedBackground.rect()});
    }

    const auto& sheet = entry->sheet;
    const auto& map = m_document.map();
    const double sw = static_cast<double>(std::max(1, sheet.imageWidth));
    const double sh = static_cast<double>(std::max(1, sheet.imageHeight));
    const auto toWidget = [&](const QPointF& t) {
      return QPointF{
        sheetRect.left() + (t.x() / sw) * sheetRect.width(),
        sheetRect.top() + (t.y() / sh) * sheetRect.height()};
    };

    for (const auto& isl : sheet.islands)
    {
      const auto r = QRectF{
        sheetRect.left() + (static_cast<double>(isl.x) / sw) * sheetRect.width(),
        sheetRect.top() + (static_cast<double>(isl.y) / sh) * sheetRect.height(),
        std::max(2.0, (static_cast<double>(isl.width) / sw) * sheetRect.width()),
        std::max(2.0, (static_cast<double>(isl.height) / sh) * sheetRect.height())};

      const bool enabled = map.isHotspotIslandEnabled(entry->pathKey, isl.id);
      const bool randomRot = map.isHotspotIslandRandomRotation(entry->pathKey, isl.id);
      const bool selected =
        m_selectedIslandId.has_value() && *m_selectedIslandId == isl.id;
      const bool isHovered =
        m_hoveredIslandId.has_value() && *m_hoveredIslandId == isl.id;
      const bool bodyHovered = isHovered && m_hoverZone == HitZone::RegionBody;
      const bool dotHovered = isHovered && m_hoverZone == HitZone::CenterDot;

      // Zero-obscuration styling: enabled regions have NO interior color wash so the
      // underlying texture stays 100% visible; disabled regions get a subtle neutral dim
      // and dashed crimson outline (no diagonal slash/X).
      QBrush fillBrush = enabled ? Qt::NoBrush : QBrush{QColor{18, 20, 24, 102}};
      QColor borderColor = enabled ? QColor{225, 230, 240, 155} : QColor{225, 82, 82, 200};
      Qt::PenStyle borderStyle = enabled ? Qt::SolidLine : Qt::DashLine;
      double borderWidth = enabled ? 1.2 : 1.5;

      if (selected)
      {
        borderColor = bodyHovered ? QColor{255, 224, 102, 255} : QColor{255, 196, 56, 250};
        borderStyle = Qt::SolidLine;
        borderWidth = 2.4;
      }
      else if (bodyHovered)
      {
        borderColor = enabled ? QColor{110, 215, 255, 245} : QColor{250, 118, 118, 245};
        borderWidth = 2.0;
      }

      painter.setBrush(fillBrush);
      painter.setPen(QPen{borderColor, borderWidth, borderStyle});
      if (isl.isPolygon())
      {
        painter.drawPolygon(hotspotIslandToQPolygonF(isl, toWidget));
      }
      else
      {
        painter.drawRect(r);
      }

      const QPointF center = toWidget(hotspotIslandVisualCenterTexel(isl));
      const double minSide = std::min(r.width(), r.height());
      const double dotRadius =
        std::clamp(minSide * 0.16, 4.0, dotHovered ? 7.0 : 5.5);

      if (dotHovered)
      {
        // Crisp dot-only white halo so it is obvious the click targets the ON/OFF dot
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen{QColor{255, 255, 255, 245}, 2.0});
        painter.drawEllipse(center, dotRadius + 2.5, dotRadius + 2.5);
      }

      painter.setBrush(enabled ? QColor{46, 218, 100, 245} : QColor{235, 68, 68, 245});
      painter.setPen(QPen{QColor{18, 20, 24, 235}, 1.4});
      painter.drawEllipse(center, dotRadius, dotRadius);

      // Compact gold badge beside the dot when session Random Rotation is enabled
      if (randomRot && minSide >= 20.0)
      {
        const QPointF badgeCenter = center + QPointF{dotRadius + 6.5, -dotRadius - 1.0};
        painter.setBrush(QColor{255, 196, 56, 240});
        painter.setPen(QPen{QColor{24, 24, 28, 230}, 1.0});
        painter.drawEllipse(badgeCenter, 5.5, 5.5);
        QFont f = painter.font();
        f.setPointSizeF(6.5);
        f.setBold(true);
        painter.setFont(f);
        painter.setPen(QColor{20, 20, 24, 255});
        painter.drawText(
          QRectF{badgeCenter.x() - 5.5, badgeCenter.y() - 5.5, 11.0, 11.0},
          Qt::AlignCenter,
          QStringLiteral("R"));
      }
    }

    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen{QColor{125, 132, 145}, 1.0});
    painter.drawRect(sheetRect);
  }

  void mouseMoveEvent(QMouseEvent* event) override
  {
    const auto* entry = activeEntry();
    auto hit = HitResult{};
    if (entry && event)
    {
      hit = hitTest(*entry, event->position());
    }
    if (hit.islandId != m_hoveredIslandId || hit.zone != m_hoverZone)
    {
      m_hoveredIslandId = hit.islandId;
      m_hoverZone = hit.zone;
      updateHoverFeedback(entry);
      update();
    }
  }

  void leaveEvent(QEvent*) override
  {
    if (m_hoveredIslandId.has_value() || m_hoverZone != HitZone::None)
    {
      m_hoveredIslandId.reset();
      m_hoverZone = HitZone::None;
      unsetCursor();
      setToolTip({});
      update();
    }
  }

  void mousePressEvent(QMouseEvent* event) override
  {
    if (!event || event->button() != Qt::LeftButton)
    {
      QWidget::mousePressEvent(event);
      return;
    }

    const auto* entry = activeEntry();
    if (!entry)
    {
      return;
    }

    const auto hit = hitTest(*entry, event->position());
    if (hit.zone == HitZone::CenterDot && hit.islandId.has_value())
    {
      m_document.map().toggleHotspotIslandEnabled(entry->pathKey, *hit.islandId);
      m_hoveredIslandId = hit.islandId;
      m_hoverZone = HitZone::CenterDot;
      updateHoverFeedback(entry);
      update();
      event->accept();
      return;
    }
    if (hit.zone == HitZone::RegionBody && hit.islandId.has_value())
    {
      setSelectedIslandId(hit.islandId);
      m_hoveredIslandId = hit.islandId;
      m_hoverZone = HitZone::RegionBody;
      updateHoverFeedback(entry);
      event->accept();
      return;
    }

    // Clicked outside any region -> clear selection
    setSelectedIslandId(std::nullopt);
    event->accept();
  }

  void mouseDoubleClickEvent(QMouseEvent* event) override
  {
    // Double-click never auto-applies; treat consistently with single click.
    mousePressEvent(event);
  }

private:
  const mdl::HotspotEntry* activeEntry() const
  {
    const auto& map = m_document.map();
    const auto& key = map.selectedHotspotSheetKey();
    if (key.empty())
    {
      return nullptr;
    }
    const auto* entry = map.hotspotLibrary().entryForKey(key);
    return (entry && entry->isValid()) ? entry : nullptr;
  }

  QRectF computeSheetRect(const mdl::HotspotEntry& entry) const
  {
    const auto& sheet = entry.sheet;
    const double sw = static_cast<double>(std::max(1, sheet.imageWidth));
    const double sh = static_cast<double>(std::max(1, sheet.imageHeight));

    const double pad = 8.0;
    const double availW = std::max(1.0, static_cast<double>(width()) - 2.0 * pad);
    const double availH = std::max(1.0, static_cast<double>(height()) - 2.0 * pad);
    const double scale = std::min(availW / sw, availH / sh);
    const double drawW = sw * scale;
    const double drawH = sh * scale;
    const double ox = (static_cast<double>(width()) - drawW) * 0.5;
    const double oy = (static_cast<double>(height()) - drawH) * 0.5;
    return QRectF{ox, oy, drawW, drawH};
  }

  HitResult hitTest(const mdl::HotspotEntry& entry, const QPointF& pos) const
  {
    const auto sheetRect = computeSheetRect(entry);
    if (!sheetRect.isValid() || sheetRect.width() < 2.0 || sheetRect.height() < 2.0)
    {
      return {};
    }

    const auto& sheet = entry.sheet;
    const double sw = static_cast<double>(std::max(1, sheet.imageWidth));
    const double sh = static_cast<double>(std::max(1, sheet.imageHeight));
    const auto toWidget = [&](const QPointF& t) {
      return QPointF{
        sheetRect.left() + (t.x() / sw) * sheetRect.width(),
        sheetRect.top() + (t.y() / sh) * sheetRect.height()};
    };

    // Zone 1: tight center dot hit test (takes priority over body selection)
    std::optional<uint32_t> bestDotId;
    double bestDistSq = std::numeric_limits<double>::max();
    for (const auto& isl : sheet.islands)
    {
      const double rw = std::max(2.0, (static_cast<double>(isl.width) / sw) * sheetRect.width());
      const double rh = std::max(2.0, (static_cast<double>(isl.height) / sh) * sheetRect.height());
      const QPointF center = toWidget(hotspotIslandVisualCenterTexel(isl));
      const double minSide = std::min(rw, rh);
      const double hitRadius = std::clamp(minSide * 0.25, 5.5, 9.5);
      const double dx = pos.x() - center.x();
      const double dy = pos.y() - center.y();
      const double distSq = dx * dx + dy * dy;
      if (distSq <= hitRadius * hitRadius && distSq < bestDistSq)
      {
        bestDistSq = distSq;
        bestDotId = isl.id;
      }
    }
    if (bestDotId.has_value())
    {
      return HitResult{HitZone::CenterDot, bestDotId};
    }

    // Zone 2: region body hit test (click inside region to select it)
    if (!sheetRect.contains(pos))
    {
      return {};
    }
    const double texX = ((pos.x() - sheetRect.left()) / sheetRect.width()) * sw;
    const double texY = ((pos.y() - sheetRect.top()) / sheetRect.height()) * sh;
    for (auto it = sheet.islands.rbegin(); it != sheet.islands.rend(); ++it)
    {
      if (
        texX < it->x || texX > it->x + it->width || texY < it->y
        || texY > it->y + it->height)
      {
        continue;
      }
      if (it->isPolygon())
      {
        if (mdl::pointInHotspotPolygon({texX, texY}, it->vertices))
        {
          return HitResult{HitZone::RegionBody, it->id};
        }
      }
      else
      {
        return HitResult{HitZone::RegionBody, it->id};
      }
    }
    return {};
  }

  void updateHoverFeedback(const mdl::HotspotEntry* entry)
  {
    if (!m_hoveredIslandId || !entry || m_hoverZone == HitZone::None)
    {
      unsetCursor();
      setToolTip({});
      return;
    }

    const auto& map = m_document.map();
    const bool enabled = map.isHotspotIslandEnabled(entry->pathKey, *m_hoveredIslandId);
    const bool randomRot =
      map.isHotspotIslandRandomRotation(entry->pathKey, *m_hoveredIslandId);
    QString label = tr("UV Region #%1").arg(*m_hoveredIslandId);
    for (const auto& isl : entry->sheet.islands)
    {
      if (isl.id == *m_hoveredIslandId)
      {
        if (!isl.name.empty())
        {
          label = QString::fromStdString(isl.name);
        }
        label += isl.isPolygon()
                   ? QString{" (%1v)"}.arg(isl.vertices.size())
                   : QString{" (%1x%2)"}.arg(isl.width).arg(isl.height);
        if (!isl.tag.empty())
        {
          label += QString{" [%1]"}.arg(QString::fromStdString(isl.tag));
        }
        break;
      }
    }

    setCursor(Qt::PointingHandCursor);
    if (m_hoverZone == HitZone::CenterDot)
    {
      setToolTip(
        enabled
          ? tr("%1: ON \u2014 click dot to exclude from Apply Hotspot").arg(label)
          : tr("%1: OFF \u2014 click dot to include in Apply Hotspot").arg(label));
    }
    else
    {
      const QString rotState = randomRot ? tr("Random Rotation: ON") : tr("Random Rotation: OFF");
      setToolTip(
        tr("%1 (%2) \u2014 click region to select; click center dot to toggle ON/OFF")
          .arg(label)
          .arg(rotState));
    }
  }

  void ensureBackgroundCached(const mdl::HotspotEntry& entry)
  {
    if (m_cachedKey == entry.pathKey && m_cachedHash == entry.hash)
    {
      return;
    }

    m_cachedKey = entry.pathKey;
    m_cachedHash = entry.hash;
    m_cachedBackground = QPixmap{};

    const auto& map = m_document.map();
    const auto& sheet = entry.sheet;
    const auto& matCfg = map.gameInfo().gameConfig.materialConfig;
    if (!m_paletteLoaded)
    {
      m_cachedPalette = mdl::loadGamePalette(map.gameFileSystem(), matCfg);
      m_paletteLoaded = true;
    }

    constexpr int MaxPreviewDim = 512;
    const double sw = static_cast<double>(std::max(1, sheet.imageWidth));
    const double sh = static_cast<double>(std::max(1, sheet.imageHeight));
    const double scale =
      std::min(1.0, static_cast<double>(MaxPreviewDim) / std::max(sw, sh));
    const int pixW = std::max(1, static_cast<int>(std::lround(sw * scale)));
    const int pixH = std::max(1, static_cast<int>(std::lround(sh * scale)));

    QPixmap pix{pixW, pixH};
    pix.fill(QColor{45, 48, 54});

    QPainter p{&pix};
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const auto toPix = [&](const QPointF& t) {
      return QPointF{t.x() * scale, t.y() * scale};
    };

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
            isl.x * scale,
            isl.y * scale,
            std::max(1.0, isl.width * scale),
            std::max(1.0, isl.height * scale)};
          if (isl.isPolygon())
          {
            p.save();
            QPainterPath clip;
            clip.addPolygon(hotspotIslandToQPolygonF(isl, toPix));
            clip.closeSubpath();
            p.setClipPath(clip);
            p.drawImage(r, it->second);
            p.restore();
          }
          else
          {
            p.drawImage(r, it->second);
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
            p.drawImage(
              QRectF{0.0, 0.0, static_cast<double>(pixW), static_cast<double>(pixH)},
              qimg);
          }
        }
      }
    }

    m_cachedBackground = std::move(pix);
  }
};

HotspotInspector::HotspotInspector(const SidebarContext& context, QWidget* parent)
  : SidebarPanel{parent}
  , m_document{context.document}
{
  setMinimumWidth(320);
  createGui(context.appController);
  connectObservers();
  updateControls();
}

HotspotInspector::~HotspotInspector()
{
  saveWidgetState(m_splitter);
}

QString HotspotInspector::panelId() const
{
  return QString::fromLatin1(PanelId);
}

QString HotspotInspector::title() const
{
  return tr("Hotspot Inspector");
}

std::filesystem::path HotspotInspector::iconPath() const
{
  return "HotspotInspector.svg";
}

bool HotspotInspector::shownByDefault() const
{
  return false;
}

std::string HotspotInspector::activeHotspotSheetKey() const
{
  const auto& map = m_document.map();
  const auto& key = map.selectedHotspotSheetKey();
  if (key.empty())
  {
    return {};
  }
  const auto* entry = map.hotspotLibrary().entryForKey(key);
  return (entry && entry->isValid()) ? entry->pathKey : std::string{};
}

bool HotspotInspector::toggleRegionById(const uint32_t islandId)
{
  const auto key = activeHotspotSheetKey();
  if (key.empty())
  {
    return false;
  }
  const auto* entry = m_document.map().hotspotLibrary().entryForKey(key);
  if (!entry || !entry->isValid())
  {
    return false;
  }
  const bool exists = std::ranges::any_of(
    entry->sheet.islands, [islandId](const auto& isl) { return isl.id == islandId; });
  if (!exists)
  {
    return false;
  }
  m_document.map().toggleHotspotIslandEnabled(key, islandId);
  return true;
}

std::optional<uint32_t> HotspotInspector::hoveredRegionId() const
{
  return m_previewWidget ? m_previewWidget->hoveredIslandId() : std::nullopt;
}

std::optional<uint32_t> HotspotInspector::selectedRegionId() const
{
  return m_previewWidget ? m_previewWidget->selectedIslandId() : std::nullopt;
}

void HotspotInspector::selectRegionById(std::optional<uint32_t> islandId)
{
  if (m_previewWidget)
  {
    m_previewWidget->setSelectedIslandId(islandId);
  }
}

void HotspotInspector::createGui(AppController& appController)
{
  // Top pane: region preview, explicit Apply Hotspot button, and hotspot options
  m_statusLabel = new QLabel{};
  m_statusLabel->setObjectName("HotspotInspector_StatusLabel");
  m_statusLabel->setWordWrap(true);
  setInfoStyle(m_statusLabel);

  m_previewWidget = new HotspotRegionPreviewWidget{m_document};
  m_previewWidget->onSelectedRegionChanged = [this](std::optional<uint32_t>) {
    updateControls();
  };

  m_selectedRegionLabel = new QLabel{tr("Click a region to select; click center dot for ON/OFF")};
  m_selectedRegionLabel->setObjectName("HotspotInspector_SelectedRegionLabel");
  setInfoStyle(m_selectedRegionLabel);

  m_regionRandomRotationCheck = new QCheckBox{tr("Random Rotation")};
  m_regionRandomRotationCheck->setObjectName("HotspotInspector_RegionRandomRotationCheck");
  m_regionRandomRotationCheck->setEnabled(false);
  m_regionRandomRotationCheck->setToolTip(tr(
    "Session-only per-region toggle: randomly rotate this UV region across valid discrete "
    "symmetry steps (0\u00B0/90\u00B0/180\u00B0/270\u00B0 for quads, 60\u00B0 for hexagons, "
    "120\u00B0 for triangles) when applying hotspots."));

  auto* selectedRegionRow = new QHBoxLayout{};
  selectedRegionRow->setContentsMargins(0, 0, 0, 0);
  selectedRegionRow->setSpacing(LayoutConstants::MediumHMargin);
  selectedRegionRow->addWidget(m_selectedRegionLabel, 1);
  selectedRegionRow->addWidget(m_regionRandomRotationCheck);

  m_applyButton = new QPushButton{tr("Apply Hotspot")};
  m_applyButton->setObjectName("HotspotInspector_ApplyButton");
  m_applyButton->setToolTip(tr(
    "Fit the currently selected brush faces and Bezier patches to the selected hotspot "
    "sheet using its enabled (green) UV regions"));
  m_applyButton->setMinimumHeight(28);

  m_nextIslandButton = new QPushButton{tr("Next Island")};
  m_nextIslandButton->setObjectName("HotspotInspector_NextIslandButton");
  m_nextIslandButton->setToolTip(
    tr("Cycle selected faces to the next enabled hotspot region (Shift+Click for previous)"));

  m_rerollButton = new QPushButton{tr("Re-roll")};
  m_rerollButton->setObjectName("HotspotInspector_RerollButton");
  m_rerollButton->setToolTip(tr("Pick a different matching region variation"));

  m_enableAllButton = new QPushButton{tr("Enable All")};
  m_enableAllButton->setObjectName("HotspotInspector_EnableAllButton");
  m_enableAllButton->setToolTip(
    tr("Re-enable all UV regions turned off in this session for the active sheet"));

  m_releaseButton = new QPushButton{tr("Release UVs")};
  m_releaseButton->setObjectName("HotspotInspector_ReleaseButton");
  m_releaseButton->setToolTip(tr(
    "Reset selected hotspot-fitted faces back to regular UVs (keeps current material)"));

  auto* actionsRow = new QHBoxLayout{};
  actionsRow->setContentsMargins(0, 0, 0, 0);
  actionsRow->setSpacing(LayoutConstants::NarrowHMargin);
  actionsRow->addWidget(m_nextIslandButton);
  actionsRow->addWidget(m_rerollButton);
  actionsRow->addWidget(m_enableAllButton);
  actionsRow->addWidget(m_releaseButton);

  m_allowTurnsCheck = new QCheckBox{tr("Allow Turns")};
  m_allowTurnsCheck->setObjectName("HotspotInspector_AllowTurnsCheck");
  m_allowTurnsCheck->setChecked(true);
  m_allowTurnsCheck->setToolTip(tr("Allow 90-degree rotations when matching UV regions"));

  m_adjoiningCheck = new QCheckBox{tr("Adjoining")};
  m_adjoiningCheck->setObjectName("HotspotInspector_AdjoiningCheck");
  m_adjoiningCheck->setChecked(true);
  m_adjoiningCheck->setToolTip(
    tr("Treat coplanar adjoining faces as one combined rectangle when fitting"));

  m_keepFittedCheck = new QCheckBox{tr("Keep Fitted")};
  m_keepFittedCheck->setObjectName("HotspotInspector_KeepFittedCheck");
  m_keepFittedCheck->setChecked(pref(Preferences::HotspotKeepFitted));
  m_keepFittedCheck->setToolTip(tr(
    "Opt-in: re-fit already hotspot-fitted faces automatically when their brush geometry "
    "is resized or clipped (OFF by default)"));

  auto* optionsRow = new QHBoxLayout{};
  optionsRow->setContentsMargins(0, 0, 0, 0);
  optionsRow->setSpacing(LayoutConstants::MediumHMargin);
  optionsRow->addWidget(m_allowTurnsCheck);
  optionsRow->addWidget(m_adjoiningCheck);
  optionsRow->addWidget(m_keepFittedCheck);
  optionsRow->addStretch(1);

  m_unmatchedLabel = new QLabel{};
  setInfoStyle(m_unmatchedLabel);
  m_selectUnmatchedButton = new QPushButton{tr("Select")};
  auto* unmatchedLayout = new QHBoxLayout{};
  unmatchedLayout->setContentsMargins(0, 0, 0, 0);
  unmatchedLayout->setSpacing(LayoutConstants::NarrowHMargin);
  unmatchedLayout->addWidget(m_unmatchedLabel, 1);
  unmatchedLayout->addWidget(m_selectUnmatchedButton);
  m_unmatchedRow = new QWidget{};
  m_unmatchedRow->setLayout(unmatchedLayout);
  m_unmatchedRow->setVisible(false);

  auto* topLayout = new QVBoxLayout{};
  topLayout->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  topLayout->setSpacing(LayoutConstants::NarrowVMargin);
  topLayout->addWidget(m_statusLabel);
  topLayout->addWidget(m_previewWidget, 1);
  topLayout->addLayout(selectedRegionRow);
  topLayout->addWidget(m_applyButton);
  topLayout->addLayout(actionsRow);
  topLayout->addLayout(optionsRow);
  topLayout->addWidget(m_unmatchedRow);

  auto* topWidget = new QWidget{};
  topWidget->setLayout(topLayout);

  // Bottom pane: Hotspot sheet browser (select/preview only)
  auto* browserPanel = new TitledPanel{tr("Hotspot Sheets")};
  m_hotspotBrowser = new HotspotBrowser{appController, m_document};
  m_hotspotBrowser->setObjectName("HotspotInspector_HotspotBrowser");
  auto* browserLayout = new QVBoxLayout{};
  browserLayout->setContentsMargins(0, 0, 0, 0);
  browserLayout->addWidget(m_hotspotBrowser, 1);
  browserPanel->getPanel()->setLayout(browserLayout);

  m_splitter = new Splitter{Qt::Vertical};
  m_splitter->setObjectName("HotspotInspector_Splitter");
  m_splitter->addWidget(topWidget);
  m_splitter->addWidget(browserPanel);
  m_splitter->setStretchFactor(0, 1);
  m_splitter->setStretchFactor(1, 1);

  auto* outerLayout = new QVBoxLayout{};
  outerLayout->setContentsMargins(0, 0, 0, 0);
  outerLayout->setSpacing(0);
  outerLayout->addWidget(m_splitter, 1);
  setLayout(outerLayout);

  connect(
    m_regionRandomRotationCheck,
    &QCheckBox::toggled,
    this,
    [this](const bool checked) {
      const auto key = activeHotspotSheetKey();
      const auto selId = selectedRegionId();
      if (!key.empty() && selId.has_value())
      {
        m_document.map().setHotspotIslandRandomRotation(key, *selId, checked);
      }
    });
  connect(
    m_applyButton, &QPushButton::clicked, this, &HotspotInspector::applyHotspotClicked);
  connect(
    m_nextIslandButton,
    &QPushButton::clicked,
    this,
    &HotspotInspector::nextIslandClicked);
  connect(
    m_rerollButton, &QPushButton::clicked, this, &HotspotInspector::rerollClicked);
  connect(
    m_enableAllButton, &QPushButton::clicked, this, &HotspotInspector::enableAllClicked);
  connect(
    m_releaseButton, &QPushButton::clicked, this, &HotspotInspector::releaseClicked);
  connect(
    m_selectUnmatchedButton,
    &QPushButton::clicked,
    this,
    &HotspotInspector::selectUnmatchedClicked);
  connect(m_keepFittedCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    PreferenceManager::instance().set(Preferences::HotspotKeepFitted, checked);
    m_document.map().editorContext().setHotspotKeepFitted(checked);
  });
  connect(
    m_hotspotBrowser,
    &HotspotBrowser::createHotspotRequested,
    this,
    &HotspotInspector::createHotspotRequested);
  connect(
    m_hotspotBrowser,
    &HotspotBrowser::editHotspotSheetRequested,
    this,
    &HotspotInspector::editHotspotSheetRequested);

  restoreWidgetState(m_splitter);
}

void HotspotInspector::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([this]() {
    m_lastUnmatchedFaces.clear();
    m_lastUnmatchedPatches.clear();
    if (m_previewWidget)
    {
      m_previewWidget->invalidateCache();
    }
    updateControls();
  });
  m_notifierConnection += m_document.documentDidChangeNotifier.connect([this]() {
    updateControls();
  });
  m_notifierConnection += m_document.nodesDidChangeNotifier.connect([this](const auto&) {
    updateControls();
  });
  m_notifierConnection += m_document.nodesWillBeRemovedNotifier.connect([this](const auto&) {
    m_lastUnmatchedFaces.clear();
    m_lastUnmatchedPatches.clear();
  });
  m_notifierConnection +=
    m_document.selectionDidChangeNotifier.connect([this](const auto&) {
      if (!m_selectingUnmatchedFaces)
      {
        m_lastUnmatchedFaces.clear();
        m_lastUnmatchedPatches.clear();
      }
      updateControls();
    });
  m_notifierConnection += m_document.materialCollectionsDidChangeNotifier.connect([this]() {
    if (m_previewWidget)
    {
      m_previewWidget->invalidateCache();
    }
    updateControls();
  });
  m_notifierConnection += m_document.hotspotLibraryDidChangeNotifier.connect([this]() {
    if (m_previewWidget)
    {
      m_previewWidget->invalidateCache();
    }
    updateControls();
  });
  m_notifierConnection += m_document.hotspotSessionDidChangeNotifier.connect([this]() {
    if (m_previewWidget)
    {
      m_previewWidget->refresh();
    }
    updateControls();
  });

  auto& prefs = PreferenceManager::instance();
  m_notifierConnection +=
    prefs.preferenceDidChangeNotifier.connect([this](const auto& path) {
      if (path == Preferences::HotspotKeepFitted.path)
      {
        const auto block = QSignalBlocker{m_keepFittedCheck};
        m_keepFittedCheck->setChecked(pref(Preferences::HotspotKeepFitted));
      }
    });
}

void HotspotInspector::updateControls()
{
  const auto& map = m_document.map();
  const auto& lib = map.hotspotLibrary();
  const auto& session = map.hotspotSessionState();
  const auto activeKey = activeHotspotSheetKey();
  const auto* entry = !activeKey.empty() ? lib.entryForKey(activeKey) : nullptr;
  const bool hasValidSheet = entry != nullptr && entry->isValid();

  const auto& selection = map.selection();
  const bool hasBrushFaces = selection.hasAnyBrushFaces();
  const bool hasPatches = !selection.allPatches().empty();
  const bool hasTargets = hasBrushFaces || hasPatches;

  size_t totalSelectedSurfaces = 0u;
  size_t fittedCount = 0u;
  const auto& matMgr = map.materialManager();
  if (hasBrushFaces)
  {
    const auto faces = selection.allBrushFaces();
    totalSelectedSurfaces += faces.size();
    for (const auto& fh : faces)
    {
      for (const auto* cand : lib.sheetsForMaterial(fh.face().materialName()))
      {
        if (
          cand && cand->isValid()
          && mdl::detectHotspotFit(fh.face(), cand->sheet, &matMgr).has_value())
        {
          ++fittedCount;
          break;
        }
      }
    }
  }
  if (hasPatches)
  {
    const auto patches = selection.allPatches();
    totalSelectedSurfaces += patches.size();
    for (const auto* patchNode : patches)
    {
      if (!patchNode)
      {
        continue;
      }
      for (const auto* cand : lib.sheetsForMaterial(patchNode->patch().materialName()))
      {
        if (
          cand && cand->isValid()
          && mdl::detectHotspotFit(patchNode->patch(), cand->sheet, &matMgr).has_value())
        {
          ++fittedCount;
          break;
        }
      }
    }
  }

  const QString surfaceWord =
    (hasBrushFaces && hasPatches) ? tr("surface(s)")
    : hasPatches                  ? tr("patch(es)")
                                  : tr("face(s)");

  if (hasValidSheet)
  {
    const size_t totalRegions = entry->sheet.islands.size();
    const size_t disabledRegions = session.disabledIslandCount(entry->pathKey);
    const size_t enabledRegions =
      totalRegions > disabledRegions ? (totalRegions - disabledRegions) : 0u;
    const auto sheetName = !entry->sheet.name.empty()
                             ? QString::fromStdString(entry->sheet.name)
                             : QString::fromStdString(entry->relativePathString);
    QString status =
      tr("Sheet: %1 (%2/%3 regions ON)").arg(sheetName).arg(enabledRegions).arg(totalRegions);
    if (totalSelectedSurfaces > 0u)
    {
      status += tr("  \u2022  %1/%2 %3 fitted")
                  .arg(fittedCount)
                  .arg(totalSelectedSurfaces)
                  .arg(surfaceWord);
    }
    m_statusLabel->setText(status);
  }
  else
  {
    if (totalSelectedSurfaces > 0u)
    {
      m_statusLabel->setText(
        tr("No hotspot sheet selected  \u2022  %1/%2 %3 fitted")
          .arg(fittedCount)
          .arg(totalSelectedSurfaces)
          .arg(surfaceWord));
    }
    else
    {
      m_statusLabel->setText(tr("No hotspot sheet selected"));
    }
  }

  // Update per-region selection bar + Random Rotation toggle
  const auto selRegionId = selectedRegionId();
  const mdl::HotspotIsland* selIsland = nullptr;
  if (hasValidSheet && selRegionId.has_value())
  {
    for (const auto& isl : entry->sheet.islands)
    {
      if (isl.id == *selRegionId)
      {
        selIsland = &isl;
        break;
      }
    }
  }
  {
    const auto blockRot = QSignalBlocker{m_regionRandomRotationCheck};
    if (selIsland != nullptr)
    {
      const auto regName = !selIsland->name.empty()
                             ? QString::fromStdString(selIsland->name)
                             : tr("Region #%1").arg(selIsland->id);
      const auto dimStr = selIsland->isPolygon()
                            ? tr("%1v poly").arg(selIsland->vertices.size())
                            : QString{"%1x%2"}.arg(selIsland->width).arg(selIsland->height);
      m_selectedRegionLabel->setText(tr("Selected: %1 (%2)").arg(regName).arg(dimStr));
      m_regionRandomRotationCheck->setEnabled(true);
      m_regionRandomRotationCheck->setChecked(
        map.isHotspotIslandRandomRotation(entry->pathKey, selIsland->id));
    }
    else
    {
      m_selectedRegionLabel->setText(
        hasValidSheet ? tr("Click a region to select; click center dot for ON/OFF")
                      : tr("No region selected"));
      m_regionRandomRotationCheck->setEnabled(false);
      m_regionRandomRotationCheck->setChecked(false);
    }
  }

  m_applyButton->setEnabled(hasValidSheet && hasTargets);
  m_nextIslandButton->setEnabled(hasTargets && (hasValidSheet || fittedCount > 0u));
  m_rerollButton->setEnabled(hasTargets && (hasValidSheet || fittedCount > 0u));
  m_releaseButton->setEnabled(fittedCount > 0u);

  const size_t disabledCount = hasValidSheet ? session.disabledIslandCount(activeKey) : 0u;
  m_enableAllButton->setEnabled(disabledCount > 0u);
  m_enableAllButton->setText(
    disabledCount > 0u ? tr("Enable All (%1 off)").arg(disabledCount) : tr("Enable All"));

  const auto blockKeep = QSignalBlocker{m_keepFittedCheck};
  m_keepFittedCheck->setChecked(pref(Preferences::HotspotKeepFitted));

  const size_t unmatchedTotal = m_lastUnmatchedFaces.size() + m_lastUnmatchedPatches.size();
  const bool hasUnmatched = unmatchedTotal > 0u;
  m_unmatchedRow->setVisible(hasUnmatched);
  if (hasUnmatched)
  {
    m_unmatchedLabel->setText(
      tr("%1 surface(s) found no enabled region within tolerance").arg(unmatchedTotal));
  }

  if (m_previewWidget)
  {
    m_previewWidget->refresh();
  }
}

void HotspotInspector::applyHotspotClicked()
{
  auto& map = m_document.map();
  const auto key = activeHotspotSheetKey();
  if (
    key.empty()
    || (!map.selection().hasAnyBrushFaces() && map.selection().allPatches().empty()))
  {
    return;
  }
  const auto* entry = map.hotspotLibrary().entryForKey(key);
  if (!entry || !entry->isValid())
  {
    return;
  }

  auto opts = mdl::HotspotFitOptions{};
  opts.allowTurns = m_allowTurnsCheck->isChecked();
  opts.treatAdjoiningAsOne = m_adjoiningCheck->isChecked();
  const auto report = mdl::fitSelectedFacesToHotspotSheet(map, *entry, opts);
  m_lastUnmatchedFaces = report.unmatchedFaceHandles;
  m_lastUnmatchedPatches = report.unmatchedPatchNodes;
  updateControls();
}

void HotspotInspector::nextIslandClicked()
{
  auto& map = m_document.map();
  if (!map.selection().hasAnyBrushFaces() && map.selection().allPatches().empty())
  {
    return;
  }
  const int delta = qApp->keyboardModifiers().testFlag(Qt::ShiftModifier) ? -1 : 1;
  const auto report = mdl::cycleSelectedHotspotIsland(
    map, delta, m_allowTurnsCheck->isChecked(), m_adjoiningCheck->isChecked());
  m_lastUnmatchedFaces = report.unmatchedFaceHandles;
  m_lastUnmatchedPatches = report.unmatchedPatchNodes;
  updateControls();
}

void HotspotInspector::rerollClicked()
{
  auto& map = m_document.map();
  if (!map.selection().hasAnyBrushFaces() && map.selection().allPatches().empty())
  {
    return;
  }
  ++m_rerollSalt;
  const auto report = mdl::rerollSelectedHotspotFaces(
    map, m_rerollSalt, m_allowTurnsCheck->isChecked(), m_adjoiningCheck->isChecked());
  m_lastUnmatchedFaces = report.unmatchedFaceHandles;
  m_lastUnmatchedPatches = report.unmatchedPatchNodes;
  updateControls();
}

void HotspotInspector::enableAllClicked()
{
  const auto key = activeHotspotSheetKey();
  if (!key.empty())
  {
    m_document.map().resetHotspotSheetRegions(key);
  }
}

void HotspotInspector::releaseClicked()
{
  mdl::releaseSelectedHotspotFits(m_document.map());
  m_lastUnmatchedFaces.clear();
  m_lastUnmatchedPatches.clear();
  updateControls();
}

void HotspotInspector::selectUnmatchedClicked()
{
  if (m_lastUnmatchedFaces.empty() && m_lastUnmatchedPatches.empty())
  {
    return;
  }

  auto& map = m_document.map();
  auto validHandles = std::vector<mdl::BrushFaceHandle>{};
  validHandles.reserve(m_lastUnmatchedFaces.size());
  for (const auto& fh : m_lastUnmatchedFaces)
  {
    if (
      fh.node() != nullptr && fh.node()->parent() != nullptr
      && fh.faceIndex() < fh.node()->brush().faceCount())
    {
      validHandles.push_back(fh);
    }
  }
  auto validPatches = std::vector<mdl::Node*>{};
  validPatches.reserve(m_lastUnmatchedPatches.size());
  for (auto* pn : m_lastUnmatchedPatches)
  {
    if (pn != nullptr && pn->parent() != nullptr)
    {
      validPatches.push_back(pn);
    }
  }

  if (!validHandles.empty() || !validPatches.empty())
  {
    const auto selecting = kdl::set_temp{m_selectingUnmatchedFaces};
    mdl::deselectAll(map);
    if (!validHandles.empty())
    {
      mdl::selectBrushFaces(map, validHandles);
    }
    if (!validPatches.empty())
    {
      mdl::selectNodes(map, validPatches);
    }
  }
}

} // namespace tb::ui
