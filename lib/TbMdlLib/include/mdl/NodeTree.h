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

#include "kd/contracts.h"
#include "kd/task_manager.h"
#include "kd/vector_utils.h"

#include "vm/bbox.h"
#include "vm/distance.h"
#include "vm/intersection.h"
#include "vm/ray.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <queue>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tb::mdl
{
class Node;

enum class TreeOverlap
{
  Outside,
  Intersecting,
  Inside
};

/**
 * Dynamic flat-array AABB bounding volume hierarchy (BVH) with AVL height balancing,
 * O(1) handle-indexed removal, and O(N log N) median-split bulk construction.
 *
 * Replaces the world spatial octree whose zero-plane rule put origin/axis-crossing
 * boxes into a single flat root list (ES B2).
 */
template <typename T, typename U>
class DynamicAabbTree
{
private:
  static constexpr int32_t NullNode = -1;

  struct TreeNode
  {
    vm::bbox<T, 3> bounds;
    int32_t parent = NullNode;
    int32_t child1 = NullNode; // next free node when height == -1
    int32_t child2 = NullNode;
    int32_t height = -1;
    U data{};

    bool isLeaf() const { return child1 == NullNode; }
  };

  std::vector<TreeNode> m_nodes;
  int32_t m_root = NullNode;
  int32_t m_freeList = NullNode;
  std::unordered_map<U, int32_t> m_leafForData;

public:
  explicit DynamicAabbTree(const T /*minSize*/ = T(0)) {}

  bool contains(const U& data) const { return m_leafForData.contains(data); }

  bool empty() const { return m_root == NullNode; }

  size_t size() const { return m_leafForData.size(); }

  int32_t height() const { return m_root == NullNode ? 0 : m_nodes[m_root].height; }

  void clear()
  {
    m_nodes.clear();
    m_leafForData.clear();
    m_root = NullNode;
    m_freeList = NullNode;
  }

  bool insert(const vm::bbox<T, 3>& bounds, U data)
  {
    contract_pre(!vm::is_nan(bounds.min) && !vm::is_nan(bounds.max));

    if (contains(data))
    {
      return false;
    }

    const int32_t leaf = allocateNode();
    m_nodes[leaf].bounds = bounds;
    m_nodes[leaf].height = 0;
    m_nodes[leaf].child1 = NullNode;
    m_nodes[leaf].child2 = NullNode;
    m_nodes[leaf].data = data;

    m_leafForData.emplace(std::move(data), leaf);
    insertLeaf(leaf);
    return true;
  }

  bool remove(const U& data)
  {
    const auto it = m_leafForData.find(data);
    if (it == m_leafForData.end())
    {
      return false;
    }

    const int32_t leaf = it->second;
    m_leafForData.erase(it);
    removeLeaf(leaf);
    freeNode(leaf);
    return true;
  }

  void update(const vm::bbox<T, 3>& newBounds, const U& data)
  {
    contract_pre(!vm::is_nan(newBounds.min) && !vm::is_nan(newBounds.max));

    const auto it = m_leafForData.find(data);
    contract_assert(it != m_leafForData.end());

    const int32_t leaf = it->second;
    removeLeaf(leaf);
    m_nodes[leaf].bounds = newBounds;
    insertLeaf(leaf);
  }

  void build(std::vector<std::pair<vm::bbox<T, 3>, U>> items)
  {
    clear();
    if (items.empty())
    {
      return;
    }

    m_nodes.reserve(items.size() * 2u);
    m_leafForData.reserve(items.size());
    m_root = buildRange(items, 0u, items.size());
    m_nodes[m_root].parent = NullNode;
  }

  void build(std::vector<std::pair<vm::bbox<T, 3>, U>> items, kdl::task_manager& taskManager)
  {
    constexpr size_t ParallelThreshold = 8192u;
    if (items.size() <= ParallelThreshold)
    {
      build(std::move(items));
      return;
    }

    clear();
    m_nodes.reserve(items.size() * 2u);
    m_leafForData.reserve(items.size());

    struct TopPartition
    {
      bool isLeaf = false;
      size_t begin = 0u;
      size_t end = 0u;
      int32_t left = NullNode;
      int32_t right = NullNode;
      size_t leafTaskIdx = 0u;
    };

    std::vector<TopPartition> topPartitions;
    topPartitions.reserve(32u);
    std::vector<std::pair<size_t, size_t>> leafRanges;
    leafRanges.reserve(16u);

    auto makePartitions = [&](auto&& self, const size_t begin, const size_t end, const int depth) -> int32_t {
      const size_t myIdx = topPartitions.size();
      topPartitions.push_back(TopPartition{});
      if (depth == 0 || end - begin <= 1024u)
      {
        const size_t taskIdx = leafRanges.size();
        leafRanges.emplace_back(begin, end);
        topPartitions[myIdx] = TopPartition{true, begin, end, NullNode, NullNode, taskIdx};
        return static_cast<int32_t>(myIdx);
      }

      auto cMin = items[begin].first.min + items[begin].first.max;
      auto cMax = cMin;
      for (size_t i = begin + 1u; i < end; ++i)
      {
        const auto c = items[i].first.min + items[i].first.max;
        cMin = vm::min(cMin, c);
        cMax = vm::max(cMax, c);
      }

      const auto extent = cMax - cMin;
      size_t axis = 0u;
      if (extent.y() > extent.x())
      {
        axis = 1u;
      }
      if (extent.z() > extent[axis])
      {
        axis = 2u;
      }

      const size_t mid = begin + (end - begin) / 2u;
      if (extent[axis] > T(0))
      {
        std::nth_element(
          items.begin() + static_cast<std::ptrdiff_t>(begin),
          items.begin() + static_cast<std::ptrdiff_t>(mid),
          items.begin() + static_cast<std::ptrdiff_t>(end),
          [axis](const auto& lhs, const auto& rhs) {
            return (lhs.first.min[axis] + lhs.first.max[axis])
                   < (rhs.first.min[axis] + rhs.first.max[axis]);
          });
      }

      const int32_t left = self(self, begin, mid, depth - 1);
      const int32_t right = self(self, mid, end, depth - 1);
      topPartitions[myIdx] = TopPartition{false, begin, end, left, right, 0u};
      return static_cast<int32_t>(myIdx);
    };

    const int32_t topRootIdx = makePartitions(makePartitions, 0u, items.size(), 4);

    struct SubtreeResult
    {
      std::vector<TreeNode> nodes;
      int32_t root = NullNode;
      std::vector<std::pair<U, int32_t>> leaves;
    };

    auto tasks = leafRanges | std::views::transform([&](const auto range) {
                   return std::function{[&items, range]() -> SubtreeResult {
                     SubtreeResult sub;
                     const size_t count = range.second - range.first;
                     sub.nodes.reserve(count * 2u);
                     sub.leaves.reserve(count);

                     auto subAlloc = [&sub]() -> int32_t {
                       const int32_t id = static_cast<int32_t>(sub.nodes.size());
                       sub.nodes.emplace_back();
                       sub.nodes[id].height = 0;
                       return id;
                     };

                     auto subBuild = [&](auto&& self, const size_t b, const size_t e) -> int32_t {
                       if (e - b == 1u)
                       {
                         contract_pre(
                           !vm::is_nan(items[b].first.min)
                           && !vm::is_nan(items[b].first.max));
                         const int32_t leaf = subAlloc();
                         sub.nodes[leaf].bounds = items[b].first;
                         sub.nodes[leaf].child1 = NullNode;
                         sub.nodes[leaf].child2 = NullNode;
                         sub.nodes[leaf].height = 0;
                         sub.nodes[leaf].data = items[b].second;
                         sub.leaves.emplace_back(std::move(items[b].second), leaf);
                         return leaf;
                       }

                       auto cMin = items[b].first.min + items[b].first.max;
                       auto cMax = cMin;
                       for (size_t i = b + 1u; i < e; ++i)
                       {
                         const auto c = items[i].first.min + items[i].first.max;
                         cMin = vm::min(cMin, c);
                         cMax = vm::max(cMax, c);
                       }

                       const auto extent = cMax - cMin;
                       size_t axis = 0u;
                       if (extent.y() > extent.x())
                       {
                         axis = 1u;
                       }
                       if (extent.z() > extent[axis])
                       {
                         axis = 2u;
                       }

                       const size_t mid = b + (e - b) / 2u;
                       if (extent[axis] > T(0))
                       {
                         std::nth_element(
                           items.begin() + static_cast<std::ptrdiff_t>(b),
                           items.begin() + static_cast<std::ptrdiff_t>(mid),
                           items.begin() + static_cast<std::ptrdiff_t>(e),
                           [axis](const auto& lhs, const auto& rhs) {
                             return (lhs.first.min[axis] + lhs.first.max[axis])
                                    < (rhs.first.min[axis] + rhs.first.max[axis]);
                           });
                       }

                       const int32_t parent = subAlloc();
                       const int32_t left = self(self, b, mid);
                       const int32_t right = self(self, mid, e);
                       sub.nodes[parent].child1 = left;
                       sub.nodes[parent].child2 = right;
                       sub.nodes[parent].height =
                         1 + std::max(sub.nodes[left].height, sub.nodes[right].height);
                       sub.nodes[parent].bounds =
                         vm::merge(sub.nodes[left].bounds, sub.nodes[right].bounds);
                       sub.nodes[left].parent = parent;
                       sub.nodes[right].parent = parent;
                       return parent;
                     };

                     sub.root = subBuild(subBuild, range.first, range.second);
                     return sub;
                   }};
                 });

    auto subResults = taskManager.run_tasks_and_wait(std::move(tasks));
    std::vector<int32_t> stitchedSubRoots(subResults.size(), NullNode);
    for (size_t i = 0u; i < subResults.size(); ++i)
    {
      auto& sub = subResults[i];
      const int32_t baseOffset = static_cast<int32_t>(m_nodes.size());
      stitchedSubRoots[i] = sub.root + baseOffset;
      for (auto& node : sub.nodes)
      {
        if (node.parent != NullNode)
        {
          node.parent += baseOffset;
        }
        if (node.child1 != NullNode)
        {
          node.child1 += baseOffset;
        }
        if (node.child2 != NullNode)
        {
          node.child2 += baseOffset;
        }
        m_nodes.push_back(std::move(node));
      }
      for (auto& [data, localLeaf] : sub.leaves)
      {
        contract_assert(
          m_leafForData.emplace(std::move(data), localLeaf + baseOffset).second);
      }
    }

    auto stitchTop = [&](auto&& self, const int32_t pIdx) -> int32_t {
      const auto& p = topPartitions[static_cast<size_t>(pIdx)];
      if (p.isLeaf)
      {
        return stitchedSubRoots[p.leafTaskIdx];
      }
      const int32_t parent = allocateNode();
      const int32_t left = self(self, p.left);
      const int32_t right = self(self, p.right);
      m_nodes[parent].child1 = left;
      m_nodes[parent].child2 = right;
      m_nodes[parent].height =
        1 + std::max(m_nodes[left].height, m_nodes[right].height);
      m_nodes[parent].bounds = vm::merge(m_nodes[left].bounds, m_nodes[right].bounds);
      m_nodes[left].parent = parent;
      m_nodes[right].parent = parent;
      return parent;
    };

    m_root = stitchTop(stitchTop, topRootIdx);
    m_nodes[m_root].parent = NullNode;
  }

  std::vector<U> find_intersectors(const vm::ray<T, 3>& ray) const
  {
    auto result = std::vector<U>{};
    find_intersectors(ray, std::back_inserter(result));
    return result;
  }

  template <typename O>
  void find_intersectors(const vm::ray<T, 3>& ray, O out) const
  {
    visit_intersecting(
      [&](const vm::bbox<T, 3>& bounds) {
        return bounds.contains(ray.origin)
               || vm::intersect_ray_bbox(ray, bounds).has_value();
      },
      [&](const U& data) { *out++ = data; });
  }

  std::vector<U> find_intersectors(const vm::bbox<T, 3>& bbox) const
  {
    auto result = std::vector<U>{};
    find_intersectors(bbox, std::back_inserter(result));
    return result;
  }

  template <typename O>
  void find_intersectors(const vm::bbox<T, 3>& bbox, O out) const
  {
    visit_intersecting(
      [&](const vm::bbox<T, 3>& bounds) { return bbox.intersects(bounds); },
      [&](const U& data) { *out++ = data; });
  }

  std::vector<U> find_containers(const vm::vec<T, 3>& point) const
  {
    auto result = std::vector<U>{};
    find_containers(point, std::back_inserter(result));
    return result;
  }

  template <typename O>
  void find_containers(const vm::vec<T, 3>& point, O out) const
  {
    visit_intersecting(
      [&](const vm::bbox<T, 3>& bounds) { return bounds.contains(point); },
      [&](const U& data) { *out++ = data; });
  }

  template <typename BoundsPredicate, typename LeafVisitor>
  void visit_intersecting(
    const BoundsPredicate& predicate, const LeafVisitor& leafVisitor) const
  {
    if (m_root == NullNode || !predicate(m_nodes[m_root].bounds))
    {
      return;
    }

    std::array<int32_t, 128> fixedStack;
    size_t sp = 0u;
    bool usingHeap = false;
    std::vector<int32_t> heapStack;

    const auto push = [&](const int32_t nodeId) {
      if (!usingHeap)
      {
        if (sp < fixedStack.size())
        {
          fixedStack[sp++] = nodeId;
          return;
        }
        heapStack.assign(fixedStack.begin(), fixedStack.end());
        sp = 0u;
        usingHeap = true;
      }
      heapStack.push_back(nodeId);
    };

    const auto emptyStack = [&]() {
      return usingHeap ? heapStack.empty() : (sp == 0u);
    };

    const auto pop = [&]() {
      if (!usingHeap)
      {
        return fixedStack[--sp];
      }
      const int32_t top = heapStack.back();
      heapStack.pop_back();
      return top;
    };

    push(m_root);
    while (!emptyStack())
    {
      const TreeNode& node = m_nodes[pop()];
      if (node.isLeaf())
      {
        leafVisitor(node.data);
      }
      else
      {
        if (predicate(m_nodes[node.child1].bounds))
        {
          push(node.child1);
        }
        if (predicate(m_nodes[node.child2].bounds))
        {
          push(node.child2);
        }
      }
    }
  }

  struct ClassifiedCursor
  {
    std::vector<std::pair<int32_t, bool>> stack; // (nodeId, subtreeFullyInside)
    bool finished = true;
  };

  ClassifiedCursor begin_classified() const
  {
    auto cursor = ClassifiedCursor{};
    if (m_root != NullNode)
    {
      cursor.stack.emplace_back(m_root, false);
      cursor.finished = false;
    }
    return cursor;
  }

  /**
   * Advances classified BVH traversal up to maxNodes popped nodes (or to completion when
   * maxNodes == 0). Returns true when traversal is complete.
   */
  template <typename Classifier, typename LeafVisitor>
  bool step_classified(
    ClassifiedCursor& cursor,
    const Classifier& classifier,
    const LeafVisitor& leafVisitor,
    const size_t maxNodes) const
  {
    if (cursor.finished)
    {
      return true;
    }

    size_t popped = 0u;
    while (!cursor.stack.empty())
    {
      if (maxNodes > 0u && popped >= maxNodes)
      {
        break;
      }

      const auto [nodeId, subtreeInside] = cursor.stack.back();
      cursor.stack.pop_back();
      ++popped;

      if (
        nodeId < 0 || static_cast<size_t>(nodeId) >= m_nodes.size()
        || m_nodes[nodeId].height < 0)
      {
        continue;
      }

      const TreeNode& node = m_nodes[nodeId];
      if (subtreeInside)
      {
        if (node.isLeaf())
        {
          leafVisitor(node.data, true);
        }
        else
        {
          cursor.stack.emplace_back(node.child1, true);
          cursor.stack.emplace_back(node.child2, true);
        }
        continue;
      }

      switch (classifier(node.bounds))
      {
      case TreeOverlap::Outside:
        break;
      case TreeOverlap::Inside:
        if (node.isLeaf())
        {
          leafVisitor(node.data, true);
        }
        else
        {
          cursor.stack.emplace_back(node.child1, true);
          cursor.stack.emplace_back(node.child2, true);
        }
        break;
      case TreeOverlap::Intersecting:
        if (node.isLeaf())
        {
          leafVisitor(node.data, false);
        }
        else
        {
          cursor.stack.emplace_back(node.child1, false);
          cursor.stack.emplace_back(node.child2, false);
        }
        break;
      }
    }

    cursor.finished = cursor.stack.empty();
    return cursor.finished;
  }

  template <typename Classifier, typename LeafVisitor>
  void visit_classified(const Classifier& classifier, const LeafVisitor& leafVisitor) const
  {
    auto cursor = begin_classified();
    step_classified(cursor, classifier, leafVisitor, 0u);
  }

  /**
   * Best-first ray proximity search: visits leaves in increasing lower-bound distance to
   * `ray`, pruning subtrees whose lower-bound distance already exceeds
   * `currentBestDistance` (as tightened by `visitor(leafData, currentBestDistance)`).
   */
  template <typename LeafVisitor>
  void visit_nearest_to_ray(const vm::ray<T, 3>& ray, const LeafVisitor& visitor) const
  {
    if (m_root == NullNode)
    {
      return;
    }

    const auto minDistToBounds = [&](const vm::bbox<T, 3>& bounds) -> T {
      if (bounds.contains(ray.origin) || vm::intersect_ray_bbox(ray, bounds).has_value())
      {
        return T(0);
      }
      const auto centerDist = vm::distance(ray, bounds.center()).distance;
      const auto radius = T(0.5) * vm::length(bounds.size());
      return std::max(T(0), centerDist - radius);
    };

    struct HeapEntry
    {
      T lowerBound;
      int32_t nodeId;
      bool operator>(const HeapEntry& other) const { return lowerBound > other.lowerBound; }
    };

    std::priority_queue<HeapEntry, std::vector<HeapEntry>, std::greater<HeapEntry>> pq;
    T currentBest = std::numeric_limits<T>::infinity();
    pq.push(HeapEntry{minDistToBounds(m_nodes[m_root].bounds), m_root});

    while (!pq.empty())
    {
      const auto top = pq.top();
      pq.pop();

      if (top.lowerBound > currentBest + T(1e-6))
      {
        break;
      }

      const TreeNode& node = m_nodes[top.nodeId];
      if (node.isLeaf())
      {
        visitor(node.data, currentBest);
      }
      else
      {
        const T d1 = minDistToBounds(m_nodes[node.child1].bounds);
        if (d1 <= currentBest + T(1e-6))
        {
          pq.push(HeapEntry{d1, node.child1});
        }
        const T d2 = minDistToBounds(m_nodes[node.child2].bounds);
        if (d2 <= currentBest + T(1e-6))
        {
          pq.push(HeapEntry{d2, node.child2});
        }
      }
    }
  }

private:
  static T surfaceArea(const vm::bbox<T, 3>& bounds)
  {
    const auto d = bounds.max - bounds.min;
    return T(2) * (d.x() * d.y() + d.y() * d.z() + d.z() * d.x());
  }

  int32_t allocateNode()
  {
    if (m_freeList != NullNode)
    {
      const int32_t nodeId = m_freeList;
      m_freeList = m_nodes[nodeId].child1;
      m_nodes[nodeId].parent = NullNode;
      m_nodes[nodeId].child1 = NullNode;
      m_nodes[nodeId].child2 = NullNode;
      m_nodes[nodeId].height = 0;
      return nodeId;
    }

    const int32_t nodeId = static_cast<int32_t>(m_nodes.size());
    m_nodes.emplace_back();
    m_nodes[nodeId].height = 0;
    return nodeId;
  }

  void freeNode(const int32_t nodeId)
  {
    m_nodes[nodeId].data = U{};
    m_nodes[nodeId].parent = NullNode;
    m_nodes[nodeId].child1 = m_freeList;
    m_nodes[nodeId].child2 = NullNode;
    m_nodes[nodeId].height = -1;
    m_freeList = nodeId;
  }

  int32_t buildRange(
    std::vector<std::pair<vm::bbox<T, 3>, U>>& items,
    const size_t begin,
    const size_t end)
  {
    contract_pre(begin < end);

    if (end - begin == 1u)
    {
      contract_pre(
        !vm::is_nan(items[begin].first.min) && !vm::is_nan(items[begin].first.max));
      const int32_t leaf = allocateNode();
      m_nodes[leaf].bounds = items[begin].first;
      m_nodes[leaf].child1 = NullNode;
      m_nodes[leaf].child2 = NullNode;
      m_nodes[leaf].height = 0;
      m_nodes[leaf].data = items[begin].second;
      contract_assert(m_leafForData.emplace(std::move(items[begin].second), leaf).second);
      return leaf;
    }

    auto cMin = items[begin].first.min + items[begin].first.max;
    auto cMax = cMin;
    for (size_t i = begin + 1u; i < end; ++i)
    {
      const auto c = items[i].first.min + items[i].first.max;
      cMin = vm::min(cMin, c);
      cMax = vm::max(cMax, c);
    }

    const auto extent = cMax - cMin;
    size_t axis = 0u;
    if (extent.y() > extent.x())
    {
      axis = 1u;
    }
    if (extent.z() > extent[axis])
    {
      axis = 2u;
    }

    const size_t mid = begin + (end - begin) / 2u;
    if (extent[axis] > T(0))
    {
      std::nth_element(
        items.begin() + static_cast<std::ptrdiff_t>(begin),
        items.begin() + static_cast<std::ptrdiff_t>(mid),
        items.begin() + static_cast<std::ptrdiff_t>(end),
        [axis](const auto& lhs, const auto& rhs) {
          return (lhs.first.min[axis] + lhs.first.max[axis])
                 < (rhs.first.min[axis] + rhs.first.max[axis]);
        });
    }

    const int32_t parent = allocateNode();
    const int32_t left = buildRange(items, begin, mid);
    const int32_t right = buildRange(items, mid, end);

    m_nodes[parent].child1 = left;
    m_nodes[parent].child2 = right;
    m_nodes[parent].height = 1 + std::max(m_nodes[left].height, m_nodes[right].height);
    m_nodes[parent].bounds = vm::merge(m_nodes[left].bounds, m_nodes[right].bounds);
    m_nodes[left].parent = parent;
    m_nodes[right].parent = parent;
    return parent;
  }

  void insertLeaf(const int32_t leaf)
  {
    if (m_root == NullNode)
    {
      m_root = leaf;
      m_nodes[m_root].parent = NullNode;
      return;
    }

    const auto& leafBounds = m_nodes[leaf].bounds;
    int32_t index = m_root;
    while (!m_nodes[index].isLeaf())
    {
      const int32_t child1 = m_nodes[index].child1;
      const int32_t child2 = m_nodes[index].child2;

      const T area = surfaceArea(m_nodes[index].bounds);
      const auto combinedBounds = vm::merge(m_nodes[index].bounds, leafBounds);
      const T combinedArea = surfaceArea(combinedBounds);

      const T cost = T(2) * combinedArea;
      const T inheritanceCost = T(2) * (combinedArea - area);

      const auto childCost = [&](const int32_t child) {
        const auto cCombined = vm::merge(leafBounds, m_nodes[child].bounds);
        if (m_nodes[child].isLeaf())
        {
          return surfaceArea(cCombined) + inheritanceCost;
        }
        const T oldArea = surfaceArea(m_nodes[child].bounds);
        return (surfaceArea(cCombined) - oldArea) + inheritanceCost;
      };

      const T cost1 = childCost(child1);
      const T cost2 = childCost(child2);

      if (cost < cost1 && cost < cost2)
      {
        break;
      }

      index = (cost1 < cost2) ? child1 : child2;
    }

    const int32_t sibling = index;
    const int32_t oldParent = m_nodes[sibling].parent;
    const int32_t newParent = allocateNode();

    m_nodes[newParent].parent = oldParent;
    m_nodes[newParent].bounds = vm::merge(m_nodes[leaf].bounds, m_nodes[sibling].bounds);
    m_nodes[newParent].height = m_nodes[sibling].height + 1;

    if (oldParent != NullNode)
    {
      if (m_nodes[oldParent].child1 == sibling)
      {
        m_nodes[oldParent].child1 = newParent;
      }
      else
      {
        m_nodes[oldParent].child2 = newParent;
      }
    }
    else
    {
      m_root = newParent;
    }

    m_nodes[newParent].child1 = sibling;
    m_nodes[newParent].child2 = leaf;
    m_nodes[sibling].parent = newParent;
    m_nodes[leaf].parent = newParent;

    refitAndBalance(m_nodes[leaf].parent);
  }

  void removeLeaf(const int32_t leaf)
  {
    if (leaf == m_root)
    {
      m_root = NullNode;
      return;
    }

    const int32_t parent = m_nodes[leaf].parent;
    const int32_t grandParent = m_nodes[parent].parent;
    const int32_t sibling =
      (m_nodes[parent].child1 == leaf) ? m_nodes[parent].child2 : m_nodes[parent].child1;

    if (grandParent != NullNode)
    {
      if (m_nodes[grandParent].child1 == parent)
      {
        m_nodes[grandParent].child1 = sibling;
      }
      else
      {
        m_nodes[grandParent].child2 = sibling;
      }
      m_nodes[sibling].parent = grandParent;
      freeNode(parent);

      refitAndBalance(grandParent);
    }
    else
    {
      m_root = sibling;
      m_nodes[sibling].parent = NullNode;
      freeNode(parent);
    }
  }

  void refitAndBalance(int32_t index)
  {
    while (index != NullNode)
    {
      index = balance(index);

      const int32_t child1 = m_nodes[index].child1;
      const int32_t child2 = m_nodes[index].child2;
      contract_assert(child1 != NullNode && child2 != NullNode);

      m_nodes[index].height =
        1 + std::max(m_nodes[child1].height, m_nodes[child2].height);
      m_nodes[index].bounds = vm::merge(m_nodes[child1].bounds, m_nodes[child2].bounds);

      index = m_nodes[index].parent;
    }
  }

  int32_t balance(const int32_t iA)
  {
    if (m_nodes[iA].isLeaf() || m_nodes[iA].height < 2)
    {
      return iA;
    }

    const int32_t iB = m_nodes[iA].child1;
    const int32_t iC = m_nodes[iA].child2;
    const int32_t bal = m_nodes[iC].height - m_nodes[iB].height;

    if (bal > 1)
    {
      const int32_t iF = m_nodes[iC].child1;
      const int32_t iG = m_nodes[iC].child2;

      m_nodes[iC].child1 = iA;
      m_nodes[iC].parent = m_nodes[iA].parent;
      m_nodes[iA].parent = iC;

      if (m_nodes[iC].parent != NullNode)
      {
        if (m_nodes[m_nodes[iC].parent].child1 == iA)
        {
          m_nodes[m_nodes[iC].parent].child1 = iC;
        }
        else
        {
          m_nodes[m_nodes[iC].parent].child2 = iC;
        }
      }
      else
      {
        m_root = iC;
      }

      if (m_nodes[iF].height > m_nodes[iG].height)
      {
        m_nodes[iC].child2 = iF;
        m_nodes[iA].child2 = iG;
        m_nodes[iG].parent = iA;
        m_nodes[iA].bounds = vm::merge(m_nodes[iB].bounds, m_nodes[iG].bounds);
        m_nodes[iC].bounds = vm::merge(m_nodes[iA].bounds, m_nodes[iF].bounds);
        m_nodes[iA].height = 1 + std::max(m_nodes[iB].height, m_nodes[iG].height);
        m_nodes[iC].height = 1 + std::max(m_nodes[iA].height, m_nodes[iF].height);
      }
      else
      {
        m_nodes[iC].child2 = iG;
        m_nodes[iA].child2 = iF;
        m_nodes[iF].parent = iA;
        m_nodes[iA].bounds = vm::merge(m_nodes[iB].bounds, m_nodes[iF].bounds);
        m_nodes[iC].bounds = vm::merge(m_nodes[iA].bounds, m_nodes[iG].bounds);
        m_nodes[iA].height = 1 + std::max(m_nodes[iB].height, m_nodes[iF].height);
        m_nodes[iC].height = 1 + std::max(m_nodes[iA].height, m_nodes[iG].height);
      }

      return iC;
    }

    if (bal < -1)
    {
      const int32_t iD = m_nodes[iB].child1;
      const int32_t iE = m_nodes[iB].child2;

      m_nodes[iB].child1 = iA;
      m_nodes[iB].parent = m_nodes[iA].parent;
      m_nodes[iA].parent = iB;

      if (m_nodes[iB].parent != NullNode)
      {
        if (m_nodes[m_nodes[iB].parent].child1 == iA)
        {
          m_nodes[m_nodes[iB].parent].child1 = iB;
        }
        else
        {
          m_nodes[m_nodes[iB].parent].child2 = iB;
        }
      }
      else
      {
        m_root = iB;
      }

      if (m_nodes[iD].height > m_nodes[iE].height)
      {
        m_nodes[iB].child2 = iD;
        m_nodes[iA].child1 = iE;
        m_nodes[iE].parent = iA;
        m_nodes[iA].bounds = vm::merge(m_nodes[iC].bounds, m_nodes[iE].bounds);
        m_nodes[iB].bounds = vm::merge(m_nodes[iA].bounds, m_nodes[iD].bounds);
        m_nodes[iA].height = 1 + std::max(m_nodes[iC].height, m_nodes[iE].height);
        m_nodes[iB].height = 1 + std::max(m_nodes[iA].height, m_nodes[iD].height);
      }
      else
      {
        m_nodes[iB].child2 = iE;
        m_nodes[iA].child1 = iD;
        m_nodes[iD].parent = iA;
        m_nodes[iA].bounds = vm::merge(m_nodes[iC].bounds, m_nodes[iD].bounds);
        m_nodes[iB].bounds = vm::merge(m_nodes[iA].bounds, m_nodes[iE].bounds);
        m_nodes[iA].height = 1 + std::max(m_nodes[iC].height, m_nodes[iD].height);
        m_nodes[iB].height = 1 + std::max(m_nodes[iA].height, m_nodes[iE].height);
      }

      return iB;
    }

    return iA;
  }
};

using NodeTree = DynamicAabbTree<double, Node*>;

} // namespace tb::mdl
