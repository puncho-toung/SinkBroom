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

#pragma once

#include "mdl/Tag.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tb
{
namespace gl
{
class Material;
}

namespace mdl
{
class BrushFace;
class BrushNode;
class EntityNodeBase;
class PatchNode;

/**
 * Manages the tags used in a document and updates smart tags on taggable objects.
 */
class TagManager
{
private:
  struct CachedTagState
  {
    TagType::Type tagMask = 0;
    kdl::flat_set<TagReference> tags;
    TagAttribute::AttributeType attributeMask = 0;
  };

  struct FaceCacheKey
  {
    const gl::Material* material = nullptr;
    std::string materialName;
    int resolvedSurfaceContents = 0;
    int resolvedSurfaceFlags = 0;
  };

  struct FaceCacheLookup
  {
    const gl::Material* material = nullptr;
    std::string_view materialName;
    int resolvedSurfaceContents = 0;
    int resolvedSurfaceFlags = 0;
  };

  struct FaceCacheHash
  {
    using is_transparent = void;
    size_t operator()(const FaceCacheKey& key) const;
    size_t operator()(const FaceCacheLookup& key) const;
  };

  struct FaceCacheEq
  {
    using is_transparent = void;
    bool operator()(const FaceCacheKey& lhs, const FaceCacheKey& rhs) const;
    bool operator()(const FaceCacheKey& lhs, const FaceCacheLookup& rhs) const;
    bool operator()(const FaceCacheLookup& lhs, const FaceCacheKey& rhs) const;
  };

  struct StringHash
  {
    using is_transparent = void;
    size_t operator()(std::string_view key) const;
  };

  struct StringEq
  {
    using is_transparent = void;
    bool operator()(std::string_view lhs, std::string_view rhs) const;
  };

  std::vector<SmartTag> m_smartTags;
  std::vector<size_t> m_faceTagIndices;
  std::vector<size_t> m_ownerTagIndices;
  bool m_useFastCache = true;
  mutable std::unordered_map<FaceCacheKey, CachedTagState, FaceCacheHash, FaceCacheEq>
    m_faceCache;
  mutable std::unordered_map<std::string, CachedTagState, StringHash, StringEq>
    m_ownerCache;

public:
  /**
   * Returns a vector containing all smart tags registered with this manager.
   */
  const std::vector<SmartTag>& smartTags() const;

  /**
   * Indicates whether a smart tag with the given name is registered with this tag
   * manager.
   *
   * @param name the tag name to check
   * @return true if a tag with the given name is registered and false otherwise
   */
  bool isRegisteredSmartTag(const std::string& name) const;

  /**
   * Returns the smart tag with the given name.
   *
   * @param name the name of the smart tag with the given name
   * @return the smart tag with the given name
   *
   * @throws std::logic_error if no tag with the given name is registered
   */
  const SmartTag& smartTag(const std::string& name) const;

  /**
   * Indicates whether a smart tag with the given index is registered with this tag
   * manager.
   *
   * @param index the tag index to check
   * @return true if a tag with the given index is registered and false otherwise
   */
  bool isRegisteredSmartTag(size_t index) const;

  /**
   * Returns the smart tag with the given index.
   *
   * @param index the index of the smart tag with the given name
   * @return the smart tag with the given index
   *
   * @throws std::logic_error if no tag with the given index is registered
   */
  const SmartTag& smartTag(size_t index) const;

  /**
   * Register the given smart tags with this tag manager.
   * The smart tags are copied into the manager and indexes and types are assigned. If
   * this manager already contains any smart tags, they are cleared before registering the
   * given smart tags.
   *
   * @param tags the smart tags to register
   *
   * @throws std::logic_error if the given vector of smart tags contains more than one
   * smart tag with the same name
   */
  void registerSmartTags(const std::vector<SmartTag>& tags);

  /**
   * Clears all registered smart tags;
   */
  void clearSmartTags();

  /**
   * Drops all cached tag evaluations so subsequent updates re-evaluate matchers against
   * current material and attribute state.
   */
  void invalidateCache() const;

  /**
   * Update the smart tags of the given taggable object.
   *
   * @param taggable the object to update
   */
  void updateTags(Taggable& taggable) const;
  void updateTags(BrushFace& face, bool clearFirst = false) const;
  void updateTags(BrushNode& brushNode, bool clearFirst = false) const;
  void updateTags(PatchNode& patchNode, bool clearFirst = false) const;

private:
  bool hasOnlySmartTags(const Taggable& taggable) const;
  void updateOwnerTags(Taggable& node, const EntityNodeBase* owner, bool clearFirst) const;
};

} // namespace mdl
} // namespace tb
