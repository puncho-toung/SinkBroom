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

// Phase 2C H4: the AAS panel's Areas section: the area selection (one a type, held as
// geometry by mdl::AasAreaSelection), Delete and Merge planned (mdl::planAasDelete,
// planAasMerge), drawn as a ghost, confirmed in the panel and written in one undo step
// (mdl::writeAasEditPlan); the rest of the panel is AasPanel.cpp.

#include <QCheckBox>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include "mdl/AasAreaEdit.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EntityNode.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/PatchNode.h"
#include "mdl/WorldNode.h"
#include "render/AasOverlayRenderer.h"
#include "ui/AasAreaPickTool.h"
#include "ui/AasPanel.h"
#include "ui/MapDocument.h"
#include "ui/QPathUtils.h"
#include "ui/ViewConstants.h"

#include <fmt/format.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace tb::ui
{
namespace
{

// as AasPanel.cpp's
QString escaped(const std::string_view text)
{
  return QString::fromUtf8(text.data(), qsizetype(text.size())).toHtmlEscaped();
}

QString formatCount(const uint64_t count)
{
  return QLocale::c().toString(qulonglong(count));
}

QString formatPlace(const vm::vec3f& p)
{
  return QString::fromStdString(fmt::format("{:.0f} {:.0f} {:.0f}", p.x(), p.y(), p.z()));
}

// Phase 2C H4 fix 1: a floor area in whole u^2
QString formatFloor(const double floor)
{
  return formatCount(uint64_t(std::llround(std::max(0.0, floor))));
}

// the undo steps writeAasEditPlan makes: an undo or a redo of one of them is H4's own
// write again, no edit the overlay misses
bool aasWriteTransaction(const std::string& name)
{
  return name == mdl::AasDeleteTransactionName || name == mdl::AasMergeTransactionName;
}

mdl::AasEditKind editKind(const AasAreaCommand command)
{
  switch (command)
  {
  case AasAreaCommand::DeleteThisType:
    return mdl::AasEditKind::DeleteType;
  case AasAreaCommand::DeleteAllTypes:
    return mdl::AasEditKind::DeleteAll;
  case AasAreaCommand::Merge:
    break;
  }
  return mdl::AasEditKind::Merge;
}

// in a sentence; H4 fix 1: Merge is the ramp (the user's name)
QString commandName(const AasAreaCommand command, const std::string& type)
{
  switch (command)
  {
  case AasAreaCommand::DeleteThisType:
    return QObject::tr("Delete for %1").arg(escaped(type));
  case AasAreaCommand::DeleteAllTypes:
    return QObject::tr("Delete for all types");
  case AasAreaCommand::Merge:
    break;
  }
  return QObject::tr("ramp");
}

// H4 fix 1: the confirmation's heading
QString commandTitle(const AasAreaCommand command, const std::string& type)
{
  return command == AasAreaCommand::Merge
           ? QObject::tr("Ramp over selected floors (monster clip)")
           : commandName(command, type);
}

// Phase 2C H4 fix 1: whether a change of the node can change the AAS's floors: a brush or
// a patch; a brush entity (its classname and keys decide how the compiler
// reads its brushes); a layer or group that holds any of them (left out of the export,
// added, removed). Never a point entity (a light, a monster, a path corner) or
// worldspawn's keys: they move no floor (H3's contract: nothing here stores an export or
// area number)
bool aasGeometryNode(const mdl::Node& node)
{
  if (
    dynamic_cast<const mdl::BrushNode*>(&node)
    || dynamic_cast<const mdl::PatchNode*>(&node))
  {
    return true;
  }
  if (dynamic_cast<const mdl::WorldNode*>(&node))
  {
    return false;
  }
  if (const auto* entityNode = dynamic_cast<const mdl::EntityNode*>(&node))
  {
    return entityNode->hasChildren();
  }
  return std::ranges::any_of(
    node.children(), [](const auto* child) { return aasGeometryNode(*child); });
}

// H4 fix 1: the record a save of a map leaves for the next session (QSettings, one key a
// map file): the file's time then, the last change of the AAS's geometry it holds, and
// whether the geometry was changed after it without a save
const auto MapEditRecordGroup = QStringLiteral("AasPanel/MapEdits");
constexpr auto MapEditRecords = 64; // the oldest beyond these are dropped

QString mapEditRecordKey(const std::filesystem::path& path)
{
  // a key holds no slashes: the path's hash; H4 fix 2 (wave w14): of the canonical path (links
  // and junctions resolved: std::filesystem's, as QFileInfo's leaves a junction; case-folded on
  // Windows), so that another spelling of the same file finds the record; the absolute path
  // while the file does not exist yet. A record under a key of fix 1 is not found: stale until
  // a compile (the safe side)
  auto error = std::error_code{};
  const auto resolved = std::filesystem::canonical(path, error);
  auto canonical = QDir::fromNativeSeparators(
    error ? QDir::cleanPath(QFileInfo{pathAsQString(path)}.absoluteFilePath())
          : pathAsQString(resolved));
#ifdef Q_OS_WIN
  canonical = canonical.toCaseFolded();
#endif
  return QString::fromLatin1(
    QCryptographicHash::hash(canonical.toUtf8(), QCryptographicHash::Md5).toHex());
}

QDateTime fileModified(const std::filesystem::path& path)
{
  return QFileInfo{pathAsQString(path)}.lastModified();
}

// Phase 2C H4 fix 2: the time of the map an overlay was compiled from, as AasPanel::loadOverlay
// takes it (Opus C): the earlier of the overlay file's time and the .map beside it; invalid
// when the overlay file is gone
QDateTime overlaySourceTime(const std::filesystem::path& overlay)
{
  auto time = fileModified(overlay);
  const auto source = overlay.parent_path() / (overlay.stem().stem().string() + ".map");
  if (auto error = std::error_code{}; time.isValid() && std::filesystem::is_regular_file(source, error))
  {
    time = std::min(time, fileModified(source));
  }
  return time;
}

// Phase 2C H4 fix 2: whether a change of the node may move an entity the compiler floods a type
// from (mdl::aasFloodSeeds): a point entity, or a layer or group holding one; never worldspawn
// or a brush entity (a change of those is one of the geometry: planned anyway)
bool pointEntityNode(const mdl::Node& node)
{
  if (dynamic_cast<const mdl::WorldNode*>(&node))
  {
    return false;
  }
  if (const auto* entityNode = dynamic_cast<const mdl::EntityNode*>(&node))
  {
    return !entityNode->hasChildren();
  }
  return std::ranges::any_of(
    node.children(), [](const auto* child) { return pointEntityNode(*child); });
}

/** A few area numbers, then "...". */
QString areaList(const std::vector<uint32_t>& areas)
{
  auto parts = QStringList{};
  for (size_t i = 0; i < areas.size() && i < 8; ++i)
  {
    parts << QString::number(areas[i]);
  }
  if (areas.size() > 8)
  {
    parts << "...";
  }
  return parts.join(" ");
}

QString red(const QString& text)
{
  const bool lightSurface =
    QGuiApplication::palette().color(QPalette::Window).lightness() >= 128;
  const auto colorHex =
    lightSurface ? QStringLiteral("#9B1C26") : QStringLiteral("#d04040");
  return QStringLiteral("<span style=\"color:%1\">%2</span>").arg(colorHex, text);
}

// a plan over thousands of areas warns about many of them: the panel lists a few, the
// views mark a few more
constexpr size_t ListedWarnings = 6;
constexpr size_t MarkedWarnings = 100;

QStringList warningLines(const std::vector<mdl::AasPlanNote>& warnings)
{
  auto lines = QStringList{};
  for (size_t i = 0; i < warnings.size() && i < ListedWarnings; ++i)
  {
    const auto text = QObject::tr("Warning: %1 (at %2)")
                        .arg(escaped(warnings[i].text))
                        .arg(formatPlace(warnings[i].place));
    // H4 fix 1: a Delete that encloses every entity the compiler starts the type from
    // drops the type's whole AAS at the next compile (planner A's text, its entry 3): red
    lines
      << (warnings[i].text.starts_with("The brushes enclose every entity") ? red(text)
                                                                           : text);
  }
  if (warnings.size() > ListedWarnings)
  {
    lines << QObject::tr(
               "... and %1 more warnings (the first %2 places are marked in the "
               "views)")
               .arg(formatCount(warnings.size() - ListedWarnings))
               .arg(formatCount(std::min(warnings.size(), MarkedWarnings)));
  }
  return lines;
}

/** A plan's ghost: its brushes' faces, the floors it predicts, the places it names. */
render::AasGhost planGhost(const mdl::AasEditPlan& plan)
{
  auto ghost = render::AasGhost{};
  ghost.kind = plan.kind == mdl::AasEditKind::Merge ? render::AasGhost::Kind::Merge
                                                    : render::AasGhost::Kind::Delete;
  for (const auto& brush : plan.brushes)
  {
    for (const auto& face : brush.faces())
    {
      auto polygon = std::vector<vm::vec3f>{};
      for (const auto& v : face.vertexPositions())
      {
        polygon.emplace_back(v);
      }
      ghost.faces.push_back(std::move(polygon));
    }
  }
  ghost.floors = plan.predictedFloors;
  if (plan.kind == mdl::AasEditKind::Merge && plan.refusal.empty())
  {
    ghost.marks.push_back(plan.liftPlace);
  }
  if (plan.refusalPlace)
  {
    ghost.marks.push_back(*plan.refusalPlace);
  }
  for (size_t i = 0; i < plan.warnings.size() && i < MarkedWarnings; ++i)
  {
    ghost.marks.push_back(plan.warnings[i].place);
  }
  return ghost;
}

} // namespace

QWidget* AasPanel::createAreaControls()
{
  // Phase 2C H4: select AAS areas, then Delete or Merge (the editor writes brushes)
  auto* widget = new QWidget{};
  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(LayoutConstants::NarrowVMargin);

  auto* pickRow = new QHBoxLayout{};
  m_pickAreasButton = new QPushButton{tr("Pick areas")};
  m_pickAreasButton->setObjectName("AasPanel_pickAreas");
  m_pickAreasButton->setCheckable(true);
  m_pickAreasButton->setMinimumWidth(0);
  m_pickAreasButton->setToolTip(tr(
    "Click AAS floor areas in a map view to select them: Ctrl + click adds or removes "
    "one, a drag selects a rectangle (Ctrl: add, Ctrl + Shift: remove). Left clicks pick "
    "instead of select while this is on; Escape in the view ends it"));
  m_clearAreasButton = new QPushButton{tr("Clear")};
  m_clearAreasButton->setObjectName("AasPanel_clearAreas");
  m_clearAreasButton->setMinimumWidth(0);
  m_clearAreasButton->setToolTip(tr("Select no area"));
  m_showAreasButton = new QPushButton{tr("Show")};
  m_showAreasButton->setObjectName("AasPanel_showAreas");
  m_showAreasButton->setMinimumWidth(0);
  m_showAreasButton->setToolTip(tr("Move the 3D camera to look at the selected areas"));
  m_previewCheck = new QCheckBox{tr("Preview")};
  m_previewCheck->setObjectName("AasPanel_preview");
  m_previewCheck->setChecked(true);
  m_previewCheck->setToolTip(
    tr("Draw the brushes the waiting Delete (red) or Ramp (blue) would write"));
  pickRow->addWidget(m_pickAreasButton);
  pickRow->addWidget(m_clearAreasButton);
  pickRow->addWidget(m_showAreasButton);
  pickRow->addStretch(1);
  layout->addLayout(pickRow);

  auto* previewRow = new QHBoxLayout{};
  previewRow->addWidget(m_previewCheck);
  previewRow->addStretch(1);
  layout->addLayout(previewRow);

  m_areaLabel = new QLabel{};
  m_areaLabel->setObjectName("AasPanel_areas");
  m_areaLabel->setWordWrap(true);
  m_areaLabel->setTextFormat(Qt::RichText);
  m_areaLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  layout->addWidget(m_areaLabel);

  auto* commandRow = new QHBoxLayout{};
  m_deleteTypeButton = new QPushButton{tr("Delete")};
  m_deleteTypeButton->setObjectName("AasPanel_deleteType");
  m_deleteTypeButton->setMinimumWidth(0);
  m_deleteTypeButton->setToolTip(
    tr("No navigation for the shown type over the selected areas: a func_aas_solid that "
       "lists this type (the other types keep theirs)"));
  m_deleteAllButton = new QPushButton{tr("Delete all types")};
  m_deleteAllButton->setObjectName("AasPanel_deleteAll");
  m_deleteAllButton->setMinimumWidth(0);
  m_deleteAllButton->setToolTip(
    tr("No navigation for any type over the selected areas: editor/aassolid brushes"));
  // H4 fix 1: Merge is the ramp (the user's name)
  m_mergeButton = new QPushButton{tr("Ramp")};
  m_mergeButton->setObjectName("AasPanel_merge");
  m_mergeButton->setMinimumWidth(0);
  m_mergeButton->setToolTip(
    tr("Ramp over selected floors (monster clip): a monster clip prism monsters walk on, "
       "so the AI floor and the collision agree over stairs and rubble. It gives fewer "
       "areas only between walls or deep drops, not on open ground or terrain"));
  commandRow->addWidget(m_deleteTypeButton);
  commandRow->addWidget(m_deleteAllButton);
  commandRow->addWidget(m_mergeButton);
  commandRow->addStretch(1);
  layout->addLayout(commandRow);

  // the command waiting for Write: what it would write, and the two buttons
  auto* confirmFrame = new QFrame{};
  confirmFrame->setFrameShape(QFrame::StyledPanel);
  auto* confirmLayout = new QVBoxLayout{};
  confirmLayout->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  confirmLayout->setSpacing(LayoutConstants::NarrowVMargin);
  m_confirmLabel = new QLabel{};
  m_confirmLabel->setObjectName("AasPanel_confirm");
  m_confirmLabel->setWordWrap(true);
  m_confirmLabel->setTextFormat(Qt::RichText);
  m_confirmLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  confirmLayout->addWidget(m_confirmLabel);
  auto* confirmRow = new QHBoxLayout{};
  m_writeButton = new QPushButton{tr("Write")};
  m_writeButton->setObjectName("AasPanel_write");
  m_writeButton->setMinimumWidth(0);
  m_writeButton->setToolTip(tr("Write the brushes (one undo step) and select them"));
  m_cancelButton = new QPushButton{tr("Cancel")};
  m_cancelButton->setObjectName("AasPanel_cancel");
  m_cancelButton->setMinimumWidth(0);
  confirmRow->addWidget(m_writeButton);
  confirmRow->addWidget(m_cancelButton);
  confirmRow->addStretch(1);
  confirmLayout->addLayout(confirmRow);
  confirmFrame->setLayout(confirmLayout);
  m_confirmBox = confirmFrame;
  m_confirmBox->setObjectName("AasPanel_confirmBox");
  layout->addWidget(m_confirmBox);
  widget->setLayout(layout);

  connect(m_pickAreasButton, &QPushButton::toggled, this, [&](const bool checked) {
    setAreaPickMode(checked);
  });
  connect(m_clearAreasButton, &QPushButton::clicked, this, &AasPanel::clearAreas);
  connect(m_showAreasButton, &QPushButton::clicked, this, &AasPanel::showAreas);
  connect(m_previewCheck, &QCheckBox::toggled, this, [&](const bool checked) {
    setAreaPreview(checked);
  });
  connect(m_deleteTypeButton, &QPushButton::clicked, this, [&]() {
    startAreaCommand(AasAreaCommand::DeleteThisType);
  });
  connect(m_deleteAllButton, &QPushButton::clicked, this, [&]() {
    startAreaCommand(AasAreaCommand::DeleteAllTypes);
  });
  connect(m_mergeButton, &QPushButton::clicked, this, [&]() {
    startAreaCommand(AasAreaCommand::Merge);
  });
  connect(m_writeButton, &QPushButton::clicked, this, [&]() { writeAreaCommand(); });
  connect(m_cancelButton, &QPushButton::clicked, this, &AasPanel::cancelAreaCommand);
  return widget;
}

void AasPanel::setAreaPickMode(const bool on)
{
  m_document.setAasAreaPickMode(on);
  // the document refuses it without an overlay: the button follows the document
  areaPickModeDidChange(m_document.aasAreaPickMode());
}

void AasPanel::areaPickModeDidChange(const bool on)
{
  {
    const auto blocker = QSignalBlocker{m_pickAreasButton};
    m_pickAreasButton->setChecked(on);
  }
  if (!on)
  {
    if (auto* renderer = m_document.aasOverlayRenderer();
        renderer && renderer->setHoverArea(0))
    {
      notifyViews();
    }
  }
  updateAreas();
}

mdl::AasAreaSelection* AasPanel::currentAreaSelection()
{
  if (!m_overlay)
  {
    return nullptr;
  }
  return &m_areaSelections.try_emplace(m_overlay->type, m_overlay->type).first->second;
}

const mdl::AasAreaSelection* AasPanel::areaSelection() const
{
  if (!m_overlay)
  {
    return nullptr;
  }
  const auto it = m_areaSelections.find(m_overlay->type);
  return it != m_areaSelections.end() ? &it->second : nullptr;
}

void AasPanel::pickAreas(const AasPickedAreas& pick)
{
  auto* selection = currentAreaSelection();
  if (!selection)
  {
    return;
  }
  m_resolveNote.clear();
  m_areaNote.clear();
  if (pick.areas.empty())
  {
    // a stray click or drag never loses a selection: Clear clears it
    m_areaNote =
      pick.rectangle
        ? tr(
            "No shown area has a floor centre in the rectangle%1; the selection is "
            "unchanged.")
            .arg(
              pick.hidden > 0 ? tr(" in front of the brushes (%1 behind them)")
                                  .arg(formatCount(pick.hidden))
                              : QString{})
        : tr(
            "No shown AAS area under the click (in the 3D view, none in front of the "
            "brush the click hit); the selection is unchanged.");
    updateAreas();
    return;
  }

  switch (pick.op)
  {
  case AasPickedAreas::Op::Replace:
    selection->clear();
    selection->add(*m_overlay, pick.areas);
    break;
  case AasPickedAreas::Op::Toggle:
    for (const auto area : pick.areas)
    {
      selection->toggle(*m_overlay, area);
    }
    break;
  case AasPickedAreas::Op::Add:
    selection->add(*m_overlay, pick.areas);
    break;
  case AasPickedAreas::Op::Remove:
    // H4 fix 1: one pass (Opus B m2)
    selection->remove(pick.areas);
    break;
  }
  // H4 fix 1: the last write's line is about the selection it covered
  m_lastWrite = std::nullopt;
  if (pick.rectangle)
  {
    m_areaNote =
      tr("The rectangle held %1 shown %2%3.")
        .arg(formatCount(pick.areas.size()))
        .arg(pick.areas.size() == 1 ? tr("area") : tr("areas"))
        .arg(
          pick.hidden > 0
            ? tr("; %1 behind brushes were left out").arg(formatCount(pick.hidden))
            : QString{});
  }
  if (m_command)
  {
    updateAreaPlan();
  }
  updateAreas();
}

std::vector<uint32_t> AasPanel::selectedAreas() const
{
  const auto* selection = areaSelection();
  return selection ? selection->areas() : std::vector<uint32_t>{};
}

bool AasPanel::hasAreaSelection() const
{
  const auto* selection = areaSelection();
  return selection && !selection->empty();
}

const mdl::AasEditPlan* AasPanel::areaPlan() const
{
  return m_command && m_plan ? &*m_plan : nullptr;
}

void AasPanel::clearAreas()
{
  // the shown type's selection; the other types keep theirs
  if (auto* selection = currentAreaSelection())
  {
    selection->clear();
  }
  m_areaNote.clear();
  m_resolveNote.clear();
  m_lastWrite = std::nullopt; // H4 fix 1
  cancelAreaCommand();
}

void AasPanel::dropAreaSelection(const QString& note)
{
  const auto had =
    std::ranges::any_of(
      m_areaSelections, [](const auto& entry) { return !entry.second.empty(); })
    || m_command.has_value();
  m_areaSelections.clear();
  m_command = std::nullopt;
  m_plan = std::nullopt;
  m_planGhost = nullptr;
  m_lastWrite = std::nullopt;
  m_resolveNote.clear();
  m_areaNote = had ? note : QString{};
  if (auto* renderer = m_document.aasOverlayRenderer())
  {
    renderer->setGhost(nullptr);
  }
  updateAreas();
}

void AasPanel::showAreas()
{
  const auto* selection = areaSelection();
  if (!selection || selection->empty())
  {
    return;
  }
  auto bounds = selection->marks().front().bounds;
  for (const auto& mark : selection->marks())
  {
    bounds = vm::merge(bounds, mark.bounds);
  }
  m_document.requestAasOverlayPlace(
    bounds.center(), std::max(128.0f, vm::length(bounds.size()) * 0.75f));
}

void AasPanel::setAreaPreview(const bool on)
{
  if (m_previewCheck->isChecked() != on)
  {
    const auto blocker = QSignalBlocker{m_previewCheck};
    m_previewCheck->setChecked(on);
  }
  if (auto* renderer = m_document.aasOverlayRenderer())
  {
    // H4 fix 1: the renderer holds the panel's ghost, no copy of it (Opus B)
    renderer->setGhost(on ? m_planGhost : nullptr);
    notifyViews();
  }
}

void AasPanel::startAreaCommand(const AasAreaCommand command)
{
  if (!m_overlay || !hasAreaSelection())
  {
    return;
  }
  m_command = command;
  updateAreaPlan();
  updateAreas();
}

void AasPanel::cancelAreaCommand()
{
  m_command = std::nullopt;
  m_plan = std::nullopt;
  m_planGhost = nullptr;
  if (auto* renderer = m_document.aasOverlayRenderer())
  {
    renderer->setGhost(nullptr);
    notifyViews();
  }
  updateAreas();
}

std::optional<AasAreaCommand> AasPanel::waitingAreaCommand() const
{
  return m_command;
}

void AasPanel::queueAreaPlan()
{
  // the plan reads the map: once the command that changed it is done
  if (m_command && !m_planQueued)
  {
    m_planQueued = true;
    QMetaObject::invokeMethod(
      this,
      [&]() {
        m_planQueued = false;
        if (!m_command)
        {
          return;
        }
        if (m_document.map().isTransactionActive())
        {
          // a drag or another long command is still changing the map
          m_planAfterTransaction = true;
          return;
        }
        // a map edited since the compile is refused at Write until the next overlay
        // (which plans the command again): no plan of the map in between
        if (areaStaleReason().isEmpty())
        {
          updateAreaPlan();
        }
        updateAreas();
      },
      Qt::QueuedConnection);
  }
}

void AasPanel::updateAreaPlan()
{
  const auto start = std::chrono::steady_clock::now();
  m_plan = std::nullopt;
  m_planGhost = nullptr;
  const auto areas = selectedAreas();
  if (m_command && m_overlay && !areas.empty())
  {
    // the other types by their boxes, from the headers the panel reads
    auto others = std::vector<mdl::AasOtherType>{};
    for (const auto& header : m_headers)
    {
      if (header.type != m_overlay->type)
      {
        others.push_back(mdl::AasOtherType{header.type, header.box, nullptr});
      }
    }
    const auto& map = m_document.map();
    m_plan = *m_command == AasAreaCommand::Merge
               ? mdl::planAasMerge(map, *m_overlay, areas, mdl::AasEditOptions{}, others)
               : mdl::planAasDelete(map, *m_overlay, areas, editKind(*m_command), others);
    m_planGhost = std::make_shared<const render::AasGhost>(planGhost(*m_plan));
  }
  m_planMilliseconds =
    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
      .count();
  if (auto* renderer = m_document.aasOverlayRenderer())
  {
    renderer->setGhost(m_previewCheck->isChecked() ? m_planGhost : nullptr);
    notifyViews();
  }
}

QString AasPanel::areaStaleReason() const
{
  if (!m_overlay)
  {
    return {};
  }
  if (m_overlayGone)
  {
    return tr("The overlay's file is gone (a compile is running or deleted it)");
  }
  // H4 review (Opus C): against the map the overlay was compiled from, not the file's time
  if (m_overlaySourceTime && m_lastMapEdit.isValid() && *m_overlaySourceTime < m_lastMapEdit)
  {
    // H4 fix 1: what made the map newer than the overlay
    return m_lastMapEditReason;
  }
  return {};
}

void AasPanel::mapTransactionDone(
  const std::string& name,
  const bool observable,
  const bool isModification,
  const bool undone)
{
  // H4 fix 1: a transaction inside another tells nothing yet; the outer one ends with the
  // nodes of both
  if (!observable)
  {
    return;
  }
  // an undo of an H4 write takes its line about the next compile with it, a redo brings
  // it back (the write being made is counted by writeAreaCommand)
  if (!m_writingAreas && aasWriteTransaction(name))
  {
    if (undone)
    {
      ++m_writesUndone;
    }
    else if (m_writesUndone > 0)
    {
      --m_writesUndone;
    }
    // H4 review (Opus C): a write the compile of an overlay saw, undone, makes the map differ
    // from that overlay (one made after it takes the map back towards it). H4 fix 2: the
    // compile of any overlay of the map (the shown one, and every type's file the panel found),
    // so that another type's overlay shown at the undo, a later load and the next session (the
    // record) know it too. A redo puts back a write that no overlay saw since its undo, as the
    // write itself did: H4's own write, no change (the overlay that saw it is stale since the
    // undo); it enters the time it goes back into the map
    auto& from = undone ? m_writeTimes : m_undoneWriteTimes;
    auto& to = undone ? m_undoneWriteTimes : m_writeTimes;
    if (!from.empty())
    {
      const auto written = from.back();
      from.pop_back();
      to.push_back(undone ? written : QDateTime::currentDateTime());
      const auto saw = [&](const std::optional<QDateTime>& source) {
        return source && source->isValid() && written < *source;
      };
      if (
        undone
        && (saw(m_overlaySourceTime) || std::ranges::any_of(m_headers, [&](const auto& header) {
              return saw(overlaySourceTime(header.path));
            })))
      {
        m_lastMapEdit = QDateTime::currentDateTime();
        m_lastMapEditReason =
          tr("An H4 write that a compile of this map's AAS saw was undone since");
      }
    }
  }
  // Phase 2C H4: H4's write, its undo and its redo change nothing the overlay should know
  // of; H4 fix 1: of every other modification, only one of the AAS's geometry (brushes,
  // brush entities and what holds them) makes the overlay older than the map;
  // an undo of one is a change too (the map no longer is what the overlay was compiled
  // from, or it is again: in doubt, refuse)
  if (std::exchange(m_aasGeometryChanged, false) && isModification)
  {
    if (!m_writingAreas && !aasWriteTransaction(name))
    {
      m_lastMapEdit = QDateTime::currentDateTime();
      m_lastMapEditReason = tr(
        "Brushes changed after the compile that wrote this overlay (H4's "
        "own writes aside)");
    }
    // the record follows the map: while it differs from its file (H4's writes too), a
    // session that ends without a save leaves the overlays in doubt; back at the file's
    // state (an undo to the last save) the record holds the last change's time
    const auto unsaved = m_document.map().modified();
    if (unsaved != m_unsavedGeometry || !unsaved)
    {
      writeMapEditRecord(unsaved);
    }
  }
  // H4 fix 2 (Opus C): a point entity added, moved, removed or keyed may be one the compiler
  // floods the type from: a waiting Delete whose flood-seed warning read other seeds is
  // planned again, once its transaction is done; the overlay stays current (no floor moves)
  if (
    std::exchange(m_pointEntitiesChanged, false) && isModification && m_command && m_plan
    && m_plan->floodSeeds
    && *m_plan->floodSeeds != mdl::aasFloodSeeds(m_document.map(), m_plan->type))
  {
    queueAreaPlan();
  }
  // a drag's changes are planned once, when its transaction is done
  if (std::exchange(m_planAfterTransaction, false))
  {
    queueAreaPlan();
  }
}

void AasPanel::mapNodesTouched(const std::vector<mdl::Node*>& nodes)
{
  const auto& map = m_document.map();
  if (map.worldNode().mapFormat() != mdl::MapFormat::Doom3_Valve && !m_overlay)
  {
    return;
  }

  // Phase 2C H4 fix 1: told to mapTransactionDone when the transaction ends
  if (!m_aasGeometryChanged)
  {
    m_aasGeometryChanged =
      std::ranges::any_of(nodes, [](const auto* node) { return aasGeometryNode(*node); });
  }
  // H4 fix 2: only a waiting Delete reads the flood seeds
  if (!m_pointEntitiesChanged && m_command && *m_command != AasAreaCommand::Merge)
  {
    m_pointEntitiesChanged =
      std::ranges::any_of(nodes, [](const auto* node) { return pointEntityNode(*node); });
  }
}

void AasPanel::loadMapEditTime()
{
  // Phase 2C H4 fix 1: a map as its file holds it was last changed (its AAS geometry)
  // when the record of its last save here says, if the file is still the one that save
  // wrote (else when the file was written: in doubt, every older overlay is refused)
  m_aasGeometryChanged = false;
  m_unsavedGeometry = false;
  // H4 review (Opus C): a loaded map has a new undo history
  m_writeTimes.clear();
  m_undoneWriteTimes.clear();
  m_pointEntitiesChanged = false; // H4 fix 2
  const auto& map = m_document.map();
  if (map.worldNode().mapFormat() != mdl::MapFormat::Doom3_Valve && !m_overlay)
  {
    m_lastMapEdit = QDateTime{};
    m_lastMapEditReason.clear();
    return;
  }
  if (!map.persistent())
  {
    m_lastMapEdit = QDateTime::currentDateTime();
    m_lastMapEditReason = tr("The map has not been saved or compiled");
    return;
  }
  const auto file = fileModified(map.path());
  auto settings = QSettings{};
  settings.beginGroup(MapEditRecordGroup);
  const auto key = mapEditRecordKey(map.path());
  const auto record = settings.value(key).toString().split(' ');
  if (
    record.size() != 3 || !file.isValid()
    || record[0].toLongLong() != file.toMSecsSinceEpoch())
  {
    m_lastMapEdit = file;
    m_lastMapEditReason = tr(
      "The map file was written after the compile that wrote this overlay, and this "
      "editor holds no record of what that save changed (a save here leaves one)");
    return;
  }
  if (record[2] == "1")
  {
    // a session changed the geometry and ended without saving it: any overlay compiled
    // until now may hold changes the file has not; a compile from now on is current
    // (recorded as "2": found at this time)
    m_lastMapEdit = QDateTime::currentDateTime();
    settings.setValue(
      key,
      QString{"%1 %2 2"}
        .arg(file.toMSecsSinceEpoch())
        .arg(m_lastMapEdit.toMSecsSinceEpoch()));
  }
  else
  {
    m_lastMapEdit = QDateTime::fromMSecsSinceEpoch(record[1].toLongLong());
  }
  m_lastMapEditReason =
    record[2] == "0"
      ? tr(
          "Brushes changed after the compile that wrote this overlay (H4's "
          "own writes aside)")
      : tr(
          "An editor session changed brushes of this map after its last "
          "save and ended without saving them");
}

void AasPanel::writeMapEditRecord(const bool unsaved)
{
  // Phase 2C H4 fix 1: the file's time, the geometry's last change, and whether the map's
  // geometry now differs from the file (written after a save, and when a change of the
  // geometry makes it differ or makes it the file's again): loadMapEditTime reads it in
  // the next session
  const auto& map = m_document.map();
  m_unsavedGeometry = unsaved;
  if (
    (map.worldNode().mapFormat() != mdl::MapFormat::Doom3_Valve && !m_overlay)
    || !map.persistent())
  {
    return;
  }
  const auto file = fileModified(map.path());
  auto settings = QSettings{};
  settings.beginGroup(MapEditRecordGroup);
  settings.setValue(
    mapEditRecordKey(map.path()),
    QString{"%1 %2 %3"}
      .arg(file.toMSecsSinceEpoch())
      .arg(m_lastMapEdit.isValid() ? m_lastMapEdit.toMSecsSinceEpoch() : 0)
      .arg(unsaved ? 1 : 0));
  // the oldest records beyond the limit are dropped
  auto keys = settings.childKeys();
  if (keys.size() > MapEditRecords)
  {
    const auto fileTime = [&](const QString& k) {
      return settings.value(k).toString().section(' ', 0, 0).toLongLong();
    };
    std::ranges::sort(
      keys, [&](const auto& a, const auto& b) { return fileTime(a) < fileTime(b); });
    for (qsizetype i = 0; i < keys.size() - MapEditRecords; ++i)
    {
      settings.remove(keys[i]);
    }
  }
}

std::vector<mdl::Node*> AasPanel::writeAreaCommand()
{
  if (!m_command || !m_plan)
  {
    return {};
  }
  const auto command = *m_command;
  const auto areas = m_plan->areas.size();
  auto& map = m_document.map();
  const auto stale = areaStaleReason().toStdString();
  m_writingAreas = true;
  const auto result = mdl::writeAasEditPlan(map, *m_plan, stale);
  m_writingAreas = false;
  if (!result.committed)
  {
    m_areaNote = red(tr("Nothing written: %1").arg(escaped(result.error)));
    updateAreas();
    return {};
  }
  m_lastWrite = AreaWrite{
    command,
    areas,
    m_plan->staying.size(),
    m_plan->type,
    m_overlayTime,
    m_plan->removedFloor,
    m_plan->leftFloor};
  m_writesUndone = 0; // H4 fix 1
  m_writeTimes.push_back(QDateTime::currentDateTime()); // H4 review (Opus C)
  m_undoneWriteTimes.clear();
  m_areaNote =
    tr(
      "Wrote the %1 (%2 %3) in the group \"%4\" and selected it; Undo takes it "
      "back. A compile shows the result (an AAS preview profile is the "
      "quickest); the panel then finds the selection again.")
      .arg(commandName(command, m_plan->type))
      .arg(formatCount(m_plan->brushes.size()))
      .arg(m_plan->brushes.size() == 1 ? tr("brush") : tr("brushes"))
      .arg(escaped(m_plan->groupName));
  m_command = std::nullopt;
  m_plan = std::nullopt;
  m_planGhost = nullptr;
  if (auto* renderer = m_document.aasOverlayRenderer())
  {
    renderer->setGhost(nullptr);
    notifyViews();
  }
  updateAreas();
  return result.nodes;
}

void AasPanel::resolveAreaSelection()
{
  // the note tells what the compile that wrote this file made of the selection: the same
  // file loaded again (the watcher, then Reload) keeps it, though it is resolved again
  const auto sameFile = m_resolveNoteTime && m_resolveNoteTime == m_overlayTime;
  if (!sameFile)
  {
    m_resolveNote.clear();
  }
  // the last write is told only by a newer overlay of its own type (the compile after
  // it); another type's overlay or the same file again leave it for that one; H4 fix 1:
  // and only while the write is in the map (not undone)
  const auto writeShown = m_lastWrite && m_writesUndone == 0
                          && m_lastWrite->type == m_overlay->type && m_overlayTime
                          && m_lastWrite->overlayTime
                          && *m_lastWrite->overlayTime < *m_overlayTime;
  auto* selection = currentAreaSelection();
  if (selection && !selection->empty())
  {
    const auto start = std::chrono::steady_clock::now();
    const auto report = selection->resolve(*m_overlay);
    m_resolveMilliseconds =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
        .count();
    auto parts = QStringList{};
    const auto part = [&](const size_t count, const QString& what) {
      if (count > 0)
      {
        parts << QString{"%1 %2"}.arg(formatCount(count)).arg(what);
      }
    };
    part(report.same, tr("as they were"));
    part(report.grown, tr("now part of a larger area"));
    part(report.shrunk, tr("smaller"));
    part(report.split, tr("split"));
    part(report.gone, tr("gone"));
    auto lines = QStringList{};
    // H4 fix 1: the floor first (the user's ruling), then the areas
    lines << tr(
               "In this overlay, of the selected floor (%1 u2): <b>%2 u2 removed, %3 u2 "
               "left</b>.")
               .arg(formatFloor(report.floorBefore))
               .arg(formatFloor(report.floorBefore - report.floorAfter))
               .arg(formatFloor(report.floorAfter));
    if (writeShown)
    {
      // what the last write was for
      const auto& write = *m_lastWrite;
      lines
        << (write.command == AasAreaCommand::Merge
              ? tr("The ramp was written over %1 areas (a ramp gives fewer areas only "
                   "between walls or deep drops).")
                  .arg(formatCount(write.areas))
              : tr("The %1 was to remove %2 u2 and leave %3 u2 (strips by the kept "
                   "neighbours).")
                  .arg(commandName(write.command, write.type))
                  .arg(formatFloor(write.removedFloor))
                  .arg(formatFloor(write.leftFloor)));
    }
    lines << tr("Of the %1 selected areas: %2. The selection now holds %3 %4.")
               .arg(formatCount(report.areasBefore))
               .arg(parts.join(", "))
               .arg(formatCount(report.areasAfter))
               .arg(report.areasAfter == 1 ? tr("area") : tr("areas"));
    // a few places of what moved, for Show and the eye
    auto shown = 0;
    for (const auto& mark : report.marks)
    {
      if (mark.status != mdl::AasMarkStatus::Same && shown < 3)
      {
        lines << tr("%1 (was area %2) at %3")
                   .arg(escaped(mdl::aasMarkStatusName(mark.status)))
                   .arg(mark.oldArea)
                   .arg(formatPlace(mark.place));
        ++shown;
      }
    }
    if (!sameFile)
    {
      m_resolveNote = lines.join("<br>");
      m_resolveNoteTime = m_overlayTime;
      m_areaNote.clear();
    }
  }
  if (writeShown)
  {
    m_lastWrite = std::nullopt;
  }
  if (m_command)
  {
    updateAreaPlan();
  }
  updateAreas();
}

QString AasPanel::areaText() const
{
  if (!m_overlay)
  {
    return m_areaNote;
  }
  const auto* selection = areaSelection();
  auto lines = QStringList{};
  if (!selection || selection->empty())
  {
    lines
      << (m_document.aasAreaPickMode()
            ? tr("Click an area of the AAS floor in a map view (Ctrl + click adds or "
                 "removes one; a drag selects a rectangle, Ctrl adds, Ctrl + Shift "
                 "removes)")
            : tr("Pick areas, then click AAS floor areas: Delete takes the navigation "
                 "off them, Ramp lays a monster clip ramp over them (the editor writes "
                 "brushes; a compile shows the result)"));
  }
  else
  {
    auto floor = 0.0;
    auto zmin = std::numeric_limits<float>::max();
    auto zmax = std::numeric_limits<float>::lowest();
    for (const auto& mark : selection->marks())
    {
      floor += double(mark.floorArea);
      zmin = std::min(zmin, mark.bounds.min.z());
      zmax = std::max(zmax, mark.bounds.max.z());
    }
    lines << tr("<b>%1 %2</b> of %3 selected: floor %4 u2, heights %5 to %6")
               .arg(formatCount(selection->size()))
               .arg(selection->size() == 1 ? tr("area") : tr("areas"))
               .arg(escaped(m_overlay->type))
               .arg(formatCount(uint64_t(std::llround(floor))))
               .arg(double(zmin), 0, 'f', 0)
               .arg(double(zmax), 0, 'f', 0);
  }
  // the other types' selections wait for their overlays
  auto others = QStringList{};
  for (const auto& [type, other] : m_areaSelections)
  {
    if (type != m_overlay->type && !other.empty())
    {
      others << QString{"%1 (%2)"}.arg(escaped(type)).arg(formatCount(other.size()));
    }
  }
  if (!others.isEmpty())
  {
    lines << tr("Also selected, shown with their overlays: %1").arg(others.join(", "));
  }
  if (!m_resolveNote.isEmpty())
  {
    lines << m_resolveNote;
  }
  if (!m_areaNote.isEmpty())
  {
    lines << m_areaNote;
  }
  return lines.join("<br>");
}

QString AasPanel::confirmText() const
{
  if (!m_command || !m_overlay)
  {
    return {};
  }
  if (!m_plan)
  {
    return tr("Select areas first.");
  }
  const auto& plan = *m_plan;
  auto lines = QStringList{};
  if (!plan.refusal.empty())
  {
    // nothing would be written: the reason, where, and what else the plan saw
    lines << tr("<b>%1</b> (%2 selected areas): nothing would be written.")
               .arg(commandTitle(*m_command, plan.type))
               .arg(formatCount(plan.areas.size()));
    lines << red(tr("Refused: %1%2")
                   .arg(escaped(plan.refusal))
                   .arg(
                     plan.refusalPlace
                       ? tr(" (at %1)").arg(formatPlace(*plan.refusalPlace))
                       : QString{}));
    lines << warningLines(plan.warnings);
    return lines.join("<br>");
  }
  const auto brushes = tr("%1 %2")
                         .arg(formatCount(plan.brushes.size()))
                         .arg(plan.brushes.size() == 1 ? tr("brush") : tr("brushes"));
  const auto group = escaped(plan.groupName);
  switch (plan.kind)
  {
  case mdl::AasEditKind::DeleteType:
    lines << tr(
               "<b>Delete for %1</b>: %2 of %3 in a %4 with %5 \"%1\", in the new group "
               "\"%6\". No other type reads it.")
               .arg(escaped(plan.type))
               .arg(brushes)
               .arg(escaped(plan.material))
               .arg(escaped(plan.classname))
               .arg(escaped(mdl::AasTypesKey))
               .arg(group);
    break;
  case mdl::AasEditKind::DeleteAll:
    lines << tr("<b>Delete for all types</b>: %1 of %2 in the new group \"%3\".")
               .arg(brushes)
               .arg(escaped(plan.material))
               .arg(group);
    break;
  case mdl::AasEditKind::Merge:
    // H4 fix 1: the ramp (the user's name), and what it does to the areas (A's line)
    lines << tr(
               "<b>%1</b>: %2 of %3 in the new group \"%4\"; monsters collide with it in "
               "the game.")
               .arg(commandTitle(AasAreaCommand::Merge, plan.type))
               .arg(brushes)
               .arg(escaped(plan.material))
               .arg(group);
    lines << escaped(mdl::AasRampAreasNote) + ".";
    break;
  }
  if (plan.kind == mdl::AasEditKind::Merge)
  {
    lines << tr("Monsters walk on its top over the %1 selected areas (%2 u2)%3.")
               .arg(formatCount(plan.areas.size()))
               .arg(formatFloor(plan.selectedFloor))
               .arg(
                 plan.neighbourAreas > 0
                   ? tr("; the hull also takes %1 areas you did not select (%2 u2)")
                       .arg(formatCount(plan.neighbourAreas))
                       .arg(formatFloor(plan.neighbourFloor))
                   : QString{});
    const auto liftLine = tr("Its top lies up to %1 u above the real floor, at %2.")
                            .arg(double(plan.lift), 0, 'f', 1)
                            .arg(formatPlace(plan.liftPlace));
    // above the warning height in red (the plan's warnings say more)
    lines << (plan.lift > mdl::AasEditOptions{}.liftWarning ? red(liftLine) : liftLine);
  }
  else
  {
    // H4 fix 1: the floor first (the user's ruling): what the brushes remove and leave
    // of the selected floor; then the areas: a staying area keeps a floor no brush can
    // take (its warning says why and where)
    lines << tr(
               "The next compile should remove <b>%1 u2</b> of the selected floor (%2 "
               "u2) and leave <b>%3 u2</b> (strips by the kept neighbours).")
               .arg(formatFloor(plan.removedFloor))
               .arg(formatFloor(plan.selectedFloor))
               .arg(formatFloor(plan.leftFloor));
    lines << tr("Areas: %1 selected%2%3.")
               .arg(formatCount(plan.areas.size()))
               .arg(
                 plan.staying.empty() ? QString{}
                                      : tr("; %1 keep a floor (areas %2)")
                                          .arg(formatCount(plan.staying.size()))
                                          .arg(areaList(plan.staying)))
               .arg(
                 plan.neighbourAreas > 0
                   ? tr("; the brushes also reach %1 other areas (%2 u2 of floor)")
                       .arg(formatCount(plan.neighbourAreas))
                       .arg(formatFloor(plan.neighbourFloor))
                   : QString{});
  }
  for (const auto& effect : plan.otherTypes)
  {
    lines << escaped(effect.text);
  }
  lines << warningLines(plan.warnings);
  if (const auto problem = mdl::aasEditWriteProblem(m_document.map()))
  {
    lines << red(tr("Cannot write now: %1").arg(escaped(*problem)));
  }
  else if (const auto stale = areaStaleReason(); !stale.isEmpty())
  {
    lines << red(tr("%1: compile again (an AAS preview profile is the quickest); the "
                    "selection is found again in the new overlay.")
                   .arg(stale));
  }
  else
  {
    lines << tr("Write adds them in one undo step and selects the group.");
  }
  return lines.join("<br>");
}

double AasPanel::areaPlanMilliseconds() const
{
  return m_planMilliseconds;
}

double AasPanel::areaResolveMilliseconds() const
{
  return m_resolveMilliseconds;
}

void AasPanel::updateAreas()
{
  if (!m_areaLabel)
  {
    return;
  }
  const auto areas = selectedAreas();
  const auto any = !areas.empty();
  m_pickAreasButton->setEnabled(m_overlay != nullptr);
  m_clearAreasButton->setEnabled(any);
  m_showAreasButton->setEnabled(any);
  m_deleteTypeButton->setText(
    m_overlay ? tr("Delete for %1").arg(QString::fromStdString(m_overlay->type))
              : tr("Delete"));
  m_deleteTypeButton->setEnabled(any);
  m_deleteAllButton->setEnabled(any);
  m_mergeButton->setEnabled(any);
  m_previewCheck->setEnabled(m_overlay != nullptr);

  const auto text = areaText();
  m_areaLabel->setText(text);
  m_areaLabel->setVisible(!text.isEmpty());
  m_confirmBox->setVisible(m_command.has_value());
  m_confirmLabel->setText(confirmText());
  m_writeButton->setEnabled(
    m_command && m_plan && m_plan->refusal.empty() && !m_plan->brushes.empty()
    && !mdl::aasEditWriteProblem(m_document.map()) && areaStaleReason().isEmpty());

  if (auto* renderer = m_document.aasOverlayRenderer();
      renderer && renderer->selectedAreas() != areas)
  {
    renderer->setSelectedAreas(areas);
    notifyViews();
  }
}

} // namespace tb::ui
