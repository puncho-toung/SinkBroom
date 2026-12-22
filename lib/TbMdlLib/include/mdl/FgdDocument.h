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
#include "mdl/EntityBlueprint.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tb::mdl
{

struct FgdBlock
{
  enum class Kind
  {
    PointClass,
    SolidClass,
    BaseClass,
    OtherClass,
    Include,
  };

  Kind kind = Kind::PointClass;
  std::string name;
  size_t metaStart = 0;
  size_t start = 0;
  size_t end = 0;
  std::optional<std::string> rawModelExpression;
  std::vector<BlueprintHeaderAttribute> extraHeaderAttributes;
  std::string metaComment;
};

FgdBlock::Kind fgdBlockKindFromBlueprintKind(BlueprintClassKind kind);
std::optional<BlueprintClassKind> blueprintKindFromFgdBlockKind(FgdBlock::Kind kind);

/**
 * Lossless byte-span scanner and splicer for FGD files.
 * Preserves every unrelated byte, comment, whitespace, and line ending when updating,
 * inserting, or removing entity class blocks or @include directives.
 */
class FgdDocument
{
private:
  std::string m_text;
  std::string m_eol = "\n";
  std::vector<FgdBlock> m_blocks;

public:
  FgdDocument() = default;

  static Result<FgdDocument> parse(std::string text);

  const std::string& text() const;
  std::string_view lineEnding() const;
  const std::vector<FgdBlock>& blocks() const;

  std::vector<std::string> includes() const;

  /** Returns the last occurrence matching kind and name (matching TrenchBroom's override
   * rule). */
  const FgdBlock* findClass(FgdBlock::Kind kind, std::string_view name) const;

  /** Returns the last class block (PointClass/SolidClass/BaseClass) matching name. */
  const FgdBlock* findClassByName(std::string_view name) const;

  std::string_view blockText(const FgdBlock& block) const;
  std::string_view blockTextWithMeta(const FgdBlock& block) const;

  /** Splices newBlockText in place of the existing matching class (including its
   * preceding // @sinkbroom metadata comment) or appends it cleanly to the document. */
  Result<FgdDocument> upsertClass(
    FgdBlock::Kind kind, std::string_view name, std::string_view newBlockText) const;

  /** Removes the matching class block (and its preceding // @sinkbroom metadata comment).
   */
  Result<FgdDocument> removeClass(FgdBlock::Kind kind, std::string_view name) const;

  /** Ensures @include "<relativePath>" is present before the first class block so later
   * overrides win. No-op if the include already exists. */
  Result<FgdDocument> withInclude(std::string_view relativePath) const;
};

} // namespace tb::mdl
