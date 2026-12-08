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

#pragma once

#include "gl/Camera.h"
#include "mdl/PickResult.h"

#include "kd/const_overload.h"
#include "kd/contracts.h"

#include <vm/bbox.h>
#include <vm/intersection.h>
#include <vm/polygon.h>
#include <vm/ray.h>
#include <vm/segment.h>
#include <vm/vec.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <ranges>
#include <tuple>
#include <type_traits>
#include <typeindex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tb::mdl
{
class Node;

/**
 * Manages geometry handles (vertices, edges, faces, ...) extracted from nodes, and tracks
 * which handles are currently selected.
 *
 * Spatial hashing (ES B5):
 * - Fine grid at `m_clumpDistance` gives O(1) neighbor clump lookup, O(log H) coincident
 *   add, and O(1) swap-and-pop removal instead of O(H^2) linear clump scans.
 * - Selected clumps are tracked in an O(S) hash set.
 * - Coarse 256-unit grid cells maintain handle bounds for ray-culled picking and
 *   frustum-culled handle rendering on large selections.
 */
class NodeHandleManager
{
private:
  class HandleMapBase
  {
  public:
    virtual ~HandleMapBase();

    virtual void addHandles(const Node& node) = 0;
    virtual void removeHandles(const Node& node) = 0;
  };

  template <typename HandleType>
  class HandleMap : public HandleMapBase
  {
  private:
    struct CellCoord
    {
      int64_t x = 0;
      int64_t y = 0;
      int64_t z = 0;

      bool operator==(const CellCoord& other) const = default;
    };

    struct CellCoordHash
    {
      size_t operator()(const CellCoord& c) const noexcept
      {
        size_t h = static_cast<size_t>(c.x) * 73856093ULL;
        h ^= static_cast<size_t>(c.y) * 19349663ULL;
        h ^= static_cast<size_t>(c.z) * 83492791ULL;
        return h;
      }
    };

    struct HandleClump
    {
      std::map<HandleType, size_t> handles;
      size_t count = 0u;
      size_t index = 0u;
      bool selected = false;

      void addHandle(const HandleType& handle, size_t handleCount = 1u)
      {
        handles[handle] += handleCount;
        count += handleCount;
      }

      void removeHandle(const HandleType& handle)
      {
        auto iHandle = handles.find(handle);
        contract_assert(iHandle != handles.end());

        --iHandle->second;
        if (iHandle->second == 0u)
        {
          handles.erase(iHandle);
        }
        --count;
      }

      bool select() { return !std::exchange(selected, true); }
      bool deselect() { return std::exchange(selected, false); }
    };

    using HandleStorage = std::map<HandleType, HandleClump*>;
    using MapIter = typename HandleStorage::iterator;

    struct CoarseCell
    {
      mutable vm::bbox3d bounds;
      mutable bool boundsDirty = false;
      std::vector<MapIter> entries;
    };

    static constexpr double CoarseCellSize = 256.0;
    static constexpr size_t SpatialPickThreshold = 256u;

    std::vector<std::unique_ptr<HandleClump>> m_handleClumps;
    std::unordered_set<HandleClump*> m_selectedClumps;
    HandleStorage m_handles;
    std::unordered_map<CellCoord, std::vector<MapIter>, CellCoordHash> m_grid;
    std::unordered_map<CellCoord, CoarseCell, CellCoordHash> m_coarseGrid;
    double m_clumpDistance;

  private:
    static vm::vec3d handleAnchor(const HandleType& handle)
    {
      using PosT = std::decay_t<decltype(handle.position)>;
      if constexpr (std::is_same_v<PosT, vm::vec3d>)
      {
        return handle.position;
      }
      else
      {
        return handle.position.center();
      }
    }

    static vm::bbox3d handleBounds(const HandleType& handle)
    {
      using PosT = std::decay_t<decltype(handle.position)>;
      if constexpr (std::is_same_v<PosT, vm::vec3d>)
      {
        return vm::bbox3d{handle.position, handle.position};
      }
      else if constexpr (std::is_same_v<PosT, vm::segment3d>)
      {
        return vm::bbox3d{
          vm::min(handle.position.start(), handle.position.end()),
          vm::max(handle.position.start(), handle.position.end())};
      }
      else
      {
        const auto& verts = handle.position.vertices();
        if (verts.empty())
        {
          return vm::bbox3d{0.0};
        }
        auto minPt = verts.front();
        auto maxPt = verts.front();
        for (size_t i = 1u; i < verts.size(); ++i)
        {
          minPt = vm::min(minPt, verts[i]);
          maxPt = vm::max(maxPt, verts[i]);
        }
        return vm::bbox3d{minPt, maxPt};
      }
    }

    CellCoord fineCellOf(const vm::vec3d& p) const
    {
      if (m_clumpDistance <= 0.0)
      {
        return CellCoord{0, 0, 0};
      }
      return CellCoord{
        static_cast<int64_t>(std::floor(p.x() / m_clumpDistance)),
        static_cast<int64_t>(std::floor(p.y() / m_clumpDistance)),
        static_cast<int64_t>(std::floor(p.z() / m_clumpDistance))};
    }

    static CellCoord coarseCellOf(const vm::vec3d& p)
    {
      return CellCoord{
        static_cast<int64_t>(std::floor(p.x() / CoarseCellSize)),
        static_cast<int64_t>(std::floor(p.y() / CoarseCellSize)),
        static_cast<int64_t>(std::floor(p.z() / CoarseCellSize))};
    }

    static const vm::bbox3d& coarseCellBounds(const CoarseCell& cell)
    {
      if (cell.boundsDirty && !cell.entries.empty())
      {
        cell.bounds = handleBounds(cell.entries.front()->first);
        for (size_t i = 1u; i < cell.entries.size(); ++i)
        {
          cell.bounds = vm::merge(cell.bounds, handleBounds(cell.entries[i]->first));
        }
        cell.boundsDirty = false;
      }
      return cell.bounds;
    }

    void indexIterator(MapIter it)
    {
      const auto anchor = handleAnchor(it->first);
      if (m_clumpDistance > 0.0)
      {
        m_grid[fineCellOf(anchor)].push_back(it);
      }

      const auto coarseCell = coarseCellOf(anchor);
      auto& cell = m_coarseGrid[coarseCell];
      const auto hb = handleBounds(it->first);
      if (cell.entries.empty())
      {
        cell.bounds = hb;
        cell.boundsDirty = false;
      }
      else if (!cell.boundsDirty)
      {
        cell.bounds = vm::merge(cell.bounds, hb);
      }
      cell.entries.push_back(it);
    }

    void unindexIterator(MapIter it)
    {
      const auto anchor = handleAnchor(it->first);
      if (m_clumpDistance > 0.0)
      {
        const auto fineCell = fineCellOf(anchor);
        if (const auto gridIt = m_grid.find(fineCell); gridIt != m_grid.end())
        {
          auto& bucket = gridIt->second;
          const auto entryIt = std::ranges::find(bucket, it);
          if (entryIt != bucket.end())
          {
            *entryIt = bucket.back();
            bucket.pop_back();
            if (bucket.empty())
            {
              m_grid.erase(gridIt);
            }
          }
        }
      }

      const auto coarseCell = coarseCellOf(anchor);
      if (const auto coarseIt = m_coarseGrid.find(coarseCell);
          coarseIt != m_coarseGrid.end())
      {
        auto& cell = coarseIt->second;
        const auto entryIt = std::ranges::find(cell.entries, it);
        if (entryIt != cell.entries.end())
        {
          *entryIt = cell.entries.back();
          cell.entries.pop_back();
          if (cell.entries.empty())
          {
            m_coarseGrid.erase(coarseIt);
          }
          else
          {
            cell.boundsDirty = true;
          }
        }
      }
    }

    static double pointToBBoxSqDist(const vm::bbox3d& b, const vm::vec3d& p)
    {
      double sq = 0.0;
      for (size_t i = 0u; i < 3u; ++i)
      {
        if (p[i] < b.min[i])
        {
          const double d = b.min[i] - p[i];
          sq += d * d;
        }
        else if (p[i] > b.max[i])
        {
          const double d = p[i] - b.max[i];
          sq += d * d;
        }
      }
      return sq;
    }

  public:
    explicit HandleMap(const double clumpDistance)
      : m_clumpDistance{clumpDistance}
    {
    }

    size_t handleCount() const { return m_handles.size(); }

    size_t selectedHandleCount() const { return m_selectedClumps.size(); }

    bool anyHandleSelected() const { return !m_selectedClumps.empty(); }

    bool allHandlesSelected() const
    {
      return m_handleClumps.empty() || m_selectedClumps.size() == m_handleClumps.size();
    }

    bool containsHandle(const HandleType& handle) const
    {
      return findHandleEntry(handle) != m_handles.end();
    }

    bool isHandleSelected(const HandleType& handle) const
    {
      const auto iEntry = findHandleEntry(handle);
      return iEntry != m_handles.end() && iEntry->second->selected;
    }

    auto allHandles() const { return m_handles | std::views::keys; }

    std::vector<HandleType> selectedHandles() const
    {
      auto result = std::vector<HandleType>{};
      for (const auto* clump : m_selectedClumps)
      {
        for (const auto& [handle, cnt] : clump->handles)
        {
          (void)cnt;
          result.push_back(handle);
        }
      }
      std::ranges::sort(result);
      return result;
    }

    auto unselectedHandles() const
    {
      const auto isUnselected = [](const auto& entry) { return !entry.second->selected; };
      return m_handles | std::views::filter(isUnselected) | std::views::keys;
    }

    template <typename FrustumPred>
    std::vector<HandleType> visibleUnselectedHandles(
      const FrustumPred& cellIntersectsFrustum,
      const vm::vec3d& referencePoint,
      const size_t maxCount) const
    {
      struct VisibleCell
      {
        double distSq = 0.0;
        const CoarseCell* cell = nullptr;
      };

      std::vector<VisibleCell> visible;
      visible.reserve(m_coarseGrid.size());
      for (const auto& [coord, cell] : m_coarseGrid)
      {
        (void)coord;
        const auto& bounds = coarseCellBounds(cell);
        if (cellIntersectsFrustum(bounds))
        {
          visible.push_back(VisibleCell{pointToBBoxSqDist(bounds, referencePoint), &cell});
        }
      }

      if (visible.size() > 1u && m_handles.size() > maxCount)
      {
        std::ranges::sort(visible, [](const auto& lhs, const auto& rhs) {
          return lhs.distSq < rhs.distSq;
        });
      }

      auto result = std::vector<HandleType>{};
      for (const auto& item : visible)
      {
        for (const auto& entryIt : item.cell->entries)
        {
          if (!entryIt->second->selected)
          {
            result.push_back(entryIt->first);
            if (result.size() >= maxCount)
            {
              return result;
            }
          }
        }
      }
      return result;
    }

    template <typename FrustumPred>
    std::vector<HandleType> visibleSelectedHandles(
      const FrustumPred& cellIntersectsFrustum) const
    {
      auto result = std::vector<HandleType>{};
      if (m_selectedClumps.empty())
      {
        return result;
      }

      if (m_selectedClumps.size() <= 4096u)
      {
        for (const auto* clump : m_selectedClumps)
        {
          for (const auto& [handle, cnt] : clump->handles)
          {
            (void)cnt;
            if (cellIntersectsFrustum(handleBounds(handle)))
            {
              result.push_back(handle);
            }
          }
        }
        return result;
      }

      for (const auto& [coord, cell] : m_coarseGrid)
      {
        (void)coord;
        if (cellIntersectsFrustum(coarseCellBounds(cell)))
        {
          for (const auto& entryIt : cell.entries)
          {
            if (entryIt->second->selected)
            {
              result.push_back(entryIt->first);
            }
          }
        }
      }
      return result;
    }

    void selectHandle(const HandleType& handle)
    {
      auto iEntry = findHandleEntry(handle);
      contract_assert(iEntry != m_handles.end());

      selectHandleClump(*iEntry->second);
    }

    void deselectHandle(const HandleType& handle)
    {
      auto iEntry = findHandleEntry(handle);
      contract_assert(iEntry != m_handles.end());

      deselectHandleClump(*iEntry->second);
    }

    void toggleHandle(const HandleType& handle)
    {
      auto iEntry = findHandleEntry(handle);
      contract_assert(iEntry != m_handles.end());

      if (!iEntry->second->selected)
      {
        selectHandleClump(*iEntry->second);
      }
      else
      {
        deselectHandleClump(*iEntry->second);
      }
    }

    void deselectAllHandles()
    {
      for (auto* handleClump : m_selectedClumps)
      {
        handleClump->selected = false;
      }
      m_selectedClumps.clear();
    }

    void clear()
    {
      m_handleClumps.clear();
      m_selectedClumps.clear();
      m_handles.clear();
      m_grid.clear();
      m_coarseGrid.clear();
    }

    template <typename... Args>
    void pick(PickResult& pickResult, Args&&... args) const
    {
      if (m_handles.size() > SpatialPickThreshold && !m_coarseGrid.empty())
      {
        if (trySpatialPick(pickResult, args...))
        {
          return;
        }
      }

      for (const auto& [handle, handleClump] : m_handles)
      {
        (void)handleClump;
        if (const auto hit = handle.pick(std::forward<Args>(args)...))
        {
          pickResult.addHit(*hit);
        }
      }
    }

    void addHandles(const Node& node) override
    {
      for (const auto& handle : HandleType::getHandles(node))
      {
        addHandle(handle);
      }
    }

    void removeHandles(const Node& node) override
    {
      for (const auto& handle : HandleType::getHandles(node))
      {
        removeHandle(handle);
      }
    }

  private:
    template <typename... Args>
    bool trySpatialPick(PickResult& pickResult, const Args&... args) const
    {
      auto tuple = std::tie(args...);
      using TupleT = std::tuple<std::decay_t<Args>...>;

      if constexpr (sizeof...(Args) >= 3)
      {
        if constexpr (
          std::is_same_v<std::tuple_element_t<0, TupleT>, vm::ray3d>
          && std::is_base_of_v<gl::Camera, std::tuple_element_t<1, TupleT>>
          && std::is_convertible_v<std::tuple_element_t<2, TupleT>, double>)
        {
          spatialPickWithRay(
            pickResult,
            std::get<0>(tuple),
            std::get<1>(tuple),
            static_cast<double>(std::get<2>(tuple)),
            args...);
          return true;
        }
      }
      if constexpr (sizeof...(Args) >= 4)
      {
        if constexpr (
          std::is_same_v<std::tuple_element_t<1, TupleT>, vm::ray3d>
          && std::is_base_of_v<gl::Camera, std::tuple_element_t<2, TupleT>>
          && std::is_convertible_v<std::tuple_element_t<3, TupleT>, double>)
        {
          spatialPickWithRay(
            pickResult,
            std::get<1>(tuple),
            std::get<2>(tuple),
            static_cast<double>(std::get<3>(tuple)),
            args...);
          return true;
        }
      }
      return false;
    }

    template <typename... Args>
    void spatialPickWithRay(
      PickResult& pickResult,
      const vm::ray3d& pickRay,
      const gl::Camera& camera,
      const double handleRadius,
      const Args&... args) const
    {
      const auto camDir = vm::vec3d{camera.direction()};
      for (const auto& [coord, cell] : m_coarseGrid)
      {
        (void)coord;
        const auto& bounds = coarseCellBounds(cell);
        const auto farCorner = vm::vec3d{
          camDir.x() >= 0.0 ? bounds.max.x() : bounds.min.x(),
          camDir.y() >= 0.0 ? bounds.max.y() : bounds.min.y(),
          camDir.z() >= 0.0 ? bounds.max.z() : bounds.min.z()};
        const double scaling = std::max(
          0.0, static_cast<double>(camera.perspectiveScalingFactor(vm::vec3f{farCorner})));
        const double pad = 1.0 + 2.0 * handleRadius * scaling;
        const auto expanded = bounds.expand(pad);
        if (!expanded.contains(pickRay.origin)
            && !vm::intersect_ray_bbox(pickRay, expanded).has_value())
        {
          continue;
        }

        for (const auto& entryIt : cell.entries)
        {
          if (const auto hit = entryIt->first.pick(args...))
          {
            pickResult.addHit(*hit);
          }
        }
      }
    }

    auto findHandleEntry(const HandleType& handle) const
    {
      if (auto iEntry = m_handles.find(handle); iEntry != m_handles.end())
      {
        return iEntry;
      }

      if (m_clumpDistance <= 0.0 || m_grid.empty())
      {
        return m_handles.end();
      }

      // A handle may be reconstructed after a geometric edit with small floating-point
      // differences; check only the 27 neighboring clump-grid cells. Return the smallest-key
      // match to preserve std::map scan tie-break determinism.
      const auto centerCell = fineCellOf(handleAnchor(handle));
      auto best = m_handles.end();
      for (int64_t dx = -1; dx <= 1; ++dx)
      {
        for (int64_t dy = -1; dy <= 1; ++dy)
        {
          for (int64_t dz = -1; dz <= 1; ++dz)
          {
            const auto gridIt = m_grid.find(
              CellCoord{centerCell.x + dx, centerCell.y + dy, centerCell.z + dz});
            if (gridIt == m_grid.end())
            {
              continue;
            }
            for (const auto& entryIt : gridIt->second)
            {
              if (
                HandleType::distance(handle, entryIt->first) < m_clumpDistance
                && (best == m_handles.end() || entryIt->first < best->first))
              {
                best = entryIt;
              }
            }
          }
        }
      }
      return best;
    }

    auto findHandleEntry(const HandleType& handle)
    {
      return KDL_CONST_OVERLOAD(findHandleEntry(handle));
    }

    void addHandle(const HandleType& handle, const size_t count = 1u)
    {
      // Fast path: exact match in m_handles (shared vertices across adjacent brushes)
      if (const auto existing = m_handles.find(handle); existing != m_handles.end())
      {
        existing->second->addHandle(handle, count);
        return;
      }

      std::vector<HandleClump*> nearbyClumps;
      if (m_clumpDistance > 0.0 && !m_grid.empty())
      {
        const auto centerCell = fineCellOf(handleAnchor(handle));
        for (int64_t dx = -1; dx <= 1; ++dx)
        {
          for (int64_t dy = -1; dy <= 1; ++dy)
          {
            for (int64_t dz = -1; dz <= 1; ++dz)
            {
              const auto gridIt = m_grid.find(
                CellCoord{centerCell.x + dx, centerCell.y + dy, centerCell.z + dz});
              if (gridIt == m_grid.end())
              {
                continue;
              }
              for (const auto& entryIt : gridIt->second)
              {
                HandleClump* candidateClump = entryIt->second;
                if (
                  std::ranges::find(nearbyClumps, candidateClump) == nearbyClumps.end()
                  && HandleType::distance(handle, entryIt->first) < m_clumpDistance)
                {
                  nearbyClumps.push_back(candidateClump);
                }
              }
            }
          }
        }
      }

      if (nearbyClumps.empty())
      {
        auto newHandleClump = std::make_unique<HandleClump>();
        newHandleClump->addHandle(handle, count);
        newHandleClump->index = m_handleClumps.size();
        HandleClump* rawPtr = newHandleClump.get();
        m_handleClumps.push_back(std::move(newHandleClump));

        auto [it, inserted] = m_handles.emplace(handle, rawPtr);
        contract_assert(inserted);
        indexIterator(it);
        return;
      }

      HandleClump* targetClump = nearbyClumps.front();
      for (size_t i = 1u; i < nearbyClumps.size(); ++i)
      {
        HandleClump* absorbed = nearbyClumps[i];
        if (absorbed->selected && !targetClump->selected)
        {
          targetClump->selected = true;
          m_selectedClumps.insert(targetClump);
        }
        for (const auto& [clumpedHandle, clumpedCount] : absorbed->handles)
        {
          targetClump->addHandle(clumpedHandle, clumpedCount);
          m_handles[clumpedHandle] = targetClump;
        }
        destroyClump(absorbed);
      }

      targetClump->addHandle(handle, count);
      auto [it, inserted] = m_handles.emplace(handle, targetClump);
      contract_assert(inserted);
      indexIterator(it);
    }

    void removeHandle(const HandleType& handle)
    {
      const auto it = m_handles.find(handle);
      contract_assert(it != m_handles.end());

      HandleClump* handleClump = it->second;
      const auto ih = handleClump->handles.find(handle);
      contract_assert(ih != handleClump->handles.end());

      // Fast path: duplicate handle at same coordinate just decrements multiplicity
      if (ih->second > 1u)
      {
        --ih->second;
        --handleClump->count;
        return;
      }

      // Fast path: sole distinct handle in its clump -> swap-and-pop removal
      if (handleClump->handles.size() == 1u)
      {
        unindexIterator(it);
        m_handles.erase(it);
        destroyClump(handleClump);
        return;
      }

      // Multi-handle clump losing a distinct coordinate: re-insert remaining handles so
      // separated clumps split accurately without stale bridges.
      const bool wasSelected = handleClump->selected;
      auto remainingHandles = std::move(handleClump->handles);
      for (const auto& [h, cnt] : remainingHandles)
      {
        (void)cnt;
        const auto hIt = m_handles.find(h);
        contract_assert(hIt != m_handles.end());
        unindexIterator(hIt);
        m_handles.erase(hIt);
      }
      destroyClump(handleClump);

      for (const auto& [remainingHandle, cnt] : remainingHandles)
      {
        if (remainingHandle != handle)
        {
          addHandle(remainingHandle, cnt);
        }
      }
      if (wasSelected)
      {
        for (const auto& [remainingHandle, cnt] : remainingHandles)
        {
          (void)cnt;
          if (remainingHandle != handle)
          {
            selectHandle(remainingHandle);
          }
        }
      }
    }

    void destroyClump(HandleClump* clump)
    {
      m_selectedClumps.erase(clump);
      const size_t idx = clump->index;
      contract_assert(idx < m_handleClumps.size() && m_handleClumps[idx].get() == clump);
      if (idx + 1u < m_handleClumps.size())
      {
        m_handleClumps[idx] = std::move(m_handleClumps.back());
        m_handleClumps[idx]->index = idx;
      }
      m_handleClumps.pop_back();
    }

    void selectHandleClump(HandleClump& handleClump)
    {
      if (handleClump.select())
      {
        contract_assert(selectedHandleCount() < handleCount());
        m_selectedClumps.insert(&handleClump);
      }
    }

    void deselectHandleClump(HandleClump& handleClump)
    {
      if (handleClump.deselect())
      {
        contract_assert(selectedHandleCount() > 0u);
        m_selectedClumps.erase(&handleClump);
      }
    }
  };

  std::unordered_map<std::type_index, std::unique_ptr<HandleMapBase>> m_handleMaps;
  double m_clumpDistance;

public:
  explicit NodeHandleManager(const double clumpDistance = 0.01)
    : m_clumpDistance{clumpDistance}
  {
  }

  template <typename HandleType>
  void registerHandleType()
  {
    const auto inserted = m_handleMaps
                            .emplace(
                              std::type_index{typeid(HandleType)},
                              std::make_unique<HandleMap<HandleType>>(m_clumpDistance))
                            .second;
    contract_assert(inserted);
  }

  template <typename HandleType>
  size_t handleCount() const
  {
    return getHandleMap<HandleType>().handleCount();
  }

  template <typename HandleType>
  size_t selectedHandleCount() const
  {
    return getHandleMap<HandleType>().selectedHandleCount();
  }

  template <typename HandleType>
  bool anyHandleSelected() const
  {
    return getHandleMap<HandleType>().anyHandleSelected();
  }

  template <typename HandleType>
  bool allHandlesSelected() const
  {
    return getHandleMap<HandleType>().allHandlesSelected();
  }

  template <typename HandleType>
  bool containsHandle(const HandleType& handle) const
  {
    return getHandleMap<HandleType>().containsHandle(handle);
  }

  template <typename HandleType>
  bool isHandleSelected(const HandleType& handle) const
  {
    return getHandleMap<HandleType>().isHandleSelected(handle);
  }

  template <typename HandleType>
  auto allHandles() const
  {
    return getHandleMap<HandleType>().allHandles();
  }

  template <typename HandleType>
  std::vector<HandleType> selectedHandles() const
  {
    return getHandleMap<HandleType>().selectedHandles();
  }

  template <typename HandleType>
  auto unselectedHandles() const
  {
    return getHandleMap<HandleType>().unselectedHandles();
  }

  template <typename HandleType, typename FrustumPred>
  std::vector<HandleType> visibleUnselectedHandles(
    const FrustumPred& cellIntersectsFrustum,
    const vm::vec3d& referencePoint,
    const size_t maxCount) const
  {
    return getHandleMap<HandleType>().visibleUnselectedHandles(
      cellIntersectsFrustum, referencePoint, maxCount);
  }

  template <typename HandleType, typename FrustumPred>
  std::vector<HandleType> visibleSelectedHandles(
    const FrustumPred& cellIntersectsFrustum) const
  {
    return getHandleMap<HandleType>().visibleSelectedHandles(cellIntersectsFrustum);
  }

  template <typename HandleType, std::ranges::range R>
  void addHandles(const R& nodes)
  {
    for (const auto* node : nodes)
    {
      addHandles<HandleType>(*node);
    }
  }

  template <typename HandleType, std::ranges::range R>
  void removeHandles(const R& nodes)
  {
    for (const auto* node : nodes)
    {
      removeHandles<HandleType>(*node);
    }
  }

  template <typename HandleType>
  void addHandles(const Node& node)
  {
    getHandleMap<HandleType>().addHandles(node);
  }

  template <typename HandleType>
  void removeHandles(const Node& node)
  {
    getHandleMap<HandleType>().removeHandles(node);
  }

  template <typename HandleType>
  void selectHandle(const HandleType& handle)
  {
    getHandleMap<HandleType>().selectHandle(handle);
  }

  template <typename HandleType>
  void deselectHandle(const HandleType& handle)
  {
    getHandleMap<HandleType>().deselectHandle(handle);
  }

  template <typename HandleType>
  void toggleHandle(const HandleType& handle)
  {
    getHandleMap<HandleType>().toggleHandle(handle);
  }

  template <typename HandleType, std::ranges::range R>
  void selectHandles(const R& handles)
  {
    auto& handleMap = getHandleMap<HandleType>();
    for (const auto& handle : handles)
    {
      handleMap.selectHandle(handle);
    }
  }

  template <typename HandleType, std::ranges::range R>
  void deselectHandles(const R& handles)
  {
    auto& handleMap = getHandleMap<HandleType>();
    for (const auto& handle : handles)
    {
      handleMap.deselectHandle(handle);
    }
  }

  template <typename HandleType, std::ranges::range R>
  void toggleHandles(const R& handles)
  {
    auto& handleMap = getHandleMap<HandleType>();
    for (const auto& handle : handles)
    {
      handleMap.toggleHandle(handle);
    }
  }

  template <typename HandleType>
  void deselectAllHandles()
  {
    getHandleMap<HandleType>().deselectAllHandles();
  }

  template <typename HandleType>
  void clear()
  {
    getHandleMap<HandleType>().clear();
  }

  template <typename HandleType, typename... Args>
  void pick(PickResult& pickResult, Args&&... args) const
  {
    getHandleMap<HandleType>().pick(pickResult, std::forward<Args>(args)...);
  }

private:
  template <typename HandleType>
  const HandleMap<HandleType>& getHandleMap() const
  {
    const auto iHandleMap = m_handleMaps.find(std::type_index{typeid(HandleType)});
    contract_assert(iHandleMap != m_handleMaps.end());
    return static_cast<const HandleMap<HandleType>&>(*iHandleMap->second);
  }

  template <typename HandleType>
  HandleMap<HandleType>& getHandleMap()
  {
    return KDL_CONST_OVERLOAD(getHandleMap<HandleType>());
  }
};

} // namespace tb::mdl
