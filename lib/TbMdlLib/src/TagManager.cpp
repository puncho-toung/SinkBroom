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

#include "mdl/TagManager.h"

#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/Entity.h"
#include "mdl/EntityNodeBase.h"
#include "mdl/PatchNode.h"
#include "mdl/Tag.h"
#include "mdl/TagMatcher.h"
#include "mdl/TagType.h"

#include "kd/contracts.h"
#include "kd/ranges/contains.h"
#include "kd/string_compare_natural.h"

#include <fmt/format.h>

#include <algorithm>
#include <functional>
#include <stdexcept>
#include <string>

namespace tb::mdl
{
namespace
{

struct TagCmp
{
  using is_transparent = void;

  bool operator()(const SmartTag& lhs, const SmartTag& rhs) const
  {
    return kdl::ci::string_less_natural{}(lhs.name(), rhs.name());
  }

  bool operator()(const std::string& lhs, const SmartTag& rhs) const
  {
    return kdl::ci::string_less_natural{}(lhs, rhs.name());
  }

  bool operator()(const SmartTag& lhs, const std::string& rhs) const
  {
    return kdl::ci::string_less_natural{}(lhs.name(), rhs);
  }

  bool operator()(const std::string& lhs, const std::string& rhs) const
  {
    return kdl::ci::string_less_natural{}(lhs, rhs);
  }
};

size_t freeTagIndex(const size_t count)
{
  static const size_t Bits = (sizeof(TagType::Type) * 8);
  const auto index = count;
  contract_assert(index <= Bits);

  return index;
}

size_t hashCombine(size_t seed, const size_t value)
{
  seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
  return seed;
}

size_t hashFaceKey(
  const gl::Material* material,
  const std::string_view materialName,
  const int resolvedSurfaceContents,
  const int resolvedSurfaceFlags)
{
  auto seed = std::hash<const gl::Material*>{}(material);
  seed = hashCombine(seed, std::hash<std::string_view>{}(materialName));
  seed = hashCombine(seed, std::hash<int>{}(resolvedSurfaceContents));
  seed = hashCombine(seed, std::hash<int>{}(resolvedSurfaceFlags));
  return seed;
}

} // namespace

size_t TagManager::FaceCacheHash::operator()(const FaceCacheKey& key) const
{
  return hashFaceKey(
    key.material,
    key.materialName,
    key.resolvedSurfaceContents,
    key.resolvedSurfaceFlags);
}

size_t TagManager::FaceCacheHash::operator()(const FaceCacheLookup& key) const
{
  return hashFaceKey(
    key.material,
    key.materialName,
    key.resolvedSurfaceContents,
    key.resolvedSurfaceFlags);
}

bool TagManager::FaceCacheEq::operator()(
  const FaceCacheKey& lhs, const FaceCacheKey& rhs) const
{
  return lhs.material == rhs.material
         && lhs.resolvedSurfaceContents == rhs.resolvedSurfaceContents
         && lhs.resolvedSurfaceFlags == rhs.resolvedSurfaceFlags
         && lhs.materialName == rhs.materialName;
}

bool TagManager::FaceCacheEq::operator()(
  const FaceCacheKey& lhs, const FaceCacheLookup& rhs) const
{
  return lhs.material == rhs.material
         && lhs.resolvedSurfaceContents == rhs.resolvedSurfaceContents
         && lhs.resolvedSurfaceFlags == rhs.resolvedSurfaceFlags
         && lhs.materialName == rhs.materialName;
}

bool TagManager::FaceCacheEq::operator()(
  const FaceCacheLookup& lhs, const FaceCacheKey& rhs) const
{
  return lhs.material == rhs.material
         && lhs.resolvedSurfaceContents == rhs.resolvedSurfaceContents
         && lhs.resolvedSurfaceFlags == rhs.resolvedSurfaceFlags
         && lhs.materialName == rhs.materialName;
}

size_t TagManager::StringHash::operator()(const std::string_view key) const
{
  return std::hash<std::string_view>{}(key);
}

bool TagManager::StringEq::operator()(
  const std::string_view lhs, const std::string_view rhs) const
{
  return lhs == rhs;
}

const std::vector<SmartTag>& TagManager::smartTags() const
{
  return m_smartTags;
}

bool TagManager::isRegisteredSmartTag(const std::string& name) const
{
  const auto iTag = std::ranges::lower_bound(m_smartTags, name, TagCmp{});
  return iTag != m_smartTags.end() && iTag->name() == name;
}

const SmartTag& TagManager::smartTag(const std::string& name) const
{
  if (const auto iTag = std::ranges::lower_bound(m_smartTags, name, TagCmp{});
      iTag != m_smartTags.end() && iTag->name() == name)
  {
    return *iTag;
  }
  throw std::logic_error{"Smart tag not registered"};
}

bool TagManager::isRegisteredSmartTag(const size_t index) const
{
  return kdl::ranges::contains(m_smartTags, index, &SmartTag::index);
}

const SmartTag& TagManager::smartTag(const size_t index) const
{
  if (const auto it = std::ranges::find_if(
        m_smartTags, [&](const auto& tag) { return tag.index() == index; });
      it != std::end(m_smartTags))
  {
    return *it;
  }
  throw std::logic_error{"Smart tag not registered"};
}

void TagManager::registerSmartTags(const std::vector<SmartTag>& tags)
{
  auto newTags = kdl::flat_set<SmartTag, TagCmp>{};
  for (const auto& tag : tags)
  {
    auto indexedTag = tag;
    indexedTag.setIndex(freeTagIndex(newTags.size()));

    if (!newTags.insert(std::move(indexedTag)).second)
    {
      throw std::logic_error{
        fmt::format("Smart tag '{}' already registered", tag.name())};
    }
  }

  m_smartTags = newTags.extract();

  invalidateCache();
  m_faceTagIndices.clear();
  m_ownerTagIndices.clear();
  m_useFastCache = true;
  for (size_t i = 0; i < m_smartTags.size(); ++i)
  {
    const auto* matcher = &m_smartTags[i].matcher();
    if (
      dynamic_cast<const MaterialNameTagMatcher*>(matcher)
      || dynamic_cast<const SurfaceParmTagMatcher*>(matcher)
      || dynamic_cast<const ContentFlagsTagMatcher*>(matcher)
      || dynamic_cast<const SurfaceFlagsTagMatcher*>(matcher))
    {
      m_faceTagIndices.push_back(i);
    }
    else if (dynamic_cast<const EntityClassNameTagMatcher*>(matcher))
    {
      m_ownerTagIndices.push_back(i);
    }
    else
    {
      m_useFastCache = false;
    }
  }
}

void TagManager::clearSmartTags()
{
  m_smartTags.clear();
  m_faceTagIndices.clear();
  m_ownerTagIndices.clear();
  m_useFastCache = true;
  invalidateCache();
}

void TagManager::invalidateCache() const
{
  m_faceCache.clear();
  m_ownerCache.clear();
}

bool TagManager::hasOnlySmartTags(const Taggable& taggable) const
{
  if (!taggable.hasAnyTag())
  {
    return true;
  }
  if (m_smartTags.empty())
  {
    return false;
  }

  const void* beginPtr = m_smartTags.data();
  const void* endPtr = m_smartTags.data() + m_smartTags.size();
  const auto ge = std::greater_equal<const void*>{};
  const auto lt = std::less<const void*>{};

  for (const auto& tagRef : taggable.tags())
  {
    const void* ptr = &tagRef.tag();
    if (!ge(ptr, beginPtr) || !lt(ptr, endPtr))
    {
      return false;
    }
  }
  return true;
}

void TagManager::updateTags(Taggable& taggable) const
{
  for (const auto& tag : m_smartTags)
  {
    tag.update(taggable);
  }
}

void TagManager::updateTags(BrushFace& face, const bool clearFirst) const
{
  if (!m_useFastCache || (!clearFirst && !hasOnlySmartTags(face)))
  {
    if (clearFirst)
    {
      face.Taggable::clearTags();
    }
    updateTags(static_cast<Taggable&>(face));
    return;
  }

  const auto lookup = FaceCacheLookup{
    face.material(),
    face.materialName(),
    face.resolvedSurfaceContents(),
    face.resolvedSurfaceFlags()};

  if (const auto it = m_faceCache.find(lookup); it != m_faceCache.end())
  {
    const auto& cached = it->second;
    face.setTags(cached.tagMask, cached.tags, cached.attributeMask);
    return;
  }

  auto state = CachedTagState{};
  for (const auto idx : m_faceTagIndices)
  {
    const auto& smartTag = m_smartTags[idx];
    if (smartTag.matches(face))
    {
      state.tagMask |= smartTag.type();
      state.tags.emplace(smartTag);
      for (const auto& attribute : smartTag.attributes())
      {
        state.attributeMask |= attribute.type;
      }
    }
  }

  face.setTags(state.tagMask, state.tags, state.attributeMask);
  m_faceCache.emplace(
    FaceCacheKey{
      lookup.material,
      std::string{lookup.materialName},
      lookup.resolvedSurfaceContents,
      lookup.resolvedSurfaceFlags},
    std::move(state));
}

void TagManager::updateTags(BrushNode& brushNode, const bool clearFirst) const
{
  updateOwnerTags(brushNode, brushNode.entity(), clearFirst);
}

void TagManager::updateTags(PatchNode& patchNode, const bool clearFirst) const
{
  updateOwnerTags(patchNode, patchNode.entity(), clearFirst);
}

void TagManager::updateOwnerTags(
  Taggable& node, const EntityNodeBase* owner, const bool clearFirst) const
{
  if (!m_useFastCache || (!clearFirst && !hasOnlySmartTags(node)))
  {
    if (clearFirst)
    {
      node.Taggable::clearTags();
    }
    updateTags(node);
    return;
  }

  if (!owner)
  {
    static const auto emptyTags = kdl::flat_set<TagReference>{};
    node.setTags(0, emptyTags, 0);
    return;
  }

  const auto classname = std::string_view{owner->entity().classname()};
  if (const auto it = m_ownerCache.find(classname); it != m_ownerCache.end())
  {
    const auto& cached = it->second;
    node.setTags(cached.tagMask, cached.tags, cached.attributeMask);
    return;
  }

  auto state = CachedTagState{};
  for (const auto idx : m_ownerTagIndices)
  {
    const auto& smartTag = m_smartTags[idx];
    if (smartTag.matches(node))
    {
      state.tagMask |= smartTag.type();
      state.tags.emplace(smartTag);
      for (const auto& attribute : smartTag.attributes())
      {
        state.attributeMask |= attribute.type;
      }
    }
  }

  node.setTags(state.tagMask, state.tags, state.attributeMask);
  m_ownerCache.emplace(std::string{classname}, std::move(state));
}

} // namespace tb::mdl
