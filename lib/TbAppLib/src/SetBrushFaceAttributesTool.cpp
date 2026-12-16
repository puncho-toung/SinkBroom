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

#include "ui/SetBrushFaceAttributesTool.h"

#include "gl/MaterialManager.h"
#include "mdl/ApplyAndSwap.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/GroupNode.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/HotspotFitter.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/LinkedGroupUtils.h"
#include "mdl/Map.h"
#include "mdl/Map_Brushes.h"
#include "mdl/Map_Hotspots.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Patches.h"
#include "mdl/Map_Picking.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/PatchNode.h"
#include "mdl/PatchUv.h"
#include "mdl/PickResult.h"
#include "mdl/Transaction.h"
#include "mdl/TransactionScope.h"
#include "mdl/UpdateBrushFaceAttributes.h"
#include "mdl/UvCoordSystem.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "kd/contracts.h"
#include "kd/overload.h"
#include "kd/string_compare.h"

#include "vm/mat.h"
#include "vm/mat_ext.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace tb::ui
{

static const std::string TransferFaceAttributesTransactionName =
  "Transfer Face Attributes";
static const std::string PaintMaterialTransactionName = "Paint Material";
static const std::string PaintHotspotSheetTransactionName = "Paint Hotspot Sheet";

SetBrushFaceAttributesTool::SetBrushFaceAttributesTool(MapDocument& document)
  : ToolController{}
  , Tool{true}
  , m_document{document}
{
}

Tool& SetBrushFaceAttributesTool::tool()
{
  return *this;
}

const Tool& SetBrushFaceAttributesTool::tool() const
{
  return *this;
}

bool SetBrushFaceAttributesTool::mouseClick(const InputState& inputState)
{
  if (canCopyAttributesFromSelection(inputState))
  {
    m_lastClickPaint.reset();
    copyAttributesFromSelection(inputState, false);
    return true;
  }

  if (canPaintArmed(inputState))
  {
    paintArmed(inputState, false);
    return true;
  }

  m_lastClickPaint.reset();
  return false;
}

bool SetBrushFaceAttributesTool::mouseDoubleClick(const InputState& inputState)
{
  if (canCopyAttributesFromSelection(inputState))
  {
    m_lastClickPaint.reset();
    using namespace mdl::HitFilters;
    const auto& hit = inputState.pickResult().first(
      type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType));
    if (hit.type() == mdl::PatchNode::PatchHitType)
    {
      return true;
    }

    auto& map = m_document.map();

    // The typical use case is, mouseClick() previously copied the selected attributes to
    // the clicked face, and now the second click has arrived so we're about to copy the
    // selected attributes to the whole brush. To make undo/redo more intuitivie, undo the
    // application to the single face now, so that if the double click is later
    // undone/redone, it appears as one atomic action.

    // The last click may not have been handled by this tool, see:
    // https://github.com/TrenchBroom/TrenchBroom/issues/3332
    if (const auto* undoCommandName = map.undoCommandName();
        undoCommandName && *undoCommandName == TransferFaceAttributesTransactionName)
    {
      const auto savedInputState = inputState;
      map.undoCommand();

      auto targetInputState = savedInputState;
      if (!vm::is_zero(savedInputState.pickRay().direction, vm::Cd::almost_zero()))
      {
        auto pickResult = mdl::PickResult::byDistance();
        mdl::pick(map, savedInputState.pickRay(), pickResult);
        targetInputState.setPickResult(std::move(pickResult));
      }

      if (canCopyAttributesFromSelection(targetInputState))
      {
        copyAttributesFromSelection(targetInputState, true);
        return true;
      }
    }

    return false;
  }

  if (canPaintArmed(inputState))
  {
    return paintDoubleClick(inputState);
  }

  m_lastClickPaint.reset();
  return false;
}

namespace
{

bool copyMaterialOnlyModifiersDown(const InputState& inputState)
{
  return inputState.modifierKeys() == (ModifierKeys::Alt | ModifierKeys::CtrlCmd);
}

bool copyMaterialAttribsProjectionModifiersDown(const InputState& inputState)
{
  return inputState.modifierKeys() == (ModifierKeys::Alt);
}

bool copyMaterialAttribsRotationModifiersDown(const InputState& inputState)
{
  return inputState.modifierKeys() == (ModifierKeys::Alt | ModifierKeys::Shift);
}

/**
 * Checks the mouse state. The requirements are the same whether this is a click, a double
 * click, or a drag.
 */
bool applies(const InputState& inputState)
{
  const auto materialOnly = copyMaterialOnlyModifiersDown(inputState);
  const auto projection = copyMaterialAttribsProjectionModifiersDown(inputState);
  const auto rotation = copyMaterialAttribsRotationModifiersDown(inputState);

  return inputState.mouseButtonsPressed(MouseButtons::Left)
         && (materialOnly || projection || rotation);
}

bool appliesForArmedPaint(const InputState& inputState)
{
  const auto materialOnly = copyMaterialOnlyModifiersDown(inputState);
  const auto projection = copyMaterialAttribsProjectionModifiersDown(inputState);

  return inputState.mouseButtonsPressed(MouseButtons::Left)
         && (materialOnly || projection);
}

size_t findClosestFace(const mdl::Brush& brush, const vm::vec3d& normal)
{
  size_t best = 0;
  for (size_t i = 1; i < brush.faceCount(); ++i)
  {
    const auto& bestFace = brush.face(best);
    const auto& face = brush.face(i);
    if (vm::dot(face.normal(), normal) > vm::dot(bestFace.normal(), normal))
    {
      best = i;
    }
  }
  return best;
}

/**
 * If the source face and the target face are in different linked groups with identical
 * link IDs, then applying a change to the target face will lead to the group containing
 * the source face to be deleted and replaced by the replicated group that contained the
 * target face. We want to avoid this.
 *
 * Instead, we want to find a face in the same group that contains the source face to
 * which we can apply the change, and achieve the same effect. For this, the new target
 * face must be linked to the old target face.
 *
 * Nested linked groups further complicate matters. We must make sure that we select the
 * innermost containing linked groups for both the old and new targets!
 */
std::optional<mdl::BrushFaceHandle> selectTargetFaceHandleForLinkedGroups(
  mdl::GroupNode& containingSourceGroupNode,
  const mdl::BrushFaceHandle& sourceFaceHandle,
  const mdl::BrushFaceHandle& oldTargetFaceHandle)
{
  const auto& sourceBrushNode = *sourceFaceHandle.node();
  const auto& oldTargetBrushNode = *oldTargetFaceHandle.node();

  // The target is already in the same linked group as the source
  if (containingSourceGroupNode.isAncestorOf(oldTargetBrushNode))
  {
    return oldTargetFaceHandle;
  }

  const auto linkedTargetBrushNodesInSourceGroup =
    mdl::collectLinkedNodes({&containingSourceGroupNode}, oldTargetBrushNode);

  if (linkedTargetBrushNodesInSourceGroup.empty())
  {
    return oldTargetFaceHandle;
  }

  auto* newTargetBrushNode =
    dynamic_cast<mdl::BrushNode*>(linkedTargetBrushNodesInSourceGroup.front());
  contract_assert(newTargetBrushNode);

  const auto* oldTargetContainingGroupNode = oldTargetBrushNode.containingGroup();
  contract_assert(oldTargetContainingGroupNode);

  const auto* newTargetContainingGroupNode = newTargetBrushNode->containingGroup();
  contract_assert(newTargetContainingGroupNode);

  contract_assert(
    oldTargetContainingGroupNode->linkId() == newTargetContainingGroupNode->linkId());

  const auto oldTargetTransformation =
    vm::invert(oldTargetContainingGroupNode->group().transformation());

  const auto newTargetTransformation =
    newTargetContainingGroupNode->group().transformation();
  const auto oldToNewTargetTransformation =
    newTargetTransformation * *oldTargetTransformation;

  // Find the face in the source group that corresponds to the target face by
  // untransforming the normal and searching the linked brush node
  const auto oldTargetNormal = oldTargetFaceHandle.face().normal();
  const auto newTargetNormal =
    vm::strip_translation(oldToNewTargetTransformation) * oldTargetNormal;

  const auto newTargetFaceIndex =
    findClosestFace(newTargetBrushNode->brush(), newTargetNormal);

  // Can't apply to the same face
  if (
    newTargetBrushNode != &sourceBrushNode
    || sourceFaceHandle.faceIndex() != newTargetFaceIndex)
  {
    return mdl::BrushFaceHandle{newTargetBrushNode, newTargetFaceIndex};
  }

  return std::nullopt;
}

auto selectTargetFaceHandlesForLinkedGroups(
  const mdl::BrushFaceHandle& sourceFaceHandle,
  const std::vector<mdl::BrushFaceHandle>& targetFaceHandles)
{
  auto* containingGroupNode = mdl::findContainingGroup(sourceFaceHandle.node());
  if (!containingGroupNode)
  {
    return targetFaceHandles;
  }

  auto result = std::vector<mdl::BrushFaceHandle>{};
  result.reserve(targetFaceHandles.size());

  for (const auto& targetFaceHandle : targetFaceHandles)
  {
    if (
      auto newTargetFaceHandle = selectTargetFaceHandleForLinkedGroups(
        *containingGroupNode, sourceFaceHandle, targetFaceHandle))
    {
      result.push_back(std::move(*newTargetFaceHandle));
    }
  }
  return result;
}

using DragTarget = std::variant<mdl::BrushFaceHandle, mdl::PatchNode*>;

struct SelectedSource
{
  DragTarget target;
  bool restorePatchAsFace = false;
};

std::optional<SelectedSource> selectedSource(const mdl::Map& map)
{
  const auto& selection = map.selection();
  if (selection.brushFaces.size() == 1u && selection.patchFaces.empty())
  {
    return SelectedSource{selection.brushFaces.front(), false};
  }
  if (selection.patchFaces.size() == 1u && selection.brushFaces.empty())
  {
    return SelectedSource{selection.patchFaces.front(), true};
  }
  if (
    selection.brushFaces.empty() && selection.patchFaces.empty()
    && selection.nodes.size() == 1u && selection.patches.size() == 1u)
  {
    return SelectedSource{selection.patches.front(), false};
  }
  return std::nullopt;
}

std::optional<DragTarget> hitToDragTarget(const mdl::Hit& hit)
{
  if (const auto faceHandle = mdl::hitToFaceHandle(hit))
  {
    return *faceHandle;
  }
  if (hit.type() == mdl::PatchNode::PatchHitType)
  {
    return hit.target<mdl::PatchNode*>();
  }
  return std::nullopt;
}

void restoreSelection(
  mdl::Map& map, const DragTarget& target, const bool restorePatchAsFace)
{
  deselectAll(map);
  if (const auto* faceHandle = std::get_if<mdl::BrushFaceHandle>(&target))
  {
    selectBrushFaces(map, {*faceHandle});
  }
  else if (auto* const* patchNode = std::get_if<mdl::PatchNode*>(&target))
  {
    if (restorePatchAsFace)
    {
      selectPatchFaces(map, {*patchNode});
    }
    else
    {
      selectNodes(map, {*patchNode});
    }
  }
}

void transferFaceAttributes(
  mdl::Map& map,
  const InputState& inputState,
  const mdl::BrushFaceHandle& sourceFaceHandle,
  const std::vector<mdl::BrushFaceHandle>& targetFaceHandles,
  const DragTarget& targetToSelectAfter,
  const bool restorePatchAsFace)
{
  const auto targetFaceHandlesForLinkedGroups =
    selectTargetFaceHandlesForLinkedGroups(sourceFaceHandle, targetFaceHandles);

  const auto style = copyMaterialAttribsRotationModifiersDown(inputState)
                       ? mdl::WrapStyle::Rotation
                       : mdl::WrapStyle::Projection;

  auto transaction = mdl::Transaction{map, TransferFaceAttributesTransactionName};
  deselectAll(map);
  selectBrushFaces(map, targetFaceHandlesForLinkedGroups);

  if (copyMaterialOnlyModifiersDown(inputState))
  {
    setBrushFaceAttributes(map, {.materialName = sourceFaceHandle.face().materialName()});
  }
  else
  {
    setBrushFaceAttributes(map, mdl::copyAllExceptContentFlags(sourceFaceHandle.face()));

    if (auto snapshot = sourceFaceHandle.face().takeUvCoordSystemSnapshot())
    {
      copyUv(
        map,
        *snapshot,
        sourceFaceHandle.face().uvAttributes(),
        sourceFaceHandle.face().boundary(),
        style);
    }
  }

  restoreSelection(map, targetToSelectAfter, restorePatchAsFace);
  transaction.commit();
}

void transferAttributes(
  mdl::Map& map,
  const InputState& inputState,
  const DragTarget& source,
  const DragTarget& target,
  const vm::vec3d& hitPoint,
  const bool applyToBrush,
  const DragTarget& selectionToRestore,
  const bool restorePatchAsFace)
{
  const auto style = copyMaterialAttribsRotationModifiersDown(inputState)
                       ? mdl::WrapStyle::Rotation
                       : mdl::WrapStyle::Projection;
  const auto materialOnly = copyMaterialOnlyModifiersDown(inputState);

  if (const auto* sourceFaceHandle = std::get_if<mdl::BrushFaceHandle>(&source))
  {
    if (const auto* targetFaceHandle = std::get_if<mdl::BrushFaceHandle>(&target))
    {
      const auto targetList = applyToBrush
                                ? mdl::toHandles(targetFaceHandle->node())
                                : std::vector<mdl::BrushFaceHandle>{*targetFaceHandle};
      transferFaceAttributes(
        map,
        inputState,
        *sourceFaceHandle,
        targetList,
        selectionToRestore,
        restorePatchAsFace);
    }
    else if (auto* const* targetPatchPtr = std::get_if<mdl::PatchNode*>(&target))
    {
      auto* targetPatch = *targetPatchPtr;
      auto transaction = mdl::Transaction{map, TransferFaceAttributesTransactionName};
      mdl::applyBrushFaceToPatch(
        map, sourceFaceHandle->face(), *targetPatch, style, hitPoint, materialOnly);
      transaction.commit();
    }
  }
  else if (auto* const* sourcePatchPtr = std::get_if<mdl::PatchNode*>(&source))
  {
    auto* sourcePatch = *sourcePatchPtr;
    if (auto* const* targetPatchPtr = std::get_if<mdl::PatchNode*>(&target))
    {
      auto* targetPatch = *targetPatchPtr;
      if (targetPatch != sourcePatch)
      {
        auto transaction = mdl::Transaction{map, TransferFaceAttributesTransactionName};
        mdl::applyPatchToPatch(
          map, sourcePatch->patch(), *targetPatch, style, hitPoint, materialOnly);
        transaction.commit();
      }
    }
    else if (const auto* targetFaceHandle = std::get_if<mdl::BrushFaceHandle>(&target))
    {
      const auto targetFaces = applyToBrush
                                 ? mdl::toHandles(targetFaceHandle->node())
                                 : std::vector<mdl::BrushFaceHandle>{*targetFaceHandle};
      auto transaction = mdl::Transaction{map, TransferFaceAttributesTransactionName};
      mdl::applyAndSwap(map, "Transfer Patch Attributes", targetFaces, [&](auto& face) {
        mdl::applyPatchToFace(face, sourcePatch->patch(), style, materialOnly);
        return true;
      });
      transaction.commit();
    }
  }
}

class SetBrushFaceAttributesDragTracker : public GestureTracker
{
private:
  mdl::Map& m_map;
  DragTarget m_initialSelectedTarget;
  bool m_restorePatchAsFace;
  std::optional<DragTarget> m_sourceTarget;
  std::optional<DragTarget> m_target;

public:
  SetBrushFaceAttributesDragTracker(
    mdl::Map& map, DragTarget initialSelectedTarget, const bool restorePatchAsFace)
    : m_map{map}
    , m_initialSelectedTarget{std::move(initialSelectedTarget)}
    , m_restorePatchAsFace{restorePatchAsFace}
  {
  }

  bool update(const InputState& inputState) override
  {
    using namespace mdl::HitFilters;

    const auto& hit = inputState.pickResult().first(
      type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType));
    const auto target = hitToDragTarget(hit);
    if (!target)
    {
      // Dragging over void
      return true;
    }

    if (target == m_target)
    {
      // Dragging on the same target as last frame
      return true;
    }

    if (!m_sourceTarget && !m_target)
    {
      // Start drag
      m_sourceTarget = m_initialSelectedTarget;
      m_target = target;
    }
    else
    {
      // Continuing drag onto new target
      m_sourceTarget = m_target;
      m_target = target;
    }

    transferAttributes(
      m_map,
      inputState,
      *m_sourceTarget,
      *m_target,
      hit.hitPoint(),
      false,
      m_initialSelectedTarget,
      m_restorePatchAsFace);

    return true;
  }

  void end(const InputState&) override { m_map.commitTransaction(); }

  void cancel() override { m_map.cancelTransaction(); }
};

struct ScopedDisableCollation
{
  mdl::Map& map;
  bool wasEnabled;

  explicit ScopedDisableCollation(mdl::Map& i_map)
    : map{i_map}
    , wasEnabled{i_map.isCommandCollationEnabled()}
  {
    map.setIsCommandCollationEnabled(false);
  }

  ~ScopedDisableCollation() { map.setIsCommandCollationEnabled(wasEnabled); }
};

const mdl::HotspotEntry* armedHotspotEntry(const mdl::Map& map)
{
  if (map.armedPaintSource() != mdl::ArmedPaintSource::HotspotSheet)
  {
    return nullptr;
  }
  const auto& key = map.selectedHotspotSheetKey();
  if (key.empty())
  {
    return nullptr;
  }
  const auto* entry = map.hotspotLibrary().entryForKey(key);
  return (entry && entry->isValid()) ? entry : nullptr;
}

bool hasArmedMaterial(const mdl::Map& map)
{
  if (map.armedPaintSource() != mdl::ArmedPaintSource::Material)
  {
    return false;
  }
  const auto& materialName = map.currentMaterialName();
  if (materialName.empty() || materialName == mdl::BrushFace::NoMaterialName)
  {
    return false;
  }
  const auto& materialManager = map.materialManager();
  return materialManager.materials().empty()
         || materialManager.material(materialName) != nullptr;
}

bool hasArmedPaintSource(const mdl::Map& map)
{
  return hasArmedMaterial(map) || armedHotspotEntry(map) != nullptr;
}

const std::string& armedPaintTransactionName(const mdl::Map& map)
{
  return map.armedPaintSource() == mdl::ArmedPaintSource::HotspotSheet
           ? PaintHotspotSheetTransactionName
           : PaintMaterialTransactionName;
}

std::optional<DragTarget> pickEditablePaintTarget(
  const mdl::Map& map, const InputState& inputState)
{
  using namespace mdl::HitFilters;

  const auto& editorContext = map.editorContext();
  const mdl::HitFilter isEditableTargetHit = [&](const mdl::Hit& hit) {
    if (const auto faceHandle = mdl::hitToFaceHandle(hit))
    {
      return editorContext.selectable(*faceHandle->node(), faceHandle->face())
             && editorContext.selectable(
               *mdl::findOutermostClosedGroupOrNode(faceHandle->node()));
    }
    if (hit.type() == mdl::PatchNode::PatchHitType)
    {
      const auto* patchNode = hit.target<mdl::PatchNode*>();
      return patchNode != nullptr && editorContext.selectablePatchFace(*patchNode)
             && editorContext.selectable(
               *mdl::findOutermostClosedGroupOrNode(patchNode));
    }
    return false;
  };

  const auto& hit = inputState.pickResult().first(
    type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType)
    && isEditableTargetHit);
  return hitToDragTarget(hit);
}

uint64_t nextPaintStrokeId()
{
  static std::atomic<uint64_t> counter{1ull << 62};
  return counter.fetch_add(1u, std::memory_order_relaxed);
}

mdl::Node* dragTargetNode(const DragTarget& target)
{
  return std::visit(
    kdl::overload(
      [](const mdl::BrushFaceHandle& faceHandle) -> mdl::Node* {
        return faceHandle.node();
      },
      [](mdl::PatchNode* patchNode) -> mdl::Node* { return patchNode; }),
    target);
}

std::optional<DragTarget> redirectTargetIntoGroup(
  mdl::GroupNode& targetGroupNode, const DragTarget& target)
{
  if (const auto* targetFaceHandle = std::get_if<mdl::BrushFaceHandle>(&target))
  {
    const auto& oldBrushNode = *targetFaceHandle->node();
    if (targetGroupNode.isAncestorOf(oldBrushNode))
    {
      return target;
    }

    const auto linkedBrushes =
      mdl::collectLinkedNodes({&targetGroupNode}, oldBrushNode);
    if (linkedBrushes.empty())
    {
      return std::nullopt;
    }

    auto* newBrushNode = linkedBrushes.front();
    const auto* oldGroup = oldBrushNode.containingGroup();
    const auto* newGroup = newBrushNode->containingGroup();
    if (!oldGroup || !newGroup || oldGroup->linkId() != newGroup->linkId())
    {
      return std::nullopt;
    }

    const auto oldInv = vm::invert(oldGroup->group().transformation());
    if (!oldInv)
    {
      return std::nullopt;
    }

    const auto oldToNew = newGroup->group().transformation() * *oldInv;
    const auto invOldToNew = vm::invert(oldToNew);
    const auto oldNormal = targetFaceHandle->face().normal();
    const auto newNormal =
      invOldToNew
        ? (vm::transpose(vm::strip_translation(*invOldToNew)) * oldNormal)
        : (vm::strip_translation(oldToNew) * oldNormal);
    const auto newFaceIndex = findClosestFace(newBrushNode->brush(), newNormal);
    return DragTarget{mdl::BrushFaceHandle{newBrushNode, newFaceIndex}};
  }

  if (auto* const* targetPatchPtr = std::get_if<mdl::PatchNode*>(&target))
  {
    auto* oldPatchNode = *targetPatchPtr;
    if (!oldPatchNode)
    {
      return std::nullopt;
    }
    if (targetGroupNode.isAncestorOf(*oldPatchNode))
    {
      return target;
    }

    const auto linkedPatches =
      mdl::collectLinkedNodes({&targetGroupNode}, *oldPatchNode);
    if (linkedPatches.empty())
    {
      return std::nullopt;
    }
    return DragTarget{linkedPatches.front()};
  }

  return std::nullopt;
}

bool paintTarget(
  mdl::Map& map,
  const DragTarget& target,
  const bool applyToBrush,
  const uint64_t strokeId = 0u)
{
  const auto& editorContext = map.editorContext();

  if (const auto* entry = armedHotspotEntry(map))
  {
    auto opts = mdl::HotspotFitOptions{};
    opts.allowTurns = map.hotspotSessionState().allowTurns();
    opts.treatAdjoiningAsOne = map.hotspotSessionState().treatAdjoiningAsOne();
    opts.strokeId = strokeId;

    if (const auto* targetFaceHandle = std::get_if<mdl::BrushFaceHandle>(&target))
    {
      auto targetFaces = std::vector<mdl::BrushFaceHandle>{};
      if (applyToBrush)
      {
        for (const auto& fh : mdl::toHandles(targetFaceHandle->node()))
        {
          if (editorContext.selectable(*fh.node(), fh.face()))
          {
            targetFaces.push_back(fh);
          }
        }
      }
      else if (editorContext.selectable(
                 *targetFaceHandle->node(), targetFaceHandle->face()))
      {
        targetFaces.push_back(*targetFaceHandle);
      }

      if (targetFaces.empty())
      {
        return false;
      }

      const auto report = mdl::fitFacesToHotspotSheet(
        map, targetFaces, *entry, opts, PaintHotspotSheetTransactionName);
      return report.anyApplied();
    }
    if (auto* const* targetPatchPtr = std::get_if<mdl::PatchNode*>(&target))
    {
      auto* targetPatch = *targetPatchPtr;
      if (!targetPatch || !editorContext.selectablePatchFace(*targetPatch))
      {
        return false;
      }

      const auto report = mdl::fitPatchesToHotspotSheet(
        map, {targetPatch}, *entry, opts, PaintHotspotSheetTransactionName);
      return report.anyApplied();
    }
    return false;
  }

  if (!hasArmedMaterial(map))
  {
    return false;
  }

  const auto materialName = map.currentMaterialName();
  if (const auto* targetFaceHandle = std::get_if<mdl::BrushFaceHandle>(&target))
  {
    const auto candidateFaces =
      applyToBrush ? mdl::toHandles(targetFaceHandle->node())
                   : std::vector<mdl::BrushFaceHandle>{*targetFaceHandle};
    auto facesToPaint = std::vector<mdl::BrushFaceHandle>{};
    facesToPaint.reserve(candidateFaces.size());
    for (const auto& fh : candidateFaces)
    {
      if (
        editorContext.selectable(*fh.node(), fh.face())
        && fh.face().materialName() != materialName)
      {
        facesToPaint.push_back(fh);
      }
    }

    if (facesToPaint.empty())
    {
      return false;
    }

    if (strokeId != 0u)
    {
      auto brush = targetFaceHandle->node()->brush();
      for (const auto& fh : facesToPaint)
      {
        brush.face(fh.faceIndex()).setMaterialName(materialName);
      }
      auto changedLinkedGroups =
        mdl::collectContainingGroups(std::vector<mdl::Node*>{targetFaceHandle->node()});
      return mdl::applyGeometryStrokeStep(
        map,
        PaintMaterialTransactionName,
        strokeId,
        {{targetFaceHandle->node(), std::move(brush)}},
        {},
        std::move(changedLinkedGroups));
    }

    return mdl::applyAndSwap(
      map, PaintMaterialTransactionName, facesToPaint, [&](auto& face) {
        face.setMaterialName(materialName);
        return true;
      });
  }
  if (auto* const* targetPatchPtr = std::get_if<mdl::PatchNode*>(&target))
  {
    auto* targetPatch = *targetPatchPtr;
    if (
      !targetPatch || !editorContext.selectablePatchFace(*targetPatch)
      || targetPatch->patch().materialName() == materialName)
    {
      return false;
    }

    if (strokeId != 0u)
    {
      auto patch = targetPatch->patch();
      patch.setMaterialName(materialName);
      auto changedLinkedGroups =
        mdl::collectContainingGroups(std::vector<mdl::Node*>{targetPatch});
      return mdl::applyGeometryStrokeStep(
        map,
        PaintMaterialTransactionName,
        strokeId,
        {},
        {{targetPatch, std::move(patch)}},
        std::move(changedLinkedGroups));
    }

    return mdl::applyAndSwap(
      map,
      PaintMaterialTransactionName,
      std::vector<mdl::PatchNode*>{targetPatch},
      mdl::collectContainingGroups(std::vector<mdl::Node*>{targetPatch}),
      kdl::overload(
        [](mdl::Layer&) { return true; },
        [](mdl::Group&) { return true; },
        [](mdl::Entity&) { return true; },
        [](mdl::Brush&) { return true; },
        [&](mdl::BezierPatch& patch) {
          patch.setMaterialName(materialName);
          return true;
        }));
  }

  return false;
}

class PaintArmedDragTracker : public GestureTracker
{
private:
  mdl::Map& m_map;
  uint64_t m_strokeId;
  std::vector<DragTarget> m_paintedTargets;
  std::unordered_map<std::string, mdl::GroupNode*> m_canonicalGroups;

  DragTarget canonicalizeTarget(const DragTarget& target)
  {
    auto resolved = target;
    if (auto* node = dragTargetNode(resolved))
    {
      for (auto* group = mdl::findContainingGroup(node); group != nullptr;
           group = mdl::findContainingGroup(group))
      {
        if (const auto it = m_canonicalGroups.find(group->linkId());
            it != m_canonicalGroups.end())
        {
          if (it->second != group)
          {
            if (auto redirected = redirectTargetIntoGroup(*it->second, resolved))
            {
              resolved = std::move(*redirected);
            }
          }
          break;
        }
      }
    }

    if (auto* finalNode = dragTargetNode(resolved))
    {
      for (auto* group = mdl::findContainingGroup(finalNode); group != nullptr;
           group = mdl::findContainingGroup(group))
      {
        m_canonicalGroups.try_emplace(group->linkId(), group);
      }
    }

    return resolved;
  }

public:
  explicit PaintArmedDragTracker(mdl::Map& map)
    : m_map{map}
    , m_strokeId{nextPaintStrokeId()}
  {
  }

  bool update(const InputState& inputState) override
  {
    const auto target = pickEditablePaintTarget(m_map, inputState);
    if (!target)
    {
      // Dragging over void
      return true;
    }

    const auto canonicalTarget = canonicalizeTarget(*target);
    if (
      std::ranges::find(m_paintedTargets, canonicalTarget) != m_paintedTargets.end())
    {
      // Already painted this target during this drag
      return true;
    }

    m_paintedTargets.push_back(canonicalTarget);
    paintTarget(m_map, canonicalTarget, false, m_strokeId);
    return true;
  }

  void end(const InputState&) override
  {
    const auto disableCollation = ScopedDisableCollation{m_map};
    m_map.commitTransaction();
  }

  void cancel() override { m_map.cancelTransaction(); }
};
} // namespace

std::unique_ptr<GestureTracker> SetBrushFaceAttributesTool::acceptMouseDrag(
  const InputState& inputState)
{
  if (!applies(inputState))
  {
    return nullptr;
  }

  m_lastClickPaint.reset();

  auto& map = m_document.map();
  if (const auto source = selectedSource(map))
  {
    map.startTransaction(
      "Drag Apply Face Attributes", mdl::TransactionScope::LongRunning);
    return std::make_unique<SetBrushFaceAttributesDragTracker>(
      map, source->target, source->restorePatchAsFace);
  }

  if (canPaintArmed(inputState))
  {
    map.startTransaction(
      armedPaintTransactionName(map), mdl::TransactionScope::LongRunning);
    auto tracker = std::make_unique<PaintArmedDragTracker>(map);
    tracker->update(inputState);
    return tracker;
  }

  return nullptr;
}

bool SetBrushFaceAttributesTool::cancel()
{
  m_lastClickPaint.reset();
  return false;
}

void SetBrushFaceAttributesTool::copyAttributesFromSelection(
  const InputState& inputState, const bool applyToBrush)
{
  using namespace mdl::HitFilters;

  contract_pre(canCopyAttributesFromSelection(inputState));

  auto& map = m_document.map();
  const auto source = selectedSource(map);
  contract_assert(source.has_value());

  const auto& hit = inputState.pickResult().first(
    type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType));
  if (const auto target = hitToDragTarget(hit))
  {
    transferAttributes(
      map,
      inputState,
      source->target,
      *target,
      hit.hitPoint(),
      applyToBrush,
      source->target,
      source->restorePatchAsFace);
  }
}

bool SetBrushFaceAttributesTool::canCopyAttributesFromSelection(
  const InputState& inputState) const
{
  using namespace mdl::HitFilters;

  if (!applies(inputState))
  {
    return false;
  }

  if (!selectedSource(m_document.map()))
  {
    return false;
  }

  const auto& hit = inputState.pickResult().first(
    type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType));
  return hit.isMatch();
}

bool SetBrushFaceAttributesTool::paintArmed(
  const InputState& inputState, const bool applyToBrush)
{
  contract_pre(canPaintArmed(inputState));

  auto& map = m_document.map();
  m_lastClickPaint.reset();

  const auto target = pickEditablePaintTarget(map, inputState);
  if (!target)
  {
    return false;
  }

  const auto transactionName = armedPaintTransactionName(map);
  const auto applied = [&]() {
    const auto disableCollation = ScopedDisableCollation{map};
    return paintTarget(map, *target, applyToBrush);
  }();

  if (applied && !applyToBrush)
  {
    if (const auto* faceHandle = std::get_if<mdl::BrushFaceHandle>(&*target))
    {
      m_lastClickPaint = LastClickPaint{
        faceHandle->node(),
        map.modificationCount(),
        transactionName,
      };
    }
  }

  return applied;
}

bool SetBrushFaceAttributesTool::paintDoubleClick(const InputState& inputState)
{
  contract_pre(canPaintArmed(inputState));

  auto& map = m_document.map();
  const auto lastClickPaint = std::exchange(m_lastClickPaint, std::nullopt);
  const auto target = pickEditablePaintTarget(map, inputState);
  if (!target)
  {
    return false;
  }
  if (std::holds_alternative<mdl::PatchNode*>(*target))
  {
    return true;
  }

  const auto* hitBrushNode = std::get<mdl::BrushFaceHandle>(*target).node();
  auto targetInputState = inputState;

  if (
    lastClickPaint && lastClickPaint->brushNode == hitBrushNode
    && lastClickPaint->modificationCount == map.modificationCount())
  {
    if (const auto* undoCommandName = map.undoCommandName();
        undoCommandName && *undoCommandName == lastClickPaint->transactionName)
    {
      const auto savedInputState = inputState;
      map.undoCommand();

      targetInputState = savedInputState;
      if (!vm::is_zero(savedInputState.pickRay().direction, vm::Cd::almost_zero()))
      {
        auto pickResult = mdl::PickResult::byDistance();
        mdl::pick(map, savedInputState.pickRay(), pickResult);
        targetInputState.setPickResult(std::move(pickResult));
      }
    }
  }

  if (canPaintArmed(targetInputState))
  {
    paintArmed(targetInputState, true);
    return true;
  }

  return false;
}

bool SetBrushFaceAttributesTool::canPaintArmed(const InputState& inputState) const
{
  if (!appliesForArmedPaint(inputState))
  {
    return false;
  }

  const auto& map = m_document.map();
  if (selectedSource(map))
  {
    return false;
  }

  if (!hasArmedPaintSource(map))
  {
    return false;
  }

  return pickEditablePaintTarget(map, inputState).has_value();
}

} // namespace tb::ui
