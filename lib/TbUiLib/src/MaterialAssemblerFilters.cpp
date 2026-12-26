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
#include <QDoubleSpinBox>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QTabBar>
#include <QTimer>
#include <QUndoCommand>
#include <QUndoStack>

#include "ui/MaterialAssemblerWidget.h"

#include "MaterialAssemblerWidget_local.h"

#include "ui/ElidedLabel.h"
#include "ui/ElidingPushButton.h"
#include "ui/FloatSliderSpinBox.h"
#include "ui/ImageCurveWidget.h"
#include "ui/MaterialAssemblerPreviewWidget.h"
#include "ui/QPathUtils.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace tb::ui
{
using namespace material_assembler_detail;

namespace
{

constexpr size_t MaxPreviewProxyDim = 1024u;
constexpr size_t MaxThumbProxyDim = 64u;
constexpr size_t MaxBakeUndoBytes = 256u * 1024u * 1024u;

img::Image downscaleProxyImage(
  const img::Image& src, const size_t maxDim, const mdl::MaterialComponentSlot slot)
{
  if (src.width <= maxDim && src.height <= maxDim)
  {
    return src;
  }
  const double scale = std::min(
    static_cast<double>(maxDim) / static_cast<double>(src.width),
    static_cast<double>(maxDim) / static_cast<double>(src.height));
  const size_t nw = std::max<size_t>(
    1u, static_cast<size_t>(std::lround(static_cast<double>(src.width) * scale)));
  const size_t nh = std::max<size_t>(
    1u, static_cast<size_t>(std::lround(static_cast<double>(src.height) * scale)));
  const bool isNormal = (slot == mdl::MaterialComponentSlot::Normal);
  const bool isSrgb =
    (slot == mdl::MaterialComponentSlot::BaseColor
     || slot == mdl::MaterialComponentSlot::Emissive
     || slot == mdl::MaterialComponentSlot::LegacySpecular);
  return img::resizeImageArea(src, nw, nh, isNormal, isSrgb);
}

QPixmap makeThumbPixmap(const img::Image& image, const double dpr)
{
  if (image.width == 0 || image.height == 0 || image.pixels.size() < image.width * image.height * 4)
  {
    return {};
  }
  const double clampedDpr = std::clamp(dpr, 1.0, 4.0);
  const int physSide = std::max(26, static_cast<int>(std::lround(26.0 * clampedDpr)));
  const auto qimg = QImage{
    image.pixels.data(),
    static_cast<int>(image.width),
    static_cast<int>(image.height),
    static_cast<int>(image.width * 4),
    QImage::Format_RGBA8888};
  const auto scaled =
    qimg.scaled(physSide, physSide, Qt::KeepAspectRatio, Qt::SmoothTransformation);
  auto pixmap = QPixmap::fromImage(scaled);
  pixmap.setDevicePixelRatio(clampedDpr);
  return pixmap;
}

QString channelSemanticHint(const mdl::RmaoChannel ch)
{
  switch (ch)
  {
    case mdl::RmaoChannel::Roughness:
      return QObject::tr("0.00 = glossy, 1.00 = rough");
    case mdl::RmaoChannel::Metallic:
      return QObject::tr("0.00 = dielectric, 1.00 = metal");
    case mdl::RmaoChannel::AmbientOcclusion:
      return QObject::tr("0.00 = occluded, 1.00 = unoccluded");
    case mdl::RmaoChannel::Height:
      return QObject::tr("0.00 = low, 0.50 = neutral, 1.00 = high");
  }
  return {};
}

class BakeSlotUndoCommand : public QUndoCommand
{
private:
  QPointer<MaterialAssemblerWidget> m_widget;
  mdl::MaterialComponentSlot m_slot;
  bool m_isRmaoChannelBake = false;
  mdl::RmaoChannel m_rmaoChannel = mdl::RmaoChannel::Roughness;
  std::optional<img::Image> m_beforeImage;
  size_t m_byteSize = 0;
  std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> m_beforeFilters;
  std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> m_beforeChannels;
  std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> m_afterFilters;
  std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> m_afterChannels;
  bool m_firstRedo = true;

public:
  BakeSlotUndoCommand(
    MaterialAssemblerWidget* widget,
    const QString& text,
    const mdl::MaterialComponentSlot slot,
    const bool isRmaoChannelBake,
    const mdl::RmaoChannel rmaoChannel,
    std::optional<img::Image> beforeImage,
    std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> beforeFilters,
    std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> beforeChannels,
    std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> afterFilters,
    std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> afterChannels)
    : QUndoCommand{text}
    , m_widget{widget}
    , m_slot{slot}
    , m_isRmaoChannelBake{isRmaoChannelBake}
    , m_rmaoChannel{rmaoChannel}
    , m_beforeImage{std::move(beforeImage)}
    , m_byteSize{m_beforeImage.has_value() ? m_beforeImage->pixels.size() : 0u}
    , m_beforeFilters{std::move(beforeFilters)}
    , m_beforeChannels{std::move(beforeChannels)}
    , m_afterFilters{std::move(afterFilters)}
    , m_afterChannels{std::move(afterChannels)}
  {
    if (m_widget && m_byteSize > 0u)
    {
      m_widget->adjustBakeUndoBytes(static_cast<ptrdiff_t>(m_byteSize));
    }
  }

  ~BakeSlotUndoCommand() override
  {
    if (m_widget && m_byteSize > 0u)
    {
      m_widget->adjustBakeUndoBytes(-static_cast<ptrdiff_t>(m_byteSize));
    }
  }

  void undo() override
  {
    if (m_widget)
    {
      m_widget->restoreSlotImageSnapshot(
        m_slot, m_beforeImage, m_beforeFilters, m_beforeChannels);
    }
  }

  void redo() override
  {
    if (m_firstRedo)
    {
      m_firstRedo = false;
      return;
    }
    if (m_widget)
    {
      m_widget->redoBakeSnapshot(
        m_slot,
        m_isRmaoChannelBake,
        m_rmaoChannel,
        m_beforeImage,
        m_beforeFilters,
        m_beforeChannels,
        m_afterFilters,
        m_afterChannels);
    }
  }
};

} // namespace

void MaterialAssemblerWidget::syncUiFromSpec()
{
  m_updatingUi = true;
  m_nameEdit->setText(QString::fromStdString(m_spec.name));
  m_folderCombo->setCurrentText(QString::fromStdString(m_spec.folder));
  if (m_mtrFileCombo)
  {
    m_mtrFileCombo->setCurrentText(QString::fromStdString(m_selectedMtrFile));
  }
  const int wfIdx = m_workflowCombo->findData(static_cast<int>(m_spec.workflow));
  if (wfIdx >= 0)
  {
    m_workflowCombo->setCurrentIndex(wfIdx);
  }
  m_densitySpin->setValue(m_spec.defaultDensity);
  if (m_displacementAlphaCheck)
  {
    m_displacementAlphaCheck->setChecked(m_spec.includeDisplacementAlpha);
  }

  const int stIdx =
    m_surfaceTypeCombo->findData(QString::fromStdString(m_spec.keywords.surfaceType));
  m_surfaceTypeCombo->setCurrentIndex(stIdx >= 0 ? stIdx : 0);
  const int sortIdx =
    m_sortCombo->findData(QString::fromStdString(m_spec.keywords.sortOrder));
  m_sortCombo->setCurrentIndex(sortIdx >= 0 ? sortIdx : 0);

  m_twoSidedCheck->setChecked(m_spec.keywords.twoSided);
  m_translucentCheck->setChecked(m_spec.keywords.translucent);
  m_alphaTestCheck->setChecked(m_spec.keywords.alphaTest);
  m_alphaTestSpin->setValue(m_spec.keywords.alphaTestThreshold);
  m_alphaTestSpin->setEnabled(m_spec.keywords.alphaTest);
  m_polygonOffsetCheck->setChecked(m_spec.keywords.polygonOffset);
  m_noShadowsCheck->setChecked(m_spec.keywords.noShadows);
  m_noSelfShadowCheck->setChecked(m_spec.keywords.noSelfShadow);
  m_nonsolidCheck->setChecked(m_spec.keywords.nonsolid);
  m_advancedText->setPlainText(QString::fromStdString(m_spec.keywords.advancedRawText));

  for (size_t i = 0; i < mdl::MaterialComponentSlotCount; ++i)
  {
    syncSlotRow(static_cast<mdl::MaterialComponentSlot>(i));
  }
  m_updatingUi = false;

  selectActiveFilterSlot(m_activeFilterSlot);
}

void MaterialAssemblerWidget::syncSlotRow(const mdl::MaterialComponentSlot slot)
{
  auto& row = m_slotRows[slotIdx(slot)];
  const auto& nativeOpt = m_images.slotImages[slotIdx(slot)];
  if (nativeOpt.has_value() && nativeOpt->width > 0 && nativeOpt->height > 0)
  {
    const auto thumbSpec = makeScaledSpecForImages(m_thumbSourceImages);
    const auto filteredThumb =
      mdl::resolveFilteredSlotImage(thumbSpec, m_thumbSourceImages, slot);
    if (filteredThumb.has_value() && filteredThumb->width > 0 && filteredThumb->height > 0)
    {
      row.thumbLabel->setPixmap(makeThumbPixmap(*filteredThumb, devicePixelRatioF()));
    }
    else
    {
      row.thumbLabel->clear();
    }

    const auto& srcPath = m_spec.sourcePaths[slotIdx(slot)];
    const auto nameStr =
      srcPath.empty() ? tr("in-memory") : pathAsQString(srcPath.filename());
    row.infoLabel->setText(
      tr("%1 (%2x%3)").arg(nameStr).arg(nativeOpt->width).arg(nativeOpt->height));
    row.infoLabel->setFullToolTip(
      srcPath.empty() ? row.infoLabel->text() : pathAsQString(srcPath));
    const bool allowClear =
      (slot != mdl::MaterialComponentSlot::Displacement) || m_spec.includeDisplacementAlpha;
    row.clearBtn->setEnabled(allowClear);
  }
  else
  {
    row.thumbLabel->clear();
    row.infoLabel->setText(tr("(empty)"));
    row.infoLabel->setFullToolTip(QString{});
    row.clearBtn->setEnabled(false);
  }
}

void MaterialAssemblerWidget::syncRmaoThumbnailsFromEffective(
  const std::optional<img::Image>& effectiveRmao)
{
  if (!effectiveRmao.has_value())
  {
    for (const auto slot : {
           mdl::MaterialComponentSlot::RmaoPacked,
           mdl::MaterialComponentSlot::Roughness,
           mdl::MaterialComponentSlot::Metallic,
           mdl::MaterialComponentSlot::AmbientOcclusion,
           mdl::MaterialComponentSlot::Displacement})
    {
      syncSlotRow(slot);
    }
    return;
  }

  // Downscale effective RMAO once to HiDPI thumbnail size before extracting channel thumbnails (avoids 4x 4K extractions).
  const double dpr = std::clamp(devicePixelRatioF(), 1.0, 4.0);
  const size_t physSide =
    static_cast<size_t>(std::max(26, static_cast<int>(std::lround(26.0 * dpr))));
  const auto thumbRmao =
    (effectiveRmao->width > physSide || effectiveRmao->height > physSide)
      ? img::resizeImageArea(
          *effectiveRmao, physSide, physSide, /*isNormalMap=*/false, /*isSrgb=*/false)
      : *effectiveRmao;

  // Update packed row thumbnail if a packed image is loaded
  if (m_images.hasSlot(mdl::MaterialComponentSlot::RmaoPacked))
  {
    auto& row = m_slotRows[slotIdx(mdl::MaterialComponentSlot::RmaoPacked)];
    row.thumbLabel->setPixmap(makeThumbPixmap(thumbRmao, dpr));
  }

  // Update individual channel thumbnails from the downscaled RMAO thumbnail
  constexpr std::array<std::pair<mdl::MaterialComponentSlot, int>, 4> chMap = {{
    {mdl::MaterialComponentSlot::Roughness, 0},
    {mdl::MaterialComponentSlot::Metallic, 1},
    {mdl::MaterialComponentSlot::AmbientOcclusion, 2},
    {mdl::MaterialComponentSlot::Displacement, 3},
  }};
  for (const auto& [slot, chIdx] : chMap)
  {
    if (chIdx == 3 && !m_spec.includeDisplacementAlpha)
    {
      continue;
    }
    if (m_images.hasSlot(slot))
    {
      auto& row = m_slotRows[slotIdx(slot)];
      const auto gray = img::extractImageChannelGrayscale(thumbRmao, chIdx);
      row.thumbLabel->setPixmap(makeThumbPixmap(gray, dpr));
    }
  }
}

void MaterialAssemblerWidget::selectActiveFilterSlot(const mdl::MaterialComponentSlot slot)
{
  bumpFilterMergeEpoch();
  m_activeFilterSlot = slot;
  for (size_t i = 0; i < mdl::MaterialComponentSlotCount; ++i)
  {
    if (m_slotRows[i].selectBtn)
    {
      m_slotRows[i].selectBtn->setChecked(i == slotIdx(slot));
    }
  }

  const bool isRmaoFamily =
    slot == mdl::MaterialComponentSlot::RmaoPacked || mdl::rmaoChannelForSlot(slot).has_value();

  if (isRmaoFamily)
  {
    if (const auto ch = mdl::rmaoChannelForSlot(slot))
    {
      m_activeRmaoChannel = *ch;
    }
    m_filterStack->setCurrentWidget(m_channelFilterPage);
    selectActiveRmaoChannel(m_activeRmaoChannel);
    return;
  }

  m_filterStack->setCurrentWidget(m_colorFilterPage);
  const auto label = mdl::materialComponentSlotLabel(slot);
  m_activeSlotLabel->setText(
    tr("Active Component: %1")
      .arg(QString::fromUtf8(label.data(), static_cast<qsizetype>(label.size()))));

  const bool isNormal = (slot == mdl::MaterialComponentSlot::Normal);
  m_contrastLabel->setText(isNormal ? tr("Normal Strength:") : tr("Contrast:"));
  m_brightnessControl->setEnabled(!isNormal);
  m_saturationControl->setEnabled(!isNormal);
  m_tintRControl->setEnabled(!isNormal);
  m_tintGControl->setEnabled(!isNormal);
  m_tintBControl->setEnabled(!isNormal);
  m_levelsBlackControl->setEnabled(!isNormal);
  m_levelsWhiteControl->setEnabled(!isNormal);
  m_gammaControl->setEnabled(!isNormal);
  m_blurSharpenControl->setEnabled(true);
  m_blurRadiusControl->setEnabled(true);
  m_invertCheck->setEnabled(!isNormal);
  m_invertUnsharpCheck->setEnabled(true);
  m_curveWidget->setEnabled(!isNormal);
  m_invertGreenCheck->setVisible(isNormal);

  syncFilterControlsFromActiveSlot();
}

void MaterialAssemblerWidget::selectActiveRmaoChannel(const mdl::RmaoChannel channel)
{
  bumpFilterMergeEpoch();
  m_activeRmaoChannel = channel;
  const bool prev = m_updatingUi;
  m_updatingUi = true;
  if (m_rmaoChannelTabs)
  {
    m_rmaoChannelTabs->setCurrentIndex(static_cast<int>(channel));
  }
  m_updatingUi = prev;

  const auto fullLabel = mdl::rmaoChannelLabel(channel);
  m_activeSlotLabel->setText(
    tr("Active Component: %1")
      .arg(QString::fromUtf8(fullLabel.data(), static_cast<qsizetype>(fullLabel.size()))));

  syncChannelControlsFromActiveChannel();
}

void MaterialAssemblerWidget::syncFilterControlsFromActiveSlot()
{
  const bool prev = m_updatingUi;
  m_updatingUi = true;
  const auto& f = m_spec.filters[slotIdx(m_activeFilterSlot)];
  m_brightnessControl->setValue(static_cast<double>(f.brightness));
  m_contrastControl->setValue(static_cast<double>(f.contrast));
  m_saturationControl->setValue(static_cast<double>(f.saturation));
  m_tintRControl->setValue(static_cast<double>(f.tintR));
  m_tintGControl->setValue(static_cast<double>(f.tintG));
  m_tintBControl->setValue(static_cast<double>(f.tintB));
  m_levelsBlackControl->setValue(static_cast<double>(f.levelsBlack));
  m_levelsWhiteControl->setValue(static_cast<double>(f.levelsWhite));
  m_gammaControl->setValue(static_cast<double>(f.gamma));
  m_blurSharpenControl->setValue(static_cast<double>(f.blurSharpen));
  m_blurRadiusControl->setValue(static_cast<double>(f.blurRadius));
  m_invertCheck->setChecked(f.invert);
  m_invertUnsharpCheck->setChecked(f.invertUnsharpMask);
  m_invertGreenCheck->setChecked(f.invertGreen);
  m_curveWidget->setPoints(f.curve);
  m_updatingUi = prev;
}

void MaterialAssemblerWidget::syncChannelControlsFromActiveChannel()
{
  const bool prev = m_updatingUi;
  m_updatingUi = true;

  const auto ch = m_activeRmaoChannel;
  const auto shortSv = mdl::rmaoChannelShortLabel(ch);
  const auto name =
    QString::fromUtf8(shortSv.data(), static_cast<qsizetype>(shortSv.size()));
  const auto& p = m_spec.rmaoChannels[rmaoIdx(ch)];
  const auto defByte = mdl::rmaoChannelDefaultByte(ch);
  const double defVal = static_cast<double>(defByte) / 255.0;

  // Dynamic component-specific field labels (never generic "Levels Black" / "Brightness")
  m_channelValueLabel->setText(tr("%1:").arg(name));
  m_channelConstantCheck->setText(tr("Fixed %1:").arg(name));
  m_channelMinLabel->setText(tr("%1 Min:").arg(name));
  m_channelMaxLabel->setText(tr("%1 Max:").arg(name));
  m_channelContrastLabel->setText(tr("%1 Contrast:").arg(name));
  m_channelGammaLabel->setText(tr("%1 Gamma:").arg(name));
  m_channelLowLabel->setText(tr("%1 Low:").arg(name));
  m_channelHighLabel->setText(tr("%1 High:").arg(name));
  m_channelBlurSharpenLabel->setText(tr("%1 Blur / Sharpen:").arg(name));
  m_channelBlurRadiusLabel->setText(tr("%1 Blur Radius:").arg(name));
  m_channelInvertCheck->setText(
    ch == mdl::RmaoChannel::Roughness ? tr("Invert Roughness (Gloss \u2192 Rough)")
                                      : tr("Invert %1").arg(name));
  m_resetChannelBtn->setText(tr("Reset %1").arg(name));
  m_bakeChannelBtn->setText(tr("Bake %1").arg(name));

  const QString hint = channelSemanticHint(ch);
  m_channelValueControl->setControlToolTip(tr("Shift %1 values (%2)").arg(name, hint));
  m_channelConstantControl->setControlToolTip(tr("Set a flat constant %1 (%2)").arg(name, hint));
  m_channelMinControl->setControlToolTip(tr("Minimum output %1 (%2)").arg(name, hint));
  m_channelMaxControl->setControlToolTip(tr("Maximum output %1 (%2)").arg(name, hint));

  const bool hasConstant = p.constant.has_value();
  m_channelValueControl->setValue(static_cast<double>(p.brightness));
  m_channelConstantCheck->setChecked(hasConstant);
  const double constVal = hasConstant ? static_cast<double>(*p.constant) : defVal;
  m_channelConstantControl->setValue(constVal);

  m_channelMinControl->setValue(static_cast<double>(p.outputMin));
  m_channelMaxControl->setValue(static_cast<double>(p.outputMax));
  m_channelContrastControl->setValue(static_cast<double>(p.contrast));
  m_channelGammaControl->setValue(static_cast<double>(p.gamma));
  m_channelLowControl->setValue(static_cast<double>(p.levelsBlack));
  m_channelHighControl->setValue(static_cast<double>(p.levelsWhite));
  m_channelBlurSharpenControl->setValue(static_cast<double>(p.blurSharpen));
  m_channelBlurRadiusControl->setValue(static_cast<double>(p.blurRadius));
  m_channelInvertCheck->setChecked(p.invert);
  m_channelInvertUnsharpCheck->setChecked(p.invertUnsharpMask);
  m_channelCurveWidget->setPoints(p.curve);

  updateChannelControlStates();
  m_updatingUi = prev;
}

void MaterialAssemblerWidget::updateChannelControlStates()
{
  const auto ch = m_activeRmaoChannel;
  const auto shortSv = mdl::rmaoChannelShortLabel(ch);
  const auto name =
    QString::fromUtf8(shortSv.data(), static_cast<qsizetype>(shortSv.size()));
  const auto& p = m_spec.rmaoChannels[rmaoIdx(ch)];
  const auto src = mdl::rmaoChannelSource(m_spec, m_images, ch);
  const auto defByte = mdl::rmaoChannelDefaultByte(ch);
  const double defVal = static_cast<double>(defByte) / 255.0;
  const QString hint = channelSemanticHint(ch);

  QString srcText;
  switch (src)
  {
    case mdl::RmaoChannelSource::IndividualSlot:
      srcText = tr("Source: %1 slot (Rec.709 luma) \u2014 %2").arg(name, hint);
      break;
    case mdl::RmaoChannelSource::PackedChannel: {
      static constexpr std::array<const char*, 4> chLetters = {"R", "G", "B", "A"};
      srcText = tr("Source: RMAO Packed (%1) \u2014 %2")
                  .arg(QString::fromLatin1(chLetters[rmaoIdx(ch)]), hint);
      break;
    }
    case mdl::RmaoChannelSource::Default:
      srcText = tr("Source: Default (%1 / %2) \u2014 %3")
                  .arg(defVal, 0, 'f', 2)
                  .arg(defByte)
                  .arg(hint);
      break;
  }
  m_channelSourceLabel->setText(srcText);

  const bool heightDisabled =
    (ch == mdl::RmaoChannel::Height && !m_spec.includeDisplacementAlpha);
  const bool hasConstant = p.constant.has_value();
  const double constVal = hasConstant ? static_cast<double>(*p.constant) : defVal;
  const int byteVal = std::clamp(static_cast<int>(std::lround(constVal * 255.0)), 0, 255);
  m_channelByteLabel->setText(tr("(%1/255)").arg(byteVal));

  const bool mapControlsEnabled = !heightDisabled && !hasConstant;
  m_channelConstantCheck->setEnabled(!heightDisabled);
  m_channelConstantControl->setEnabled(!heightDisabled && hasConstant);
  m_channelValueControl->setEnabled(mapControlsEnabled);
  m_channelMinControl->setEnabled(mapControlsEnabled);
  m_channelMaxControl->setEnabled(mapControlsEnabled);
  m_channelContrastControl->setEnabled(mapControlsEnabled);
  m_channelGammaControl->setEnabled(mapControlsEnabled);
  m_channelLowControl->setEnabled(mapControlsEnabled);
  m_channelHighControl->setEnabled(mapControlsEnabled);
  m_channelBlurSharpenControl->setEnabled(mapControlsEnabled);
  m_channelBlurRadiusControl->setEnabled(mapControlsEnabled);
  m_channelInvertCheck->setEnabled(mapControlsEnabled);
  m_channelInvertUnsharpCheck->setEnabled(mapControlsEnabled);
  m_channelCurveWidget->setEnabled(mapControlsEnabled);
  m_resetChannelBtn->setEnabled(!heightDisabled && !p.isIdentity());

  const bool canBake =
    !heightDisabled && src != mdl::RmaoChannelSource::Default && !p.isIdentity();
  m_bakeChannelBtn->setEnabled(canBake);
  m_bakeChannelBtn->setToolTip(
    src == mdl::RmaoChannelSource::Default
      ? tr("Use Fixed %1 to write a constant value without needing a source image").arg(name)
      : tr("Bake %1 adjustments into the working image copy (never modifies original disk files)")
          .arg(name));
}

void MaterialAssemblerWidget::bumpFilterMergeEpoch()
{
  ++m_mergeEpoch;
}

void MaterialAssemblerWidget::markNonUndoableDirty()
{
  m_nonUndoableDirty = true;
  updateDirtyState();
}

void MaterialAssemblerWidget::updateDirtyState()
{
  setDirty(m_nonUndoableDirty || !m_undoStack->isClean());
}

void MaterialAssemblerWidget::applyFilterControlsToActiveSlot(const FilterControlId controlId)
{
  const auto beforeF = m_spec.filters;
  const auto beforeC = m_spec.rmaoChannels;

  auto& f = m_spec.filters[slotIdx(m_activeFilterSlot)];
  f.brightness = static_cast<float>(m_brightnessControl->value());
  f.contrast = static_cast<float>(m_contrastControl->value());
  f.saturation = static_cast<float>(m_saturationControl->value());
  f.tintR = static_cast<float>(m_tintRControl->value());
  f.tintG = static_cast<float>(m_tintGControl->value());
  f.tintB = static_cast<float>(m_tintBControl->value());
  f.levelsBlack = static_cast<float>(m_levelsBlackControl->value());
  f.levelsWhite = static_cast<float>(m_levelsWhiteControl->value());
  f.gamma = static_cast<float>(m_gammaControl->value());
  f.blurSharpen = static_cast<float>(m_blurSharpenControl->value());
  f.blurRadius = static_cast<float>(m_blurRadiusControl->value());
  f.invert = m_invertCheck->isChecked();
  f.invertUnsharpMask = m_invertUnsharpCheck->isChecked();
  f.invertGreen = m_invertGreenCheck->isChecked();
  f.curve = m_curveWidget->points();

  if (m_spec.filters != beforeF)
  {
    const auto now = std::chrono::steady_clock::now();
    if (
      m_lastFilterPushTime != std::chrono::steady_clock::time_point{}
      && (now - m_lastFilterPushTime) > std::chrono::milliseconds{800})
    {
      bumpFilterMergeEpoch();
    }
    m_lastFilterPushTime = now;
    const int mergeId =
      (controlId == FilterControlId::DiscreteToggle)
        ? -1
        : (1000 + static_cast<int>(slotIdx(m_activeFilterSlot)) * 32
           + static_cast<int>(controlId));
    m_undoStack->push(new FilterParamsUndoCommand{
      this,
      tr("Adjust Component Filter"),
      mergeId,
      m_mergeEpoch,
      beforeF,
      beforeC,
      m_spec.filters,
      m_spec.rmaoChannels});
  }

  updateDirtyState();
  m_pendingSlotThumbnailMask |= (1u << slotIdx(m_activeFilterSlot));
  schedulePreviewUpdate(dirtyFlagForSlot(m_activeFilterSlot));
}

void MaterialAssemblerWidget::applyChannelControlsToActiveChannel(
  const FilterControlId controlId)
{
  const auto beforeF = m_spec.filters;
  const auto beforeC = m_spec.rmaoChannels;

  const auto c = rmaoIdx(m_activeRmaoChannel);
  auto& p = m_spec.rmaoChannels[c];
  p.brightness = static_cast<float>(m_channelValueControl->value());
  if (m_channelConstantCheck->isChecked())
  {
    p.constant = static_cast<float>(m_channelConstantControl->value());
  }
  else
  {
    p.constant.reset();
  }
  p.outputMin = static_cast<float>(m_channelMinControl->value());
  p.outputMax = static_cast<float>(m_channelMaxControl->value());
  p.contrast = static_cast<float>(m_channelContrastControl->value());
  p.gamma = static_cast<float>(m_channelGammaControl->value());
  p.levelsBlack = static_cast<float>(m_channelLowControl->value());
  p.levelsWhite = static_cast<float>(m_channelHighControl->value());
  p.blurSharpen = static_cast<float>(m_channelBlurSharpenControl->value());
  p.blurRadius = static_cast<float>(m_channelBlurRadiusControl->value());
  p.invert = m_channelInvertCheck->isChecked();
  p.invertUnsharpMask = m_channelInvertUnsharpCheck->isChecked();
  p.curve = m_channelCurveWidget->points();

  if (m_spec.rmaoChannels != beforeC)
  {
    const auto now = std::chrono::steady_clock::now();
    if (
      m_lastFilterPushTime != std::chrono::steady_clock::time_point{}
      && (now - m_lastFilterPushTime) > std::chrono::milliseconds{800})
    {
      bumpFilterMergeEpoch();
    }
    m_lastFilterPushTime = now;
    const int mergeId =
      (controlId == FilterControlId::DiscreteToggle)
        ? -1
        : (2000 + static_cast<int>(c) * 32 + static_cast<int>(controlId));
    const auto sv = mdl::rmaoChannelShortLabel(m_activeRmaoChannel);
    m_undoStack->push(new FilterParamsUndoCommand{
      this,
      tr("Adjust %1").arg(QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()))),
      mergeId,
      m_mergeEpoch,
      beforeF,
      beforeC,
      m_spec.filters,
      m_spec.rmaoChannels});
  }

  updateChannelControlStates();
  updateDirtyState();
  schedulePreviewUpdate(MaterialAssemblerPreviewWidget::DirtyRmao);
}

void MaterialAssemblerWidget::bakeActiveSlotFilters()
{
  const auto slot = m_activeFilterSlot;
  if (!m_images.hasSlot(slot))
  {
    return;
  }
  if (m_spec.filters[slotIdx(slot)].isIdentity())
  {
    return;
  }
  const auto answer = QMessageBox::warning(
    this,
    tr("Bake Filter Adjustments?"),
    tr("This will bake the current adjustments into the working copy of '%1' "
       "and reset its filter sliders to neutral (undoable via Edit \u2192 Undo).\n\n"
       "Your original source file on disk is never modified.")
      .arg(QString::fromUtf8(
        mdl::materialComponentSlotLabel(slot).data(),
        static_cast<qsizetype>(mdl::materialComponentSlotLabel(slot).size()))),
    QMessageBox::Ok | QMessageBox::Cancel,
    QMessageBox::Cancel);
  if (answer != QMessageBox::Ok)
  {
    return;
  }

  if (auto baked = mdl::resolveFilteredSlotImage(m_spec, m_images, slot))
  {
    const auto beforeImg = m_images.slotImages[slotIdx(slot)];
    const auto beforeF = m_spec.filters;
    const auto beforeC = m_spec.rmaoChannels;

    const size_t cmdBytes = beforeImg.has_value() ? beforeImg->pixels.size() : 0u;
    if (cmdBytes > 0u && m_bakeUndoBytes + cmdBytes > MaxBakeUndoBytes)
    {
      markNonUndoableDirty();
      m_undoStack->clear();
    }

    m_images.setSlotImage(slot, std::move(*baked));
    syncSlotProxies(slot);
    m_spec.filters[slotIdx(slot)] = img::ImageFilterParams{};

    m_undoStack->push(new BakeSlotUndoCommand{
      this,
      tr("Bake Slot Filters"),
      slot,
      false,
      mdl::RmaoChannel::Roughness,
      beforeImg,
      beforeF,
      beforeC,
      m_spec.filters,
      m_spec.rmaoChannels});

    syncFilterControlsFromActiveSlot();
    syncSlotRow(slot);
    bumpFilterMergeEpoch();
    updateDirtyState();
    markPreviewDirty(dirtyFlagForSlot(slot));
    updatePreviewAndMtr();
  }
}

void MaterialAssemblerWidget::bakeActiveRmaoChannel()
{
  const auto ch = m_activeRmaoChannel;
  const auto src = mdl::rmaoChannelSource(m_spec, m_images, ch);
  if (src == mdl::RmaoChannelSource::Default || m_spec.rmaoChannels[rmaoIdx(ch)].isIdentity())
  {
    return;
  }

  const auto sv = mdl::rmaoChannelLabel(ch);
  const auto label = QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()));
  const auto answer = QMessageBox::warning(
    this,
    tr("Bake Filter Adjustments?"),
    tr("This will bake the current %1 adjustments into the working copy and reset its "
       "sliders to neutral (undoable via Edit \u2192 Undo).\n\n"
       "Other RMAO channels and your original source files on disk are never modified.")
      .arg(label),
    QMessageBox::Ok | QMessageBox::Cancel,
    QMessageBox::Cancel);
  if (answer != QMessageBox::Ok)
  {
    return;
  }

  const auto targetSlot = (src == mdl::RmaoChannelSource::IndividualSlot)
                            ? mdl::slotForRmaoChannel(ch)
                            : mdl::MaterialComponentSlot::RmaoPacked;
  const auto beforeImg = m_images.slotImages[slotIdx(targetSlot)];
  const auto beforeF = m_spec.filters;
  const auto beforeC = m_spec.rmaoChannels;

  if (mdl::bakeRmaoChannel(m_spec, m_images, ch))
  {
    const size_t cmdBytes = beforeImg.has_value() ? beforeImg->pixels.size() : 0u;
    if (cmdBytes > 0u && m_bakeUndoBytes + cmdBytes > MaxBakeUndoBytes)
    {
      markNonUndoableDirty();
      m_undoStack->clear();
    }

    syncSlotProxies(targetSlot);
    m_undoStack->push(new BakeSlotUndoCommand{
      this,
      tr("Bake %1").arg(label),
      targetSlot,
      true,
      ch,
      beforeImg,
      beforeF,
      beforeC,
      m_spec.filters,
      m_spec.rmaoChannels});

    syncChannelControlsFromActiveChannel();
    bumpFilterMergeEpoch();
    updateDirtyState();
    markPreviewDirty(MaterialAssemblerPreviewWidget::DirtyRmao);
    updatePreviewAndMtr();
  }
}

void MaterialAssemblerWidget::adjustBakeUndoBytes(const ptrdiff_t delta)
{
  if (delta >= 0)
  {
    m_bakeUndoBytes += static_cast<size_t>(delta);
  }
  else
  {
    const auto sub = static_cast<size_t>(-delta);
    m_bakeUndoBytes = (m_bakeUndoBytes > sub) ? (m_bakeUndoBytes - sub) : 0u;
  }
}

void MaterialAssemblerWidget::restoreFilterSnapshot(
  const std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount>& filters,
  const std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount>& rmaoChannels)
{
  m_spec.filters = filters;
  m_spec.rmaoChannels = rmaoChannels;
  syncFilterControlsFromActiveSlot();
  syncChannelControlsFromActiveChannel();
  for (const auto slot : {
         mdl::MaterialComponentSlot::BaseColor,
         mdl::MaterialComponentSlot::Normal,
         mdl::MaterialComponentSlot::Emissive,
         mdl::MaterialComponentSlot::LegacySpecular})
  {
    syncSlotRow(slot);
  }
  bumpFilterMergeEpoch();
  updateDirtyState();
  markPreviewDirty(MaterialAssemblerPreviewWidget::DirtyAll);
  updatePreviewAndMtr();
}

void MaterialAssemblerWidget::restoreSlotImageSnapshot(
  const mdl::MaterialComponentSlot slot,
  const std::optional<img::Image>& image,
  const std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount>& filters,
  const std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount>& rmaoChannels)
{
  if (image.has_value())
  {
    m_images.setSlotImage(slot, *image);
  }
  else
  {
    m_images.clearSlot(slot);
  }
  syncSlotProxies(slot);
  restoreFilterSnapshot(filters, rmaoChannels);
}

void MaterialAssemblerWidget::redoBakeSnapshot(
  const mdl::MaterialComponentSlot slot,
  const bool isRmaoChannelBake,
  const mdl::RmaoChannel rmaoChannel,
  const std::optional<img::Image>& beforeImage,
  const std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount>& beforeFilters,
  const std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount>& beforeChannels,
  const std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount>& afterFilters,
  const std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount>& afterChannels)
{
  if (beforeImage.has_value())
  {
    m_images.setSlotImage(slot, *beforeImage);
  }
  else
  {
    m_images.clearSlot(slot);
  }
  m_spec.filters = beforeFilters;
  m_spec.rmaoChannels = beforeChannels;

  bool bakedOk = false;
  if (isRmaoChannelBake)
  {
    bakedOk = mdl::bakeRmaoChannel(m_spec, m_images, rmaoChannel);
  }
  else if (auto baked = mdl::resolveFilteredSlotImage(m_spec, m_images, slot))
  {
    m_images.setSlotImage(slot, std::move(*baked));
    bakedOk = true;
  }
  syncSlotProxies(slot);
  if (bakedOk)
  {
    restoreFilterSnapshot(afterFilters, afterChannels);
  }
  else
  {
    restoreFilterSnapshot(beforeFilters, beforeChannels);
  }
}

void MaterialAssemblerWidget::updateWorkflowVisibility()
{
  const bool isPbr = (m_spec.workflow == mdl::MaterialWorkflowMode::PbrRmao);
  for (const auto slot : {
         mdl::MaterialComponentSlot::RmaoPacked,
         mdl::MaterialComponentSlot::Roughness,
         mdl::MaterialComponentSlot::Metallic,
         mdl::MaterialComponentSlot::AmbientOcclusion,
         mdl::MaterialComponentSlot::Displacement})
  {
    if (auto* w = m_slotRows[slotIdx(slot)].container)
    {
      w->setVisible(isPbr);
    }
  }
  if (auto* w = m_slotRows[slotIdx(mdl::MaterialComponentSlot::LegacySpecular)].container)
  {
    w->setVisible(!isPbr);
  }

  // Enable/disable Displacement slot controls & Height tab according to RMAO alpha checkbox (D-MA-1)
  auto& dispRow = m_slotRows[slotIdx(mdl::MaterialComponentSlot::Displacement)];
  const bool dispEnabled = isPbr && m_spec.includeDisplacementAlpha;
  if (dispRow.selectBtn)
  {
    dispRow.selectBtn->setEnabled(dispEnabled);
  }
  if (dispRow.loadBtn)
  {
    dispRow.loadBtn->setEnabled(dispEnabled);
  }
  if (dispRow.clearBtn)
  {
    dispRow.clearBtn->setEnabled(
      dispEnabled && m_images.hasSlot(mdl::MaterialComponentSlot::Displacement));
  }
  // Keep active filter slot, checked row button, and stacked filter page in sync BEFORE
  // disabling the Height tab (so QTabBar doesn't jump arbitrarily to an adjacent tab).
  const bool activeIsPbrOnly =
    m_activeFilterSlot == mdl::MaterialComponentSlot::RmaoPacked
    || mdl::rmaoChannelForSlot(m_activeFilterSlot).has_value();
  if (!isPbr && activeIsPbrOnly)
  {
    selectActiveFilterSlot(mdl::MaterialComponentSlot::BaseColor);
  }
  else if (isPbr && m_activeFilterSlot == mdl::MaterialComponentSlot::LegacySpecular)
  {
    selectActiveFilterSlot(mdl::MaterialComponentSlot::BaseColor);
  }
  else if (isPbr && !m_spec.includeDisplacementAlpha)
  {
    if (m_activeFilterSlot == mdl::MaterialComponentSlot::Displacement)
    {
      selectActiveFilterSlot(mdl::MaterialComponentSlot::Roughness);
    }
    else if (m_activeRmaoChannel == mdl::RmaoChannel::Height)
    {
      selectActiveRmaoChannel(mdl::RmaoChannel::Roughness);
    }
  }

  if (m_rmaoChannelTabs)
  {
    m_rmaoChannelTabs->setTabEnabled(static_cast<int>(mdl::RmaoChannel::Height), dispEnabled);
    m_rmaoChannelTabs->setTabToolTip(
      static_cast<int>(mdl::RmaoChannel::Height),
      dispEnabled
        ? tr("Adjust Height / Displacement (RMAO Alpha channel)")
        : tr("Enable the Height / Disp checkbox above to include Height in _rmaod"));
  }
}

void MaterialAssemblerWidget::syncSlotProxies(const mdl::MaterialComponentSlot slot)
{
  const auto& nativeOpt = m_images.slotImages[slotIdx(slot)];
  if (nativeOpt.has_value() && nativeOpt->width > 0 && nativeOpt->height > 0)
  {
    m_previewSourceImages.setSlotImage(
      slot, downscaleProxyImage(*nativeOpt, MaxPreviewProxyDim, slot));
    m_thumbSourceImages.setSlotImage(
      slot, downscaleProxyImage(*nativeOpt, MaxThumbProxyDim, slot));
  }
  else
  {
    m_previewSourceImages.clearSlot(slot);
    m_thumbSourceImages.clearSlot(slot);
  }
}

void MaterialAssemblerWidget::rebuildAllProxies()
{
  for (size_t i = 0; i < mdl::MaterialComponentSlotCount; ++i)
  {
    syncSlotProxies(static_cast<mdl::MaterialComponentSlot>(i));
  }
}

mdl::MaterialAssemblerSpec MaterialAssemblerWidget::makeScaledSpecForImages(
  const mdl::MaterialAssemblerImages& proxyImages) const
{
  auto scaled = m_spec;
  for (size_t i = 0; i < mdl::MaterialComponentSlotCount; ++i)
  {
    const auto& nat = m_images.slotImages[i];
    const auto& prox = proxyImages.slotImages[i];
    if (nat.has_value() && prox.has_value() && nat->width > 0 && prox->width < nat->width)
    {
      const float ratio =
        static_cast<float>(prox->width) / static_cast<float>(nat->width);
      scaled.filters[i].blurRadius = std::max(0.5f, scaled.filters[i].blurRadius * ratio);
    }
  }
  for (size_t c = 0; c < mdl::RmaoChannelCount; ++c)
  {
    const auto ch = static_cast<mdl::RmaoChannel>(c);
    const auto srcKind = mdl::rmaoChannelSource(m_spec, m_images, ch);
    if (srcKind == mdl::RmaoChannelSource::Default)
    {
      continue;
    }
    const auto srcSlot = (srcKind == mdl::RmaoChannelSource::IndividualSlot)
                           ? mdl::slotForRmaoChannel(ch)
                           : mdl::MaterialComponentSlot::RmaoPacked;
    const auto& nat = m_images.slotImages[slotIdx(srcSlot)];
    const auto& prox = proxyImages.slotImages[slotIdx(srcSlot)];
    if (nat.has_value() && prox.has_value() && nat->width > 0 && prox->width < nat->width)
    {
      const float ratio =
        static_cast<float>(prox->width) / static_cast<float>(nat->width);
      scaled.rmaoChannels[c].blurRadius =
        std::max(0.5f, scaled.rmaoChannels[c].blurRadius * ratio);
    }
  }
  return scaled;
}

void MaterialAssemblerWidget::markPreviewDirty(const uint32_t mask)
{
  m_pendingPreviewDirtyMask |= mask;
}

void MaterialAssemblerWidget::schedulePreviewUpdate(const uint32_t dirtyMask)
{
  markPreviewDirty(dirtyMask);
  if (m_previewDebounce)
  {
    m_previewDebounce->start();
  }
  else
  {
    updatePreviewAndMtr();
  }
}

void MaterialAssemblerWidget::updateMtrTextOnly()
{
  const auto text = generatedMtrText();
  if (m_mtrPreview)
  {
    m_mtrPreview->setPlainText(
      text.empty()
        ? tr("// Enter a material name and load at least a Base Color image to preview .mtr output.")
        : QString::fromStdString(text));
  }
}

void MaterialAssemblerWidget::updatePreviewAndMtr()
{
  if (m_previewDebounce && m_previewDebounce->isActive())
  {
    m_previewDebounce->stop();
  }

  updateMtrTextOnly();

  if (m_pendingSlotThumbnailMask != 0u)
  {
    const uint32_t mask = m_pendingSlotThumbnailMask;
    m_pendingSlotThumbnailMask = 0u;
    for (size_t i = 0; i < mdl::MaterialComponentSlotCount; ++i)
    {
      if ((mask & (1u << i)) != 0u)
      {
        syncSlotRow(static_cast<mdl::MaterialComponentSlot>(i));
      }
    }
  }

  const uint32_t dirtyMask =
    (m_pendingPreviewDirtyMask != 0u) ? m_pendingPreviewDirtyMask
                                      : MaterialAssemblerPreviewWidget::DirtyAll;
  m_pendingPreviewDirtyMask = 0u;

  const auto previewSpec = makeScaledSpecForImages(m_previewSourceImages);

  if ((dirtyMask & MaterialAssemblerPreviewWidget::DirtyRmao) != 0u)
  {
    m_cachedPreviewEffectiveRmao =
      (m_spec.workflow == mdl::MaterialWorkflowMode::PbrRmao)
        ? mdl::resolveEffectiveRmaoImage(previewSpec, m_previewSourceImages)
        : std::nullopt;
    syncRmaoThumbnailsFromEffective(m_cachedPreviewEffectiveRmao);
  }

  if (m_previewWidget)
  {
    m_previewWidget->updateMaterial(
      previewSpec, m_previewSourceImages, m_cachedPreviewEffectiveRmao, dirtyMask);
  }
}

void MaterialAssemblerWidget::setDirty(const bool dirty)
{
  if (m_dirty != dirty)
  {
    m_dirty = dirty;
    emit dirtyStateChanged(m_dirty);
  }
}

bool MaterialAssemblerWidget::hasAnyNonIdentityFilters() const
{
  for (const auto slot : {
         mdl::MaterialComponentSlot::BaseColor,
         mdl::MaterialComponentSlot::Normal,
         mdl::MaterialComponentSlot::Emissive,
         mdl::MaterialComponentSlot::LegacySpecular})
  {
    if (m_images.hasSlot(slot) && !m_spec.filters[slotIdx(slot)].isIdentity())
    {
      return true;
    }
  }
  if (m_spec.workflow == mdl::MaterialWorkflowMode::PbrRmao)
  {
    for (size_t c = 0; c < 3u; ++c)
    {
      if (!m_spec.rmaoChannels[c].isIdentity())
      {
        return true;
      }
    }
    if (m_spec.includeDisplacementAlpha && !m_spec.rmaoChannels[3u].isIdentity())
    {
      return true;
    }
  }
  return false;
}

} // namespace tb::ui
