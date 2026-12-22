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

#include "ui/FaceAttribsEditor.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QShowEvent>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtGlobal>

#include "gl/Material.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Grid.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Brushes.h"
#include "mdl/Map_Patches.h"
#include "mdl/PatchNode.h"
#include "mdl/PatchUv.h"
#include "mdl/Transaction.h"
#include "mdl/UpdateBrushFaceAttributes.h"
#include "mdl/UvAlignment.h"
#include "mdl/UvWrap.h"
#include "mdl/WorldNode.h"
#include "ui/BitmapButton.h"
#include "ui/BorderLine.h"
#include "ui/FlagsPopupEditor.h"
#include "ui/MapDocument.h"
#include "ui/QStyleUtils.h"
#include "ui/SignalDelayer.h"
#include "ui/SpinControl.h"
#include "ui/UvEditor.h"
#include "ui/UvViewHelper.h"
#include "ui/ViewConstants.h"
#include "ui/ViewUtils.h"

#include "vm/vec_io.h" // IWYU pragma: keep

#include <ctre.hpp>

#include <chrono>
#include <string>

namespace tb::ui
{
namespace
{

class ColorValidator : public QValidator
{
public:
  State validate(QString& input, int&) const override
  {
    static constexpr auto matcher = ctre::match<R"(^\s*(?:\d+\s*){0,3}$)">;

    const auto str = input.toStdString();
    return str.empty() || RgbB::parse(str).is_success() ? State::Acceptable
           : matcher(str)                               ? State::Intermediate
                                                        : State::Invalid;
  };
};

std::tuple<QList<int>, QStringList, QStringList> getFlags(
  const std::vector<mdl::FlagConfig>& flags)
{
  auto values = QList<int>{};
  auto names = QStringList{};
  auto descriptions = QStringList{};

  for (const auto& flag : flags)
  {
    values.push_back(flag.value);
    names.push_back(QString::fromStdString(flag.name));
    descriptions.push_back(QString::fromStdString(flag.description));
  }

  return {std::move(values), std::move(names), std::move(descriptions)};
}

template <typename FaceFn, typename PatchFn>
void applySurfaceUvAction(
  mdl::Map& map,
  const std::string& transactionName,
  FaceFn&& faceFn,
  PatchFn&& patchFn)
{
  const bool hasFaces = !map.selection().allBrushFaces().empty();
  const bool hasPatches = !map.selection().allPatches().empty();
  if (hasFaces && hasPatches)
  {
    auto transaction = mdl::Transaction{map, transactionName};
    faceFn();
    patchFn();
    transaction.commit();
  }
  else if (hasFaces)
  {
    faceFn();
  }
  else if (hasPatches)
  {
    patchFn();
  }
}

template <typename FaceFn, typename PatchFn>
bool applySurfaceUvAttribute(mdl::Map& map, FaceFn&& faceFn, PatchFn&& patchFn)
{
  const bool hasFaces = !map.selection().allBrushFaces().empty();
  const bool hasPatches = !map.selection().allPatches().empty();
  if (!hasFaces && !hasPatches)
  {
    return true;
  }

  if (hasFaces && hasPatches)
  {
    auto transaction = mdl::Transaction{map, "Change Face Attributes"};
    const bool ok = faceFn() && patchFn();
    if (ok)
    {
      transaction.commit();
    }
    else
    {
      transaction.cancel();
    }
    return ok;
  }
  if (hasFaces)
  {
    return faceFn();
  }
  return patchFn();
}

} // namespace

FaceAttribsEditor::FaceAttribsEditor(
  AppController& appController, MapDocument& document, QWidget* parent)
  : QWidget{parent}
  , m_document{document}
  , m_updateControlsSignalDelayer{new SignalDelayer{this}}
  , m_dragUpdateControlsSignalDelayer{
      new SignalDelayer{std::chrono::milliseconds{33}, this}}
{
  createGui(appController);
  bindEvents();
  connectObservers();
  updateIncrements();
}

void FaceAttribsEditor::showEvent(QShowEvent* event)
{
  QWidget::showEvent(event);
  if (m_controlsDirty)
  {
    m_controlsDirty = false;
    updateControls();
  }
}

bool FaceAttribsEditor::cancelMouseDrag()
{
  return m_uvEditor->cancelMouseDrag();
}

void FaceAttribsEditor::alignClicked()
{
  const auto policy = qApp->keyboardModifiers().testFlag(Qt::ShiftModifier)
                        ? mdl::UvPolicy::prev
                        : mdl::UvPolicy::next;

  auto& map = m_document.map();
  applySurfaceUvAction(
    map,
    "Align Texture",
    [&]() { alignUv(map, policy); },
    [&]() { mdl::alignPatchUv(map, policy); });
}

void FaceAttribsEditor::justifyClicked(const mdl::UvJustifyDirection uvJustifyDirection)
{
  const auto uvPolicy = qApp->keyboardModifiers().testFlag(Qt::ShiftModifier)
                          ? mdl::UvPolicy::prev
                          : mdl::UvPolicy::next;

  auto& map = m_document.map();
  applySurfaceUvAction(
    map,
    "Justify Texture",
    [&]() { justifyUv(map, uvJustifyDirection, uvPolicy); },
    [&]() { mdl::justifyPatchUv(map, uvJustifyDirection, uvPolicy); });
}

void FaceAttribsEditor::fitClicked(const mdl::UvFitDirection uvFitDirection)
{
  const auto uvPolicy = qApp->keyboardModifiers().testFlag(Qt::ShiftModifier)
                          ? mdl::UvPolicy::prev
                          : mdl::UvPolicy::next;

  const auto uvFitMode = qApp->keyboardModifiers().testFlag(Qt::ControlModifier)
                           ? mdl::UvFitMode::trimSheet
                           : mdl::UvFitMode::fitToFace;

  auto& map = m_document.map();
  applySurfaceUvAction(
    map,
    "Fit Texture",
    [&]() { fitUv(map, uvFitDirection, uvPolicy, uvFitMode); },
    [&]() { mdl::fitPatchUv(map, uvFitDirection, uvPolicy, uvFitMode); });
}

void FaceAttribsEditor::autoFitClicked()
{
  auto& map = m_document.map();
  applySurfaceUvAction(
    map,
    "Auto Fit Texture",
    [&]() { autoFitUv(map); },
    [&]() { mdl::autoFitPatchUv(map); });
}

void FaceAttribsEditor::wrapUvClicked(const mdl::UvWrapMode mode)
{
  const auto seamlessFit = !qApp->keyboardModifiers().testFlag(Qt::ShiftModifier);
  auto& map = m_document.map();
  const bool wrapFaces =
    !map.selection().allBrushFaces().empty()
    && mdl::isParallelUvCoordSystem(map.worldNode().mapFormat());
  const bool wrapPatches = !map.selection().allPatches().empty();

  if (wrapFaces && wrapPatches)
  {
    auto transaction = mdl::Transaction{map, "Wrap UV"};
    mdl::wrapUv(map, mode, seamlessFit);
    mdl::wrapPatchUv(map, mode, seamlessFit);
    transaction.commit();
  }
  else if (wrapFaces)
  {
    mdl::wrapUv(map, mode, seamlessFit);
  }
  else if (wrapPatches)
  {
    mdl::wrapPatchUv(map, mode, seamlessFit);
  }
}

void FaceAttribsEditor::xOffsetChanged(const double value)
{
  auto& map = m_document.map();
  const auto ok = applySurfaceUvAttribute(
    map,
    [&]() {
      return setBrushFaceAttributes(map, {.xOffset = mdl::SetValue{float(value)}});
    },
    [&]() { return mdl::setPatchUvOffset(map, float(value), std::nullopt); });
  if (!ok)
  {
    updateControls();
  }
}

void FaceAttribsEditor::yOffsetChanged(const double value)
{
  auto& map = m_document.map();
  const auto ok = applySurfaceUvAttribute(
    map,
    [&]() {
      return setBrushFaceAttributes(map, {.yOffset = mdl::SetValue{float(value)}});
    },
    [&]() { return mdl::setPatchUvOffset(map, std::nullopt, float(value)); });
  if (!ok)
  {
    updateControls();
  }
}

void FaceAttribsEditor::rotationChanged(const double value)
{
  auto& map = m_document.map();
  const auto ok = applySurfaceUvAttribute(
    map,
    [&]() {
      return setBrushFaceAttributes(map, {.rotation = mdl::SetValue{float(value)}});
    },
    [&]() { return mdl::setPatchUvRotation(map, float(value)); });
  if (!ok)
  {
    updateControls();
  }
}

void FaceAttribsEditor::xScaleChanged(const double value)
{
  auto& map = m_document.map();
  const auto ok = applySurfaceUvAttribute(
    map,
    [&]() {
      return setBrushFaceAttributes(map, {.xScale = mdl::SetValue{float(value)}});
    },
    [&]() { return mdl::setPatchUvScale(map, float(value), std::nullopt); });
  if (!ok)
  {
    updateControls();
  }
}

void FaceAttribsEditor::yScaleChanged(const double value)
{
  auto& map = m_document.map();
  const auto ok = applySurfaceUvAttribute(
    map,
    [&]() {
      return setBrushFaceAttributes(map, {.yScale = mdl::SetValue{float(value)}});
    },
    [&]() { return mdl::setPatchUvScale(map, std::nullopt, float(value)); });
  if (!ok)
  {
    updateControls();
  }
}

void FaceAttribsEditor::surfaceFlagChanged(
  const size_t /* index */, const int value, const int setFlag, const int /* mixedFlag */)
{
  auto& map = m_document.map();
  if (map.selection().allBrushFaces().empty())
  {
    return;
  }

  if (!setBrushFaceAttributes(
        map,
        {.surfaceFlags = setFlag & value ? mdl::FlagOp{mdl::SetFlagBits{value}}
                                         : mdl::FlagOp{mdl::ClearFlagBits{value}}}))
  {
    updateControls();
  }
}

void FaceAttribsEditor::contentFlagChanged(
  const size_t /* index */, const int value, const int setFlag, const int /* mixedFlag */)
{
  auto& map = m_document.map();
  if (map.selection().allBrushFaces().empty())
  {
    return;
  }

  if (!setBrushFaceAttributes(
        map,
        {.surfaceContents = setFlag & value ? mdl::FlagOp{mdl::SetFlagBits{value}}
                                            : mdl::FlagOp{mdl::ClearFlagBits{value}}}))
  {
    updateControls();
  }
}

void FaceAttribsEditor::surfaceValueChanged(const double value)
{
  auto& map = m_document.map();
  if (map.selection().allBrushFaces().empty())
  {
    return;
  }

  if (!setBrushFaceAttributes(map, {.surfaceValue = mdl::SetValue{float(value)}}))
  {
    updateControls();
  }
}

void FaceAttribsEditor::colorValueChanged()
{
  auto& map = m_document.map();
  if (map.selection().allBrushFaces().empty())
  {
    return;
  }

  const auto str = m_colorEditor->text().toStdString();
  const auto color = RgbB::parse(str)
                     | kdl::transform([&](const auto& c) { return std::optional{c}; })
                     | kdl::value_or(std::nullopt);

  setBrushFaceAttributes(map, {.color = std::optional<std::optional<Color>>{color}});
}

void FaceAttribsEditor::surfaceFlagsUnset()
{
  auto& map = m_document.map();
  if (map.selection().allBrushFaces().empty())
  {
    return;
  }

  if (!setBrushFaceAttributes(map, {.surfaceFlags = mdl::SetFlags{std::nullopt}}))
  {
    updateControls();
  }
}

void FaceAttribsEditor::contentFlagsUnset()
{
  auto& map = m_document.map();
  if (map.selection().allBrushFaces().empty())
  {
    return;
  }

  if (!setBrushFaceAttributes(map, {.surfaceContents = mdl::SetFlags{std::nullopt}}))
  {
    updateControls();
  }
}

void FaceAttribsEditor::surfaceValueUnset()
{
  auto& map = m_document.map();
  if (map.selection().allBrushFaces().empty())
  {
    return;
  }

  if (!setBrushFaceAttributes(map, {.surfaceValue = mdl::SetValue{std::nullopt}}))
  {
    updateControls();
  }
}

void FaceAttribsEditor::colorValueUnset()
{
  auto& map = m_document.map();
  if (map.selection().allBrushFaces().empty())
  {
    return;
  }

  const auto color = std::optional<Color>{std::nullopt};
  setBrushFaceAttributes(map, {.color = std::optional<std::optional<Color>>{color}});
}

void FaceAttribsEditor::updateIncrements()
{
  auto& map = m_document.map();
  const auto& grid = map.grid();

  m_xOffsetEditor->setIncrements(grid.actualSize(), 2.0 * grid.actualSize(), 1.0);
  m_yOffsetEditor->setIncrements(grid.actualSize(), 2.0 * grid.actualSize(), 1.0);
  m_rotationEditor->setIncrements(vm::to_degrees(grid.angle()), 90.0, 1.0);
}

static QWidget* createUnsetButtonLayout(QWidget* expandWidget, QWidget* button)
{
  auto* wrapper = new QWidget();
  auto* rowLayout = new QHBoxLayout();
  rowLayout->setContentsMargins(0, 0, 0, 0);
  rowLayout->setSpacing(LayoutConstants::NarrowHMargin);
  rowLayout->addWidget(expandWidget, 1);
  rowLayout->addWidget(button);
  wrapper->setLayout(rowLayout);
  return wrapper;
}

void FaceAttribsEditor::createGui(AppController& appController)
{
  m_uvEditor = new UvEditor{appController, m_document};

  auto* buttonsWidget = createButtonsWidget();
  auto* faceAttribsWidget = createAttribsWidget();

  auto* innerLayout = new QHBoxLayout{};
  innerLayout->setContentsMargins(0, 0, 0, 0);
  innerLayout->setSpacing(LayoutConstants::NarrowHMargin);
  innerLayout->addWidget(buttonsWidget, 0);
  innerLayout->addWidget(new BorderLine{BorderLine::Direction::Vertical});
  innerLayout->addWidget(faceAttribsWidget, 1);

  auto* outerLayout = new QVBoxLayout{};
  outerLayout->setContentsMargins(0, 0, 0, 0);
  outerLayout->setSpacing(0);
  outerLayout->addWidget(m_uvEditor, 1);
  outerLayout->addWidget(new BorderLine{});
  outerLayout->addLayout(innerLayout);
  outerLayout->addWidget(createPatchInfoWidget(), 0);

  setLayout(outerLayout);
}

QWidget* FaceAttribsEditor::createPatchInfoWidget()
{
  m_patchInfoWidget = new QWidget{};
  m_patchInfoWidget->setObjectName("FaceAttribsEditor_PatchInfo");

  auto* patchHeader = new QLabel{tr("Patch")};
  setEmphasizedStyle(patchHeader);

  m_patchGridLabel = new QLabel{};
  m_patchGridLabel->setObjectName("FaceAttribsEditor_PatchGridLabel");
  setInfoStyle(m_patchGridLabel);

  m_patchSubdivLabel = new QLabel{};
  m_patchSubdivLabel->setObjectName("FaceAttribsEditor_PatchSubdivLabel");
  setInfoStyle(m_patchSubdivLabel);

  auto* infoRow = new QHBoxLayout{};
  infoRow->setContentsMargins(0, 0, 0, 0);
  infoRow->setSpacing(LayoutConstants::MediumHMargin);
  infoRow->addWidget(patchHeader);
  infoRow->addWidget(m_patchGridLabel, 1);
  infoRow->addWidget(m_patchSubdivLabel, 1);

  const auto makePatchBtn = [&](const QString& text, const QString& tooltip) {
    auto* btn = new QPushButton{text};
    btn->setToolTip(tooltip);
    btn->setFocusPolicy(Qt::NoFocus);
    btn->setMinimumWidth(0);
    setSmallStyle(btn);
    return btn;
  };

  m_patchInvertButton = makePatchBtn(
    tr("Invert Facing"),
    tr("Flip the surface normal of the selected Bezier patch(es)"));
  m_patchNaturalButton = makePatchBtn(
    tr("Natural UV"),
    tr("Reset patch UVs to natural arc-length mapping"));
  m_patchWorldButton = makePatchBtn(
    tr("World UV"),
    tr("Project patch UVs from world coordinates"));

  auto* btnRow = new QHBoxLayout{};
  btnRow->setContentsMargins(0, 0, 0, 0);
  btnRow->setSpacing(LayoutConstants::NarrowHMargin);
  btnRow->addWidget(m_patchInvertButton);
  btnRow->addWidget(m_patchNaturalButton);
  btnRow->addWidget(m_patchWorldButton);
  btnRow->addStretch(1);

  auto* inner = new QVBoxLayout{};
  inner->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  inner->setSpacing(LayoutConstants::NarrowVMargin);
  inner->addLayout(infoRow);
  inner->addLayout(btnRow);

  auto* outer = new QVBoxLayout{};
  outer->setContentsMargins(0, 0, 0, 0);
  outer->setSpacing(0);
  outer->addWidget(new BorderLine{});
  outer->addLayout(inner);
  m_patchInfoWidget->setLayout(outer);
  m_patchInfoWidget->setVisible(false);

  connect(m_patchInvertButton, &QPushButton::clicked, this, [this]() {
    mdl::invertPatches(m_document.map());
  });
  connect(m_patchNaturalButton, &QPushButton::clicked, this, [this]() {
    mdl::resetPatchUv(m_document.map());
  });
  connect(m_patchWorldButton, &QPushButton::clicked, this, [this]() {
    mdl::resetPatchUvToWorld(m_document.map());
  });

  return m_patchInfoWidget;
}

QWidget* FaceAttribsEditor::createButtonsWidget()
{
  m_alignButton = createBitmapButton(
    "AlignTexture.svg",
    tr(R"(Align texture to face edges.
Click again to cycle through edges.
Hold %1 to cycle backwards.)")
      .arg(nativeModifierLabel(Qt::SHIFT)),
    this);
  m_justifyUpButton = createBitmapButton(
    "JustifyTextureUp.svg",
    tr(R"(Justify texture to top edge.
Click again to cycle through options.
Hold %1 to cycle backwards.)")
      .arg(nativeModifierLabel(Qt::SHIFT)),
    this);
  m_justifyDownButton = createBitmapButton(
    "JustifyTextureDown.svg",
    tr(R"(Justify texture to bottom edge.
Click again to cycle through options.
Hold %1 to cycle backwards.)")
      .arg(nativeModifierLabel(Qt::SHIFT)),
    this);
  m_justifyLeftButton = createBitmapButton(
    "JustifyTextureLeft.svg",
    tr(R"(Justify texture to left edge.
Click again to cycle through options.
Hold %1 to cycle backwards.)")
      .arg(nativeModifierLabel(Qt::SHIFT)),
    this);
  m_justifyRightButton = createBitmapButton(
    "JustifyTextureRight.svg",
    tr(
      R"(Justify texture to right edge.
Click again to cycle through options.
Hold %1 to cycle backwards.)")
      .arg(nativeModifierLabel(Qt::SHIFT)),
    this);
  m_fitHButton = createBitmapButton(
    "FitTextureHorizontally.svg",
    tr(
      R"(Fit texture horizontally.
Click again to cycle through options.
Hold %1 to cycle backwards.
Hold %2 to keep trim sheet subdivisions.)")
      .arg(nativeModifierLabel(Qt::SHIFT))
      .arg(nativeModifierLabel(Qt::CTRL)),
    this);
  m_fitVButton = createBitmapButton(
    "FitTextureVertically.svg",
    tr(R"(Fit texture vertically.
Click again to cycle through options.
Hold %1 to cycle backwards.
Hold %2 to keep trim sheet subdivisions.)")
      .arg(nativeModifierLabel(Qt::SHIFT))
      .arg(nativeModifierLabel(Qt::CTRL)),
    this);
  m_autoFitButton =
    createBitmapButton("AutoFitTexture.svg", tr("Fit texture to face."), this);

  auto* innerLayout = new QGridLayout{};
  innerLayout->addWidget(m_justifyUpButton, 0, 1);
  innerLayout->addWidget(m_justifyLeftButton, 1, 0);
  innerLayout->addWidget(m_autoFitButton, 1, 1);
  innerLayout->addWidget(m_justifyRightButton, 1, 2);
  innerLayout->addWidget(m_justifyDownButton, 2, 1);

  innerLayout->addWidget(m_alignButton, 3, 0);
  innerLayout->addWidget(m_fitHButton, 3, 1);
  innerLayout->addWidget(m_fitVButton, 3, 2);

  innerLayout->setContentsMargins(QMargins{0, 0, 0, 0});
  innerLayout->setSpacing(LayoutConstants::NarrowHMargin);

  auto* outerLayout = new QVBoxLayout{};
  outerLayout->setContentsMargins(QMargins{0, 0, 0, 0});
  outerLayout->addLayout(innerLayout);
  outerLayout->addStretch(0);

  auto* container = new QWidget{};
  container->setLayout(outerLayout);
  container->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
  return container;
}

QWidget* FaceAttribsEditor::createAttribsWidget()
{
  auto* materialNameLabel = new QLabel{"Material"};
  setEmphasizedStyle(materialNameLabel);
  m_materialName = new QLabel{"none"};
  m_materialName->setMinimumWidth(40);
  m_materialName->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  m_materialName->setTextInteractionFlags(Qt::TextSelectableByMouse);

  auto* textureSizeLabel = new QLabel{"Size"};
  setEmphasizedStyle(textureSizeLabel);
  m_textureSize = new QLabel{""};

  const auto max = std::numeric_limits<double>::max();
  const auto min = -max;

  auto* xOffsetLabel = new QLabel{"X Offset"};
  setEmphasizedStyle(xOffsetLabel);
  m_xOffsetEditor = new SpinControl{};
  m_xOffsetEditor->setMinimumWidth(52);
  m_xOffsetEditor->setRange(min, max);
  m_xOffsetEditor->setDigits(0, 6);
  m_xOffsetEditor->setToolTip(
    tr("Horizontal UV offset in texels (for patches, measured at the first control point)"));

  auto* yOffsetLabel = new QLabel{"Y Offset"};
  setEmphasizedStyle(yOffsetLabel);
  m_yOffsetEditor = new SpinControl{};
  m_yOffsetEditor->setMinimumWidth(52);
  m_yOffsetEditor->setRange(min, max);
  m_yOffsetEditor->setDigits(0, 6);
  m_yOffsetEditor->setToolTip(
    tr("Vertical UV offset in texels (for patches, measured at the first control point)"));

  auto* xScaleLabel = new QLabel{"X Scale"};
  setEmphasizedStyle(xScaleLabel);
  m_xScaleEditor = new SpinControl{};
  m_xScaleEditor->setMinimumWidth(52);
  m_xScaleEditor->setRange(min, max);
  m_xScaleEditor->setIncrements(0.1, 0.25, 0.01);
  m_xScaleEditor->setDigits(0, 6);

  auto* yScaleLabel = new QLabel{"Y Scale"};
  setEmphasizedStyle(yScaleLabel);
  m_yScaleEditor = new SpinControl{};
  m_yScaleEditor->setMinimumWidth(52);
  m_yScaleEditor->setRange(min, max);
  m_yScaleEditor->setIncrements(0.1, 0.25, 0.01);
  m_yScaleEditor->setDigits(0, 6);

  auto* rotationLabel = new QLabel{"Angle"};
  setEmphasizedStyle(rotationLabel);
  m_rotationEditor = new SpinControl{};
  m_rotationEditor->setMinimumWidth(52);
  m_rotationEditor->setRange(min, max);
  m_rotationEditor->setDigits(0, 6);

  m_surfaceValueLabel = new QLabel{"Value"};
  setEmphasizedStyle(m_surfaceValueLabel);
  m_surfaceValueEditor = new SpinControl{};
  m_surfaceValueEditor->setMinimumWidth(52);
  m_surfaceValueEditor->setRange(min, max);
  m_surfaceValueEditor->setIncrements(1.0, 10.0, 100.0);
  m_surfaceValueEditor->setDigits(0, 6);
  m_surfaceValueUnsetButton =
    createBitmapButton("ResetUV.svg", tr("Unset surface value"));
  m_surfaceValueEditorLayout =
    createUnsetButtonLayout(m_surfaceValueEditor, m_surfaceValueUnsetButton);

  m_surfaceFlagsLabel = new QLabel{"Surface"};
  setEmphasizedStyle(m_surfaceFlagsLabel);
  m_surfaceFlagsEditor = new FlagsPopupEditor{2};
  m_surfaceFlagsUnsetButton =
    createBitmapButton("ResetUV.svg", tr("Unset surface flags"));
  m_surfaceFlagsEditorLayout =
    createUnsetButtonLayout(m_surfaceFlagsEditor, m_surfaceFlagsUnsetButton);

  m_contentFlagsLabel = new QLabel{"Content"};
  setEmphasizedStyle(m_contentFlagsLabel);
  m_contentFlagsEditor = new FlagsPopupEditor{2};
  m_contentFlagsUnsetButton =
    createBitmapButton("ResetUV.svg", tr("Unset content flags"));
  m_contentFlagsEditorLayout =
    createUnsetButtonLayout(m_contentFlagsEditor, m_contentFlagsUnsetButton);

  m_colorLabel = new QLabel{"Color"};
  setEmphasizedStyle(m_colorLabel);
  m_colorEditor = new QLineEdit{};
  m_colorEditor->setProperty("error", false);
  m_colorUnsetButton = createBitmapButton("ResetUV.svg", tr("Unset color"));
  m_colorEditorLayout = createUnsetButtonLayout(m_colorEditor, m_colorUnsetButton);

  m_colorEditor->setValidator(new ColorValidator{});

  const auto makeWrapButton = [&](const QString& text, const QString& tooltip) {
    auto* button = new QPushButton{text};
    button->setToolTip(tooltip);
    button->setFocusPolicy(Qt::NoFocus);
    button->setMinimumWidth(0);
    setSmallStyle(button);
    return button;
  };

  const auto shiftLabel = nativeModifierLabel(Qt::SHIFT);
  m_wrapCylindricalButton = makeWrapButton(
    tr("Cyl/Cone"),
    tr("Wrap UVs cylindrically / conically around selected faces.\nHold %1 to keep "
       "current scale without seamless repeat fitting.")
      .arg(shiftLabel));
  m_wrapSphericalButton = makeWrapButton(
    tr("Sphere"),
    tr("Wrap UVs spherically around selected faces.\nHold %1 to keep current scale "
       "without seamless repeat fitting.")
      .arg(shiftLabel));
  m_wrapPlanarButton = makeWrapButton(
    tr("Planar"),
    tr("Wrap UVs planarly onto selected faces.\nHold %1 to keep current scale without "
       "seamless repeat fitting.")
      .arg(shiftLabel));
  m_wrapBoxButton = makeWrapButton(
    tr("Box"),
    tr("Wrap UVs with horizon-locked box projection onto selected faces.\nHold %1 to "
       "keep current scale without seamless repeat fitting.")
      .arg(shiftLabel));

  auto* wrapLabel = new QLabel{"Wrap"};
  setEmphasizedStyle(wrapLabel);
  auto* wrapLayout = new QHBoxLayout{};
  wrapLayout->setContentsMargins(0, 0, 0, 0);
  wrapLayout->setSpacing(LayoutConstants::NarrowHMargin);
  wrapLayout->addWidget(m_wrapCylindricalButton);
  wrapLayout->addWidget(m_wrapSphericalButton);
  wrapLayout->addWidget(m_wrapPlanarButton);
  wrapLayout->addWidget(m_wrapBoxButton);
  auto* wrapWidget = new QWidget{};
  wrapWidget->setLayout(wrapLayout);

  const Qt::Alignment LabelFlags = Qt::AlignVCenter | Qt::AlignRight;
  const Qt::Alignment ValueFlags = Qt::AlignVCenter;

  auto* faceAttribsLayout = new QGridLayout{};
  faceAttribsLayout->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::MediumVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::MediumVMargin);
  faceAttribsLayout->setHorizontalSpacing(LayoutConstants::MediumHMargin);
  faceAttribsLayout->setVerticalSpacing(LayoutConstants::MediumVMargin);

  int r = 0;
  int c = 0;

  faceAttribsLayout->addWidget(materialNameLabel, r, c++, LabelFlags);
  faceAttribsLayout->addWidget(m_materialName, r, c++, ValueFlags);
  faceAttribsLayout->addWidget(textureSizeLabel, r, c++, LabelFlags);
  faceAttribsLayout->addWidget(m_textureSize, r, c++, ValueFlags);
  ++r;
  c = 0;

  faceAttribsLayout->addWidget(xOffsetLabel, r, c++, LabelFlags);
  faceAttribsLayout->addWidget(m_xOffsetEditor, r, c++);
  faceAttribsLayout->addWidget(yOffsetLabel, r, c++, LabelFlags);
  faceAttribsLayout->addWidget(m_yOffsetEditor, r, c++);
  ++r;
  c = 0;

  faceAttribsLayout->addWidget(xScaleLabel, r, c++, LabelFlags);
  faceAttribsLayout->addWidget(m_xScaleEditor, r, c++);
  faceAttribsLayout->addWidget(yScaleLabel, r, c++, LabelFlags);
  faceAttribsLayout->addWidget(m_yScaleEditor, r, c++);
  ++r;
  c = 0;

  faceAttribsLayout->addWidget(rotationLabel, r, c++, LabelFlags);
  faceAttribsLayout->addWidget(m_rotationEditor, r, c++);
  faceAttribsLayout->addWidget(m_surfaceValueLabel, r, c++, LabelFlags);
  faceAttribsLayout->addWidget(m_surfaceValueEditorLayout, r, c++);
  ++r;
  c = 0;

  faceAttribsLayout->addWidget(m_surfaceFlagsLabel, r, c++, LabelFlags);
  faceAttribsLayout->addWidget(m_surfaceFlagsEditorLayout, r, c++, 1, 3);
  ++r;
  c = 0;

  faceAttribsLayout->addWidget(m_contentFlagsLabel, r, c++, LabelFlags);
  faceAttribsLayout->addWidget(m_contentFlagsEditorLayout, r, c++, 1, 3);
  ++r;
  c = 0;

  faceAttribsLayout->addWidget(m_colorLabel, r, c++, LabelFlags);
  faceAttribsLayout->addWidget(m_colorEditorLayout, r, c++, 1, 3);
  ++r;
  c = 0;

  faceAttribsLayout->addWidget(wrapLabel, r, c++, LabelFlags);
  faceAttribsLayout->addWidget(wrapWidget, r, c++, 1, 3);
  ++r;
  c = 0;

  faceAttribsLayout->setColumnStretch(1, 1);
  faceAttribsLayout->setColumnStretch(3, 1);

  auto* container = new QWidget{};
  container->setLayout(faceAttribsLayout);
  return container;
}

void FaceAttribsEditor::bindEvents()
{
  connect(
    m_alignButton, &QAbstractButton::clicked, this, &FaceAttribsEditor::alignClicked);
  connect(m_justifyUpButton, &QAbstractButton::clicked, [&]() {
    justifyClicked(mdl::UvJustifyDirection::Up);
  });
  connect(m_justifyDownButton, &QAbstractButton::clicked, [&]() {
    justifyClicked(mdl::UvJustifyDirection::Down);
  });
  connect(m_justifyLeftButton, &QAbstractButton::clicked, [&]() {
    justifyClicked(mdl::UvJustifyDirection::Left);
  });
  connect(m_justifyRightButton, &QAbstractButton::clicked, [&]() {
    justifyClicked(mdl::UvJustifyDirection::Right);
  });
  connect(m_fitHButton, &QAbstractButton::clicked, [&]() {
    fitClicked(mdl::UvFitDirection::Horizontal);
  });
  connect(m_fitVButton, &QAbstractButton::clicked, [&]() {
    fitClicked(mdl::UvFitDirection::Vertical);
  });
  connect(m_autoFitButton, &QAbstractButton::clicked, [&]() { autoFitClicked(); });
  connect(m_wrapCylindricalButton, &QAbstractButton::clicked, this, [this]() {
    wrapUvClicked(mdl::UvWrapMode::Cylindrical);
  });
  connect(m_wrapSphericalButton, &QAbstractButton::clicked, this, [this]() {
    wrapUvClicked(mdl::UvWrapMode::Spherical);
  });
  connect(m_wrapPlanarButton, &QAbstractButton::clicked, this, [this]() {
    wrapUvClicked(mdl::UvWrapMode::Planar);
  });
  connect(m_wrapBoxButton, &QAbstractButton::clicked, this, [this]() {
    wrapUvClicked(mdl::UvWrapMode::Box);
  });

  connect(
    m_xOffsetEditor,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    &FaceAttribsEditor::xOffsetChanged);
  connect(
    m_yOffsetEditor,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    &FaceAttribsEditor::yOffsetChanged);
  connect(
    m_xScaleEditor,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    &FaceAttribsEditor::xScaleChanged);
  connect(
    m_yScaleEditor,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    &FaceAttribsEditor::yScaleChanged);
  connect(
    m_rotationEditor,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    &FaceAttribsEditor::rotationChanged);
  connect(
    m_surfaceValueEditor,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    &FaceAttribsEditor::surfaceValueChanged);
  connect(
    m_surfaceFlagsEditor,
    &FlagsPopupEditor::flagChanged,
    this,
    &FaceAttribsEditor::surfaceFlagChanged);
  connect(
    m_contentFlagsEditor,
    &FlagsPopupEditor::flagChanged,
    this,
    &FaceAttribsEditor::contentFlagChanged);
  connect(
    m_colorEditor,
    &QLineEdit::editingFinished,
    this,
    &FaceAttribsEditor::colorValueChanged);
  connect(
    m_surfaceValueUnsetButton,
    &QAbstractButton::clicked,
    this,
    &FaceAttribsEditor::surfaceValueUnset);
  connect(
    m_surfaceFlagsUnsetButton,
    &QAbstractButton::clicked,
    this,
    &FaceAttribsEditor::surfaceFlagsUnset);
  connect(
    m_contentFlagsUnsetButton,
    &QAbstractButton::clicked,
    this,
    &FaceAttribsEditor::contentFlagsUnset);
  connect(
    m_colorUnsetButton,
    &QAbstractButton::clicked,
    this,
    &FaceAttribsEditor::colorValueUnset);
  connect(
    m_updateControlsSignalDelayer,
    &SignalDelayer::processSignal,
    this,
    &FaceAttribsEditor::updateControls);
  connect(
    m_dragUpdateControlsSignalDelayer,
    &SignalDelayer::processSignal,
    this,
    &FaceAttribsEditor::updateControls);
}

void FaceAttribsEditor::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([&] { refresh(); });
  m_notifierConnection +=
    m_document.documentDidChangeNotifier.connect([&] { refreshThrottled(); });
  m_notifierConnection +=
    m_document.nodesDidChangeNotifier.connect([&](const auto&) { refreshThrottled(); });
  m_notifierConnection +=
    m_document.resourcesWereProcessedNotifier.connect([&](const auto&) { refresh(); });
  m_notifierConnection +=
    m_document.materialCollectionsDidChangeNotifier.connect([&] { refresh(); });
  m_notifierConnection +=
    m_document.selectionDidChangeNotifier.connect([&](const auto&) { refresh(); });
  m_notifierConnection +=
    m_document.gridDidChangeNotifier.connect(this, &FaceAttribsEditor::updateIncrements);
}

void FaceAttribsEditor::refresh()
{
  updateControlsDelayed();
}

void FaceAttribsEditor::refreshThrottled()
{
  m_dragUpdateControlsSignalDelayer->queueSignal();
}

static void disableAndSetPlaceholder(QDoubleSpinBox* box, const QString& text)
{
  box->setSpecialValueText(text);
  box->setValue(box->minimum());
  box->setEnabled(false);
}

static void setValueOrMulti(QDoubleSpinBox* box, const bool multi, const double value)
{
  if (multi)
  {
    box->setSpecialValueText("multi");
    box->setValue(box->minimum());
  }
  else
  {
    box->setSpecialValueText("");
    box->setValue(value);
  }
}

void FaceAttribsEditor::updateControls()
{
  if (const auto* topLevel = window(); topLevel && topLevel->isVisible() && !isVisible())
  {
    m_controlsDirty = true;
    return;
  }
  m_controlsDirty = false;

  // block signals emitted when updating the editor values
  const auto blockXOffsetEditor = QSignalBlocker{m_xOffsetEditor};
  const auto blockYOffsetEditor = QSignalBlocker{m_yOffsetEditor};
  const auto blockRotationEditor = QSignalBlocker{m_rotationEditor};
  const auto blockXScaleEditor = QSignalBlocker{m_xScaleEditor};
  const auto blockYScaleEditor = QSignalBlocker{m_yScaleEditor};
  const auto blockSurfaceValueEditor = QSignalBlocker{m_surfaceValueEditor};
  const auto blockSurfaceFlagsEditor = QSignalBlocker{m_surfaceFlagsEditor};
  const auto blockContentFlagsEditor = QSignalBlocker{m_contentFlagsEditor};
  const auto blockColorEditor = QSignalBlocker{m_colorEditor};

  const auto& selection = m_document.map().selection();
  const bool fastPatchOnly =
    !selection.hasAnyBrushFaces() && !selection.allPatches().empty();

  const bool showSurfaceFlags = hasSurfaceFlags();
  int knownSurfaceFlagsMask = 0;
  if (showSurfaceFlags && !fastPatchOnly)
  {
    const auto [values, labels, tooltips] = getSurfaceFlags();
    for (const int v : values)
    {
      knownSurfaceFlagsMask |= v;
    }
    m_surfaceFlagsEditor->setFlags(values, labels, tooltips);
  }

  const bool showContentFlags = hasContentFlags();
  int knownContentFlagsMask = 0;
  if (showContentFlags && !fastPatchOnly)
  {
    const auto [values, labels, tooltips] = getContentFlags();
    for (const int v : values)
    {
      knownContentFlagsMask |= v;
    }
    m_contentFlagsEditor->setFlags(values, labels, tooltips);
  }

  const bool showColorAttribs = hasColorAttribs();

  bool hasAnyFaces = false;
  const gl::Material* singleMaterial = nullptr;
  auto materialMulti = false;
  auto xOffsetMulti = false;
  auto yOffsetMulti = false;
  auto rotationMulti = false;
  auto xScaleMulti = false;
  auto yScaleMulti = false;
  auto surfaceValueMulti = false;
  auto colorValueMulti = false;

  std::string materialName;
  float xOffset = 0.0f;
  float yOffset = 0.0f;
  float rotation = 0.0f;
  float xScale = 1.0f;
  float yScale = 1.0f;
  int setSurfaceFlags = 0;
  int setSurfaceContents = 0;
  int mixedSurfaceFlags = 0;
  int mixedSurfaceContents = 0;
  float surfaceValue = 0.0f;
  std::optional<Color> colorValue;
  auto hasSurfaceValue = false;
  auto hasSurfaceFlagsAttr = false;
  auto hasSurfaceContentsAttr = false;
  auto hasColorValue = false;

  const auto visitFace = [&](const mdl::BrushFace& face) -> bool {
    if (!hasAnyFaces)
    {
      hasAnyFaces = true;
      singleMaterial = face.material();
      materialName = face.materialName();
      const auto& firstUvAttributes = face.uvAttributes();
      const auto& firstSurfaceAttributes = face.surfaceAttributes();
      xOffset = firstUvAttributes.offset.x();
      yOffset = firstUvAttributes.offset.y();
      rotation = firstUvAttributes.rotation;
      xScale = firstUvAttributes.scale.x();
      yScale = firstUvAttributes.scale.y();
      setSurfaceFlags = face.resolvedSurfaceFlags();
      setSurfaceContents = face.resolvedSurfaceContents();
      surfaceValue = face.resolvedSurfaceValue();
      colorValue = firstSurfaceAttributes.color;
      hasSurfaceValue = firstSurfaceAttributes.value.has_value();
      hasSurfaceFlagsAttr = firstSurfaceAttributes.flags.has_value();
      hasSurfaceContentsAttr = firstSurfaceAttributes.contents.has_value();
      hasColorValue = firstSurfaceAttributes.color.has_value();
      return true;
    }

    materialMulti |= (materialName != face.materialName());
    const auto& uvAttributes = face.uvAttributes();
    const auto& surfaceAttributes = face.surfaceAttributes();
    xOffsetMulti |= (xOffset != uvAttributes.offset.x());
    yOffsetMulti |= (yOffset != uvAttributes.offset.y());
    rotationMulti |= (rotation != uvAttributes.rotation);
    xScaleMulti |= (xScale != uvAttributes.scale.x());
    yScaleMulti |= (yScale != uvAttributes.scale.y());
    surfaceValueMulti |= (surfaceValue != face.resolvedSurfaceValue());
    colorValueMulti |= (colorValue != surfaceAttributes.color);
    hasSurfaceValue |= surfaceAttributes.value.has_value();
    hasSurfaceFlagsAttr |= surfaceAttributes.flags.has_value();
    hasSurfaceContentsAttr |= surfaceAttributes.contents.has_value();
    hasColorValue |= surfaceAttributes.color.has_value();

    combineFlags(
      sizeof(int) * 8, face.resolvedSurfaceFlags(), setSurfaceFlags, mixedSurfaceFlags);
    combineFlags(
      sizeof(int) * 8,
      face.resolvedSurfaceContents(),
      setSurfaceContents,
      mixedSurfaceContents);

    // Early out once every visible field is already known to be multi/saturated.
    if (
      materialMulti && xOffsetMulti && yOffsetMulti && rotationMulti && xScaleMulti
      && yScaleMulti && (!showSurfaceFlags || (surfaceValueMulti && hasSurfaceValue))
      && (!showColorAttribs || (colorValueMulti && hasColorValue))
      && (mixedSurfaceFlags & knownSurfaceFlagsMask) == knownSurfaceFlagsMask
      && (mixedSurfaceContents & knownContentFlagsMask) == knownContentFlagsMask
      && (!showSurfaceFlags || knownSurfaceFlagsMask == 0 || hasSurfaceFlagsAttr)
      && (!showContentFlags || knownContentFlagsMask == 0 || hasSurfaceContentsAttr))
    {
      return false;
    }
    return true;
  };

  constexpr size_t FaceSummaryThreshold = 1024u;
  if (
    !selection.hasBrushFaces() && m_document.map().worldNode().groupCount() < 2
    && selection.allBrushes().size() > FaceSummaryThreshold)
  {
    const auto& summary = selection.faceAttribsSummary();
    if (!summary.empty())
    {
      hasAnyFaces = true;
      materialMulti = summary.materialNameCounts.size() > 1u;
      if (!materialMulti && !summary.materialNameCounts.empty())
      {
        materialName = summary.materialNameCounts.begin()->first;
        singleMaterial = m_document.map().materialManager().material(materialName);
      }

      xOffsetMulti = summary.xOffsetCounts.size() > 1u;
      if (!xOffsetMulti && !summary.xOffsetCounts.empty())
      {
        xOffset = mdl::FaceAttribsSummary::bitsToFloat(summary.xOffsetCounts.begin()->first);
      }
      yOffsetMulti = summary.yOffsetCounts.size() > 1u;
      if (!yOffsetMulti && !summary.yOffsetCounts.empty())
      {
        yOffset = mdl::FaceAttribsSummary::bitsToFloat(summary.yOffsetCounts.begin()->first);
      }
      rotationMulti = summary.rotationCounts.size() > 1u;
      if (!rotationMulti && !summary.rotationCounts.empty())
      {
        rotation = mdl::FaceAttribsSummary::bitsToFloat(summary.rotationCounts.begin()->first);
      }
      xScaleMulti = summary.xScaleCounts.size() > 1u;
      if (!xScaleMulti && !summary.xScaleCounts.empty())
      {
        xScale = mdl::FaceAttribsSummary::bitsToFloat(summary.xScaleCounts.begin()->first);
      }
      yScaleMulti = summary.yScaleCounts.size() > 1u;
      if (!yScaleMulti && !summary.yScaleCounts.empty())
      {
        yScale = mdl::FaceAttribsSummary::bitsToFloat(summary.yScaleCounts.begin()->first);
      }
      surfaceValueMulti = summary.surfaceValueCounts.size() > 1u;
      if (!surfaceValueMulti && !summary.surfaceValueCounts.empty())
      {
        surfaceValue =
          mdl::FaceAttribsSummary::bitsToFloat(summary.surfaceValueCounts.begin()->first);
      }
      colorValueMulti = summary.optionalColorCounts.size() > 1u;
      if (!colorValueMulti && !summary.optionalColorCounts.empty())
      {
        colorValue = summary.optionalColorCounts.begin()->second.second;
      }

      std::tie(setSurfaceFlags, mixedSurfaceFlags) = summary.surfaceFlagsState();
      std::tie(setSurfaceContents, mixedSurfaceContents) = summary.surfaceContentsState();
      hasSurfaceValue = summary.hasSurfaceValueCount > 0u;
      hasSurfaceFlagsAttr = summary.hasSurfaceFlagsAttrCount > 0u;
      hasSurfaceContentsAttr = summary.hasSurfaceContentsAttrCount > 0u;
      hasColorValue = summary.hasColorValueCount > 0u;
    }
  }
  else if (!selection.hasBrushFaces() && m_document.map().worldNode().groupCount() < 2)
  {
    for (const auto* brushNode : selection.allBrushes())
    {
      bool keepGoing = true;
      for (const auto& face : brushNode->brush().faces())
      {
        if (!visitFace(face))
        {
          keepGoing = false;
          break;
        }
      }
      if (!keepGoing)
      {
        break;
      }
    }
  }
  else
  {
    const auto& faceHandles = selection.allBrushFaces();
    for (const auto& faceHandle : faceHandles)
    {
      if (!visitFace(faceHandle.face()))
      {
        break;
      }
    }
  }

  bool hasAnyPatches = false;
  bool hasAnySurfaces = hasAnyFaces;
  for (const auto* patchNode : selection.allPatches())
  {
    hasAnyPatches = true;
    const auto& patch = patchNode->patch();
    const auto summary = mdl::computePatchUvSummary(patch);
    if (!hasAnySurfaces)
    {
      hasAnySurfaces = true;
      singleMaterial = patch.material();
      materialName = patch.materialName();
      xOffset = summary.offset.x();
      yOffset = summary.offset.y();
      rotation = summary.rotation;
      xScale = summary.scale.x();
      yScale = summary.scale.y();
    }
    else
    {
      materialMulti |= (materialName != patch.materialName());
      xOffsetMulti |= (std::abs(xOffset - summary.offset.x()) > 1e-3f);
      yOffsetMulti |= (std::abs(yOffset - summary.offset.y()) > 1e-3f);
      rotationMulti |= (std::abs(rotation - summary.rotation) > 1e-3f);
      xScaleMulti |= (std::abs(xScale - summary.scale.x()) > 1e-4f);
      yScaleMulti |= (std::abs(yScale - summary.scale.y()) > 1e-4f);

      if (
        materialMulti && xOffsetMulti && yOffsetMulti && rotationMulti && xScaleMulti
        && yScaleMulti)
      {
        break;
      }
    }
  }

  if (hasAnySurfaces)
  {
    m_alignButton->setEnabled(true);
    m_justifyUpButton->setEnabled(true);
    m_justifyDownButton->setEnabled(true);
    m_justifyLeftButton->setEnabled(true);
    m_justifyRightButton->setEnabled(true);
    m_fitHButton->setEnabled(true);
    m_fitVButton->setEnabled(true);
    m_autoFitButton->setEnabled(true);

    const auto canWrap =
      (hasAnyFaces && mdl::isParallelUvCoordSystem(m_document.map().worldNode().mapFormat()))
      || hasAnyPatches;
    m_wrapCylindricalButton->setEnabled(canWrap);
    m_wrapSphericalButton->setEnabled(canWrap);
    m_wrapPlanarButton->setEnabled(canWrap);
    m_wrapBoxButton->setEnabled(canWrap);

    m_xOffsetEditor->setEnabled(true);
    m_yOffsetEditor->setEnabled(true);
    m_rotationEditor->setEnabled(true);
    m_xScaleEditor->setEnabled(true);
    m_yScaleEditor->setEnabled(true);

    if (materialMulti)
    {
      m_materialName->setText("multi");
      m_materialName->setToolTip("multi");
      m_materialName->setEnabled(false);
      m_textureSize->setText("multi");
      m_textureSize->setEnabled(false);
    }
    else
    {
      if (materialName == mdl::BrushFace::NoMaterialName || materialName.empty())
      {
        m_materialName->setText("none");
        m_materialName->setToolTip("none");
        m_materialName->setEnabled(false);
        m_textureSize->setText("");
        m_textureSize->setEnabled(false);
      }
      else
      {
        if (const auto* texture = getTexture(singleMaterial))
        {
          const auto qName = QString::fromStdString(materialName);
          m_materialName->setText(qName);
          m_materialName->setToolTip(qName);
          m_textureSize->setText(
            QStringLiteral("%1 * %2").arg(texture->width()).arg(texture->height()));
          m_materialName->setEnabled(true);
          m_textureSize->setEnabled(true);
        }
        else
        {
          const auto qName = QString::fromStdString(materialName) + " (not found)";
          m_materialName->setText(qName);
          m_materialName->setToolTip(qName);
          m_materialName->setEnabled(false);
          m_textureSize->setText(tr("(not found)"));
          m_textureSize->setEnabled(false);
        }
      }
    }
    setValueOrMulti(m_xOffsetEditor, xOffsetMulti, double(xOffset));
    setValueOrMulti(m_yOffsetEditor, yOffsetMulti, double(yOffset));
    setValueOrMulti(m_rotationEditor, rotationMulti, double(rotation));
    setValueOrMulti(m_xScaleEditor, xScaleMulti, double(xScale));
    setValueOrMulti(m_yScaleEditor, yScaleMulti, double(yScale));
  }
  else
  {
    m_alignButton->setEnabled(false);
    m_justifyUpButton->setEnabled(false);
    m_justifyDownButton->setEnabled(false);
    m_justifyLeftButton->setEnabled(false);
    m_justifyRightButton->setEnabled(false);
    m_fitHButton->setEnabled(false);
    m_fitVButton->setEnabled(false);
    m_autoFitButton->setEnabled(false);

    m_wrapCylindricalButton->setEnabled(false);
    m_wrapSphericalButton->setEnabled(false);
    m_wrapPlanarButton->setEnabled(false);
    m_wrapBoxButton->setEnabled(false);

    m_materialName->setText(tr("none"));
    m_materialName->setToolTip(tr("none"));
    m_materialName->setEnabled(false);
    m_textureSize->setText(QString{});
    m_textureSize->setEnabled(false);

    disableAndSetPlaceholder(m_xOffsetEditor, "n/a");
    disableAndSetPlaceholder(m_yOffsetEditor, "n/a");
    disableAndSetPlaceholder(m_xScaleEditor, "n/a");
    disableAndSetPlaceholder(m_yScaleEditor, "n/a");
    disableAndSetPlaceholder(m_rotationEditor, "n/a");
  }

  const bool patchOnlySelection = hasAnyPatches && !hasAnyFaces;
  setSurfaceFlagsEditorVisible(showSurfaceFlags && !patchOnlySelection);
  setContentFlagsEditorVisible(showContentFlags && !patchOnlySelection);
  setColorAttribEditorVisible(showColorAttribs && !patchOnlySelection);

  if (m_patchInfoWidget)
  {
    m_patchInfoWidget->setVisible(hasAnyPatches);
    if (hasAnyPatches)
    {
      const auto& patches = selection.allPatches();
      if (patches.size() == 1u)
      {
        const auto& p = patches.front()->patch();
        m_patchGridLabel->setText(
          tr("Grid: %1\u00D7%2 (%3\u00D7%4 surf)")
            .arg(p.pointRowCount())
            .arg(p.pointColumnCount())
            .arg(p.surfaceRowCount())
            .arg(p.surfaceColumnCount()));
        if (const auto& sub = p.explicitSubdivisions())
        {
          m_patchSubdivLabel->setText(
            tr("Subdiv: %1\u00D7%2 (patchDef3)").arg(sub->horizontal).arg(sub->vertical));
        }
        else
        {
          m_patchSubdivLabel->setText(tr("Subdiv: auto (patchDef2)"));
        }
      }
      else
      {
        const auto& first = patches.front()->patch();
        bool sameGrid = true;
        bool sameSubdiv = true;
        for (size_t i = 1u; i < patches.size(); ++i)
        {
          const auto& p = patches[i]->patch();
          if (
            p.pointRowCount() != first.pointRowCount()
            || p.pointColumnCount() != first.pointColumnCount())
          {
            sameGrid = false;
          }
          if (p.explicitSubdivisions() != first.explicitSubdivisions())
          {
            sameSubdiv = false;
          }
        }
        m_patchGridLabel->setText(
          sameGrid ? tr("%1 patches (%2\u00D7%3)")
                       .arg(patches.size())
                       .arg(first.pointRowCount())
                       .arg(first.pointColumnCount())
                   : tr("%1 patches (mixed grid)").arg(patches.size()));
        if (!sameSubdiv)
        {
          m_patchSubdivLabel->setText(tr("Subdiv: mixed"));
        }
        else if (const auto& sub = first.explicitSubdivisions())
        {
          m_patchSubdivLabel->setText(
            tr("Subdiv: %1\u00D7%2 (patchDef3)").arg(sub->horizontal).arg(sub->vertical));
        }
        else
        {
          m_patchSubdivLabel->setText(tr("Subdiv: auto (patchDef2)"));
        }
      }
    }
  }

  if (hasAnyFaces)
  {
    m_surfaceValueEditor->setEnabled(true);
    m_surfaceFlagsEditor->setEnabled(true);
    m_contentFlagsEditor->setEnabled(true);
    m_colorEditor->setEnabled(true);

    setValueOrMulti(m_surfaceValueEditor, surfaceValueMulti, double(surfaceValue));
    if (hasColorValue)
    {
      if (colorValueMulti)
      {
        m_colorEditor->setPlaceholderText("multi");
        m_colorEditor->setText("");
      }
      else
      {
        m_colorEditor->setPlaceholderText("");
        m_colorEditor->setText(QString::fromStdString(colorValue->to<RgbB>().toString()));
      }
    }
    else
    {
      m_colorEditor->setPlaceholderText("");
      m_colorEditor->setText("");
    }
    m_surfaceFlagsEditor->setFlagValue(setSurfaceFlags, mixedSurfaceFlags);
    m_contentFlagsEditor->setFlagValue(setSurfaceContents, mixedSurfaceContents);

    m_surfaceValueUnsetButton->setEnabled(hasSurfaceValue);
    m_surfaceFlagsUnsetButton->setEnabled(hasSurfaceFlagsAttr);
    m_contentFlagsUnsetButton->setEnabled(hasSurfaceContentsAttr);
    m_colorUnsetButton->setEnabled(hasColorValue);
  }
  else
  {
    disableAndSetPlaceholder(m_surfaceValueEditor, "n/a");

    m_surfaceFlagsEditor->setEnabled(false);
    m_contentFlagsEditor->setEnabled(false);
    m_colorEditor->setText("");
    m_colorEditor->setPlaceholderText("n/a");
    m_colorEditor->setEnabled(false);

    m_surfaceValueUnsetButton->setEnabled(false);
    m_surfaceFlagsUnsetButton->setEnabled(false);
    m_contentFlagsUnsetButton->setEnabled(false);
    m_colorUnsetButton->setEnabled(false);
  }
}

void FaceAttribsEditor::updateControlsDelayed()
{
  m_updateControlsSignalDelayer->queueSignal();
}

bool FaceAttribsEditor::hasSurfaceFlags() const
{
  const auto& gameInfo = m_document.map().gameInfo();
  return !gameInfo.gameConfig.faceAttribsConfig.surfaceFlags.flags.empty();
}

bool FaceAttribsEditor::hasContentFlags() const
{
  const auto& gameInfo = m_document.map().gameInfo();
  return !gameInfo.gameConfig.faceAttribsConfig.contentFlags.flags.empty();
}

void FaceAttribsEditor::setSurfaceFlagsEditorVisible(const bool visible)
{
  m_surfaceValueLabel->setVisible(visible);
  m_surfaceValueEditorLayout->setVisible(visible);
  m_surfaceFlagsLabel->setVisible(visible);
  m_surfaceFlagsEditorLayout->setVisible(visible);
}

void FaceAttribsEditor::setContentFlagsEditorVisible(const bool visible)
{
  m_contentFlagsLabel->setVisible(visible);
  m_contentFlagsEditorLayout->setVisible(visible);
}

bool FaceAttribsEditor::hasColorAttribs() const
{
  return m_document.map().worldNode().mapFormat() == mdl::MapFormat::Daikatana;
}

void FaceAttribsEditor::setColorAttribEditorVisible(const bool visible)
{
  m_colorLabel->setVisible(visible);
  m_colorEditorLayout->setVisible(visible);
}

std::tuple<QList<int>, QStringList, QStringList> FaceAttribsEditor::getSurfaceFlags()
  const
{
  const auto& gameInfo = m_document.map().gameInfo();
  const auto& surfaceFlags = gameInfo.gameConfig.faceAttribsConfig.surfaceFlags;
  return getFlags(surfaceFlags.flags);
}

std::tuple<QList<int>, QStringList, QStringList> FaceAttribsEditor::getContentFlags()
  const
{
  const auto& gameInfo = m_document.map().gameInfo();
  const auto& contentFlags = gameInfo.gameConfig.faceAttribsConfig.contentFlags;
  return getFlags(contentFlags.flags);
}

} // namespace tb::ui
