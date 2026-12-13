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

#include "ui/SelectToolPage.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QLabel>

#include "ui/MarqueeSelectTool.h"
#include "ui/ViewConstants.h"

namespace tb::ui
{

SelectToolPage::SelectToolPage(MarqueeSelectTool& tool, QWidget* parent)
  : QWidget{parent}
  , m_tool{tool}
{
  createGui();
  m_notifierConnection +=
    m_tool.encloseModeDidChangeNotifier.connect(this, &SelectToolPage::encloseModeDidChange);
}

void SelectToolPage::createGui()
{
  auto* label = new QLabel{tr("Select")};

  m_encloseCheckBox = new QCheckBox{tr("Enclose")};
  m_encloseCheckBox->setToolTip(
    tr("When enabled, the marquee selects only objects fully inside the box"));
  m_encloseCheckBox->setChecked(m_tool.enclose());
  connect(m_encloseCheckBox, &QCheckBox::toggled, this, [this](const bool enclose) {
    m_tool.setEnclose(enclose);
  });

  auto* hint = new QLabel{tr(
    "Drag: Select \u2022 Shift: Add \u2022 Alt: Subtract \u2022 Ctrl: Click/Paint Select \u2022 Esc: Draw Shape")};

  auto* layout = new QHBoxLayout{};
  layout->setContentsMargins(QMargins{});
  layout->setSpacing(LayoutConstants::MediumHMargin);

  layout->addWidget(label, 0, Qt::AlignVCenter);
  layout->addWidget(m_encloseCheckBox, 0, Qt::AlignVCenter);
  layout->addWidget(hint, 0, Qt::AlignVCenter);
  layout->addStretch(2);

  setLayout(layout);
}

void SelectToolPage::encloseModeDidChange(const bool enclose)
{
  if (m_encloseCheckBox && m_encloseCheckBox->isChecked() != enclose)
  {
    m_encloseCheckBox->setChecked(enclose);
  }
}

} // namespace tb::ui
