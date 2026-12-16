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

#include "mdl/Map_Hotspots.h"

#include "base/Logger.h"
#include "gl/MaterialManager.h"
#include "mdl/ApplyAndSwap.h"
#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Node.h"
#include "mdl/NodeHandleManager.h"
#include "mdl/NodeHandles.h"
#include "mdl/PatchNode.h"
#include "mdl/PatchUv.h"
#include "mdl/Selection.h"
#include "mdl/Transaction.h"
#include "mdl/UpdateBrushFaceAttributes.h"
#include "mdl/WorldNode.h"

#include "kd/string_compare.h"

#include "vm/vec.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <unordered_map>
#include <unordered_set>

namespace tb::mdl
{
namespace
{

struct DisjointSet
{
  std::vector<size_t> parent;

  explicit DisjointSet(const size_t n)
    : parent(n)
  {
    std::iota(parent.begin(), parent.end(), size_t{0});
  }

  size_t find(size_t x)
  {
    while (parent[x] != x)
    {
      parent[x] = parent[parent[x]];
      x = parent[x];
    }
    return x;
  }

  void unite(const size_t a, const size_t b)
  {
    const auto ra = find(a);
    const auto rb = find(b);
    if (ra != rb)
    {
      parent[rb] = ra;
    }
  }
};

struct FaceClusterInfo
{
  HotspotFaceFrame mergedFrame;
  vm::vec3d hashCenter;
};

std::vector<FaceClusterInfo> computeAdjoiningClusters(
  const std::vector<BrushFaceHandle>& faces)
{
  const auto n = faces.size();
  auto frames = std::vector<HotspotFaceFrame>{};
  frames.reserve(n);
  for (const auto& fh : faces)
  {
    frames.push_back(computeHotspotFaceFrame(fh.face()));
  }

  auto dsu = DisjointSet{n};
  constexpr double normalCosTol = 0.999; // ~2.5 deg
  constexpr double distTol = 0.25;
  constexpr double touchEps = 0.5;

  const auto checkPair = [&](const size_t i, const size_t j) {
    const auto& fi = faces[i].face();
    const auto& fj = faces[j].face();
    if (vm::dot(fi.boundary().normal, fj.boundary().normal) < normalCosTol)
    {
      return;
    }
    if (std::abs(fi.boundary().distance - fj.boundary().distance) > distTol)
    {
      return;
    }

    // Zero-alloc projection of fj's vertices onto fi's frame to check 2D AABB touch/overlap
    const auto& ref = frames[i];
    double fjUMin = std::numeric_limits<double>::max();
    double fjUMax = std::numeric_limits<double>::lowest();
    double fjVMin = std::numeric_limits<double>::max();
    double fjVMax = std::numeric_limits<double>::lowest();
    for (const auto* v : fj.vertices())
    {
      const auto p = v->position();
      const double u = vm::dot(p, ref.uAxis);
      const double w = vm::dot(p, ref.vAxis);
      fjUMin = std::min(fjUMin, u);
      fjUMax = std::max(fjUMax, u);
      fjVMin = std::min(fjVMin, w);
      fjVMax = std::max(fjVMax, w);
    }
    if (fjUMin > fjUMax)
    {
      return;
    }

    const bool overlapU =
      fjUMin <= ref.uMax + touchEps && fjUMax >= ref.uMin - touchEps;
    const bool overlapV =
      fjVMin <= ref.vMax + touchEps && fjVMax >= ref.vMin - touchEps;
    if (overlapU && overlapV)
    {
      dsu.unite(i, j);
    }
  };

  if (n <= 64u)
  {
    for (size_t i = 0u; i < n; ++i)
    {
      for (size_t j = i + 1u; j < n; ++j)
      {
        checkPair(i, j);
      }
    }
  }
  else
  {
    // Bucket faces by quantized normal (cell width 0.05 > sqrt(2*(1 - 0.999)) = 0.04472)
    // and sort each bucket by plane distance so coplanar neighbors are found in O(N log N).
    struct NormalBucketKey
    {
      int nx;
      int ny;
      int nz;
      bool operator==(const NormalBucketKey&) const = default;
    };
    struct NormalBucketHash
    {
      size_t operator()(const NormalBucketKey& k) const noexcept
      {
        size_t h = static_cast<size_t>(k.nx) * 73856093u;
        h ^= static_cast<size_t>(k.ny) * 19349663u;
        h ^= static_cast<size_t>(k.nz) * 83492791u;
        return h;
      }
    };
    struct BucketEntry
    {
      double dist;
      size_t faceIdx;
    };

    constexpr double NormalQuant = 20.0;
    auto buckets =
      std::unordered_map<NormalBucketKey, std::vector<BucketEntry>, NormalBucketHash>{};
    buckets.reserve(n);
    auto keys = std::vector<NormalBucketKey>{};
    keys.reserve(n);

    for (size_t i = 0u; i < n; ++i)
    {
      const auto& b = faces[i].face().boundary();
      const auto key = NormalBucketKey{
        static_cast<int>(std::lround(b.normal.x() * NormalQuant)),
        static_cast<int>(std::lround(b.normal.y() * NormalQuant)),
        static_cast<int>(std::lround(b.normal.z() * NormalQuant))};
      keys.push_back(key);
      buckets[key].push_back(BucketEntry{b.distance, i});
    }

    for (auto& [key, list] : buckets)
    {
      std::ranges::sort(list, [](const auto& a, const auto& b) {
        return a.dist < b.dist || (a.dist == b.dist && a.faceIdx < b.faceIdx);
      });
    }

    for (size_t i = 0u; i < n; ++i)
    {
      const double di = faces[i].face().boundary().distance;
      const auto& baseKey = keys[i];
      for (int dx = -1; dx <= 1; ++dx)
      {
        for (int dy = -1; dy <= 1; ++dy)
        {
          for (int dz = -1; dz <= 1; ++dz)
          {
            const auto nk =
              NormalBucketKey{baseKey.nx + dx, baseKey.ny + dy, baseKey.nz + dz};
            const auto bIt = buckets.find(nk);
            if (bIt == buckets.end())
            {
              continue;
            }
            const auto& list = bIt->second;
            auto it = std::lower_bound(
              list.begin(),
              list.end(),
              di - distTol,
              [](const BucketEntry& e, const double v) { return e.dist < v; });
            for (; it != list.end() && it->dist <= di + distTol; ++it)
            {
              if (it->faceIdx > i)
              {
                checkPair(i, it->faceIdx);
              }
            }
          }
        }
      }
    }
  }

  auto membersByRoot = std::unordered_map<size_t, std::vector<size_t>>{};
  for (size_t i = 0u; i < n; ++i)
  {
    membersByRoot[dsu.find(i)].push_back(i);
  }

  auto clusterByRoot = std::unordered_map<size_t, FaceClusterInfo>{};
  for (const auto& [root, members] : membersByRoot)
  {
    const auto& refFrame = frames[root];
    auto mergedFrame = refFrame;
    mergedFrame.uMin = std::numeric_limits<double>::max();
    mergedFrame.uMax = std::numeric_limits<double>::lowest();
    mergedFrame.vMin = std::numeric_limits<double>::max();
    mergedFrame.vMax = std::numeric_limits<double>::lowest();
    auto centerSum = vm::vec3d{0.0, 0.0, 0.0};
    for (const auto idx : members)
    {
      const auto& f = faces[idx].face();
      for (const auto* v : f.vertices())
      {
        const auto p = v->position();
        const double u = vm::dot(p, refFrame.uAxis);
        const double w = vm::dot(p, refFrame.vAxis);
        mergedFrame.uMin = std::min(mergedFrame.uMin, u);
        mergedFrame.uMax = std::max(mergedFrame.uMax, u);
        mergedFrame.vMin = std::min(mergedFrame.vMin, w);
        mergedFrame.vMax = std::max(mergedFrame.vMax, w);
      }
      centerSum = centerSum + f.boundsCenter();
    }
    const auto avgCenter = centerSum / static_cast<double>(members.size());
    clusterByRoot.emplace(root, FaceClusterInfo{mergedFrame, avgCenter});
  }

  auto result = std::vector<FaceClusterInfo>{};
  result.reserve(n);
  for (size_t i = 0u; i < n; ++i)
  {
    result.push_back(clusterByRoot.at(dsu.find(i)));
  }
  return result;
}

const HotspotEntry* resolveSheetForMaterial(
  const Map& map, const std::string& matName)
{
  const auto& lib = map.hotspotLibrary();
  const auto& session = map.hotspotSessionState();

  // Prefer the currently selected sheet if it contains this material
  if (!session.selectedSheetKey().empty())
  {
    if (const auto* selected = lib.entryForKey(session.selectedSheetKey());
        selected && selected->isValid() && materialBelongsToSheet(matName, selected->sheet))
    {
      return selected;
    }
  }

  const auto preferred = session.lastUsedSheetForMaterial(matName);
  return lib.defaultSheetForMaterial(matName, preferred);
}

const HotspotEntry* resolveSheetForFace(const Map& map, const BrushFace& face)
{
  return resolveSheetForMaterial(map, face.materialName());
}

const HotspotEntry* resolveSheetForPatch(const Map& map, const BezierPatch& patch)
{
  return resolveSheetForMaterial(map, patch.materialName());
}

void mergeFitReport(HotspotFitReport& dst, const HotspotFitReport& src)
{
  dst.fittedFaces += src.fittedFaces;
  dst.unmatchedFaces += src.unmatchedFaces;
  dst.fittedPatches += src.fittedPatches;
  dst.unmatchedPatches += src.unmatchedPatches;
  dst.unloadedFaces += src.unloadedFaces;
  dst.refusedFaces += src.refusedFaces;
  dst.allRegionsDisabled = dst.allRegionsDisabled || src.allRegionsDisabled;
  dst.unmatchedFaceHandles.insert(
    dst.unmatchedFaceHandles.end(),
    src.unmatchedFaceHandles.begin(),
    src.unmatchedFaceHandles.end());
  dst.unmatchedPatchNodes.insert(
    dst.unmatchedPatchNodes.end(),
    src.unmatchedPatchNodes.begin(),
    src.unmatchedPatchNodes.end());
}

} // namespace

HotspotFitReport fitFacesToHotspotSheet(
  Map& map,
  const std::vector<BrushFaceHandle>& faces,
  const HotspotEntry& entry,
  const HotspotFitOptions& options,
  std::string commandName)
{
  auto report = HotspotFitReport{};
  if (faces.empty() || !entry.isValid())
  {
    return report;
  }

  auto effectiveOptions = options;
  if (effectiveOptions.mapSeed == 0u)
  {
    effectiveOptions.mapSeed = map.hotspotMapSeed();
  }
  if (!effectiveOptions.applicationSalt.has_value() && effectiveOptions.islandCycleDelta == 0)
  {
    effectiveOptions.applicationSalt = map.hotspotSessionState().advanceApplicationCounter();
  }

  // Optional adjoining-as-one clustering
  auto clusters = std::vector<FaceClusterInfo>{};
  if (effectiveOptions.treatAdjoiningAsOne && faces.size() > 1u)
  {
    clusters = computeAdjoiningClusters(faces);
  }

  auto brushes = std::unordered_map<BrushNode*, Brush>{};
  brushes.reserve(faces.size());

  bool loggedDisabledWarning = false;
  bool loggedUnloadedWarning = false;
  bool loggedRefusalWarning = false;
  bool loggedScalingInfo = false;

  std::optional<uint32_t> lastAppliedIslandId;
  for (size_t i = 0u; i < faces.size(); ++i)
  {
    const auto& fh = faces[i];
    auto* brushNode = fh.node();
    auto it = brushes.find(brushNode);
    if (it == brushes.end())
    {
      it = brushes.emplace(brushNode, brushNode->brush()).first;
    }

    auto& face = it->second.face(fh.faceIndex());
    const auto* overrideFrame =
      !clusters.empty() ? &clusters[i].mergedFrame : nullptr;
    const auto* overrideCenter =
      !clusters.empty() ? &clusters[i].hashCenter : nullptr;

    Logger* faceLogger = loggedScalingInfo ? nullptr : &map.logger();
    const auto fitRes = fitBrushFaceToHotspotSheet(
      face,
      entry.sheet,
      entry.pathKey,
      &map.hotspotSessionState(),
      effectiveOptions,
      &map.materialManager(),
      overrideFrame,
      overrideCenter,
      faceLogger);

    if (fitRes.applied)
    {
      loggedScalingInfo = true;
      ++report.fittedFaces;
      if (fitRes.choice.has_value())
      {
        lastAppliedIslandId = fitRes.choice->islandId;
      }
      if (!fitRes.withinTolerance)
      {
        ++report.unmatchedFaces;
        report.unmatchedFaceHandles.push_back(fh);
      }
    }
    else if (fitRes.allRegionsDisabled)
    {
      report.allRegionsDisabled = true;
      if (!loggedDisabledWarning)
      {
        map.logger().warn()
          << "Hotspot sheet '" << entry.sheet.name
          << "' has all UV regions disabled in this session; enable at least one region "
             "in the UV editor to auto-fit.";
        loggedDisabledWarning = true;
      }
    }
    else if (fitRes.unloadedMaterial)
    {
      ++report.unloadedFaces;
      if (!loggedUnloadedWarning)
      {
        map.logger().warn() << fitRes.refusalReason;
        loggedUnloadedWarning = true;
      }
    }
    else
    {
      ++report.refusedFaces;
      if (!loggedRefusalWarning && !fitRes.refusalReason.empty())
      {
        map.logger().warn() << fitRes.refusalReason;
        loggedRefusalWarning = true;
      }
    }
  }

  if (report.fittedFaces == 0u)
  {
    return report;
  }

  auto touchedNodes = std::vector<Node*>{};
  touchedNodes.reserve(brushes.size());
  for (const auto& brushEntry : brushes)
  {
    touchedNodes.push_back(brushEntry.first);
  }
  auto changedLinkedGroups = collectContainingGroups(touchedNodes);

  bool applied = false;
  if (effectiveOptions.strokeId != 0u)
  {
    auto updatedBrushes = std::vector<std::pair<BrushNode*, Brush>>{};
    updatedBrushes.reserve(brushes.size());
    for (auto& brushEntry : brushes)
    {
      updatedBrushes.emplace_back(brushEntry.first, std::move(brushEntry.second));
    }
    applied = applyGeometryStrokeStep(
      map,
      commandName,
      effectiveOptions.strokeId,
      std::move(updatedBrushes),
      {},
      std::move(changedLinkedGroups));
  }
  else
  {
    auto newNodes = std::vector<std::pair<Node*, NodeContents>>{};
    newNodes.reserve(brushes.size());
    for (auto& brushEntry : brushes)
    {
      newNodes.emplace_back(brushEntry.first, NodeContents{std::move(brushEntry.second)});
    }
    applied = updateNodeContents(
      map, std::move(commandName), std::move(newNodes), std::move(changedLinkedGroups));
  }

  if (!applied)
  {
    report.fittedFaces = 0u;
    report.unmatchedFaces = 0u;
    report.unmatchedFaceHandles.clear();
    return report;
  }

  // Record last-used sheet per material in session state
  for (const auto& matName : allSheetMaterials(entry.sheet))
  {
    map.hotspotSessionState().setLastUsedSheetForMaterial(matName, entry.pathKey);
  }
  if (lastAppliedIslandId.has_value())
  {
    map.hotspotSessionState().setLastCycledIslandId(entry.pathKey, *lastAppliedIslandId);
  }

  return report;
}

HotspotFitReport fitPatchesToHotspotSheet(
  Map& map,
  const std::vector<PatchNode*>& patches,
  const HotspotEntry& entry,
  const HotspotFitOptions& options,
  std::string commandName)
{
  auto report = HotspotFitReport{};
  if (patches.empty() || !entry.isValid())
  {
    return report;
  }

  auto effectiveOptions = options;
  if (effectiveOptions.mapSeed == 0u)
  {
    effectiveOptions.mapSeed = map.hotspotMapSeed();
  }
  if (!effectiveOptions.applicationSalt.has_value() && effectiveOptions.islandCycleDelta == 0)
  {
    effectiveOptions.applicationSalt = map.hotspotSessionState().advanceApplicationCounter();
  }

  auto updatedPatches = std::vector<std::pair<PatchNode*, BezierPatch>>{};
  updatedPatches.reserve(patches.size());

  bool loggedDisabledWarning = false;
  bool loggedUnloadedWarning = false;
  bool loggedRefusalWarning = false;
  bool loggedScalingInfo = false;
  std::optional<uint32_t> lastAppliedIslandId;

  for (auto* patchNode : patches)
  {
    if (!patchNode)
    {
      continue;
    }
    auto patchCopy = patchNode->patch();
    Logger* patchLogger = loggedScalingInfo ? nullptr : &map.logger();
    const auto fitRes = fitPatchToHotspotSheet(
      patchCopy,
      entry.sheet,
      entry.pathKey,
      &map.hotspotSessionState(),
      effectiveOptions,
      &map.materialManager(),
      patchLogger);

    if (fitRes.applied)
    {
      loggedScalingInfo = true;
      ++report.fittedPatches;
      if (fitRes.choice.has_value())
      {
        lastAppliedIslandId = fitRes.choice->islandId;
      }
      updatedPatches.emplace_back(patchNode, std::move(patchCopy));
      if (!fitRes.withinTolerance)
      {
        ++report.unmatchedPatches;
        report.unmatchedPatchNodes.push_back(patchNode);
      }
    }
    else if (fitRes.allRegionsDisabled)
    {
      report.allRegionsDisabled = true;
      if (!loggedDisabledWarning)
      {
        map.logger().warn()
          << "Hotspot sheet '" << entry.sheet.name
          << "' has all UV regions disabled in this session; enable at least one region "
             "in the UV editor to auto-fit.";
        loggedDisabledWarning = true;
      }
    }
    else if (fitRes.unloadedMaterial)
    {
      ++report.unloadedFaces;
      if (!loggedUnloadedWarning)
      {
        map.logger().warn() << fitRes.refusalReason;
        loggedUnloadedWarning = true;
      }
    }
    else
    {
      ++report.refusedFaces;
      if (!loggedRefusalWarning && !fitRes.refusalReason.empty())
      {
        map.logger().warn() << fitRes.refusalReason;
        loggedRefusalWarning = true;
      }
    }
  }

  if (updatedPatches.empty())
  {
    return report;
  }

  auto touchedNodes = std::vector<Node*>{};
  touchedNodes.reserve(updatedPatches.size());
  for (const auto& patchEntry : updatedPatches)
  {
    touchedNodes.push_back(patchEntry.first);
  }
  auto changedLinkedGroups = collectContainingGroups(touchedNodes);

  bool applied = false;
  if (effectiveOptions.strokeId != 0u)
  {
    applied = applyGeometryStrokeStep(
      map,
      commandName,
      effectiveOptions.strokeId,
      {},
      std::move(updatedPatches),
      std::move(changedLinkedGroups));
  }
  else
  {
    auto newNodes = std::vector<std::pair<Node*, NodeContents>>{};
    newNodes.reserve(updatedPatches.size());
    for (auto& patchEntry : updatedPatches)
    {
      newNodes.emplace_back(patchEntry.first, NodeContents{std::move(patchEntry.second)});
    }
    applied = updateNodeContents(
      map, std::move(commandName), std::move(newNodes), std::move(changedLinkedGroups));
  }

  if (!applied)
  {
    report.fittedPatches = 0u;
    report.unmatchedPatches = 0u;
    report.unmatchedPatchNodes.clear();
    return report;
  }

  for (const auto& matName : allSheetMaterials(entry.sheet))
  {
    map.hotspotSessionState().setLastUsedSheetForMaterial(matName, entry.pathKey);
  }
  if (lastAppliedIslandId.has_value())
  {
    map.hotspotSessionState().setLastCycledIslandId(entry.pathKey, *lastAppliedIslandId);
  }
  return report;
}

HotspotFitReport fitSelectedFacesToHotspotSheet(
  Map& map, const HotspotEntry& entry, const HotspotFitOptions& options)
{
  const auto faces = map.selection().allBrushFaces();
  const auto patches = map.selection().allPatches();
  if (faces.empty() && patches.empty())
  {
    return {};
  }

  auto batchOpts = options;
  if (!batchOpts.applicationSalt.has_value() && batchOpts.islandCycleDelta == 0)
  {
    batchOpts.applicationSalt = map.hotspotSessionState().advanceApplicationCounter();
  }

  if (patches.empty())
  {
    return fitFacesToHotspotSheet(map, faces, entry, batchOpts);
  }
  if (faces.empty())
  {
    return fitPatchesToHotspotSheet(map, patches, entry, batchOpts, "Fit to Hotspot Sheet");
  }

  auto combined = HotspotFitReport{};
  auto transaction = Transaction{map, "Fit to Hotspot Sheet"};
  mergeFitReport(
    combined, fitFacesToHotspotSheet(map, faces, entry, batchOpts, "Fit to Hotspot Sheet"));
  mergeFitReport(
    combined,
    fitPatchesToHotspotSheet(map, patches, entry, batchOpts, "Fit to Hotspot Sheet"));
  if (combined.anyApplied())
  {
    transaction.commit();
  }
  else
  {
    transaction.cancel();
  }
  return combined;
}

HotspotFitReport cycleSelectedHotspotIsland(
  Map& map,
  const int delta,
  const bool allowTurns,
  const bool treatAdjoiningAsOne)
{
  auto combined = HotspotFitReport{};
  const auto faces = map.selection().allBrushFaces();
  const auto patches = map.selection().allPatches();
  if ((faces.empty() && patches.empty()) || delta == 0)
  {
    return combined;
  }

  auto groupedFaces =
    std::unordered_map<const HotspotEntry*, std::vector<BrushFaceHandle>>{};
  for (const auto& fh : faces)
  {
    if (const auto* entry = resolveSheetForFace(map, fh.face()))
    {
      groupedFaces[entry].push_back(fh);
    }
  }
  auto groupedPatches =
    std::unordered_map<const HotspotEntry*, std::vector<PatchNode*>>{};
  for (auto* patchNode : patches)
  {
    if (patchNode)
    {
      if (const auto* entry = resolveSheetForPatch(map, patchNode->patch()))
      {
        groupedPatches[entry].push_back(patchNode);
      }
    }
  }

  if (groupedFaces.empty() && groupedPatches.empty())
  {
    return combined;
  }

  const auto cmdName =
    delta > 0 ? std::string{"Next Hotspot Island"} : std::string{"Previous Hotspot Island"};

  // Snapshot every sheet's cycle cursor BEFORE applying any face or patch group so
  // cycling faces + patches on the same loose sheet does not double-step patches.
  auto initialCursors = std::unordered_map<std::string, std::optional<uint32_t>>{};
  for (const auto& [entry, _] : groupedFaces)
  {
    initialCursors.try_emplace(
      entry->pathKey, map.hotspotSessionState().lastCycledIslandId(entry->pathKey));
  }
  for (const auto& [entry, _] : groupedPatches)
  {
    initialCursors.try_emplace(
      entry->pathKey, map.hotspotSessionState().lastCycledIslandId(entry->pathKey));
  }

  const auto resolveCycleStart =
    [&](const HotspotEntry& entry, const std::string& matName) -> std::optional<uint32_t> {
    if (!entry.sheet.looseMode)
    {
      return std::nullopt;
    }
    const auto it = initialCursors.find(entry.pathKey);
    const auto lastId =
      (it != initialCursors.end()) ? it->second : std::optional<uint32_t>{};
    if (!lastId.has_value())
    {
      return std::nullopt;
    }
    for (const auto& isl : entry.sheet.islands)
    {
      if (
        isl.id == *lastId && !isl.sourceMaterial.empty()
        && kdl::ci::str_is_equal(isl.sourceMaterial, matName))
      {
        return lastId;
      }
    }
    return std::nullopt;
  };

  auto transaction = Transaction{map, cmdName};
  for (const auto& [entry, groupFaces] : groupedFaces)
  {
    if (entry->sheet.looseMode)
    {
      // Partition loose-sheet faces by material (preserving encounter order) so faces
      // with distinct loose materials each advance from their own material's cursor.
      auto byMaterial = std::vector<std::pair<std::string, std::vector<BrushFaceHandle>>>{};
      for (const auto& fh : groupFaces)
      {
        const auto& matName = fh.face().materialName();
        auto bucketIt = std::ranges::find_if(byMaterial, [&](const auto& pair) {
          return kdl::ci::str_is_equal(pair.first, matName);
        });
        if (bucketIt == byMaterial.end())
        {
          byMaterial.emplace_back(matName, std::vector<BrushFaceHandle>{fh});
        }
        else
        {
          bucketIt->second.push_back(fh);
        }
      }
      for (const auto& [matName, matFaces] : byMaterial)
      {
        auto opts = HotspotFitOptions{};
        opts.allowTurns = allowTurns;
        opts.treatAdjoiningAsOne = treatAdjoiningAsOne;
        opts.islandCycleDelta = delta;
        opts.cycleFromIslandId = resolveCycleStart(*entry, matName);
        mergeFitReport(
          combined, fitFacesToHotspotSheet(map, matFaces, *entry, opts, cmdName));
      }
    }
    else
    {
      auto opts = HotspotFitOptions{};
      opts.allowTurns = allowTurns;
      opts.treatAdjoiningAsOne = treatAdjoiningAsOne;
      opts.islandCycleDelta = delta;
      mergeFitReport(
        combined, fitFacesToHotspotSheet(map, groupFaces, *entry, opts, cmdName));
    }
  }
  for (const auto& [entry, groupPatches] : groupedPatches)
  {
    if (entry->sheet.looseMode)
    {
      auto byMaterial = std::vector<std::pair<std::string, std::vector<PatchNode*>>>{};
      for (auto* patchNode : groupPatches)
      {
        if (!patchNode)
        {
          continue;
        }
        const auto& matName = patchNode->patch().materialName();
        auto bucketIt = std::ranges::find_if(byMaterial, [&](const auto& pair) {
          return kdl::ci::str_is_equal(pair.first, matName);
        });
        if (bucketIt == byMaterial.end())
        {
          byMaterial.emplace_back(matName, std::vector<PatchNode*>{patchNode});
        }
        else
        {
          bucketIt->second.push_back(patchNode);
        }
      }
      for (const auto& [matName, matPatches] : byMaterial)
      {
        auto opts = HotspotFitOptions{};
        opts.allowTurns = allowTurns;
        opts.islandCycleDelta = delta;
        opts.cycleFromIslandId = resolveCycleStart(*entry, matName);
        mergeFitReport(
          combined, fitPatchesToHotspotSheet(map, matPatches, *entry, opts, cmdName));
      }
    }
    else
    {
      auto opts = HotspotFitOptions{};
      opts.allowTurns = allowTurns;
      opts.islandCycleDelta = delta;
      mergeFitReport(
        combined, fitPatchesToHotspotSheet(map, groupPatches, *entry, opts, cmdName));
    }
  }
  transaction.commit();
  return combined;
}

HotspotFitReport rerollSelectedHotspotFaces(
  Map& map,
  const uint32_t rerollSalt,
  const bool allowTurns,
  const bool treatAdjoiningAsOne)
{
  auto combined = HotspotFitReport{};
  const auto faces = map.selection().allBrushFaces();
  const auto patches = map.selection().allPatches();
  if (faces.empty() && patches.empty())
  {
    return combined;
  }

  auto groupedFaces =
    std::unordered_map<const HotspotEntry*, std::vector<BrushFaceHandle>>{};
  for (const auto& fh : faces)
  {
    if (const auto* entry = resolveSheetForFace(map, fh.face()))
    {
      groupedFaces[entry].push_back(fh);
    }
  }
  auto groupedPatches =
    std::unordered_map<const HotspotEntry*, std::vector<PatchNode*>>{};
  for (auto* patchNode : patches)
  {
    if (patchNode)
    {
      if (const auto* entry = resolveSheetForPatch(map, patchNode->patch()))
      {
        groupedPatches[entry].push_back(patchNode);
      }
    }
  }

  if (groupedFaces.empty() && groupedPatches.empty())
  {
    return combined;
  }

  auto transaction = Transaction{map, "Re-roll Hotspot Island"};
  for (const auto& [entry, groupFaces] : groupedFaces)
  {
    auto opts = HotspotFitOptions{};
    opts.allowTurns = allowTurns;
    opts.treatAdjoiningAsOne = treatAdjoiningAsOne;
    opts.rerollSalt = rerollSalt;
    mergeFitReport(
      combined,
      fitFacesToHotspotSheet(map, groupFaces, *entry, opts, "Re-roll Hotspot Island"));
  }
  for (const auto& [entry, groupPatches] : groupedPatches)
  {
    auto opts = HotspotFitOptions{};
    opts.allowTurns = allowTurns;
    opts.rerollSalt = rerollSalt;
    mergeFitReport(
      combined,
      fitPatchesToHotspotSheet(map, groupPatches, *entry, opts, "Re-roll Hotspot Island"));
  }
  transaction.commit();
  return combined;
}

HotspotFitReport autoFitFacesIfHotspotMaterial(
  Map& map,
  const std::vector<BrushFaceHandle>& faces,
  const std::string_view materialNameOverride,
  const HotspotFitOptions& options)
{
  auto combined = HotspotFitReport{};
  if (faces.empty())
  {
    return combined;
  }

  const auto& lib = map.hotspotLibrary();
  const auto& session = map.hotspotSessionState();

  auto grouped = std::unordered_map<const HotspotEntry*, std::vector<BrushFaceHandle>>{};
  for (const auto& fh : faces)
  {
    const auto matName = !materialNameOverride.empty()
                           ? std::string{materialNameOverride}
                           : fh.face().materialName();
    if (!lib.isHotspotMaterial(matName))
    {
      continue;
    }

    const HotspotEntry* entry = nullptr;
    if (!session.selectedSheetKey().empty())
    {
      if (const auto* selected = lib.entryForKey(session.selectedSheetKey());
          selected && selected->isValid() && materialBelongsToSheet(matName, selected->sheet))
      {
        entry = selected;
      }
    }
    if (!entry)
    {
      entry = lib.defaultSheetForMaterial(matName, session.lastUsedSheetForMaterial(matName));
    }
    if (entry && entry->isValid())
    {
      grouped[entry].push_back(fh);
    }
  }

  if (grouped.empty())
  {
    return combined;
  }

  auto transaction = Transaction{map, "Fit to Hotspot Sheet"};
  for (const auto& [entry, groupFaces] : grouped)
  {
    auto groupOpts = options;
    if (
      !materialNameOverride.empty() && entry->sheet.looseMode
      && groupOpts.restrictToMaterialName.empty())
    {
      const bool hasMatIsland = std::ranges::any_of(entry->sheet.islands, [&](const auto& isl) {
        return kdl::ci::str_is_equal(isl.sourceMaterial, materialNameOverride);
      });
      if (hasMatIsland)
      {
        groupOpts.restrictToMaterialName = std::string{materialNameOverride};
      }
    }
    const auto rep =
      fitFacesToHotspotSheet(map, groupFaces, *entry, groupOpts, "Fit to Hotspot Sheet");
    combined.fittedFaces += rep.fittedFaces;
    combined.unmatchedFaces += rep.unmatchedFaces;
    combined.unloadedFaces += rep.unloadedFaces;
    combined.refusedFaces += rep.refusedFaces;
    combined.allRegionsDisabled = combined.allRegionsDisabled || rep.allRegionsDisabled;
    combined.unmatchedFaceHandles.insert(
      combined.unmatchedFaceHandles.end(),
      rep.unmatchedFaceHandles.begin(),
      rep.unmatchedFaceHandles.end());
  }

  if (combined.fittedFaces > 0u)
  {
    transaction.commit();
  }
  else
  {
    transaction.cancel();
  }
  return combined;
}

HotspotFitReport autoFitNodesIfHotspotMaterial(
  Map& map, const std::vector<Node*>& nodes, const HotspotFitOptions& options)
{
  if (
    nodes.empty() || map.hotspotLibrary().entries().empty()
    || map.selectedHotspotSheetKey().empty())
  {
    return HotspotFitReport{};
  }

  const auto* selectedEntry =
    map.hotspotLibrary().entryForKey(map.selectedHotspotSheetKey());
  if (!selectedEntry || !selectedEntry->isValid())
  {
    return HotspotFitReport{};
  }

  const auto sheetMats = allSheetMaterials(selectedEntry->sheet);
  const auto matchesSelectedSheet = [&](const std::string& matName) {
    if (matName.empty() || matName == BrushFace::NoMaterialName)
    {
      return true;
    }
    return std::ranges::any_of(
      sheetMats, [&](const auto& m) { return kdl::ci::str_is_equal(m, matName); });
  };

  auto faces = std::vector<BrushFaceHandle>{};
  for (auto* node : nodes)
  {
    if (auto* brushNode = dynamic_cast<BrushNode*>(node))
    {
      const auto faceCount = brushNode->brush().faceCount();
      for (size_t i = 0u; i < faceCount; ++i)
      {
        if (matchesSelectedSheet(brushNode->brush().face(i).materialName()))
        {
          faces.emplace_back(brushNode, i);
        }
      }
    }
  }

  if (faces.empty())
  {
    return HotspotFitReport{};
  }

  return fitFacesToHotspotSheet(map, faces, *selectedEntry, options, "Fit to Hotspot Sheet");
}

bool flipSelectedHotspotFaces(Map& map, const bool flipHorizontal)
{
  const auto faces = map.selection().allBrushFaces();
  if (faces.empty())
  {
    return true;
  }

  const auto cmdName =
    flipHorizontal ? std::string{"Flip UV Horizontally"} : std::string{"Flip UV Vertically"};

  return applyAndSwap(map, cmdName, faces, [&](BrushFace& face) {
    if (const auto* entry = resolveSheetForFace(map, face))
    {
      if (flipHotspotFittedFace(
            face, entry->sheet, flipHorizontal, &map.materialManager(), &map.logger()))
      {
        return true;
      }
    }

    const auto update = flipHorizontal
                          ? UpdateBrushFaceAttributes{.xScale = MultiplyValue{-1.0f}}
                          : UpdateBrushFaceAttributes{.yScale = MultiplyValue{-1.0f}};
    return evaluate(update, face).is_success();
  });
}

bool rotateSelectedHotspotFaces(Map& map, const bool clockwise)
{
  const auto faces = map.selection().allBrushFaces();
  if (faces.empty())
  {
    return true;
  }

  return applyAndSwap(map, "Rotate UV", faces, [&](BrushFace& face) {
    if (const auto* entry = resolveSheetForFace(map, face))
    {
      if (rotateHotspotFittedFace(
            face, entry->sheet, clockwise, &map.materialManager(), &map.logger()))
      {
        return true;
      }
    }

    const auto update =
      UpdateBrushFaceAttributes{.rotation = AddValue{clockwise ? -90.0f : 90.0f}};
    return evaluate(update, face).is_success();
  });
}

ChangedHotspotSheetMatches findFacesFittedToPreviousLayouts(
  const Map& map, const HotspotEntry& entry)
{
  auto matches = ChangedHotspotSheetMatches{};
  matches.sheetKey = entry.pathKey;
  matches.sheetName = entry.sheet.name;
  if (!entry.isValid() || entry.sheet.previousLayouts.empty())
  {
    return matches;
  }

  // Pre-build temporary HotspotSheet views for each previous layout snapshot
  auto prevSheets = std::vector<HotspotSheet>{};
  prevSheets.reserve(entry.sheet.previousLayouts.size());
  for (const auto& snap : entry.sheet.previousLayouts)
  {
    auto s = entry.sheet;
    s.imageWidth = snap.imageWidth;
    s.imageHeight = snap.imageHeight;
    s.inset = snap.inset;
    if (snap.looseMode.has_value())
    {
      s.looseMode = *snap.looseMode;
    }
    if (snap.density.has_value() && *snap.density > 1e-6)
    {
      s.density = *snap.density;
    }
    s.islands = snap.islands;
    s.previousLayouts.clear();
    prevSheets.push_back(std::move(s));
  }

  // Union of material names across current and previous layouts (O(1) case-insensitive lookup)
  auto relevantMaterials =
    std::unordered_set<std::string, CiStringHash, CiStringEqual>{};
  for (const auto& m : allSheetMaterials(entry.sheet))
  {
    relevantMaterials.insert(m);
  }
  for (const auto& ps : prevSheets)
  {
    for (const auto& m : allSheetMaterials(ps))
    {
      relevantMaterials.insert(m);
    }
  }

  const auto isRelevantMat = [&](std::string_view matName) {
    return relevantMaterials.contains(matName);
  };

  const auto& matMgr = map.materialManager();

  map.worldNode().accept(kdl::overload(
    [](auto&& self, const WorldNode& world) { world.visitChildren(self); },
    [](auto&& self, const LayerNode& layer) { layer.visitChildren(self); },
    [](auto&& self, const GroupNode& group) { group.visitChildren(self); },
    [](auto&& self, const EntityNode& entity) { entity.visitChildren(self); },
    [&](const BrushNode& brushNode) {
      const auto& brush = brushNode.brush();
      const bool isLocked = brushNode.locked();
      for (size_t i = 0u; i < brush.faceCount(); ++i)
      {
        const auto& face = brush.face(i);
        if (!isRelevantMat(face.materialName()))
        {
          continue;
        }
        // Skip faces already fitted to the current sheet layout
        if (detectHotspotFit(face, entry.sheet, &matMgr).has_value())
        {
          continue;
        }
        // Check if fitted to any previous layout snapshot
        bool matchedPrev = false;
        for (const auto& ps : prevSheets)
        {
          if (detectHotspotFit(face, ps, &matMgr).has_value())
          {
            matchedPrev = true;
            break;
          }
        }
        if (matchedPrev)
        {
          auto handle = BrushFaceHandle{const_cast<BrushNode*>(&brushNode), i};
          if (isLocked)
          {
            matches.lockedFaces.push_back(handle);
          }
          else
          {
            matches.editableFaces.push_back(handle);
          }
        }
      }
    },
    [](const PatchNode&) {}));

  return matches;
}

HotspotFitReport refitChangedSheetFaces(
  Map& map,
  const HotspotEntry& entry,
  const std::vector<BrushFaceHandle>& editableFaces)
{
  return fitFacesToHotspotSheet(
    map, editableFaces, entry, {}, "Update Faces for Changed Hotspot Sheet");
}

namespace
{

HotspotFitReport refitHotspotFittedFacesImpl(
  Map& map, const std::unordered_set<BrushNode*>& brushes)
{
  auto report = HotspotFitReport{};
  if (
    !map.editorContext().hotspotKeepFitted() || map.hotspotLibrary().entries().empty()
    || brushes.empty())
  {
    return report;
  }

  auto newNodes = std::vector<std::pair<Node*, NodeContents>>{};
  for (auto* brushNode : brushes)
  {
    if (!brushNode)
    {
      continue;
    }
    const auto beforeFits = captureBrushHotspotFits(map, brushNode->brush());
    if (!hasAnyCapturedHotspotFits(beforeFits))
    {
      continue;
    }

    auto newBrush = brushNode->brush();
    refitBrushHotspotFits(map, newBrush, beforeFits, true);
    if (newBrush != brushNode->brush())
    {
      newNodes.emplace_back(brushNode, NodeContents{std::move(newBrush)});
      report.fittedFaces += static_cast<size_t>(std::ranges::count_if(
        beforeFits, [](const auto& r) { return r.has_value() && r->fitted; }));
    }
  }

  if (newNodes.empty())
  {
    return report;
  }

  auto& handles = map.nodeHandles();
  const auto selectedVertices = handles.anyHandleSelected<VertexHandle>()
                                  ? handles.selectedHandles<VertexHandle>()
                                  : std::vector<VertexHandle>{};
  const auto selectedEdges = handles.anyHandleSelected<EdgeHandle>()
                               ? handles.selectedHandles<EdgeHandle>()
                               : std::vector<EdgeHandle>{};
  const auto selectedFaces = handles.anyHandleSelected<FaceHandle>()
                               ? handles.selectedHandles<FaceHandle>()
                               : std::vector<FaceHandle>{};

  auto changedLinkedGroups = collectContainingGroups(
    newNodes | std::views::keys | kdl::ranges::to<std::vector>());
  if (!updateNodeContents(
        map, "Refit Hotspot Faces", std::move(newNodes), std::move(changedLinkedGroups)))
  {
    report.fittedFaces = 0u;
  }

  for (const auto& h : selectedVertices)
  {
    if (handles.containsHandle<VertexHandle>(h))
    {
      handles.selectHandle<VertexHandle>(h);
    }
  }
  for (const auto& h : selectedEdges)
  {
    if (handles.containsHandle<EdgeHandle>(h))
    {
      handles.selectHandle<EdgeHandle>(h);
    }
  }
  for (const auto& h : selectedFaces)
  {
    if (handles.containsHandle<FaceHandle>(h))
    {
      handles.selectHandle<FaceHandle>(h);
    }
  }

  return report;
}

} // namespace

HotspotFitReport refitSelectedHotspotFittedFaces(Map& map)
{
  if (!map.editorContext().hotspotKeepFitted() || map.hotspotLibrary().entries().empty())
  {
    return HotspotFitReport{};
  }

  auto selectedBrushes = std::unordered_set<BrushNode*>{};
  for (auto* b : map.selection().allBrushes())
  {
    selectedBrushes.insert(b);
  }
  for (const auto& fh : map.selection().brushFaces)
  {
    if (fh.node())
    {
      selectedBrushes.insert(fh.node());
    }
  }
  return refitHotspotFittedFacesImpl(map, selectedBrushes);
}

HotspotFitReport refitHotspotFittedFaces(Map& map, const std::vector<BrushNode*>& brushes)
{
  if (
    !map.editorContext().hotspotKeepFitted() || map.hotspotLibrary().entries().empty()
    || brushes.empty())
  {
    return HotspotFitReport{};
  }

  auto brushSet = std::unordered_set<BrushNode*>{brushes.begin(), brushes.end()};
  return refitHotspotFittedFacesImpl(map, brushSet);
}

bool isFaceHotspotFitted(const Map& map, const BrushFace& face)
{
  const auto& lib = map.hotspotLibrary();
  if (lib.entries().empty())
  {
    return false;
  }
  const auto& matName = face.materialName();
  if (matName.empty())
  {
    return false;
  }
  const auto& sheets = lib.sheetsForMaterial(matName);
  if (sheets.empty())
  {
    return false;
  }
  const auto& matMgr = map.materialManager();
  for (const auto* entry : sheets)
  {
    if (
      entry && entry->isValid()
      && detectHotspotFit(face, entry->sheet, &matMgr).has_value())
    {
      return true;
    }
  }
  return false;
}

bool isPatchHotspotFitted(const Map& map, const BezierPatch& patch)
{
  const auto& lib = map.hotspotLibrary();
  if (lib.entries().empty())
  {
    return false;
  }
  const auto& matName = patch.materialName();
  if (matName.empty())
  {
    return false;
  }
  const auto& sheets = lib.sheetsForMaterial(matName);
  if (sheets.empty())
  {
    return false;
  }
  const auto& matMgr = map.materialManager();
  for (const auto* entry : sheets)
  {
    if (
      entry && entry->isValid()
      && detectHotspotFit(patch, entry->sheet, &matMgr).has_value())
    {
      return true;
    }
  }
  return false;
}

bool setMaterialReleasingHotspotFits(Map& map, const std::string& materialName)
{
  const auto faces = map.selection().allBrushFaces();
  if (faces.empty())
  {
    return true;
  }

  const auto& defaultUv =
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes;

  return applyAndSwap(map, "Set Material", faces, [&](BrushFace& face) {
    if (isFaceHotspotFitted(map, face))
    {
      auto resetUpdate = resetAll(defaultUv);
      resetUpdate.materialName = materialName;
      return evaluate(resetUpdate, face).is_success();
    }
    return evaluate(UpdateBrushFaceAttributes{.materialName = materialName}, face)
      .is_success();
  });
}

bool releaseSelectedHotspotFits(Map& map)
{
  const auto faces = map.selection().allBrushFaces();
  auto fittedFaces = std::vector<BrushFaceHandle>{};
  fittedFaces.reserve(faces.size());
  for (const auto& fh : faces)
  {
    if (isFaceHotspotFitted(map, fh.face()))
    {
      fittedFaces.push_back(fh);
    }
  }

  const auto patches = map.selection().allPatches();
  auto fittedPatches = std::vector<PatchNode*>{};
  fittedPatches.reserve(patches.size());
  for (auto* patchNode : patches)
  {
    if (patchNode && isPatchHotspotFitted(map, patchNode->patch()))
    {
      fittedPatches.push_back(patchNode);
    }
  }

  if (fittedFaces.empty() && fittedPatches.empty())
  {
    return false;
  }

  const auto& defaultUv =
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes;
  const auto resetUpdate = resetAll(defaultUv);

  auto transaction = Transaction{map, "Release Hotspot UVs"};
  bool ok = true;
  if (!fittedFaces.empty())
  {
    ok = applyAndSwap(map, "Release Hotspot UVs", fittedFaces, [&](BrushFace& face) {
      return evaluate(resetUpdate, face).is_success();
    });
  }
  if (ok && !fittedPatches.empty())
  {
    auto newNodes = std::vector<std::pair<Node*, NodeContents>>{};
    newNodes.reserve(fittedPatches.size());
    for (auto* patchNode : fittedPatches)
    {
      auto copy = patchNode->patch();
      resetPatchUv(copy, defaultUv);
      newNodes.emplace_back(patchNode, NodeContents{std::move(copy)});
    }
    auto changedLinkedGroups = collectContainingGroups(
      newNodes | std::views::keys | kdl::ranges::to<std::vector>());
    ok = updateNodeContents(
      map, "Release Hotspot UVs", std::move(newNodes), std::move(changedLinkedGroups));
  }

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

} // namespace tb::mdl
