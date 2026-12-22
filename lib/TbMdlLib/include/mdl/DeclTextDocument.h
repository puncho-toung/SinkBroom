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

#include "base/Result.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tb::mdl
{

struct DeclBlock
{
  std::string type;
  std::string name;
  size_t start = 0;
  size_t bodyStart = 0; // byte index just after opening '{'
  size_t bodyEnd = 0;   // byte index of closing '}'
  size_t end = 0;       // exclusive byte index just after closing '}'
};

struct Doom3EntityDef
{
  std::string name;
  std::vector<std::pair<std::string, std::string>> entries;

  bool operator==(const Doom3EntityDef&) const = default;
};

struct Doom3ModelDef
{
  std::string name;
  std::string inherit;
  std::string mesh;
  std::vector<std::pair<std::string, std::string>> anims;

  bool operator==(const Doom3ModelDef&) const = default;
};

struct Doom3ScriptObject
{
  std::string name;
  std::string base;
  std::filesystem::path sourcePath;

  bool operator==(const Doom3ScriptObject&) const = default;
};

/**
 * Lossless splitter and splicer for idTech 4 `.def` / decl files (entityDef, model, etc.).
 */
class DeclTextDocument
{
private:
  std::string m_text;
  std::string m_eol = "\n";
  std::vector<DeclBlock> m_blocks;
  bool m_unterminatedBrace = false;
  bool m_unclosedComment = false;

public:
  DeclTextDocument() = default;

  static Result<DeclTextDocument> parse(std::string text);

  const std::string& text() const;
  std::string_view lineEnding() const;
  const std::vector<DeclBlock>& blocks() const;

  bool unterminatedBrace() const;
  bool unclosedComment() const;

  /** Case-insensitive lookup returning the last block matching (type, name). */
  const DeclBlock* find(std::string_view type, std::string_view name) const;

  std::string_view body(const DeclBlock& block) const;
  std::string_view blockText(const DeclBlock& block) const;

  /** Replaces an existing matching decl in place or appends it cleanly. */
  Result<DeclTextDocument> upsert(
    std::string_view type, std::string_view name, std::string_view declText) const;

  /** Removes the matching decl block if present. */
  Result<DeclTextDocument> remove(std::string_view type, std::string_view name) const;
};

Result<Doom3EntityDef> parseEntityDefBody(std::string_view name, std::string_view body);
Doom3ModelDef parseModelDefBody(std::string_view name, std::string_view body);
std::vector<Doom3ScriptObject> scanScriptObjects(
  std::string_view scriptText, const std::filesystem::path& sourcePath = {});

} // namespace tb::mdl
