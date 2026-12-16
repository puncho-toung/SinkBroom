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

#include "gl/MaterialManager.h"

#include "base/Logger.h"
#include "gl/Material.h"
#include "gl/MaterialCollection.h"

#include "kd/const_overload.h"
#include "kd/ranges/to.h"
#include "kd/string_compare_natural.h"
#include "kd/string_format.h"

#include <algorithm>
#include <filesystem>
#include <ranges>
#include <string>
#include <unordered_set>
#include <vector>

namespace tb::gl
{

MaterialManager::MaterialManager(Logger& logger)
  : m_logger{&logger}
{
}

MaterialManager::~MaterialManager() = default;

void MaterialManager::setLogger(Logger& logger)
{
  m_logger = &logger;
}

void MaterialManager::setMaterialCollections(std::vector<MaterialCollection> collections)
{
  for (auto& collection : collections)
  {
    addMaterialCollection(std::move(collection));
  }
  updateMaterials();
}

Material* MaterialManager::replaceMaterialInPlace(Material material)
{
  auto* existing = this->material(material.name());
  if (!existing || existing->collectionName() != material.collectionName())
  {
    return nullptr;
  }

  const auto usageCount = existing->usageCount();
  *existing = std::move(material);
  existing->setUsageCount(usageCount);
  return existing;
}

Material* MaterialManager::insertMaterial(Material material)
{
  const auto collectionPath = std::filesystem::path{material.collectionName()};
  const auto nameKey = kdl::str_to_lower(material.name());

  auto colIt = std::ranges::find_if(m_collections, [&](const auto& collection) {
    return collection.path() == collectionPath;
  });

  if (colIt == m_collections.end())
  {
    auto collectionMaterials = std::vector<Material>{};
    collectionMaterials.push_back(std::move(material));
    auto newCollection = MaterialCollection{collectionPath, std::move(collectionMaterials)};
    const auto insertPos = std::ranges::upper_bound(
      m_collections,
      newCollection,
      [](const auto& lhs, const auto& rhs) {
        return kdl::ci::string_less_natural{}(
          lhs.path().generic_string(), rhs.path().generic_string());
      });
    m_collections.insert(insertPos, std::move(newCollection));
  }
  else
  {
    auto& colMaterials = colIt->materials();
    const auto insertPos = std::ranges::upper_bound(
      colMaterials,
      material,
      [](const auto& lhs, const auto& rhs) {
        return lhs.relativePath() < rhs.relativePath();
      });
    colMaterials.insert(insertPos, std::move(material));
  }

  updateMaterials();
  auto it = m_materialsByName.find(nameKey);
  return it != m_materialsByName.end() ? it->second : nullptr;
}

void MaterialManager::clear()
{
  m_collections.clear();
  m_materialsByName.clear();
  m_materials.clear();

  // Remove logging because it might fail when the document is already destroyed.
}

const Material* MaterialManager::material(const std::string& name) const
{
  auto it = m_materialsByName.find(kdl::str_to_lower(name));
  return it != m_materialsByName.end() ? it->second : nullptr;
}

Material* MaterialManager::material(const std::string& name)
{
  return KDL_CONST_OVERLOAD(material(name));
}

const std::vector<const Material*> MaterialManager::findMaterialsByTextureResourceId(
  const std::vector<ResourceId>& textureResourceIds) const
{
  const auto resourceIdSet =
    std::unordered_set<ResourceId>{textureResourceIds.begin(), textureResourceIds.end()};

  return m_materials | std::views::filter([&](const auto* material) {
           return resourceIdSet.count(material->textureResource().id()) > 0;
         })
         | kdl::ranges::to<std::vector>();
}

const std::vector<const Material*>& MaterialManager::materials() const
{
  return m_materials;
}

const std::vector<MaterialCollection>& MaterialManager::collections() const
{
  return m_collections;
}

void MaterialManager::addMaterialCollection(MaterialCollection collection)
{
  const auto index = m_collections.size();
  m_collections.push_back(std::move(collection));

  m_logger->debug() << "Added material collection " << m_collections[index].path();
}

void MaterialManager::updateMaterials()
{
  m_materialsByName.clear();
  m_materials.clear();

  for (auto& collection : m_collections)
  {
    for (auto& material : collection.materials())
    {
      const auto key = kdl::str_to_lower(material.name());

      auto mIt = m_materialsByName.find(key);
      if (mIt != m_materialsByName.end())
      {
        mIt->second = &material;
      }
      else
      {
        m_materialsByName.insert(std::make_pair(key, &material));
      }
    }
  }

  m_materials =
    m_materialsByName | std::views::values
    | std::views::transform([](auto* t) { return const_cast<const Material*>(t); })
    | kdl::ranges::to<std::vector>();
}
} // namespace tb::gl
