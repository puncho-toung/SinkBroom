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

#include "mdl/Map_Patches.h"

#include "base/Macros.h"
#include "mdl/ApplyAndSwap.h"
#include "mdl/BezierPatch.h"
#include "mdl/BrushNode.h"
#include "mdl/BrushToPatchMerge.h"
#include "mdl/ControlPointCommand.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/PatchNode.h"
#include "mdl/PatchUtils.h"
#include "mdl/PatchUv.h"
#include "mdl/Selection.h"
#include "mdl/Transaction.h"

#include "kd/flat_set.h"
#include "kd/overload.h"
#include "kd/ranges/to.h"
#include "kd/string_format.h"
#include "kd/vector_utils.h"

#include "vm/bbox.h"
#include "vm/scalar.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <ranges>
#include <utility>

namespace tb::mdl
{
namespace
{

template <typename Fn>
bool applyToPatches(
  Map& map,
  const std::string& commandName,
  const std::vector<PatchNode*>& patchNodes,
  Fn&& fn)
{
  return applyAndSwap(
    map,
    commandName,
    patchNodes,
    collectContainingGroups(kdl::vec_static_cast<Node*>(patchNodes)),
    kdl::overload(
      [](Layer&) { return true; },
      [](Group&) { return true; },
      [](Entity&) { return true; },
      [](Brush&) { return true; },
      [&](BezierPatch& patch) {
        fn(patch);
        return true;
      }));
}

template <typename Fn>
bool applyToSelectedPatches(Map& map, const std::string& commandName, Fn&& fn)
{
  return applyToPatches(
    map, commandName, map.selection().allPatches(), std::forward<Fn>(fn));
}

std::string wrapCommandName(const UvWrapMode mode)
{
  switch (mode)
  {
  case UvWrapMode::Cylindrical:
    return "Wrap UV (Cylindrical)";
  case UvWrapMode::Spherical:
    return "Wrap UV (Spherical)";
  case UvWrapMode::Planar:
    return "Wrap UV (Planar)";
  case UvWrapMode::Box:
    return "Wrap UV (Box)";
    switchDefault();
  }
}

vm::vec3d snapToCardinal(const vm::vec3d& dir, const bool positiveOnly)
{
  const double cos15Deg = std::cos(vm::to_radians(15.0));
  constexpr auto cardinals = std::array<vm::vec3d, 3>{
    vm::vec3d{1.0, 0.0, 0.0},
    vm::vec3d{0.0, 1.0, 0.0},
    vm::vec3d{0.0, 0.0, 1.0},
  };

  auto bestAxis = dir;
  double bestDot = cos15Deg;
  for (const auto& cardinal : cardinals)
  {
    const double d = vm::dot(dir, cardinal);
    if (d > bestDot)
    {
      bestDot = d;
      bestAxis = cardinal;
    }
    if (!positiveOnly && -d > bestDot)
    {
      bestDot = -d;
      bestAxis = -cardinal;
    }
  }
  return bestAxis;
}

std::pair<vm::bbox3d, vm::vec3d> computePatchWrapBoundsAndAxis(
  const std::vector<PatchNode*>& patchNodes)
{
  auto bounds = patchNodes.front()->patch().bounds();

  struct WeightedNormal
  {
    vm::vec3d normal;
    double weight;
  };
  auto curvedNormals = std::vector<WeightedNormal>{};
  auto allNormals = std::vector<WeightedNormal>{};
  double curvedWeightSum = 0.0;
  double allWeightSum = 0.0;

  for (const auto* patchNode : patchNodes)
  {
    const auto& patch = patchNode->patch();
    bounds = vm::merge(bounds, patch.bounds());

    const size_t sRows = patch.surfaceRowCount();
    const size_t sCols = patch.surfaceColumnCount();
    auto patchSamples = std::vector<WeightedNormal>{};
    patchSamples.reserve(sRows * sCols);

    for (size_t sr = 0u; sr < sRows; ++sr)
    {
      for (size_t sc = 0u; sc < sCols; ++sc)
      {
        const auto c0 = patch.controlPoint(2u * sr, 2u * sc).xyz();
        const auto c1 = patch.controlPoint(2u * sr, 2u * sc + 2u).xyz();
        const auto c2 = patch.controlPoint(2u * sr + 2u, 2u * sc + 2u).xyz();
        const auto c3 = patch.controlPoint(2u * sr + 2u, 2u * sc).xyz();

        auto n = vm::cross(c3 - c0, c1 - c0);
        if (vm::length(n) <= 1e-6)
        {
          n = vm::cross(c1 - c2, c3 - c2);
        }
        const double len = vm::length(n);
        if (len > 1e-6)
        {
          patchSamples.push_back({n / len, 0.5 * len});
        }
      }
    }

    bool isCurved = false;
    if (patchSamples.size() >= 2u)
    {
      const auto& firstN = patchSamples.front().normal;
      for (size_t i = 1u; i < patchSamples.size(); ++i)
      {
        if (vm::dot(firstN, patchSamples[i].normal) < 0.999)
        {
          isCurved = true;
          break;
        }
      }
    }

    for (const auto& sample : patchSamples)
    {
      allNormals.push_back(sample);
      allWeightSum += sample.weight;
      if (isCurved)
      {
        curvedNormals.push_back(sample);
        curvedWeightSum += sample.weight;
      }
    }
  }

  const auto& samples = (curvedWeightSum > 1e-6) ? curvedNormals : allNormals;
  const double totalWeight = (curvedWeightSum > 1e-6) ? curvedWeightSum : allWeightSum;

  auto axis = vm::vec3d{0.0, 0.0, 1.0};
  if (totalWeight > 1e-12)
  {
    auto weightedSum = vm::vec3d::zero();
    for (const auto& sample : samples)
    {
      weightedSum = weightedSum + sample.weight * sample.normal;
    }
    const double sumLength = vm::length(weightedSum);
    if ((sumLength / totalWeight) > 0.15)
    {
      axis = snapToCardinal(weightedSum / sumLength, false);
    }
    else
    {
      const auto meanN = weightedSum / totalWeight;
      auto var = vm::vec3d::zero();
      for (const auto& sample : samples)
      {
        for (size_t k = 0u; k < 3u; ++k)
        {
          const double diff = sample.normal[k] - meanN[k];
          var[k] += sample.weight * diff * diff;
        }
      }
      var = var / totalWeight;

      const double minVar = vm::min(var.x(), var.y(), var.z());
      size_t bestIdx = 2u;
      if (var.z() - minVar > 0.02)
      {
        bestIdx = (var.x() <= var.y()) ? 0u : 1u;
      }
      axis = vm::vec3d::axis(bestIdx);
    }
  }

  return {bounds, axis};
}

} // namespace

void convertSelectionToPatches(
  Map& map, const size_t pointRowCount, const size_t pointColumnCount)
{
  const auto& selection = map.selection();
  contract_assert(selection.hasAnyBrushFaces());

  auto patchNodes =
    selection.allBrushFaces() | std::views::transform([&](const auto& faceHandle) {
      return createPatch(faceHandle.face(), pointRowCount, pointColumnCount);
    })
    | std::views::join | std::views::transform([](auto patch) {
        return static_cast<Node*>(
          std::make_unique<PatchNode>(std::move(patch)).release());
      })
    | kdl::ranges::to<std::vector>();

  auto nodesToRemove = selection.allBrushFaces()
                       | std::views::transform([](const auto& faceHandle) {
                           return static_cast<Node*>(faceHandle.node());
                         })
                       | kdl::ranges::to<std::vector>();
  kdl::vec_sort_and_remove_duplicates(nodesToRemove);

  auto transaction = Transaction{map, "Convert Selection to Patches"};

  auto addedNodes = addNodes(map, {{&parentForNodes(map), patchNodes}});
  deselectAll(map);
  removeNodes(map, nodesToRemove);
  selectNodes(map, addedNodes);

  transaction.commit();
}

bool convertAndMergeBrushesToPatches(Map& map)
{
  const auto brushNodes = map.selection().allBrushes();
  if (brushNodes.empty())
  {
    return false;
  }

  const auto brushes =
    brushNodes
    | std::views::transform([](const auto* node) { return &node->brush(); })
    | kdl::ranges::to<std::vector>();

  auto mergedPatches = mdl::convertAndMergeBrushesToPatches(brushes);
  if (mergedPatches.empty())
  {
    return false;
  }

  auto patchNodes =
    mergedPatches
    | std::views::transform([](auto& patch) {
        return static_cast<Node*>(
          std::make_unique<PatchNode>(std::move(patch)).release());
      })
    | kdl::ranges::to<std::vector>();

  auto transaction = Transaction{map, "Convert and Merge Brushes to Patches"};
  auto& targetParent = parentForNodes(map);
  auto addedNodes = addNodes(map, {{&targetParent, patchNodes}});
  if (addedNodes.empty())
  {
    transaction.cancel();
    return false;
  }

  deselectAll(map);
  removeNodes(map, kdl::vec_static_cast<Node*>(brushNodes));
  selectNodes(map, addedNodes);

  return transaction.commit();
}

bool invertPatches(Map& map)
{
  if (map.selection().allPatches().empty())
  {
    return false;
  }
  return applyToSelectedPatches(
    map, "Invert Patch Facing", [](BezierPatch& patch) { patch.invert(); });
}

bool resamplePatches(Map& map, const size_t pointRowCount, const size_t pointColumnCount)
{
  const auto allSelectedHandlePositions =
    map.nodeHandles().selectedHandles<ControlPointHandle>()
    | std::views::transform([](const auto& handle) { return handle.position; })
    | kdl::ranges::to<std::vector>();

  auto newNodes = applyToNodeContents(
    map.selection().allPatches(),
    kdl::overload(
      [](Layer&) { return true; },
      [](Group&) { return true; },
      [](Entity&) { return true; },
      [](Brush&) { return true; },
      [&](BezierPatch& patch) {
        patch = resamplePatch(patch, pointRowCount, pointColumnCount);
        return true;
      }));

  if (!newNodes)
  {
    return false;
  }

  auto transaction = Transaction{map, "Resample Patch"};

  const auto changedLinkedGroups = collectContainingGroups(
    *newNodes | std::views::keys | kdl::ranges::to<std::vector>());

  auto command = std::make_unique<ControlPointCommand>(
    "Resample Patch",
    std::move(*newNodes),
    allSelectedHandlePositions,
    std::vector<ControlPointHandle::Position>{});

  if (!map.executeAndStore(std::move(command)))
  {
    transaction.cancel();
    return false;
  }

  setHasPendingChanges(changedLinkedGroups, true);

  return transaction.commit();
}

bool transformControlPoints(
  Map& map,
  const std::vector<vm::vec3d>& controlPointPositions,
  const vm::mat4x4d& transform)
{
  const auto controlPointPositionSet =
    kdl::flat_set<vm::vec3d>{controlPointPositions.begin(), controlPointPositions.end()};

  const auto& worldBounds = map.worldBounds();
  for (const auto& pos : controlPointPositions)
  {
    if (!worldBounds.contains(transform * pos))
    {
      return false;
    }
  }

  auto affectedPatches = std::vector<PatchNode*>{};
  for (auto* patchNode : map.selection().allPatches())
  {
    const bool touches = std::ranges::any_of(
      patchNode->patch().controlPoints(),
      [&](const auto& cp) { return controlPointPositionSet.contains(cp.xyz()); });
    if (touches)
    {
      affectedPatches.push_back(patchNode);
    }
  }
  if (affectedPatches.empty())
  {
    return true;
  }

  auto newNodes = applyToNodeContents(
    affectedPatches,
    kdl::overload(
      [](Layer&) { return true; },
      [](Group&) { return true; },
      [](Entity&) { return true; },
      [](Brush&) { return true; },
      [&](BezierPatch& patch) {
        patch.transformControlPoints(controlPointPositionSet, transform);
        return true;
      }));

  if (!newNodes)
  {
    return false;
  }

  auto newControlPointPositions = transform * controlPointPositions;
  kdl::vec_sort_and_remove_duplicates(newControlPointPositions);

  auto commandName = kdl::str_plural(
    controlPointPositions.size(), "Move Control Point", "Move Control Points");
  auto transaction = Transaction{map, commandName};

  const auto changedLinkedGroups = collectContainingGroups(
    *newNodes | std::views::keys | kdl::ranges::to<std::vector>());

  auto command = std::make_unique<ControlPointCommand>(
    std::move(commandName),
    std::move(*newNodes),
    controlPointPositions,
    newControlPointPositions);

  if (!map.executeAndStore(std::move(command)))
  {
    transaction.cancel();
    return false;
  }

  setHasPendingChanges(changedLinkedGroups, true);

  return transaction.commit();
}

bool setPatchMaterial(Map& map, const std::string& materialName)
{
  return applyToSelectedPatches(
    map, "Set Material", [&](BezierPatch& patch) { patch.setMaterialName(materialName); });
}

bool applyBrushFaceToPatch(
  Map& map,
  const BrushFace& sourceFace,
  PatchNode& targetPatch,
  const WrapStyle wrapStyle,
  const std::optional<vm::vec3d>& hitPoint,
  const bool materialOnly)
{
  return applyToPatches(
    map,
    "Apply Material to Patch",
    std::vector<PatchNode*>{&targetPatch},
    [&](BezierPatch& patch) {
      mdl::applyFaceToPatch(patch, sourceFace, wrapStyle, hitPoint, materialOnly);
    });
}

bool applyPatchToPatch(
  Map& map,
  const BezierPatch& sourcePatch,
  PatchNode& targetPatch,
  const WrapStyle wrapStyle,
  const std::optional<vm::vec3d>& hitPoint,
  const bool materialOnly)
{
  return applyToPatches(
    map,
    "Apply Material to Patch",
    std::vector<PatchNode*>{&targetPatch},
    [&](BezierPatch& patch) {
      mdl::applyPatchToPatch(patch, sourcePatch, wrapStyle, hitPoint, materialOnly);
    });
}

bool setPatchUvOffset(
  Map& map, const std::optional<float> xOffset, const std::optional<float> yOffset)
{
  return applyToSelectedPatches(
    map, "Change Patch UV Attributes", [&](BezierPatch& patch) {
      mdl::setPatchUvOffset(patch, xOffset, yOffset);
    });
}

bool setPatchUvScale(
  Map& map, const std::optional<float> xScale, const std::optional<float> yScale)
{
  return applyToSelectedPatches(
    map, "Change Patch UV Attributes", [&](BezierPatch& patch) {
      mdl::setPatchUvScale(patch, xScale, yScale);
    });
}

bool setPatchUvRotation(Map& map, const float angle)
{
  return applyToSelectedPatches(
    map, "Change Patch UV Attributes", [&](BezierPatch& patch) {
      mdl::setPatchUvRotation(patch, angle);
    });
}

bool rotatePatchUv(Map& map, const float angleDelta)
{
  return applyToSelectedPatches(map, "Rotate UV", [&](BezierPatch& patch) {
    mdl::rotatePatchUv(patch, angleDelta);
  });
}

bool flipPatchUv(Map& map, const bool flipU, const bool flipV)
{
  return applyToSelectedPatches(map, "Flip UV", [&](BezierPatch& patch) {
    mdl::flipPatchUv(patch, flipU, flipV);
  });
}

bool flipPatchUvCameraRelative(
  Map& map,
  const vm::vec3f& cameraUp,
  const vm::vec3f& cameraRight,
  const vm::direction direction)
{
  const bool isHFlip =
    (direction == vm::direction::left || direction == vm::direction::right);
  return applyToSelectedPatches(
    map,
    isHFlip ? "Flip UV Horizontally" : "Flip UV Vertically",
    [&](BezierPatch& patch) {
      mdl::flipPatchUvCameraRelative(
        patch, vm::vec3d{cameraUp}, vm::vec3d{cameraRight}, direction);
    });
}

bool translatePatchUv(
  Map& map,
  const vm::vec3f& cameraUp,
  const vm::vec3f& cameraRight,
  const vm::vec2f& delta)
{
  return applyToSelectedPatches(map, "Translate UV", [&](BezierPatch& patch) {
    mdl::translatePatchUv(
      patch, vm::vec3d{cameraUp}, vm::vec3d{cameraRight}, delta);
  });
}

bool translatePatchUvInUvSpace(Map& map, const vm::vec2f& deltaTexels)
{
  if (
    !std::isfinite(deltaTexels.x()) || !std::isfinite(deltaTexels.y())
    || (std::abs(deltaTexels.x()) < 1e-6f && std::abs(deltaTexels.y()) < 1e-6f))
  {
    return false;
  }
  return applyToSelectedPatches(map, "Move Patch UV", [&](BezierPatch& patch) {
    mdl::translatePatchUvInUvSpace(patch, deltaTexels);
  });
}

bool rotatePatchUvAbout(
  Map& map, const float angleDeltaDegrees, const vm::vec2f& pivotTexels)
{
  if (
    !std::isfinite(angleDeltaDegrees) || std::abs(angleDeltaDegrees) < 1e-6f
    || !std::isfinite(pivotTexels.x()) || !std::isfinite(pivotTexels.y()))
  {
    return false;
  }
  return applyToSelectedPatches(map, "Rotate Patch UV", [&](BezierPatch& patch) {
    mdl::rotatePatchUvAbout(patch, angleDeltaDegrees, pivotTexels);
  });
}

bool scalePatchUvAbout(
  Map& map, const vm::vec2f& factor, const vm::vec2f& pivotTexels)
{
  if (
    !std::isfinite(factor.x()) || !std::isfinite(factor.y())
    || !std::isfinite(pivotTexels.x()) || !std::isfinite(pivotTexels.y())
    || std::abs(factor.x()) < 1e-5f || std::abs(factor.y()) < 1e-5f
    || (std::abs(factor.x() - 1.0f) < 1e-6f && std::abs(factor.y() - 1.0f) < 1e-6f))
  {
    return false;
  }
  return applyToSelectedPatches(map, "Scale Patch UV", [&](BezierPatch& patch) {
    mdl::scalePatchUvAbout(patch, factor, pivotTexels);
  });
}

bool resetPatchUv(Map& map)
{
  const auto& defaultUvAttributes =
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes;
  return applyToSelectedPatches(map, "Reset Patch UV", [&](BezierPatch& patch) {
    mdl::resetPatchUv(patch, defaultUvAttributes);
  });
}

bool resetPatchUvToWorld(Map& map)
{
  const auto& defaultUvAttributes =
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes;
  return applyToSelectedPatches(map, "Reset Patch UV to World", [&](BezierPatch& patch) {
    mdl::resetPatchUvToWorld(patch, defaultUvAttributes);
  });
}

bool alignPatchUv(Map& map, const UvPolicy policy)
{
  return applyToSelectedPatches(map, "Align Texture", [&](BezierPatch& patch) {
    mdl::alignPatchUv(patch, policy);
  });
}

bool justifyPatchUv(
  Map& map, const UvJustifyDirection direction, const UvPolicy policy)
{
  return applyToSelectedPatches(map, "Justify Texture", [&](BezierPatch& patch) {
    mdl::justifyPatchUv(patch, direction, policy);
  });
}

bool fitPatchUv(
  Map& map,
  const UvFitDirection direction,
  const UvPolicy policy,
  const UvFitMode fitMode)
{
  return applyToSelectedPatches(map, "Fit Texture", [&](BezierPatch& patch) {
    mdl::fitPatchUv(patch, direction, policy, fitMode);
  });
}

bool autoFitPatchUv(Map& map)
{
  return applyToSelectedPatches(map, "Auto Fit Texture", [&](BezierPatch& patch) {
    mdl::autoFitPatchUv(patch);
  });
}

bool wrapPatchUv(Map& map, const UvWrapMode mode, const bool seamlessFit)
{
  const auto& patchNodes = map.selection().allPatches();
  if (patchNodes.empty())
  {
    return false;
  }

  const auto [bounds, axis] = computePatchWrapBoundsAndAxis(patchNodes);
  return applyToPatches(map, wrapCommandName(mode), patchNodes, [&](BezierPatch& patch) {
    mdl::wrapPatchUv(patch, bounds, axis, mode, seamlessFit);
  });
}

} // namespace tb::mdl
