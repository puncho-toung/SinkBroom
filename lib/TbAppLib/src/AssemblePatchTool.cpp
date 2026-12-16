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

#include "ui/AssemblePatchTool.h"

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Patches.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchNode.h"
#include "mdl/PatchPrimitives.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/PatchRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "render/SelectionBoundsRenderer.h"
#include "ui/DrawShapeToolExtensionKind.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "kd/ranges/as_rvalue_view.h"
#include "kd/ranges/to.h"
#include "kd/result.h"

#include <fmt/format.h>

#include <algorithm>
#include <ranges>

namespace tb::ui
{
namespace
{

std::optional<DrawShapeToolExtensionKind> toExtensionKind(const PatchShapeKind kind)
{
  switch (kind)
  {
  case PatchShapeKind::Cuboid:
    return DrawShapeToolExtensionKind::Cuboid;
  case PatchShapeKind::Stairs:
    return DrawShapeToolExtensionKind::Stairs;
  case PatchShapeKind::Arch:
    return DrawShapeToolExtensionKind::Arch;
  case PatchShapeKind::Cylinder:
    return DrawShapeToolExtensionKind::Cylinder;
  case PatchShapeKind::Cone:
    return DrawShapeToolExtensionKind::Cone;
  case PatchShapeKind::UvSphere:
    return DrawShapeToolExtensionKind::UvSphere;
  case PatchShapeKind::IcoSphere:
    return DrawShapeToolExtensionKind::IcoSphere;
  case PatchShapeKind::QuadSphere:
    return DrawShapeToolExtensionKind::QuadSphere;
  case PatchShapeKind::Freeform:
  case PatchShapeKind::Sheet:
    return std::nullopt;
  }
  return std::nullopt;
}

} // namespace

AssemblePatchTool::AssemblePatchTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
  , m_extensionManager{document}
  , m_polyhedron{std::make_unique<mdl::Polyhedron3>()}
  , m_patchRenderer{
      std::make_unique<render::PatchRenderer>(document.map().editorContext())}
{
  m_notifierConnection += m_extensionManager.applyParametersNotifier.connect([this]() {
    applyShapeToSelection();
  });
  m_notifierConnection +=
    m_extensionManager.parameters().parametersDidChangeNotifier.connect([this]() {
      if (m_pendingShapeVolume)
      {
        updateShapePreview(
          m_pendingShapeVolume->currentBounds, m_pendingShapeVolume->sheetAxis);
        refreshViews();
      }
    });
}

AssemblePatchTool::~AssemblePatchTool()
{
  clearPreview();
}

MapDocument& AssemblePatchTool::document()
{
  return m_document;
}

const MapDocument& AssemblePatchTool::document() const
{
  return m_document;
}

const mdl::Grid& AssemblePatchTool::grid() const
{
  return m_document.map().grid();
}

PatchShapeKind AssemblePatchTool::shapeKind() const
{
  return m_shapeKind;
}

void AssemblePatchTool::setShapeKind(const PatchShapeKind kind)
{
  if (m_shapeKind == kind)
  {
    return;
  }

  m_shapeKind = kind;
  m_pendingShapeVolume.reset();
  if (const auto extKind = toExtensionKind(kind))
  {
    m_extensionManager.setCurrentExtensionIndex(static_cast<size_t>(*extKind));
  }
  clearHistory();
  updatePolyhedron(mdl::Polyhedron3{});
  modeDidChangeNotifier();
  refreshViews();
}

size_t AssemblePatchTool::pointRowCount() const
{
  return m_pointRowCount;
}

void AssemblePatchTool::setPointRowCount(const size_t rows)
{
  const size_t normalized = mdl::normalizePatchGridSize(rows);
  if (m_pointRowCount != normalized)
  {
    m_pointRowCount = normalized;
    if (m_pendingShapeVolume)
    {
      updateShapePreview(
        m_pendingShapeVolume->currentBounds, m_pendingShapeVolume->sheetAxis);
    }
    modeDidChangeNotifier();
    refreshViews();
  }
}

size_t AssemblePatchTool::pointColumnCount() const
{
  return m_pointColumnCount;
}

void AssemblePatchTool::setPointColumnCount(const size_t cols)
{
  const size_t normalized = mdl::normalizePatchGridSize(cols);
  if (m_pointColumnCount != normalized)
  {
    m_pointColumnCount = normalized;
    if (m_pendingShapeVolume)
    {
      updateShapePreview(
        m_pendingShapeVolume->currentBounds, m_pendingShapeVolume->sheetAxis);
    }
    modeDidChangeNotifier();
    refreshViews();
  }
}

void AssemblePatchTool::setPointGridSize(const size_t rows, const size_t cols)
{
  const size_t normRows = mdl::normalizePatchGridSize(rows);
  const size_t normCols = mdl::normalizePatchGridSize(cols);
  if (m_pointRowCount != normRows || m_pointColumnCount != normCols)
  {
    m_pointRowCount = normRows;
    m_pointColumnCount = normCols;
    if (m_pendingShapeVolume)
    {
      updateShapePreview(
        m_pendingShapeVolume->currentBounds, m_pendingShapeVolume->sheetAxis);
    }
    modeDidChangeNotifier();
    refreshViews();
  }
}

bool AssemblePatchTool::groupCreatedPatches() const
{
  return m_groupCreatedPatches;
}

void AssemblePatchTool::setGroupCreatedPatches(const bool group)
{
  if (m_groupCreatedPatches != group)
  {
    m_groupCreatedPatches = group;
    modeDidChangeNotifier();
  }
}

DrawShapeToolExtensionManager& AssemblePatchTool::extensionManager()
{
  return m_extensionManager;
}

const DrawShapeToolExtensionManager& AssemblePatchTool::extensionManager() const
{
  return m_extensionManager;
}

const mdl::Polyhedron3& AssemblePatchTool::polyhedron() const
{
  return *m_polyhedron;
}

bool AssemblePatchTool::hasPreviewPatches() const
{
  return !m_previewPatches.empty();
}

const std::vector<std::unique_ptr<mdl::PatchNode>>& AssemblePatchTool::previewPatches()
  const
{
  return m_previewPatches;
}

void AssemblePatchTool::clearPreview()
{
  m_patchRenderer->clear();
  m_previewPatches.clear();
}

void AssemblePatchTool::setPreviewPatches(std::vector<mdl::BezierPatch> patches)
{
  clearPreview();
  m_previewPatches.reserve(patches.size());
  for (auto& patch : patches)
  {
    auto node = std::make_unique<mdl::PatchNode>(std::move(patch));
    m_patchRenderer->addPatch(*node);
    m_previewPatches.push_back(std::move(node));
  }
}

void AssemblePatchTool::updatePolyhedron(const mdl::Polyhedron3& polyhedron)
{
  *m_polyhedron = polyhedron;
  if (m_polyhedron->closed())
  {
    const auto& map = m_document.map();
    const auto builder = mdl::BrushBuilder{
      map.worldNode().mapFormat(),
      map.worldBounds(),
      map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
      map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

    builder.createBrush(*m_polyhedron, map.currentMaterialName())
      | kdl::transform([&](auto brush) {
          setPreviewPatches(mdl::createPatchesFromBrushes(
            {brush}, m_pointRowCount, m_pointColumnCount));
        })
      | kdl::transform_error([&](auto e) {
          clearPreview();
          m_document.logger().error() << "Could not update patch preview: " << e.msg;
        });
  }
  else
  {
    clearPreview();
  }
  refreshViews();
}

void AssemblePatchTool::commitPolyhedronChange(
  const mdl::Polyhedron3& previousPolyhedron,
  const mdl::Polyhedron3& newPolyhedron,
  std::string actionName)
{
  updatePolyhedron(newPolyhedron);
  if (previousPolyhedron == newPolyhedron)
  {
    return;
  }

  m_undoStack.push_back(HistoryEntry{std::move(actionName), previousPolyhedron});
  m_redoStack.clear();
  refreshViews();
  undoStateDidChangeNotifier();
}

Result<std::vector<mdl::BezierPatch>> AssemblePatchTool::buildPatchesForKind(
  const PatchShapeKind kind,
  const vm::bbox3d& bounds,
  const vm::axis::type sheetAxis,
  const std::string& materialOverride) const
{
  const auto& map = m_document.map();
  const auto materialName =
    !materialOverride.empty() ? materialOverride : map.currentMaterialName();
  const auto& params = m_extensionManager.parameters();

  switch (kind)
  {
  case PatchShapeKind::Freeform:
  case PatchShapeKind::Cuboid:
    return mdl::createPatchCuboid(
      bounds, m_pointRowCount, m_pointColumnCount, materialName);
  case PatchShapeKind::Sheet:
    return mdl::createPatchSheet(
      bounds, sheetAxis, m_pointRowCount, m_pointColumnCount, materialName);
  case PatchShapeKind::Cylinder:
    return mdl::createPatchCylinder(
      bounds,
      params.axis(),
      m_pointRowCount,
      m_pointColumnCount,
      params.hollow(),
      params.thickness(),
      materialName);
  case PatchShapeKind::Cone:
    return mdl::createPatchCone(
      bounds, params.axis(), m_pointRowCount, m_pointColumnCount, materialName);
  case PatchShapeKind::Arch:
    return mdl::createPatchArch(
      bounds,
      params.axis(),
      m_pointRowCount,
      m_pointColumnCount,
      params.thickness(),
      params.createSpandrel(),
      materialName);
  case PatchShapeKind::UvSphere:
    return mdl::createPatchUvSphere(
      bounds, params.axis(), m_pointRowCount, m_pointColumnCount, materialName);
  case PatchShapeKind::QuadSphere:
    return mdl::createPatchQuadSphere(
      bounds, m_pointRowCount, m_pointColumnCount, materialName);
  case PatchShapeKind::Stairs:
  case PatchShapeKind::IcoSphere: {
    const auto extKind = toExtensionKind(kind);
    if (!extKind)
    {
      return Error{"Unsupported patch extension"};
    }
    const auto* ext = m_extensionManager.extensions()[static_cast<size_t>(*extKind)];
    return ext->createBrushes(bounds, params)
           | kdl::transform([&](const std::vector<mdl::Brush>& brushes) {
               auto patches = mdl::createPatchesFromBrushes(
                 brushes, m_pointRowCount, m_pointColumnCount);
               if (!materialOverride.empty())
               {
                 for (auto& patch : patches)
                 {
                   if (patch.materialName().empty())
                   {
                     patch.setMaterialName(materialOverride);
                   }
                 }
               }
               return patches;
             });
  }
  }
  return Error{"Unknown patch shape kind"};
}

void AssemblePatchTool::updateShapePreview(
  const vm::bbox3d& bounds, const std::optional<vm::axis::type> sheetAxis)
{
  const auto effAxis = sheetAxis.value_or(m_extensionManager.parameters().axis());
  buildPatchesForKind(m_shapeKind, bounds, effAxis)
    | kdl::transform([&](auto patches) { setPreviewPatches(std::move(patches)); })
    | kdl::transform_error([&](auto e) {
        clearPreview();
        m_document.logger().error() << "Could not update patch shape: " << e;
      });
}

std::string AssemblePatchTool::currentShapeName() const
{
  switch (m_shapeKind)
  {
  case PatchShapeKind::Freeform:
    return "Patch";
  case PatchShapeKind::Sheet:
    return "Patch Sheet";
  case PatchShapeKind::Cuboid:
    return "Patch Cuboid";
  case PatchShapeKind::Stairs:
    return "Patch Stairs";
  case PatchShapeKind::Arch:
    return "Patch Arch";
  case PatchShapeKind::Cylinder:
    return "Patch Cylinder";
  case PatchShapeKind::Cone:
    return "Patch Cone";
  case PatchShapeKind::UvSphere:
    return "Patch UV Sphere";
  case PatchShapeKind::IcoSphere:
    return "Patch IcoSphere";
  case PatchShapeKind::QuadSphere:
    return "Patch Quad Sphere";
  }
  return "Patch";
}

std::optional<std::string> AssemblePatchTool::groupNameForCreatedPatches() const
{
  return (m_shapeKind != PatchShapeKind::Freeform && m_groupCreatedPatches)
           ? std::optional{currentShapeName()}
           : std::nullopt;
}

bool AssemblePatchTool::hasPendingShapeVolume() const
{
  return m_pendingShapeVolume.has_value();
}

const std::optional<ShapeVolumeDraft>& AssemblePatchTool::pendingShapeVolume() const
{
  return m_pendingShapeVolume;
}

void AssemblePatchTool::beginShapeVolumeExtrusion(ShapeVolumeDraft draft)
{
  m_pendingShapeVolume = std::move(draft);
  updateShapePreview(
    m_pendingShapeVolume->currentBounds, m_pendingShapeVolume->sheetAxis);
}

bool AssemblePatchTool::updateShapeVolumeExtrusion(
  const InputState& inputState, const bool forceTrack)
{
  if (!m_pendingShapeVolume)
  {
    return false;
  }
  if (!updateShapeVolumeDraftFromInput(
        *m_pendingShapeVolume,
        inputState,
        grid(),
        m_document.map().worldBounds(),
        forceTrack))
  {
    return false;
  }
  updateShapePreview(
    m_pendingShapeVolume->currentBounds, m_pendingShapeVolume->sheetAxis);
  return true;
}

bool AssemblePatchTool::commitPendingShapeVolume()
{
  if (!m_pendingShapeVolume)
  {
    return false;
  }
  const auto bounds = m_pendingShapeVolume->currentBounds;
  const auto sheetAxis = m_pendingShapeVolume->sheetAxis;
  m_pendingShapeVolume.reset();
  if (!hasPreviewPatches())
  {
    updateShapePreview(bounds, sheetAxis);
  }
  return createPatches(groupNameForCreatedPatches());
}

bool AssemblePatchTool::cancelPendingShapeVolume()
{
  if (!m_pendingShapeVolume)
  {
    return false;
  }
  m_pendingShapeVolume.reset();
  clearPreview();
  refreshViews();
  return true;
}

void AssemblePatchTool::handleShapeVolumeMouseDown(const InputState& inputState)
{
  if (m_pendingShapeVolume)
  {
    noteShapeVolumeMouseDown(*m_pendingShapeVolume, inputState);
  }
}

bool AssemblePatchTool::handleShapeVolumeMouseUp(const InputState& inputState)
{
  if (m_pendingShapeVolume && consumeShapeVolumeMouseUp(*m_pendingShapeVolume, inputState))
  {
    return commitPendingShapeVolume();
  }
  return false;
}

bool AssemblePatchTool::handleShapeVolumeMouseClick(const InputState& inputState)
{
  if (!m_pendingShapeVolume)
  {
    return false;
  }
  if (inputState.mouseButtonsDown(MouseButtons::Left))
  {
    if (canCommitShapeVolumeOnClick(*m_pendingShapeVolume, inputState))
    {
      commitPendingShapeVolume();
    }
    return true;
  }
  if (inputState.mouseButtonsDown(MouseButtons::Right))
  {
    cancelPendingShapeVolume();
    return true;
  }
  return false;
}

bool AssemblePatchTool::handleShapeVolumeMouseDoubleClick(const InputState& inputState)
{
  return handleShapeVolumeMouseClick(inputState);
}

bool AssemblePatchTool::canStartShapeVolumeDrag() const
{
  return m_pendingShapeVolume.has_value() && m_pendingShapeVolume->stage1Released;
}

bool AssemblePatchTool::createPatches(std::optional<std::string> groupName)
{
  m_pendingShapeVolume.reset();
  if (m_previewPatches.empty())
  {
    return false;
  }

  auto nodesToAdd =
    m_previewPatches | kdl::views::as_rvalue
    | std::views::transform([](auto node) { return static_cast<mdl::Node*>(node.release()); })
    | kdl::ranges::to<std::vector<mdl::Node*>>();
  clearPreview();
  clearHistory();
  *m_polyhedron = mdl::Polyhedron3{};

  auto& map = m_document.map();
  auto transaction = mdl::Transaction{map, "Create Patch"};
  mdl::deselectAll(map);
  auto addedNodes = mdl::addNodes(map, {{&mdl::parentForNodes(map), nodesToAdd}});
  mdl::selectNodes(map, addedNodes);
  if (groupName && addedNodes.size() > 1u)
  {
    mdl::groupSelectedNodes(map, *groupName);
  }
  const bool ok = transaction.commit();

  modeDidChangeNotifier();
  refreshViews();
  return ok;
}

bool AssemblePatchTool::createFlatPatchesFromPolyhedron()
{
  if (m_previewPatches.empty() && m_polyhedron->polygon() && !m_polyhedron->faces().empty())
  {
    const auto* face = m_polyhedron->faces().front();
    const auto mat = m_document.map().currentMaterialName();
    bool built = false;
    mdl::createPatchFromPolygon(
      face->vertexPositions(), face->normal(), m_pointRowCount, m_pointColumnCount, mat)
      | kdl::transform([&](auto patches) {
          setPreviewPatches(std::move(patches));
          built = true;
        })
      | kdl::transform_error([](const Error&) {});
    if (!built)
    {
      return false;
    }
  }

  return createPatches(groupNameForCreatedPatches());
}

bool AssemblePatchTool::applyShapeToSelection()
{
  auto& map = m_document.map();
  if (m_shapeKind == PatchShapeKind::Freeform)
  {
    if (!map.selection().hasAnyBrushFaces())
    {
      return false;
    }
    mdl::convertSelectionToPatches(map, m_pointRowCount, m_pointColumnCount);
    refreshViews();
    return true;
  }

  if (!map.selection().hasNodes())
  {
    return false;
  }

  const auto selectionBounds = map.selectionBounds();
  if (!selectionBounds)
  {
    return false;
  }

  PatchShapeKind applyKind = m_shapeKind;
  vm::axis::type sheetAxis = m_extensionManager.parameters().axis();
  if (applyKind == PatchShapeKind::Freeform)
  {
    const auto sz = selectionBounds->size();
    if (sz.x() <= 1e-4)
    {
      applyKind = PatchShapeKind::Sheet;
      sheetAxis = vm::axis::x;
    }
    else if (sz.y() <= 1e-4)
    {
      applyKind = PatchShapeKind::Sheet;
      sheetAxis = vm::axis::y;
    }
    else if (sz.z() <= 1e-4)
    {
      applyKind = PatchShapeKind::Sheet;
      sheetAxis = vm::axis::z;
    }
    else
    {
      applyKind = PatchShapeKind::Cuboid;
    }
  }

  std::string material = map.currentMaterialName();
  if (material.empty())
  {
    const auto& sel = map.selection();
    if (!sel.brushes.empty() && !sel.brushes.front()->brush().faces().empty())
    {
      material = sel.brushes.front()->brush().faces().front().materialName();
    }
    else if (!sel.allBrushes().empty() && !sel.allBrushes().front()->brush().faces().empty())
    {
      material = sel.allBrushes().front()->brush().faces().front().materialName();
    }
    else if (!sel.patches.empty())
    {
      material = sel.patches.front()->patch().materialName();
    }
  }

  bool ok = false;
  buildPatchesForKind(applyKind, *selectionBounds, sheetAxis, material)
    | kdl::transform([&](auto patches) {
        std::vector<mdl::Node*> nodesToAdd;
        nodesToAdd.reserve(patches.size());
        for (auto& patch : patches)
        {
          nodesToAdd.push_back(
            std::make_unique<mdl::PatchNode>(std::move(patch)).release());
        }

        auto transaction = mdl::Transaction{map, "Apply Patch Shape"};
        mdl::removeSelectedNodes(map);
        const auto addedNodes = mdl::addNodes(map, {{&mdl::parentForNodes(map), nodesToAdd}});
        mdl::selectNodes(map, addedNodes);
        if (m_groupCreatedPatches && addedNodes.size() > 1u)
        {
          mdl::groupSelectedNodes(map, currentShapeName());
        }
        ok = transaction.commit();
      })
    | kdl::transform_error([&](auto e) {
        m_document.logger().error() << "Could not apply patch shape: " << e;
      });

  if (ok)
  {
    refreshViews();
  }
  return ok;
}

bool AssemblePatchTool::canUndo() const
{
  return !m_undoStack.empty();
}

bool AssemblePatchTool::canRedo() const
{
  return !m_redoStack.empty();
}

const std::string* AssemblePatchTool::undoName() const
{
  return m_undoStack.empty() ? nullptr : &m_undoStack.back().name;
}

const std::string* AssemblePatchTool::redoName() const
{
  return m_redoStack.empty() ? nullptr : &m_redoStack.back().name;
}

bool AssemblePatchTool::undo()
{
  if (m_undoStack.empty())
  {
    return false;
  }

  auto entry = std::move(m_undoStack.back());
  m_undoStack.pop_back();
  m_redoStack.push_back(HistoryEntry{entry.name, *m_polyhedron});

  updatePolyhedron(entry.polyhedron);
  undoStateDidChangeNotifier();
  return true;
}

bool AssemblePatchTool::redo()
{
  if (m_redoStack.empty())
  {
    return false;
  }

  auto entry = std::move(m_redoStack.back());
  m_redoStack.pop_back();
  m_undoStack.push_back(HistoryEntry{entry.name, *m_polyhedron});

  updatePolyhedron(entry.polyhedron);
  undoStateDidChangeNotifier();
  return true;
}

void AssemblePatchTool::clearHistory()
{
  const bool hadHistory = !m_undoStack.empty() || !m_redoStack.empty();
  m_undoStack.clear();
  m_redoStack.clear();
  if (hadHistory)
  {
    undoStateDidChangeNotifier();
  }
}

void AssemblePatchTool::clearRedoHistory()
{
  if (!m_redoStack.empty())
  {
    m_redoStack.clear();
    undoStateDidChangeNotifier();
  }
}

bool AssemblePatchTool::doActivate()
{
  m_pendingShapeVolume.reset();
  clearHistory();
  updatePolyhedron(mdl::Polyhedron3{});
  return true;
}

bool AssemblePatchTool::doDeactivate()
{
  m_pendingShapeVolume.reset();
  clearHistory();
  updatePolyhedron(mdl::Polyhedron3{});
  return true;
}

void AssemblePatchTool::render(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const std::optional<vm::ray3d>& pickRay,
  const bool shiftDown) const
{
  if (!m_previewPatches.empty())
  {
    m_patchRenderer->setDefaultColor(pref(Preferences::FaceColor));
    m_patchRenderer->setEdgeColor(pref(Preferences::SelectedEdgeColor));
    m_patchRenderer->setShowEdges(true);
    m_patchRenderer->setShowOccludedEdges(true);
    m_patchRenderer->setOccludedEdgeColor(RgbaF{
      pref(Preferences::SelectedEdgeColor).to<RgbF>(),
      pref(Preferences::OccludedSelectedEdgeAlpha)});
    m_patchRenderer->setTint(true);
    m_patchRenderer->setTintColor(pref(Preferences::SelectedFaceColor));
    m_patchRenderer->setForceTransparent(true);
    m_patchRenderer->setTransparencyAlpha(0.7f);
    m_patchRenderer->renderOpaque(renderContext, renderBatch);
    m_patchRenderer->renderTransparent(renderContext, renderBatch);

    const auto bounds = vm::bbox3d::build(
      m_previewPatches | std::views::transform([](const auto& p) {
        return p->logicalBounds();
      }));
    if (bounds)
    {
      auto boundsRenderer = render::SelectionBoundsRenderer{*bounds};
      boundsRenderer.render(renderContext, renderBatch);
    }
  }

  if (m_pendingShapeVolume)
  {
    renderShapeVolumeOverlay(
      *m_pendingShapeVolume, currentShapeName(), renderContext, renderBatch);
  }

  if (m_polyhedron->empty())
  {
    return;
  }

  auto renderService = render::RenderService{renderContext, renderBatch};
  renderService.setForegroundColor(pref(Preferences::HandleColor));
  renderService.setLineWidth(2.0f);

  for (const auto* edge : m_polyhedron->edges())
  {
    renderService.renderLine(
      vm::vec3f{edge->firstVertex()->position()},
      vm::vec3f{edge->secondVertex()->position()});
  }
  for (const auto* vertex : m_polyhedron->vertices())
  {
    renderService.renderHandle(vm::vec3f{vertex->position()});
  }

  if (m_polyhedron->polygon() && shiftDown && pickRay)
  {
    if (m_polyhedron->pickFace(*pickRay))
    {
      const auto* face = m_polyhedron->faces().front();
      auto pos3f = face->vertexPositions()
                   | std::views::transform([](const auto& pos) { return vm::vec3f{pos}; })
                   | kdl::ranges::to<std::vector>();

      renderService.setForegroundColor(
        RgbaF{pref(Preferences::HandleColor).to<RgbF>(), 0.5f});
      renderService.renderFilledPolygon(pos3f);

      std::ranges::reverse(pos3f);
      renderService.renderFilledPolygon(pos3f);
    }
  }

  renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
  renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
  if (m_polyhedron->polygon())
  {
    renderService.renderHeadsUp(fmt::format(
      "Patch Shape: {} vertices ({}x{}) | Shift+Drag: Extrude, Enter: Flat Patch",
      m_polyhedron->vertexCount(),
      m_pointRowCount,
      m_pointColumnCount));
  }
  else
  {
    renderService.renderHeadsUp(fmt::format(
      "Patch Shape: {} vertices ({}x{}) | Click to add vertices",
      m_polyhedron->vertexCount(),
      m_pointRowCount,
      m_pointColumnCount));
  }
}

} // namespace tb::ui
