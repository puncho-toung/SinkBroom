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

#include "mdl/ScriptIncludeRegistry.h"

#include "kd/string_compare.h"

#include <fmt/format.h>

#include <algorithm>
#include <cctype>
#include <optional>

namespace tb::mdl
{
namespace
{

std::string normalizeScriptPath(const std::string_view p)
{
  auto s = std::string{p};
  std::replace(s.begin(), s.end(), '\\', '/');
  return s;
}

std::string_view trimLeft(const std::string_view sv)
{
  size_t i = 0u;
  while (i < sv.size() && (sv[i] == ' ' || sv[i] == '\t'))
  {
    ++i;
  }
  return sv.substr(i);
}

std::optional<std::string> extractIncludePathFromLine(const std::string_view line)
{
  const auto trimmed = trimLeft(line);
  if (!trimmed.starts_with("#include"))
  {
    return std::nullopt;
  }
  const auto q1 = trimmed.find('"');
  if (q1 == std::string_view::npos)
  {
    return std::nullopt;
  }
  const auto q2 = trimmed.find('"', q1 + 1u);
  if (q2 == std::string_view::npos)
  {
    return std::nullopt;
  }
  return std::string{trimmed.substr(q1 + 1u, q2 - (q1 + 1u))};
}

struct LineSpan
{
  size_t start = 0u;
  size_t contentEnd = 0u;
  size_t fullEnd = 0u;
};

std::vector<LineSpan> splitLineSpans(const std::string_view text)
{
  auto spans = std::vector<LineSpan>{};
  size_t pos = 0u;
  while (pos < text.size())
  {
    const auto start = pos;
    auto nl = text.find('\n', pos);
    if (nl == std::string_view::npos)
    {
      auto contentEnd = text.size();
      if (contentEnd > start && text[contentEnd - 1u] == '\r')
      {
        --contentEnd;
      }
      spans.push_back(LineSpan{start, contentEnd, text.size()});
      break;
    }
    auto contentEnd = nl;
    if (contentEnd > start && text[contentEnd - 1u] == '\r')
    {
      --contentEnd;
    }
    spans.push_back(LineSpan{start, contentEnd, nl + 1u});
    pos = nl + 1u;
  }
  return spans;
}

} // namespace

std::vector<std::string> parseScriptIncludes(const std::string_view scriptText)
{
  auto includes = std::vector<std::string>{};
  for (const auto& span : splitLineSpans(scriptText))
  {
    const auto line = scriptText.substr(span.start, span.contentEnd - span.start);
    if (auto path = extractIncludePathFromLine(line))
    {
      includes.push_back(std::move(*path));
    }
  }
  return includes;
}

std::string withScriptInclude(
  const std::string_view scriptText,
  const std::string_view includePath,
  const std::string_view beforeSymbol,
  const std::string_view eol)
{
  const auto normTarget = normalizeScriptPath(includePath);
  const auto spans = splitLineSpans(scriptText);

  // Check if already present
  for (const auto& span : spans)
  {
    const auto line = scriptText.substr(span.start, span.contentEnd - span.start);
    if (const auto inc = extractIncludePathFromLine(line))
    {
      if (kdl::ci::str_is_equal(normalizeScriptPath(*inc), normTarget))
      {
        return std::string{scriptText};
      }
    }
  }

  const auto includeLine = fmt::format("#include \"{}\"{}", normTarget, eol);

  // Find last #include before `beforeSymbol` (e.g. `void doom_main()`)
  size_t symbolLineIdx = spans.size();
  if (!beforeSymbol.empty())
  {
    for (size_t i = 0u; i < spans.size(); ++i)
    {
      const auto line =
        scriptText.substr(spans[i].start, spans[i].contentEnd - spans[i].start);
      const auto trimmed = trimLeft(line);
      if (trimmed.starts_with("//"))
      {
        continue;
      }
      if (trimmed.find(beforeSymbol) != std::string_view::npos)
      {
        symbolLineIdx = i;
        break;
      }
    }
  }

  std::optional<size_t> lastIncludeBeforeSymbol;
  for (size_t i = 0u; i < symbolLineIdx; ++i)
  {
    const auto line =
      scriptText.substr(spans[i].start, spans[i].contentEnd - spans[i].start);
    if (extractIncludePathFromLine(line).has_value())
    {
      lastIncludeBeforeSymbol = i;
    }
  }

  size_t insertPos = scriptText.size();
  if (lastIncludeBeforeSymbol)
  {
    insertPos = spans[*lastIncludeBeforeSymbol].fullEnd;
  }
  else if (symbolLineIdx < spans.size())
  {
    insertPos = spans[symbolLineIdx].start;
  }

  std::string out;
  out.reserve(scriptText.size() + includeLine.size() + eol.size());
  out.append(scriptText.data(), insertPos);
  if (insertPos > 0u && scriptText[insertPos - 1u] != '\n')
  {
    out.append(eol);
  }
  out.append(includeLine);
  out.append(scriptText.data() + insertPos, scriptText.size() - insertPos);
  return out;
}

std::string withoutScriptInclude(
  const std::string_view scriptText,
  const std::string_view includePath,
  const std::string_view /*eol*/)
{
  const auto normTarget = normalizeScriptPath(includePath);
  const auto spans = splitLineSpans(scriptText);

  std::string out;
  out.reserve(scriptText.size());
  for (const auto& span : spans)
  {
    const auto line = scriptText.substr(span.start, span.contentEnd - span.start);
    if (const auto inc = extractIncludePathFromLine(line))
    {
      if (kdl::ci::str_is_equal(normalizeScriptPath(*inc), normTarget))
      {
        continue;
      }
    }
    out.append(scriptText.data() + span.start, span.fullEnd - span.start);
  }
  return out;
}

std::string withAggregatorInclude(
  const std::string_view aggregatorText,
  const std::string_view includePath,
  const std::vector<std::string>& orderedDependencies,
  const std::string_view eol)
{
  const auto normTarget = normalizeScriptPath(includePath);
  auto spans = splitLineSpans(aggregatorText);

  // If already present, ensure it comes after all dependencies; if already ordered, keep
  std::optional<size_t> existingIdx;
  std::optional<size_t> lastDepIdx;

  for (size_t i = 0u; i < spans.size(); ++i)
  {
    const auto line =
      aggregatorText.substr(spans[i].start, spans[i].contentEnd - spans[i].start);
    const auto inc = extractIncludePathFromLine(line);
    if (!inc)
    {
      continue;
    }
    const auto normInc = normalizeScriptPath(*inc);
    if (kdl::ci::str_is_equal(normInc, normTarget))
    {
      existingIdx = i;
    }
    for (const auto& dep : orderedDependencies)
    {
      if (kdl::ci::str_is_equal(normInc, normalizeScriptPath(dep)))
      {
        lastDepIdx = i;
      }
    }
  }

  if (existingIdx && (!lastDepIdx || *existingIdx > *lastDepIdx))
  {
    return std::string{aggregatorText};
  }

  // Remove out-of-order existing line if present, then insert after last dependency (or
  // at end of includes)
  const auto cleaned =
    existingIdx ? withoutScriptInclude(aggregatorText, includePath, eol)
                : std::string{aggregatorText};

  const auto cleanedSpans = splitLineSpans(cleaned);
  std::optional<size_t> insertAfterIdx;
  for (size_t i = 0u; i < cleanedSpans.size(); ++i)
  {
    const auto line = std::string_view{cleaned}.substr(
      cleanedSpans[i].start, cleanedSpans[i].contentEnd - cleanedSpans[i].start);
    const auto inc = extractIncludePathFromLine(line);
    if (!inc)
    {
      continue;
    }
    insertAfterIdx = i;
  }

  const auto includeLine = fmt::format("#include \"{}\"{}", normTarget, eol);
  const auto insertPos =
    insertAfterIdx ? cleanedSpans[*insertAfterIdx].fullEnd : cleaned.size();

  std::string out;
  out.reserve(cleaned.size() + includeLine.size() + eol.size());
  out.append(cleaned.data(), insertPos);
  if (insertPos > 0u && cleaned[insertPos - 1u] != '\n')
  {
    out.append(eol);
  }
  out.append(includeLine);
  out.append(cleaned.data() + insertPos, cleaned.size() - insertPos);
  return out;
}

} // namespace tb::mdl
