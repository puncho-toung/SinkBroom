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
#include "el/Value.h"

#include "kd/reflection_decl.h"

#include <filesystem>
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tb::mdl
{

/**
 * How a material-level keyword is written inside a Doom 3 / RBDOOM-3-BFG material decl.
 */
enum class MaterialKeywordKind
{
  /** Bare flag with no arguments, e.g. `ssr`, `twoSided`. */
  Flag,
  /** Keyword followed by one or more numbers (some keywords allow 0), e.g. `anisotropy 0.5`. */
  Numbers,
  /** Keyword followed by one choice token from `choices`, e.g. `sort decal`. */
  Choice,
  /** Mutually exclusive bare keyword chosen from `choices` (no prefix word), e.g. `stone`. */
  BareChoice,
  /** Keyword followed by free-form argument text, e.g. `emissive 1.0`, `slot pom 0.04 8 16 1.0`. */
  FreeText,
};

std::ostream& operator<<(std::ostream& lhs, MaterialKeywordKind rhs);
std::string_view materialKeywordKindName(MaterialKeywordKind kind);
std::optional<MaterialKeywordKind> parseMaterialKeywordKind(std::string_view name);

/**
 * Definition of one material-level keyword shown in the Edit .mtr window.
 */
struct MaterialKeywordDef
{
  std::string name;
  std::string group;
  MaterialKeywordKind kind = MaterialKeywordKind::Flag;
  std::string defaultArg;
  std::vector<std::string> choices;
  std::string description;

  kdl_reflect_decl(
    MaterialKeywordDef, name, group, kind, defaultArg, choices, description);
};

/**
 * Per-game configurable list of material-level keywords (`MaterialKeywords.cfg`).
 */
struct MaterialKeywordConfig
{
  std::vector<MaterialKeywordDef> keywords;

  kdl_reflect_decl(MaterialKeywordConfig, keywords);
};

/**
 * State of one keyword entry read from a material declaration's top-level block.
 */
struct MaterialKeywordState
{
  bool present = false;
  std::string argText;

  kdl_reflect_decl(MaterialKeywordState, present, argText);
};

/**
 * Result of moving a material declaration between two `.mtr` texts.
 */
struct MoveMaterialTextResult
{
  std::string updatedSourceText;
  std::string updatedTargetText;

  kdl_reflect_decl(MoveMaterialTextResult, updatedSourceText, updatedTargetText);
};

/**
 * Returns the built-in table of material-level keywords parsed by RBDOOM-3-BFG's
 * `idMaterial::ParseMaterial`, ordered by group (Reflection, Emissive and glow,
 * Shading model, Shadows and AO, Surface, Lights and portals, Other).
 */
const std::vector<MaterialKeywordDef>& defaultMaterialKeywords();

/**
 * Returns the default `MaterialKeywordConfig` populated with `defaultMaterialKeywords()`.
 */
MaterialKeywordConfig defaultMaterialKeywordConfig();

/**
 * Converts a `MaterialKeywordConfig` to an EL value (version 1).
 */
el::Value toValue(const MaterialKeywordConfig& config);

/**
 * Formats a `MaterialKeywordConfig` as plain-text EL/JSON with one keyword per line,
 * readable and editable by hand.
 */
std::string serializeMaterialKeywordConfig(const MaterialKeywordConfig& config);

/**
 * Parses a `MaterialKeywordConfig` from `MaterialKeywords.cfg` text.
 */
Result<MaterialKeywordConfig> parseMaterialKeywordConfig(std::string_view str);

/**
 * Reads top-level material keywords from `declText` (the slice returned by
 * `materialDeclText`) for every entry in `table`. Comments (`//`, `/* * /`), quoted
 * strings, stage blocks `{ }`, and arguments of non-table directives (such as image
 * shortcuts) are skipped; matching is case-insensitive.
 */
std::vector<MaterialKeywordState> readMaterialKeywords(
  std::string_view declText, const std::vector<MaterialKeywordDef>& table);

/**
 * Returns a new decl text with `keyword` added, updated, or removed at top level while
 * preserving every other byte (comments, blank lines, CRLF/LF line endings, indentation,
 * stage blocks). Setting `keyword` to the state it already has returns `declText`
 * unchanged byte-for-byte.
 */
std::string setMaterialKeyword(
  std::string_view declText,
  const MaterialKeywordDef& keyword,
  bool enabled,
  std::string_view argText,
  const std::vector<MaterialKeywordDef>& table);

/**
 * Validates that `editedDeclText` is a single well-formed material declaration with
 * balanced braces whose canonical name matches `expectedDeclPath` (no rename).
 */
Result<void> validateEditedMaterialDecl(
  std::string_view expectedDeclPath, std::string_view editedDeclText);

/**
 * Validates a new material decl path (slash-separated segments each checked with
 * `sanitizeMaterialIdentifier`, no backslashes or empty segments). Returns the
 * normalized path on success.
 */
Result<std::string> validateNewMaterialDeclPath(std::string_view rawDeclPath);

/**
 * Builds an empty material declaration: `<declPath>\n{\n}\n`.
 */
std::string makeEmptyMaterialDeclText(std::string_view declPath);

/**
 * Adds a new empty material declaration to `mtrText`, refusing invalid names or
 * duplicates (compared by `canonicalIdTech4DeclName`).
 */
Result<std::string> addNewMaterialToMtrText(
  std::string_view mtrText, std::string_view newDeclPath);

/**
 * Duplicates `sourceDeclPath` inside `mtrText` under `newDeclPath`, keeping the source's
 * exact body, comments, stages, and formatting, and refusing invalid or duplicate names.
 */
Result<std::string> duplicateMaterialInMtrText(
  std::string_view mtrText, std::string_view sourceDeclPath, std::string_view newDeclPath);

/**
 * Deletes `declPath` from `mtrText`, refusing if `declPath` is not present.
 */
Result<std::string> deleteMaterialFromMtrText(
  std::string_view mtrText, std::string_view declPath);

/**
 * Moves `declPath` from `sourceMtrText` into `targetMtrText`, refusing if `declPath` is
 * missing from the source or already exists in the target.
 */
Result<MoveMaterialTextResult> moveMaterialBetweenMtrTexts(
  std::string_view sourceMtrText,
  std::string_view targetMtrText,
  std::string_view declPath);

/**
 * Moves `declPath` from `sourceMtrPath` to `targetMtrPath` on disk, writing the target
 * file atomically FIRST before removing from the source file atomically. Refuses if the
 * files are identical or the target already contains a decl with the same canonical name.
 */
Result<void> moveMaterialBetweenMtrFiles(
  const std::filesystem::path& sourceMtrPath,
  const std::filesystem::path& targetMtrPath,
  std::string_view declPath);

} // namespace tb::mdl
