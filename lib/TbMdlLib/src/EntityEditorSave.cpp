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

#include "mdl/EntityEditorSave.h"

#include "base/Logger.h"
#include "base/ParserStatus.h"
#include "mdl/DeclTextDocument.h"
#include "mdl/EntityDefWriter.h"
#include "mdl/EntityDefinitionClassInfo.h"
#include "mdl/EntityFgdWriter.h"
#include "mdl/EntityScriptWriter.h"
#include "mdl/FgdDocument.h"
#include "mdl/FgdParser.h"

#include "kd/string_compare.h"
#include "kd/string_format.h"

#include <fmt/format.h>
#include <fmt/std.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <fstream>
#include <iterator>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace tb::mdl
{
namespace
{

std::atomic<uint64_t> g_tempWriteCounter{0u};

Result<std::optional<std::string>> readBinaryFile(const std::filesystem::path& path)
{
  auto ec = std::error_code{};
  if (!std::filesystem::exists(path, ec))
  {
    return std::optional<std::string>{std::nullopt};
  }
  auto stream = std::ifstream{path, std::ios::binary};
  if (!stream.is_open())
  {
    return Error{fmt::format("Failed to open '{}' for reading", path)};
  }
  auto content = std::string{
    std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
  if (stream.bad())
  {
    return Error{fmt::format("I/O error while reading '{}'", path)};
  }
  return std::optional<std::string>{std::move(content)};
}

Result<void> writeBinaryFileAtomic(
  const std::filesystem::path& path, const std::string& content)
{
  auto ec = std::error_code{};
  if (const auto parent = path.parent_path(); !parent.empty())
  {
    std::filesystem::create_directories(parent, ec);
    if (ec)
    {
      return Error{fmt::format("Failed to create directory '{}': {}", parent, ec.message())};
    }
  }

  const auto suffix = g_tempWriteCounter.fetch_add(1u);
  auto tempPath = path;
  tempPath += fmt::format(".sbtmp.{}", suffix);

  {
    auto stream = std::ofstream{tempPath, std::ios::binary | std::ios::trunc};
    if (!stream.is_open())
    {
      return Error{fmt::format("Failed to open temp file '{}' for writing", tempPath)};
    }
    stream.write(content.data(), static_cast<std::streamsize>(content.size()));
    stream.flush();
    if (!stream.good())
    {
      stream.close();
      std::filesystem::remove(tempPath, ec);
      return Error{fmt::format("Failed to write temp file '{}'", tempPath)};
    }
  }

  // Atomically replace target without deleting it first: MoveFileExW on Windows,
  // rename() on POSIX.
#ifdef _WIN32
  if (!MoveFileExW(
        tempPath.c_str(),
        path.c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
  {
    const auto lastErr = GetLastError();
    auto removeEc = std::error_code{};
    std::filesystem::remove(tempPath, removeEc);
    return Error{fmt::format(
      "Failed to replace '{}' with '{}' (Win32 error {})",
      path,
      tempPath,
      lastErr)};
  }
#else
  std::filesystem::rename(tempPath, path, ec);
  if (ec)
  {
    auto removeEc = std::error_code{};
    std::filesystem::remove(tempPath, removeEc);
    return Error{
      fmt::format("Failed to move '{}' into '{}': {}", tempPath, path, ec.message())};
  }
#endif

  return kdl::void_success;
}

Result<std::optional<std::string>> readForPlanning(
  const EntitySaveRequest& request, const std::filesystem::path& path)
{
  if (request.readFile)
  {
    auto res = request.readFile(path);
    if (res.is_error())
    {
      // Treat missing file in custom reader as non-existent (new file)
      return std::optional<std::string>{std::nullopt};
    }
    return std::optional<std::string>{std::move(res.value())};
  }
  return readBinaryFile(path);
}

class FgdValidationStatus : public ParserStatus
{
private:
  struct DiscardLogger : public Logger
  {
    void doLog(LogLevel, std::string_view) override {}
  };
  static DiscardLogger& discardLogger()
  {
    static auto logger = DiscardLogger{};
    return logger;
  }

public:
  std::vector<std::string> errors;
  std::vector<std::string> warnings;

  FgdValidationStatus()
    : ParserStatus{discardLogger(), ""}
  {
  }

protected:
  void doProgress(double) override {}
  void doLog(const LogLevel level, const std::string& str) override
  {
    if (level == LogLevel::Error)
    {
      errors.push_back(str);
    }
    else if (level == LogLevel::Warn)
    {
      warnings.push_back(str);
    }
  }
};

std::string makeRelativeScriptIncludePath(
  const std::filesystem::path& modRoot, const std::filesystem::path& scriptAbsPath)
{
  if (!modRoot.empty())
  {
    const auto rel = scriptAbsPath.lexically_relative(modRoot);
    if (!rel.empty() && !rel.is_absolute() && !rel.generic_string().starts_with(".."))
    {
      return rel.generic_string();
    }
  }
  return (std::filesystem::path{"script"} / scriptAbsPath.filename()).generic_string();
}

std::string detectLineEndingOrDefault(const std::optional<std::string>& text)
{
  if (!text)
  {
    return "\n";
  }
  const auto pos = text->find('\n');
  if (pos != std::string::npos && pos > 0u && (*text)[pos - 1u] == '\r')
  {
    return "\r\n";
  }
  return "\n";
}

} // namespace

Result<EntitySavePlan> planEntitySave(const EntitySaveRequest& request)
{
  // 1. Basic validation
  if (const auto nameErr = validateEntityName(request.blueprint.name))
  {
    return Error{*nameErr};
  }
  if (request.targetFgdPath.empty())
  {
    return Error{"Target FGD collection path cannot be empty."};
  }

  // Read target FGD first to check read-only header & line ending
  auto origFgdRes = readForPlanning(request, request.targetFgdPath);
  if (origFgdRes.is_error())
  {
    return std::get<Error>(origFgdRes.error());
  }
  const auto origFgd = std::move(origFgdRes.value());

  std::string fgdFirstLine;
  if (origFgd)
  {
    const auto nl = origFgd->find('\n');
    fgdFirstLine = nl != std::string::npos ? origFgd->substr(0u, nl) : *origFgd;
    if (!fgdFirstLine.empty() && fgdFirstLine.back() == '\r')
    {
      fgdFirstLine.pop_back();
    }
  }
  if (isReadOnlyCollection(
        request.targetFgdPath, request.targetFgdOrigin, fgdFirstLine))
  {
    return Error{fmt::format(
      "Target FGD collection '{}' is read-only. Create a user overlay or standalone fork first.",
      request.targetFgdPath.filename())};
  }

  const auto fgdEol = detectLineEndingOrDefault(origFgd);

  // Prepare blueprint copy with resolved defFile/scriptFile metadata if saving them
  auto bp = request.blueprint;
  const auto hasScript =
    request.writeScript && bp.script.mode != ScriptMode::Inherit;

  std::filesystem::path resolvedDefPath;
  if (request.writeDef)
  {
    resolvedDefPath = !bp.defFile.empty()
                        ? request.paths.defFile(bp.defFile)
                        : request.paths.defaultDefFileForEntity(bp.name);
    if (resolvedDefPath.empty())
    {
      return Error{fmt::format("Invalid or unsafe .def file path '{}'.", bp.defFile)};
    }
    if (bp.defFile.empty())
    {
      bp.defFile = (std::filesystem::path{"def"} / resolvedDefPath.filename()).generic_string();
    }
  }

  std::filesystem::path resolvedScriptPath;
  if (hasScript)
  {
    resolvedScriptPath = !bp.scriptFile.empty()
                           ? request.paths.scriptFile(bp.scriptFile)
                           : request.paths.defaultScriptFileForEntity(bp.name);
    if (resolvedScriptPath.empty())
    {
      return Error{
        fmt::format("Invalid or unsafe .script file path '{}'.", bp.scriptFile)};
    }
    if (bp.scriptFile.empty())
    {
      bp.scriptFile = makeRelativeScriptIncludePath(
        request.paths.modDir, resolvedScriptPath);
    }
    if (bp.script.objectName.empty())
    {
      bp.script.objectName = bp.name;
    }
  }

  // 2. Generate code + collect problems
  const auto codeCtx = EntityCodeContext{
    request.catalog,
    request.assetIndex,
    request.collection,
    request.defaultColor,
    fgdEol,
  };
  const auto generated = generateEntityCode(bp, codeCtx);

  for (const auto& problem : generated.problems)
  {
    if (problem.severity == CodeProblemSeverity::Error)
    {
      return Error{fmt::format("{}: {}", problem.field, problem.message)};
    }
  }

  auto plan = EntitySavePlan{};
  plan.warnings = generated.problems;

  // Helper to stage writes in required order: [Script, Def, ScriptAggregator, ScriptEntry, Fgd]
  std::optional<PlannedFileWrite> scriptWrite;
  std::optional<PlannedFileWrite> defWrite;
  std::optional<PlannedFileWrite> aggregatorWrite;
  std::optional<PlannedFileWrite> entryWrite;

  // 3. Plan Script write + registration
  if (hasScript)
  {
    if (const auto issue = checkScriptBalance(generated.script))
    {
      return Error{fmt::format(
        "Script syntax balance error on line {}: {}", issue->line, issue->message)};
    }

    auto origScriptRes = readForPlanning(request, resolvedScriptPath);
    if (origScriptRes.is_error())
    {
      return std::get<Error>(origScriptRes.error());
    }
    const auto origScript = std::move(origScriptRes.value());

    // Warn if overwriting a manually edited script with Generated mode
    if (
      origScript && bp.script.mode == ScriptMode::Generated
      && !scriptIsUnmodifiedGenerated(*origScript))
    {
      plan.warnings.push_back(CodeProblem{
        CodeProblemSeverity::Warning,
        "script",
        fmt::format(
          "Existing script '{}' has manual edits that will be overwritten.",
          resolvedScriptPath.filename())});
    }

    scriptWrite = PlannedFileWrite{
      PlannedFileRole::Script,
      resolvedScriptPath,
      origScript,
      generated.script,
      true,
    };

    if (request.scriptRegistration != ScriptRegistration::Manual)
    {
      const auto scriptRelInc = makeRelativeScriptIncludePath(
        request.paths.modDir, resolvedScriptPath);
      const auto aggPath = request.paths.scriptFile(request.scriptAggregatorRelPath);
      if (aggPath.empty())
      {
        return Error{fmt::format(
          "Invalid or unsafe script aggregator path '{}'.",
          request.scriptAggregatorRelPath)};
      }
      auto origAggRes = readForPlanning(request, aggPath);
      if (origAggRes.is_error())
      {
        return std::get<Error>(origAggRes.error());
      }
      const auto origAgg = std::move(origAggRes.value());
      const auto aggEol = detectLineEndingOrDefault(origAgg);

      auto deps = std::vector<std::string>{};
      if (request.assetIndex != nullptr && !bp.script.baseObject.empty())
      {
        if (const auto* baseObj =
              request.assetIndex->findScriptObject(bp.script.baseObject);
            baseObj != nullptr && !baseObj->sourcePath.empty())
        {
          deps.push_back(baseObj->sourcePath.generic_string());
        }
      }

      const auto newAgg = withAggregatorInclude(
        origAgg.value_or(""), scriptRelInc, deps, aggEol);
      if (!origAgg || *origAgg != newAgg)
      {
        aggregatorWrite = PlannedFileWrite{
          PlannedFileRole::ScriptAggregator,
          aggPath,
          origAgg,
          newAgg,
          true,
        };
      }

      const auto entryFileName =
        (request.scriptRegistration == ScriptRegistration::DoomMain)
          ? "doom_main.script"
          : "mod_main.script";
      const auto entryPath = request.paths.scriptFile(entryFileName);
      if (entryPath.empty())
      {
        return Error{
          fmt::format("Invalid or unsafe script entry path '{}'.", entryFileName)};
      }
      auto origEntryRes = readForPlanning(request, entryPath);
      if (origEntryRes.is_error())
      {
        return std::get<Error>(origEntryRes.error());
      }
      const auto origEntry = std::move(origEntryRes.value());
      const auto entryEol = detectLineEndingOrDefault(origEntry);
      const auto aggRelInc =
        makeRelativeScriptIncludePath(request.paths.modDir, aggPath);

      const auto newEntry = withScriptInclude(
        origEntry.value_or(""), aggRelInc, "doom_main", entryEol);
      if (!origEntry || *origEntry != newEntry)
      {
        entryWrite = PlannedFileWrite{
          PlannedFileRole::ScriptEntry,
          entryPath,
          origEntry,
          newEntry,
          true,
        };
      }
    }
  }

  // 4. Plan .def write
  if (request.writeDef)
  {
    auto origDefRes = readForPlanning(request, resolvedDefPath);
    if (origDefRes.is_error())
    {
      return std::get<Error>(origDefRes.error());
    }
    const auto origDef = std::move(origDefRes.value());
    const auto defEol = detectLineEndingOrDefault(origDef);

    auto defDocRes = DeclTextDocument::parse(origDef.value_or(""));
    if (defDocRes.is_error())
    {
      return std::get<Error>(defDocRes.error());
    }
    const auto& defDoc = defDocRes.value();
    if (defDoc.unterminatedBrace() || defDoc.unclosedComment())
    {
      return Error{fmt::format(
        "Existing def file '{}' has unclosed braces or comments; refusing to splice.",
        resolvedDefPath)};
    }

    if (
      !request.allowOverwriteDefInSameFile
      && defDoc.find("entityDef", bp.name) != nullptr)
    {
      return Error{fmt::format(
        "entityDef '{}' already exists in '{}'.", bp.name, resolvedDefPath.filename())};
    }

    const auto defText = writeEntityDef(bp, defEol);
    auto splicedDefRes = defDoc.upsert("entityDef", bp.name, defText);
    if (splicedDefRes.is_error())
    {
      return std::get<Error>(splicedDefRes.error());
    }

    defWrite = PlannedFileWrite{
      PlannedFileRole::Def,
      resolvedDefPath,
      origDef,
      splicedDefRes.value().text(),
      true,
    };
  }

  // 5. Plan FGD splice + validate via FgdParser
  auto fgdDocRes = FgdDocument::parse(origFgd.value_or(""));
  if (fgdDocRes.is_error())
  {
    return Error{fmt::format(
      "Failed to parse target FGD '{}': {}",
      request.targetFgdPath,
      std::get<Error>(fgdDocRes.error()).msg)};
  }

  const auto fgdBlockText = writeFgdClassWithMetadata(bp, fgdEol);
  auto splicedFgdRes = fgdDocRes.value().upsertClass(
    fgdBlockKindFromBlueprintKind(bp.kind), bp.name, fgdBlockText);
  if (splicedFgdRes.is_error())
  {
    return std::get<Error>(splicedFgdRes.error());
  }
  const auto newFgdText = splicedFgdRes.value().text();

  // Validate spliced FGD block/file via FgdParser (allow warnings like duplicate class
  // overrides, reject errors!)
  {
    auto status = FgdValidationStatus{};
    try
    {
      auto parser = FgdParser{
        fgdBlockText, request.defaultColor};
      (void)parser.parseClassInfosOnly(status);
    }
    catch (const std::exception& e)
    {
      return Error{fmt::format("Generated FGD failed validation: {}", e.what())};
    }
    if (!status.errors.empty())
    {
      return Error{
        fmt::format("Generated FGD failed validation: {}", status.errors.front())};
    }
  }

  auto fgdWrite = PlannedFileWrite{
    PlannedFileRole::Fgd,
    request.targetFgdPath,
    origFgd,
    newFgdText,
    true,
  };

  // Assemble writes in strict order: [Script, Def, ScriptAggregator, ScriptEntry, Fgd]
  if (scriptWrite)
  {
    plan.writes.push_back(std::move(*scriptWrite));
  }
  if (defWrite)
  {
    plan.writes.push_back(std::move(*defWrite));
  }
  if (aggregatorWrite)
  {
    plan.writes.push_back(std::move(*aggregatorWrite));
  }
  if (entryWrite)
  {
    plan.writes.push_back(std::move(*entryWrite));
  }
  plan.writes.push_back(std::move(fgdWrite));

  plan.summary = fmt::format(
    "Save '{}' ({} file{})",
    bp.name,
    plan.writes.size(),
    plan.writes.size() == 1u ? "" : "s");

  return plan;
}

Result<EntitySaveReport> commitEntitySave(const EntitySavePlan& plan)
{
  // 1. Pre-flight conflict check: re-read every target file and verify it still matches
  //    expectedOriginalContent!
  for (const auto& write : plan.writes)
  {
    auto currentRes = readBinaryFile(write.path);
    if (currentRes.is_error())
    {
      return std::get<Error>(currentRes.error());
    }
    const auto& current = currentRes.value();
    if (current != write.expectedOriginalContent)
    {
      return Error{fmt::format(
        "File '{}' was modified externally since planning; aborting save to avoid data loss.",
        write.path)};
    }
  }

  auto report = EntitySaveReport{};
  struct RollbackEntry
  {
    std::filesystem::path path;
    std::optional<std::string> previousContent;
  };
  auto rollbackStack = std::vector<RollbackEntry>{};

  auto rollbackAll = [&]() {
    auto ec = std::error_code{};
    for (auto it = rollbackStack.rbegin(); it != rollbackStack.rend(); ++it)
    {
      if (it->previousContent)
      {
        (void)writeBinaryFileAtomic(it->path, *it->previousContent);
      }
      else
      {
        std::filesystem::remove(it->path, ec);
      }
    }
  };

  // 2. Back up existing files once to `<file>.sbbak`, then write atomically in order
  for (const auto& write : plan.writes)
  {
    if (write.createBackup && write.expectedOriginalContent)
    {
      auto backupPath = write.path;
      backupPath += ".sbbak";
      auto ec = std::error_code{};
      if (!std::filesystem::exists(backupPath, ec))
      {
        if (auto bakRes =
              writeBinaryFileAtomic(backupPath, *write.expectedOriginalContent);
            bakRes.is_error())
        {
          rollbackAll();
          return Error{fmt::format(
            "Failed to create backup '{}': {}",
            backupPath,
            std::get<Error>(bakRes.error()).msg)};
        }
        report.backupFiles.push_back(backupPath);
      }
    }

    if (auto writeRes = writeBinaryFileAtomic(write.path, write.newContent);
        writeRes.is_error())
    {
      rollbackAll();
      return std::get<Error>(writeRes.error());
    }

    rollbackStack.push_back(RollbackEntry{write.path, write.expectedOriginalContent});
    report.writtenFiles.push_back(write.path);
  }

  return report;
}

} // namespace tb::mdl
