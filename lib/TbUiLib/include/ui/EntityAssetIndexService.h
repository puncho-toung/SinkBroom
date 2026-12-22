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

#pragma once

#include <QObject>

#include "mdl/EntityAssetIndex.h"
#include "ui/EntityEditorRegistry.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tb::mdl
{
struct EnvironmentConfig;
struct GameConfig;
} // namespace tb::mdl

namespace tb::ui
{

class EntityAssetIndexService : public QObject
{
  Q_OBJECT
private:
  std::shared_ptr<mdl::AssetIndexProgress> m_activeProgress;
  std::optional<AssetIndexCacheKey> m_activeKey;
  std::shared_ptr<const mdl::EntityAssetIndex> m_index;
  uint64_t m_generation = 0;
  bool m_indexing = false;

public:
  explicit EntityAssetIndexService(QObject* parent = nullptr);
  ~EntityAssetIndexService() override;

  void requestIndex(
    const mdl::EnvironmentConfig& environmentConfig,
    const mdl::GameConfig& gameConfig,
    const std::filesystem::path& gamePath,
    const std::vector<std::filesystem::path>& enabledMods,
    std::vector<std::string> materialNames,
    bool forceRefresh = false);

  void cancel();

  bool isIndexing() const;
  std::shared_ptr<const mdl::EntityAssetIndex> currentIndex() const;

  void handleIndexBuilt(
    uint64_t generation,
    const std::filesystem::path& gamePath,
    const std::vector<std::filesystem::path>& enabledMods,
    std::shared_ptr<const mdl::EntityAssetIndex> index);

signals:
  void indexingStarted();
  void indexReady(std::shared_ptr<const tb::mdl::EntityAssetIndex> index);
};

} // namespace tb::ui
