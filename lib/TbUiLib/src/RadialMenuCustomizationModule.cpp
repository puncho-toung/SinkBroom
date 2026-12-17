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

#include "ui/RadialMenuCustomizationModule.h"

#include <QBoxLayout>
#include <QComboBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>

#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"
#include "ui/ImageUtils.h"
#include "ui/QPathUtils.h"
#include "ui/QStyleUtils.h"
#include "ui/ViewConstants.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <unordered_set>
#include <utility>

namespace tb::ui
{
namespace
{

QString wedgePositionHint(
  const size_t index, const size_t total, const bool hasQuickAccess)
{
  const size_t n = std::max<size_t>(1u, total);
  // Matches RadialMenuWidget:
  // - With Quick Access: 240° upper/side arc starting clockwise at +150° (~8 o'clock)
  // - Without Quick Access: full 360° ring with Wedge 0 centered at 270° (12 o'clock)
  double angleDeg =
    hasQuickAccess
      ? (150.0 + (240.0 / static_cast<double>(n)) * (static_cast<double>(index) + 0.5))
      : (270.0 + (360.0 / static_cast<double>(n)) * static_cast<double>(index));
  angleDeg = std::fmod(angleDeg, 360.0);
  if (angleDeg < 0.0)
  {
    angleDeg += 360.0;
  }

  QString clockLabel;
  if (angleDeg >= 65.0 && angleDeg < 115.0)
  {
    clockLabel = QStringLiteral("Bottom");
  }
  else if (angleDeg >= 115.0 && angleDeg < 165.0)
  {
    clockLabel = QStringLiteral("Lower-Left");
  }
  else if (angleDeg >= 165.0 && angleDeg < 205.0)
  {
    clockLabel = QStringLiteral("Left");
  }
  else if (angleDeg >= 205.0 && angleDeg < 255.0)
  {
    clockLabel = QStringLiteral("Upper-Left");
  }
  else if (angleDeg >= 255.0 && angleDeg < 285.0)
  {
    clockLabel = QStringLiteral("Top");
  }
  else if (angleDeg >= 285.0 && angleDeg < 335.0)
  {
    clockLabel = QStringLiteral("Upper-Right");
  }
  else if (angleDeg >= 335.0 || angleDeg < 15.0)
  {
    clockLabel = QStringLiteral("Right");
  }
  else
  {
    clockLabel = QStringLiteral("Lower-Right");
  }

  return QStringLiteral("%1 (%2)").arg(index + 1u).arg(clockLabel);
}

void clearGridLayout(QGridLayout* grid)
{
  if (!grid)
  {
    return;
  }
  while (QLayoutItem* item = grid->takeAt(0))
  {
    if (auto* widget = item->widget())
    {
      widget->hide();
      widget->deleteLater();
    }
    delete item;
  }
}

} // namespace

RadialMenuCustomizationModule::RadialMenuCustomizationModule(QWidget* parent)
  : UiCustomizationModule{parent}
{
  createGui();
  updateControls();
}

QString RadialMenuCustomizationModule::moduleId() const
{
  return QStringLiteral("radial_menu");
}

QString RadialMenuCustomizationModule::title() const
{
  return tr("Radial Menu");
}

void RadialMenuCustomizationModule::createGui()
{
  auto* content = new QWidget{};
  auto* contentLayout = new QVBoxLayout{content};
  contentLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin);
  contentLayout->setSpacing(LayoutConstants::WideVMargin);

  // Wedge count + wedge assignments group
  auto* wedgesGroup = new QGroupBox{tr("Radial Wedges (Upper && Side Arc)"), content};
  auto* wedgesGroupLayout = new QVBoxLayout{wedgesGroup};
  wedgesGroupLayout->setSpacing(LayoutConstants::MediumVMargin);

  auto* countRow = new QHBoxLayout{};
  auto* countLabel = new QLabel{tr("Number of wedges:"), wedgesGroup};
  m_wedgeCountSpinBox = new QSpinBox{wedgesGroup};
  m_wedgeCountSpinBox->setObjectName(
    QStringLiteral("RadialMenuCustomizationModule_wedgeCount"));
  m_wedgeCountSpinBox->setRange(
    static_cast<int>(MinRadialWedges), static_cast<int>(MaxRadialWedges));
  countRow->addWidget(countLabel);
  countRow->addWidget(m_wedgeCountSpinBox);
  countRow->addStretch(1);
  wedgesGroupLayout->addLayout(countRow);

  auto* wedgeInfo = new QLabel{
    tr("Wedges are arranged clockwise from Lower-Left through Top to Lower-Right, "
       "leaving a 6 o'clock channel for the Quick Access list."),
    wedgesGroup};
  wedgeInfo->setWordWrap(true);
  setInfoStyle(wedgeInfo);
  wedgesGroupLayout->addWidget(wedgeInfo);

  m_wedgesContainer = new QWidget{wedgesGroup};
  m_wedgesGrid = new QGridLayout{m_wedgesContainer};
  m_wedgesGrid->setContentsMargins(0, LayoutConstants::NarrowVMargin, 0, 0);
  m_wedgesGrid->setHorizontalSpacing(LayoutConstants::MediumHMargin);
  m_wedgesGrid->setVerticalSpacing(LayoutConstants::NarrowVMargin);
  m_wedgesGrid->setColumnStretch(1, 1);
  wedgesGroupLayout->addWidget(m_wedgesContainer);

  contentLayout->addWidget(wedgesGroup);

  // 6 o'clock Quick Access list editor group
  auto* qaGroup =
    new QGroupBox{tr("Central Quick Access List (6 o'clock)"), content};
  auto* qaLayout = new QHBoxLayout{qaGroup};
  qaLayout->setSpacing(LayoutConstants::MediumHMargin);

  auto* availCol = new QVBoxLayout{};
  auto* availLabel = new QLabel{tr("Available Actions"), qaGroup};
  setEmphasizedStyle(availLabel);
  m_availableQuickAccessList = new QListWidget{qaGroup};
  m_availableQuickAccessList->setObjectName(
    QStringLiteral("RadialMenuCustomizationModule_availableQuickAccess"));
  m_availableQuickAccessList->setMinimumHeight(150);
  availCol->addWidget(availLabel);
  availCol->addWidget(m_availableQuickAccessList, 1);

  auto* btnCol = new QVBoxLayout{};
  btnCol->addStretch(1);
  m_addQuickAccessButton = new QPushButton{tr("Add ->"), qaGroup};
  m_removeQuickAccessButton = new QPushButton{tr("<- Remove"), qaGroup};
  m_moveQuickAccessUpButton = new QPushButton{tr("Move Up"), qaGroup};
  m_moveQuickAccessDownButton = new QPushButton{tr("Move Down"), qaGroup};
  btnCol->addWidget(m_addQuickAccessButton);
  btnCol->addWidget(m_removeQuickAccessButton);
  btnCol->addSpacing(LayoutConstants::WideVMargin);
  btnCol->addWidget(m_moveQuickAccessUpButton);
  btnCol->addWidget(m_moveQuickAccessDownButton);
  btnCol->addStretch(1);

  auto* activeCol = new QVBoxLayout{};
  auto* activeLabel = new QLabel{tr("Active Quick Access (Top to Bottom)"), qaGroup};
  setEmphasizedStyle(activeLabel);
  m_activeQuickAccessList = new QListWidget{qaGroup};
  m_activeQuickAccessList->setObjectName(
    QStringLiteral("RadialMenuCustomizationModule_activeQuickAccess"));
  m_activeQuickAccessList->setMinimumHeight(150);
  activeCol->addWidget(activeLabel);
  activeCol->addWidget(m_activeQuickAccessList, 1);

  qaLayout->addLayout(availCol, 1);
  qaLayout->addLayout(btnCol);
  qaLayout->addLayout(activeCol, 1);

  contentLayout->addWidget(qaGroup, 1);

  auto* scrollArea = new QScrollArea{this};
  scrollArea->setWidget(content);
  scrollArea->setWidgetResizable(true);
  scrollArea->setFrameShape(QFrame::NoFrame);
  scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

  auto* rootLayout = new QVBoxLayout{this};
  rootLayout->setContentsMargins(0, 0, 0, 0);
  rootLayout->addWidget(scrollArea);

  connect(
    m_wedgeCountSpinBox,
    qOverload<int>(&QSpinBox::valueChanged),
    this,
    &RadialMenuCustomizationModule::onWedgeCountChanged);
  connect(
    m_addQuickAccessButton,
    &QPushButton::clicked,
    this,
    &RadialMenuCustomizationModule::onAddQuickAccess);
  connect(
    m_removeQuickAccessButton,
    &QPushButton::clicked,
    this,
    &RadialMenuCustomizationModule::onRemoveQuickAccess);
  connect(
    m_moveQuickAccessUpButton, &QPushButton::clicked, this, [this]() {
      onMoveQuickAccess(-1);
    });
  connect(
    m_moveQuickAccessDownButton, &QPushButton::clicked, this, [this]() {
      onMoveQuickAccess(+1);
    });
  connect(
    m_availableQuickAccessList,
    &QListWidget::itemDoubleClicked,
    this,
    [this](QListWidgetItem*) { onAddQuickAccess(); });
  connect(
    m_activeQuickAccessList,
    &QListWidget::itemDoubleClicked,
    this,
    [this](QListWidgetItem*) { onRemoveQuickAccess(); });
  connect(
    m_availableQuickAccessList,
    &QListWidget::currentRowChanged,
    this,
    [this](int) { updateQuickAccessButtonStates(); });
  connect(
    m_activeQuickAccessList,
    &QListWidget::currentRowChanged,
    this,
    [this](int) { updateQuickAccessButtonStates(); });
}

void RadialMenuCustomizationModule::syncWedgeShadow()
{
  if (m_wedgeShadow.size() < m_config.wedgeCategoryIds.size())
  {
    m_wedgeShadow.resize(m_config.wedgeCategoryIds.size());
  }
  for (size_t i = 0u; i < m_config.wedgeCategoryIds.size(); ++i)
  {
    m_wedgeShadow[i] = m_config.wedgeCategoryIds[i];
  }
}

void RadialMenuCustomizationModule::updateControls()
{
  if (m_updatingControls)
  {
    return;
  }
  auto& prefs = PreferenceManager::instance();
  auto parsed =
    parseRadialMenuConfig(prefs.getPendingValue(Preferences::RadialMenuConfig));
  if (m_initialized && parsed == m_config)
  {
    return;
  }

  m_updatingControls = true;
  m_config = std::move(parsed);
  m_initialized = true;
  syncWedgeShadow();

  {
    const QSignalBlocker blocker{m_wedgeCountSpinBox};
    m_wedgeCountSpinBox->setValue(static_cast<int>(m_config.wedgeCount));
  }

  rebuildWedgeRows();
  rebuildQuickAccessLists();
  m_updatingControls = false;
}

void RadialMenuCustomizationModule::resetToDefaults()
{
  m_updatingControls = true;
  m_wedgeShadow.clear();
  m_initialized = false;
  PreferenceManager::instance().resetToDefault(Preferences::RadialMenuConfig);
  m_updatingControls = false;
  updateControls();
}

void RadialMenuCustomizationModule::rebuildWedgeRows()
{
  m_wedgeCombos.clear();
  clearGridLayout(m_wedgesGrid);

  const auto categories = radialWedgeCategories();
  const size_t n = m_config.wedgeCategoryIds.size();
  m_wedgeCombos.reserve(n);

  for (size_t i = 0u; i < n; ++i)
  {
    const int row = static_cast<int>(i);
    auto* posLabel = new QLabel{
      wedgePositionHint(i, n, !m_config.quickAccessIds.empty()), m_wedgesContainer};
    posLabel->setMinimumWidth(110);

    auto* combo = new QComboBox{m_wedgesContainer};
    int selectedIdx = 0;
    for (size_t c = 0u; c < categories.size(); ++c)
    {
      const auto& cat = categories[c];
      combo->addItem(
        loadSVGIcon(pathFromQString(cat.iconFile)), cat.label, cat.id);
      combo->setItemData(static_cast<int>(c), cat.description, Qt::ToolTipRole);
      if (cat.id == m_config.wedgeCategoryIds[i])
      {
        selectedIdx = static_cast<int>(c);
      }
    }
    combo->setCurrentIndex(selectedIdx);

    auto* upBtn = new QPushButton{tr("Up"), m_wedgesContainer};
    upBtn->setEnabled(i > 0u);
    auto* downBtn = new QPushButton{tr("Down"), m_wedgesContainer};
    downBtn->setEnabled(i + 1u < n);

    m_wedgesGrid->addWidget(posLabel, row, 0);
    m_wedgesGrid->addWidget(combo, row, 1);
    m_wedgesGrid->addWidget(upBtn, row, 2);
    m_wedgesGrid->addWidget(downBtn, row, 3);

    connect(
      combo,
      qOverload<int>(&QComboBox::currentIndexChanged),
      this,
      [this, i, combo](const int idx) {
        if (idx >= 0)
        {
          onWedgeCategoryChanged(i, combo->itemData(idx).toString());
        }
      });
    connect(upBtn, &QPushButton::clicked, this, [this, i]() { onMoveWedge(i, -1); });
    connect(downBtn, &QPushButton::clicked, this, [this, i]() { onMoveWedge(i, +1); });

    m_wedgeCombos.push_back(combo);
  }
}

void RadialMenuCustomizationModule::rebuildQuickAccessLists()
{
  const QSignalBlocker b1{m_availableQuickAccessList};
  const QSignalBlocker b2{m_activeQuickAccessList};

  const QString prevAvailId =
    m_availableQuickAccessList->currentItem()
      ? m_availableQuickAccessList->currentItem()->data(Qt::UserRole).toString()
      : QString{};
  const QString prevActiveId =
    m_activeQuickAccessList->currentItem()
      ? m_activeQuickAccessList->currentItem()->data(Qt::UserRole).toString()
      : QString{};

  m_availableQuickAccessList->clear();
  m_activeQuickAccessList->clear();

  auto activeSet = std::unordered_set<QString>{};
  for (const auto& id : m_config.quickAccessIds)
  {
    activeSet.insert(id);
    if (const auto meta = findRadialQuickAccessAction(id))
    {
      auto* item = new QListWidgetItem{
        loadSVGIcon(pathFromQString(meta->iconFile)),
        meta->label,
        m_activeQuickAccessList};
      item->setData(Qt::UserRole, meta->id);
      if (meta->id == prevActiveId)
      {
        m_activeQuickAccessList->setCurrentItem(item);
      }
    }
  }

  for (const auto& meta : radialQuickAccessActions())
  {
    if (!activeSet.contains(meta.id))
    {
      auto* item = new QListWidgetItem{
        loadSVGIcon(pathFromQString(meta.iconFile)),
        meta.label,
        m_availableQuickAccessList};
      item->setData(Qt::UserRole, meta.id);
      if (meta.id == prevAvailId)
      {
        m_availableQuickAccessList->setCurrentItem(item);
      }
    }
  }

  updateQuickAccessButtonStates();
}

void RadialMenuCustomizationModule::updateQuickAccessButtonStates()
{
  const bool hasAvailSelection = m_availableQuickAccessList->currentRow() >= 0;
  const int activeRow = m_activeQuickAccessList->currentRow();
  const int activeCount = m_activeQuickAccessList->count();

  m_addQuickAccessButton->setEnabled(hasAvailSelection);
  m_removeQuickAccessButton->setEnabled(activeRow >= 0);
  m_moveQuickAccessUpButton->setEnabled(activeRow > 0);
  m_moveQuickAccessDownButton->setEnabled(activeRow >= 0 && activeRow + 1 < activeCount);
}

void RadialMenuCustomizationModule::persistConfig()
{
  m_config = normalizeRadialMenuConfig(std::move(m_config));
  auto& prefs = PreferenceManager::instance();
  const auto& committedRaw = prefs.get(Preferences::RadialMenuConfig);
  const auto valueToStore =
    (m_config == parseRadialMenuConfig(committedRaw))
      ? committedRaw
      : (m_config == defaultRadialMenuConfig() ? std::string{} : serializeRadialMenuConfig(m_config));
  const bool prevUpdating = m_updatingControls;
  m_updatingControls = true;
  prefs.set(Preferences::RadialMenuConfig, valueToStore);
  m_updatingControls = prevUpdating;
}

void RadialMenuCustomizationModule::onWedgeCountChanged(const int count)
{
  if (m_updatingControls)
  {
    return;
  }
  const size_t newCount = std::clamp(
    static_cast<size_t>(std::max(0, count)), MinRadialWedges, MaxRadialWedges);
  m_config.wedgeCount = newCount;

  if (newCount > m_config.wedgeCategoryIds.size())
  {
    auto used = std::unordered_set<QString>{
      m_config.wedgeCategoryIds.begin(), m_config.wedgeCategoryIds.end()};
    for (size_t i = m_config.wedgeCategoryIds.size();
         i < newCount && i < m_wedgeShadow.size();
         ++i)
    {
      const auto& shadowId = m_wedgeShadow[i];
      if (!shadowId.isEmpty() && used.insert(shadowId).second)
      {
        m_config.wedgeCategoryIds.push_back(shadowId);
      }
      else
      {
        m_config.wedgeCategoryIds.emplace_back();
      }
    }
  }

  persistConfig();
  syncWedgeShadow();
  rebuildWedgeRows();
}

void RadialMenuCustomizationModule::onWedgeCategoryChanged(
  const size_t index, const QString& categoryId)
{
  if (m_updatingControls || index >= m_config.wedgeCategoryIds.size())
  {
    return;
  }
  if (m_config.wedgeCategoryIds[index] == categoryId)
  {
    return;
  }

  auto existingIt = std::ranges::find(m_config.wedgeCategoryIds, categoryId);
  if (existingIt != m_config.wedgeCategoryIds.end())
  {
    const auto otherIdx =
      static_cast<size_t>(std::distance(m_config.wedgeCategoryIds.begin(), existingIt));
    std::swap(m_config.wedgeCategoryIds[index], m_config.wedgeCategoryIds[otherIdx]);
    syncWedgeShadow();
    persistConfig();
    rebuildWedgeRows();
    return;
  }

  m_config.wedgeCategoryIds[index] = categoryId;
  syncWedgeShadow();
  persistConfig();
}

void RadialMenuCustomizationModule::onMoveWedge(const size_t index, const int delta)
{
  if (m_updatingControls || index >= m_config.wedgeCategoryIds.size())
  {
    return;
  }
  const int target = static_cast<int>(index) + delta;
  if (target < 0 || target >= static_cast<int>(m_config.wedgeCategoryIds.size()))
  {
    return;
  }
  std::swap(
    m_config.wedgeCategoryIds[index],
    m_config.wedgeCategoryIds[static_cast<size_t>(target)]);
  syncWedgeShadow();
  persistConfig();
  rebuildWedgeRows();
}

void RadialMenuCustomizationModule::onAddQuickAccess()
{
  if (m_updatingControls)
  {
    return;
  }
  auto* item = m_availableQuickAccessList->currentItem();
  if (!item)
  {
    return;
  }
  const QString id = item->data(Qt::UserRole).toString();
  if (std::ranges::find(m_config.quickAccessIds, id) != m_config.quickAccessIds.end())
  {
    return;
  }
  const bool wasEmpty = m_config.quickAccessIds.empty();
  m_config.quickAccessIds.push_back(id);
  persistConfig();
  if (wasEmpty)
  {
    rebuildWedgeRows();
  }
  rebuildQuickAccessLists();

  for (int i = 0; i < m_activeQuickAccessList->count(); ++i)
  {
    if (m_activeQuickAccessList->item(i)->data(Qt::UserRole).toString() == id)
    {
      m_activeQuickAccessList->setCurrentRow(i);
      break;
    }
  }
  updateQuickAccessButtonStates();
}

void RadialMenuCustomizationModule::onRemoveQuickAccess()
{
  if (m_updatingControls)
  {
    return;
  }
  const int row = m_activeQuickAccessList->currentRow();
  if (row < 0 || row >= static_cast<int>(m_config.quickAccessIds.size()))
  {
    return;
  }
  const QString removedId = m_config.quickAccessIds[static_cast<size_t>(row)];
  m_config.quickAccessIds.erase(
    m_config.quickAccessIds.begin() + static_cast<std::ptrdiff_t>(row));
  persistConfig();
  if (m_config.quickAccessIds.empty())
  {
    rebuildWedgeRows();
  }
  rebuildQuickAccessLists();

  if (m_activeQuickAccessList->count() > 0)
  {
    m_activeQuickAccessList->setCurrentRow(
      std::min(row, m_activeQuickAccessList->count() - 1));
  }
  for (int i = 0; i < m_availableQuickAccessList->count(); ++i)
  {
    if (m_availableQuickAccessList->item(i)->data(Qt::UserRole).toString() == removedId)
    {
      m_availableQuickAccessList->setCurrentRow(i);
      break;
    }
  }
  updateQuickAccessButtonStates();
}

void RadialMenuCustomizationModule::onMoveQuickAccess(const int delta)
{
  if (m_updatingControls)
  {
    return;
  }
  const int row = m_activeQuickAccessList->currentRow();
  const int target = row + delta;
  if (
    row < 0 || target < 0
    || row >= static_cast<int>(m_config.quickAccessIds.size())
    || target >= static_cast<int>(m_config.quickAccessIds.size()))
  {
    return;
  }
  std::swap(
    m_config.quickAccessIds[static_cast<size_t>(row)],
    m_config.quickAccessIds[static_cast<size_t>(target)]);
  persistConfig();
  rebuildQuickAccessLists();
  m_activeQuickAccessList->setCurrentRow(target);
  updateQuickAccessButtonStates();
}

} // namespace tb::ui
