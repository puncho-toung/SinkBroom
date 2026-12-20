/*
 Copyright (C) 2026 Kristian Duske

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

#include "ui/ControlPointToolPage.h"
#include "ui/SpinBoxFocusReturnFilter.h"

#include <QBoxLayout>
#include <QLabel>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QValidator>

#include "mdl/CommandProcessor.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Patches.h"
#include "mdl/PatchNode.h" // IWYU pragma: keep
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "ui/MapDocument.h"
#include "ui/PatchCollision.h"

#include "kd/ranges/fold.h"

#include <optional>
#include <ranges>

namespace tb::ui
{

namespace
{

class OddSpinBox : public QSpinBox
{
public:
  using QSpinBox::QSpinBox;

protected:
  QValidator::State validate(QString& input, int& pos) const override
  {
    const auto state = QSpinBox::validate(input, pos);
    return state == QValidator::Acceptable && valueFromText(input) % 2 == 0
             ? QValidator::Intermediate
             : state;
  }

  void fixup(QString& input) const override
  {
    auto value = valueFromText(input);
    value += (value % 2 == 0) ? 1 : 0;
    input = textFromValue(value);
  }
};

bool applySubdivisionChange(
  mdl::Map& map, const mdl::PatchSubdivisionAxis axis, const int value)
{
  if (value > 0)
  {
    return mdl::setPatchSubdivisionAxis(
      map, axis, size_t(value), ui::automaticPatchSubdivisions);
  }
  return mdl::setPatchSubdivisions(map, std::nullopt);
}

} // namespace

ControlPointToolPage::ControlPointToolPage(MapDocument& document, QWidget* parent)
  : QWidget{parent}
  , m_document{document}
  , m_rows{new OddSpinBox{this}}
  , m_cols{new OddSpinBox{this}}
  , m_subdivHorz{new QSpinBox{this}}
  , m_subdivVert{new QSpinBox{this}}
{
  m_rows->setMinimum(3);
  m_rows->setMaximum(31);
  m_rows->setSingleStep(2);
  m_cols->setMinimum(3);
  m_cols->setMaximum(31);
  m_cols->setSingleStep(2);

  m_subdivHorz->setMinimum(0);
  m_subdivHorz->setMaximum(int(mdl::MaxPatchSubdivisions));
  m_subdivHorz->setSpecialValueText(tr("Auto"));
  m_subdivHorz->setToolTip(tr(
    "Horizontal subdivisions (between rows) per patch surface in the game; Auto lets the "
    "engine choose"));

  m_subdivVert->setMinimum(0);
  m_subdivVert->setMaximum(int(mdl::MaxPatchSubdivisions));
  m_subdivVert->setSpecialValueText(tr("Auto"));
  m_subdivVert->setToolTip(tr(
    "Vertical subdivisions (between columns) per patch surface in the game; Auto lets the "
    "engine choose"));

  auto* layout = new QHBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);

  layout->addWidget(new QLabel{tr("Rows:")});
  layout->addWidget(m_rows);
  layout->addWidget(new QLabel{tr("Columns:")});
  layout->addWidget(m_cols);
  layout->addWidget(new QLabel{tr("Subdivisions:")});
  layout->addWidget(m_subdivHorz);
  layout->addWidget(m_subdivVert);
  layout->addStretch();

  setLayout(layout);

  connect(m_rows, &QSpinBox::valueChanged, this, [this](auto) { updateControlPoints(); });
  connect(m_cols, &QSpinBox::valueChanged, this, [this](auto) { updateControlPoints(); });
  connect(
    m_subdivHorz,
    &QSpinBox::valueChanged,
    this,
    [this](const int value) { updateHorizontalSubdivisions(value); });
  connect(
    m_subdivVert,
    &QSpinBox::valueChanged,
    this,
    [this](const int value) { updateVerticalSubdivisions(value); });

  connectObservers();
  installSpinBoxFocusReturnFilters(*this);
  updateControls();
}

void ControlPointToolPage::showEvent(QShowEvent* event)
{
  QWidget::showEvent(event);
  if (m_dirty)
  {
    m_dirty = false;
    updateControls();
  }
}

void ControlPointToolPage::connectObservers()
{
  m_notifierConnection +=
    m_document.documentDidChangeNotifier.connect([this]() { updateControls(); });
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    [this](const auto&) { updateControls(); });
}

void ControlPointToolPage::updateControls()
{
  if (const auto* topLevel = window(); topLevel && topLevel->isVisible() && !isVisible())
  {
    m_dirty = true;
    return;
  }
  m_dirty = false;

  const QSignalBlocker blockRows{m_rows};
  const QSignalBlocker blockCols{m_cols};
  const QSignalBlocker blockSubdivHorz{m_subdivHorz};
  const QSignalBlocker blockSubdivVert{m_subdivVert};

  const auto& map = m_document.map();
  const auto& patches = map.selection().allPatches();
  if (!patches.empty())
  {
    const auto returnIfEqual = [](const auto& lhs, const auto& rhs) {
      return lhs && *lhs == rhs ? lhs : std::nullopt;
    };

    const auto rowCounts =
      patches | std::views::transform([](const auto* patchNode) {
        return patchNode->patch().pointRowCount();
      });

    const auto colCounts =
      patches | std::views::transform([](const auto* patchNode) {
        return patchNode->patch().pointColumnCount();
      });

    const auto horzSubdivs =
      patches | std::views::transform([](const auto* patchNode) {
        const auto& subdivs = patchNode->patch().explicitSubdivisions();
        return subdivs ? subdivs->horizontal : size_t{0};
      });

    const auto vertSubdivs =
      patches | std::views::transform([](const auto* patchNode) {
        const auto& subdivs = patchNode->patch().explicitSubdivisions();
        return subdivs ? subdivs->vertical : size_t{0};
      });

    const auto rows = kdl::ranges::fold_left(
      rowCounts | std::views::drop(1),
      std::optional<size_t>{rowCounts.front()},
      returnIfEqual);

    const auto cols = kdl::ranges::fold_left(
      colCounts | std::views::drop(1),
      std::optional<size_t>{colCounts.front()},
      returnIfEqual);

    const auto horz = kdl::ranges::fold_left(
      horzSubdivs | std::views::drop(1),
      std::optional<size_t>{horzSubdivs.front()},
      returnIfEqual);

    const auto vert = kdl::ranges::fold_left(
      vertSubdivs | std::views::drop(1),
      std::optional<size_t>{vertSubdivs.front()},
      returnIfEqual);

    m_rows->setEnabled(rows != std::nullopt);
    m_cols->setEnabled(cols != std::nullopt);
    // only a map format that keeps a patch's subdivisions (other formats would lose them
    // at the next save)
    const auto subdivisionsKept =
      mdl::hasPatchSubdivisionSupport(map.worldNode().mapFormat());
    m_subdivHorz->setEnabled(subdivisionsKept && horz != std::nullopt);
    m_subdivVert->setEnabled(subdivisionsKept && vert != std::nullopt);

    m_rows->setValue(int(rows.value_or(3)));
    m_cols->setValue(int(cols.value_or(3)));
    m_subdivHorz->setValue(int(horz.value_or(0)));
    m_subdivVert->setValue(int(vert.value_or(0)));
  }
  else
  {
    m_rows->setEnabled(false);
    m_cols->setEnabled(false);
    m_subdivHorz->setEnabled(false);
    m_subdivVert->setEnabled(false);
  }
}

void ControlPointToolPage::updateControlPoints()
{
  mdl::resamplePatches(
    m_document.map(), size_t(m_rows->value()), size_t(m_cols->value()));
}

void ControlPointToolPage::updateHorizontalSubdivisions(const int value)
{
  if (!applySubdivisionChange(
        m_document.map(), mdl::PatchSubdivisionAxis::Horizontal, value))
  {
    // nothing was changed (the edit was refused, or changed nothing): show what the
    // patches have, not what was typed
    updateControls();
  }
}

void ControlPointToolPage::updateVerticalSubdivisions(const int value)
{
  if (!applySubdivisionChange(
        m_document.map(), mdl::PatchSubdivisionAxis::Vertical, value))
  {
    updateControls();
  }
}

} // namespace tb::ui
