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

#include "base/Result.h"
#include "mdl/MapFormat.h"
#include "mdl/NodeSerializer.h"

#include <deque>
#include <filesystem>
#include <iosfwd>
#include <memory>
#include <string>
#include <string_view>
#include <vector>


namespace tb
{
namespace mdl
{
class BezierPatch;
class Brush;
class BrushNode;
class BrushFace;
class EntityProperty;
class Node;
class PatchNode;

class SerializedMapSnapshot
{
private:
  static constexpr size_t ArenaChunkCapacity = 1048576u;
  std::vector<std::shared_ptr<const std::string>> m_ownedBlocks;
  std::deque<std::string> m_arenas;
  std::vector<std::string_view> m_slices;
  size_t m_totalBytes = 0u;

public:
  void appendTransient(std::string_view text);
  void appendOwned(std::shared_ptr<const std::string> text);

  size_t totalBytes() const { return m_totalBytes; }
  bool empty() const { return m_totalBytes == 0u; }

  std::string toString() const;
  Result<void> writeToFile(const std::filesystem::path& path) const;
};

class MapFileSerializer : public NodeSerializer
{
private:
  using LineStack = std::vector<size_t>;
  LineStack m_startLineStack;
  size_t m_line;
  MapFormat m_format;
  std::ostream* m_stream = nullptr;
  SerializedMapSnapshot* m_snapshot = nullptr;

protected:
  struct PrecomputedString
  {
    std::string string;
    size_t lineCount;
  };

public:
  static std::unique_ptr<NodeSerializer> create(MapFormat format, std::ostream& stream);
  static std::unique_ptr<NodeSerializer> createSnapshot(
    MapFormat format, SerializedMapSnapshot& snapshot);

protected:
  MapFileSerializer(MapFormat format, std::ostream& stream);
  MapFileSerializer(MapFormat format, SerializedMapSnapshot& snapshot);

private:
  void doBeginFile(
    const std::vector<const Node*>& rootNodes, kdl::task_manager& taskManager) override;
  void doEndFile() override;

  void doBeginEntity(const Node& node) override;
  void doEndEntity(const Node& node) override;
  void doEntityProperty(const EntityProperty& attribute) override;
  void doEntityPropertiesBlock(
    const Node& node, const std::vector<EntityProperty>& properties) override;
  void doBrush(const BrushNode& brushNode) override;
  void doBrushFace(const BrushFace& face) override;

  void doPatch(const PatchNode& patchNode) override;

private:
  void emitTransient(std::string_view text);
  void emitOwned(const std::shared_ptr<const std::string>& text);
  void setFilePosition(const Node& node);
  size_t startLine();

private: // threadsafe
  virtual void doWriteBrushFace(std::ostream& stream, const BrushFace& face) const = 0;
  PrecomputedString writeBrushFaces(const Brush& brush) const;
  virtual PrecomputedString doWritePatch(const BezierPatch& patch) const;
};

} // namespace mdl
} // namespace tb
