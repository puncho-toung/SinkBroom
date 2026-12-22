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

#include "mdl/FgdDocument.h"

#include "kd/string_compare.h"

#include <fmt/format.h>

#include <algorithm>
#include <cctype>

namespace tb::mdl
{
namespace
{

std::string detectLineEnding(const std::string_view text)
{
  const auto pos = text.find('\n');
  if (pos != std::string_view::npos && pos > 0u && text[pos - 1u] == '\r')
  {
    return "\r\n";
  }
  return "\n";
}

bool isWordChar(const char c)
{
  const auto uc = static_cast<unsigned char>(c);
  return std::isalnum(uc) != 0 || c == '_' || c == '-' || c == '.' || c == '@';
}

bool isWhitespace(const char c)
{
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

std::string trimWhitespace(const std::string_view sv)
{
  size_t b = 0u;
  while (b < sv.size() && isWhitespace(sv[b]))
  {
    ++b;
  }
  size_t e = sv.size();
  while (e > b && isWhitespace(sv[e - 1u]))
  {
    --e;
  }
  return std::string{sv.substr(b, e - b)};
}

std::string stripTrailingLineEndings(const std::string_view sv)
{
  size_t e = sv.size();
  while (e > 0u && (sv[e - 1u] == '\n' || sv[e - 1u] == '\r'))
  {
    --e;
  }
  return std::string{sv.substr(0u, e)};
}

std::string normalizeIncludePath(const std::string_view p)
{
  auto s = std::string{p};
  std::replace(s.begin(), s.end(), '\\', '/');
  return s;
}

class FgdScanner
{
private:
  std::string_view m_text;
  size_t m_pos = 0u;

public:
  explicit FgdScanner(const std::string_view text)
    : m_text{text}
  {
  }

  bool eof() const { return m_pos >= m_text.size(); }
  size_t pos() const { return m_pos; }
  char peek(const size_t offset = 0u) const
  {
    return (m_pos + offset < m_text.size()) ? m_text[m_pos + offset] : '\0';
  }

  void skipLineComment()
  {
    while (!eof() && peek() != '\n')
    {
      ++m_pos;
    }
  }

  void skipWhitespaceAndComments()
  {
    while (!eof())
    {
      if (isWhitespace(peek()))
      {
        ++m_pos;
      }
      else if (peek() == '/' && peek(1u) == '/')
      {
        skipLineComment();
      }
      else
      {
        break;
      }
    }
  }

  // Outside header parens: FGD strings do NOT interpret backslash escapes.
  bool skipFgdString(std::string* outContent = nullptr)
  {
    if (peek() != '"')
    {
      return false;
    }
    ++m_pos;
    const auto contentStart = m_pos;
    while (!eof() && peek() != '"')
    {
      ++m_pos;
    }
    if (eof())
    {
      return false;
    }
    if (outContent != nullptr)
    {
      *outContent = std::string{m_text.substr(contentStart, m_pos - contentStart)};
    }
    ++m_pos; // closing quote
    return true;
  }

  // Inside header parens (...): honour \" escapes so EL expressions inside model(...)
  // with escaped quotes and nested braces/parens scan cleanly.
  bool skipEscapedString()
  {
    if (peek() != '"')
    {
      return false;
    }
    ++m_pos;
    while (!eof())
    {
      if (peek() == '\\' && m_pos + 1u < m_text.size())
      {
        m_pos += 2u;
      }
      else if (peek() == '"')
      {
        ++m_pos;
        return true;
      }
      else
      {
        ++m_pos;
      }
    }
    return false;
  }

  // Scans balanced (...) starting at '('. Returns inner substring if balanced.
  std::optional<std::string> scanParenthesizedArgs()
  {
    if (peek() != '(')
    {
      return std::nullopt;
    }
    ++m_pos;
    const auto innerStart = m_pos;
    int depth = 1;
    while (!eof() && depth > 0)
    {
      const char c = peek();
      if (c == '/' && peek(1u) == '/')
      {
        skipLineComment();
      }
      else if (c == '"')
      {
        if (!skipEscapedString())
        {
          return std::nullopt;
        }
      }
      else if (c == '(')
      {
        ++depth;
        ++m_pos;
      }
      else if (c == ')')
      {
        --depth;
        if (depth == 0)
        {
          const auto innerEnd = m_pos;
          ++m_pos;
          return trimWhitespace(m_text.substr(innerStart, innerEnd - innerStart));
        }
        ++m_pos;
      }
      else
      {
        ++m_pos;
      }
    }
    return std::nullopt;
  }

  std::string readWord()
  {
    const auto start = m_pos;
    while (!eof() && isWordChar(peek()))
    {
      ++m_pos;
    }
    return std::string{m_text.substr(start, m_pos - start)};
  }

  std::string readClassName()
  {
    const auto start = m_pos;
    while (!eof())
    {
      const char c = peek();
      if (
        isWhitespace(c) || c == ':' || c == '[' || c == ']' || c == '=' || c == '('
        || c == ')' || c == ',' || (c == '/' && peek(1u) == '/'))
      {
        break;
      }
      ++m_pos;
    }
    return std::string{m_text.substr(start, m_pos - start)};
  }

  // Scans balanced [ ... ] body (handles nested [...] for choices/flags).
  bool scanBracketBody()
  {
    if (peek() != '[')
    {
      return false;
    }
    ++m_pos;
    int depth = 1;
    while (!eof() && depth > 0)
    {
      const char c = peek();
      if (c == '/' && peek(1u) == '/')
      {
        skipLineComment();
      }
      else if (c == '"')
      {
        if (!skipFgdString())
        {
          return false;
        }
      }
      else if (c == '[')
      {
        ++depth;
        ++m_pos;
      }
      else if (c == ']')
      {
        --depth;
        ++m_pos;
      }
      else
      {
        ++m_pos;
      }
    }
    return depth == 0;
  }

  // Looks backwards from directiveStart for immediately preceding `// @sinkbroom ...`
  // comment lines (separated only by newlines/horizontal whitespace).
  std::pair<size_t, std::string> findPrecedingMetadata(const size_t directiveStart) const
  {
    // Walk back to start of line containing directiveStart
    size_t lineStart = directiveStart;
    while (lineStart > 0u && m_text[lineStart - 1u] != '\n')
    {
      if (m_text[lineStart - 1u] != ' ' && m_text[lineStart - 1u] != '\t')
      {
        return {directiveStart, {}};
      }
      --lineStart;
    }

    size_t metaStart = directiveStart;
    std::vector<std::string> metaLines;
    size_t scanEnd = lineStart;

    while (scanEnd > 0u)
    {
      // Step back over '\n' (and optional '\r')
      size_t prevLineEnd = scanEnd - 1u;
      if (prevLineEnd > 0u && m_text[prevLineEnd - 1u] == '\r')
      {
        --prevLineEnd;
      }
      size_t prevLineStart = prevLineEnd;
      while (prevLineStart > 0u && m_text[prevLineStart - 1u] != '\n')
      {
        --prevLineStart;
      }

      const auto lineView = m_text.substr(prevLineStart, prevLineEnd - prevLineStart);
      const auto trimmed = trimWhitespace(lineView);
      if (trimmed.starts_with("// @sinkbroom") || trimmed.starts_with("//@sinkbroom"))
      {
        metaStart = prevLineStart;
        metaLines.push_back(trimmed);
        scanEnd = prevLineStart;
      }
      else
      {
        break;
      }
    }

    if (metaLines.empty())
    {
      return {directiveStart, {}};
    }

    std::reverse(metaLines.begin(), metaLines.end());
    std::string combined;
    for (size_t i = 0u; i < metaLines.size(); ++i)
    {
      if (i > 0u)
      {
        combined += '\n';
      }
      combined += metaLines[i];
    }
    return {metaStart, combined};
  }

  Result<std::vector<FgdBlock>> scanAll()
  {
    auto blocks = std::vector<FgdBlock>{};

    while (!eof())
    {
      skipWhitespaceAndComments();
      if (eof())
      {
        break;
      }

      if (peek() != '@')
      {
        // Skip stray non-directive token gracefully
        if (peek() == '"')
        {
          if (!skipFgdString())
          {
            return Error{"Unterminated string literal in FGD document"};
          }
        }
        else
        {
          ++m_pos;
        }
        continue;
      }

      const auto directiveStart = m_pos;
      const auto directive = readWord();

      if (kdl::ci::str_is_equal(directive, "@include"))
      {
        skipWhitespaceAndComments();
        std::string includePath;
        if (!skipFgdString(&includePath))
        {
          return Error{"Expected quoted path after @include"};
        }
        auto block = FgdBlock{};
        block.kind = FgdBlock::Kind::Include;
        block.name = std::move(includePath);
        block.metaStart = directiveStart;
        block.start = directiveStart;
        block.end = m_pos;
        blocks.push_back(std::move(block));
        continue;
      }

      // Check if this is a class directive (@PointClass, @SolidClass, @BaseClass, or
      // another @...Class) or another top-level directive like @mapsize(...) /
      // @AutoVisGroup(...) / @MaterialExclusion [...]
      FgdBlock::Kind kind = FgdBlock::Kind::OtherClass;
      bool isClassDirective = false;
      if (kdl::ci::str_is_equal(directive, "@PointClass"))
      {
        kind = FgdBlock::Kind::PointClass;
        isClassDirective = true;
      }
      else if (kdl::ci::str_is_equal(directive, "@SolidClass"))
      {
        kind = FgdBlock::Kind::SolidClass;
        isClassDirective = true;
      }
      else if (kdl::ci::str_is_equal(directive, "@BaseClass"))
      {
        kind = FgdBlock::Kind::BaseClass;
        isClassDirective = true;
      }
      else if (kdl::ci::str_is_suffix(directive, "class"))
      {
        kind = FgdBlock::Kind::OtherClass;
        isClassDirective = true;
      }

      if (!isClassDirective)
      {
        // Skip non-class directive (e.g. @mapsize(-16384, 16384) or @MaterialExclusion [...])
        skipWhitespaceAndComments();
        if (peek() == '(')
        {
          if (!scanParenthesizedArgs())
          {
            return Error{fmt::format("Unterminated '(' in directive {}", directive)};
          }
        }
        skipWhitespaceAndComments();
        if (peek() == '=')
        {
          ++m_pos;
          skipWhitespaceAndComments();
          while (!eof() && peek() != '[' && peek() != '@')
          {
            if (peek() == '"')
            {
              if (!skipFgdString())
              {
                return Error{"Unterminated string in FGD directive"};
              }
            }
            else if (peek() == '/' && peek(1u) == '/')
            {
              skipLineComment();
            }
            else
            {
              ++m_pos;
            }
          }
        }
        if (peek() == '[')
        {
          if (!scanBracketBody())
          {
            return Error{fmt::format("Unterminated '[' in directive {}", directive)};
          }
        }
        continue;
      }

      auto [metaStart, metaComment] = findPrecedingMetadata(directiveStart);
      auto block = FgdBlock{};
      block.kind = kind;
      block.metaStart = metaStart;
      block.start = directiveStart;
      block.metaComment = std::move(metaComment);

      // Scan header attributes up to '='
      while (!eof())
      {
        skipWhitespaceAndComments();
        if (eof() || peek() == '=')
        {
          break;
        }
        const auto attrName = readWord();
        if (attrName.empty())
        {
          return Error{fmt::format(
            "Unexpected character '{}' in {} header", peek(), directive)};
        }
        skipWhitespaceAndComments();
        std::string rawArgs;
        if (peek() == '(')
        {
          auto argsOpt = scanParenthesizedArgs();
          if (!argsOpt)
          {
            return Error{
              fmt::format("Unterminated '(' in {} attribute '{}'", directive, attrName)};
          }
          rawArgs = std::move(*argsOpt);
        }

        if (kdl::ci::str_is_equal(attrName, "model"))
        {
          block.rawModelExpression = std::move(rawArgs);
        }
        else if (
          !kdl::ci::str_is_equal(attrName, "base")
          && !kdl::ci::str_is_equal(attrName, "color")
          && !kdl::ci::str_is_equal(attrName, "size"))
        {
          block.extraHeaderAttributes.push_back(
            BlueprintHeaderAttribute{attrName, std::move(rawArgs)});
        }
      }

      if (peek() != '=')
      {
        return Error{fmt::format("Expected '=' after {} header", directive)};
      }
      ++m_pos; // consume '='

      skipWhitespaceAndComments();
      block.name = readClassName();
      if (block.name.empty())
      {
        return Error{fmt::format("Expected class name after '=' in {}", directive)};
      }

      // Optional `: "description" + "more"` (and possible extra metadata) before `[`
      // Track last end position in case this class has no `[...]` body.
      auto lastLogicalEnd = m_pos;
      while (!eof())
      {
        skipWhitespaceAndComments();
        if (eof() || peek() == '@')
        {
          break;
        }
        if (peek() == '[')
        {
          if (!scanBracketBody())
          {
            return Error{fmt::format(
              "Unterminated '[' in class '{}' body", block.name)};
          }
          lastLogicalEnd = m_pos;
          break;
        }
        if (peek() == ':')
        {
          ++m_pos;
          skipWhitespaceAndComments();
          if (peek() == '"')
          {
            if (!skipFgdString())
            {
              return Error{fmt::format(
                "Unterminated description string in class '{}'", block.name)};
            }
            lastLogicalEnd = m_pos;
            // Handle string continuations: "a" + "b"
            while (!eof())
            {
              const auto saved = m_pos;
              skipWhitespaceAndComments();
              if (peek() == '+')
              {
                ++m_pos;
                skipWhitespaceAndComments();
                if (peek() == '"')
                {
                  if (!skipFgdString())
                  {
                    return Error{fmt::format(
                      "Unterminated continued string in class '{}'", block.name)};
                  }
                  lastLogicalEnd = m_pos;
                  continue;
                }
              }
              m_pos = saved;
              break;
            }
          }
          else
          {
            // Non-string token after ':' (e.g. legacy flags)
            while (!eof() && peek() != '[' && peek() != '@' && peek() != '\n')
            {
              ++m_pos;
            }
            lastLogicalEnd = m_pos;
          }
        }
        else
        {
          // Unexpected token before '['; stop this class here
          break;
        }
      }

      block.end = lastLogicalEnd;
      blocks.push_back(std::move(block));
    }

    return blocks;
  }
};

} // namespace

FgdBlock::Kind fgdBlockKindFromBlueprintKind(const BlueprintClassKind kind)
{
  switch (kind)
  {
  case BlueprintClassKind::Point:
    return FgdBlock::Kind::PointClass;
  case BlueprintClassKind::Solid:
    return FgdBlock::Kind::SolidClass;
  case BlueprintClassKind::Base:
    return FgdBlock::Kind::BaseClass;
  }
  return FgdBlock::Kind::PointClass;
}

std::optional<BlueprintClassKind> blueprintKindFromFgdBlockKind(const FgdBlock::Kind kind)
{
  switch (kind)
  {
  case FgdBlock::Kind::PointClass:
    return BlueprintClassKind::Point;
  case FgdBlock::Kind::SolidClass:
    return BlueprintClassKind::Solid;
  case FgdBlock::Kind::BaseClass:
    return BlueprintClassKind::Base;
  case FgdBlock::Kind::OtherClass:
  case FgdBlock::Kind::Include:
    return std::nullopt;
  }
  return std::nullopt;
}

Result<FgdDocument> FgdDocument::parse(std::string text)
{
  auto scanner = FgdScanner{text};
  auto blocksResult = scanner.scanAll();
  if (blocksResult.is_error())
  {
    return std::get<Error>(blocksResult.error());
  }

  auto doc = FgdDocument{};
  doc.m_eol = detectLineEnding(text);
  doc.m_text = std::move(text);
  doc.m_blocks = std::move(blocksResult.value());
  return doc;
}

const std::string& FgdDocument::text() const
{
  return m_text;
}

std::string_view FgdDocument::lineEnding() const
{
  return m_eol;
}

const std::vector<FgdBlock>& FgdDocument::blocks() const
{
  return m_blocks;
}

std::vector<std::string> FgdDocument::includes() const
{
  auto result = std::vector<std::string>{};
  for (const auto& block : m_blocks)
  {
    if (block.kind == FgdBlock::Kind::Include)
    {
      result.push_back(block.name);
    }
  }
  return result;
}

const FgdBlock* FgdDocument::findClass(
  const FgdBlock::Kind kind, const std::string_view name) const
{
  for (auto it = m_blocks.rbegin(); it != m_blocks.rend(); ++it)
  {
    if (it->kind == kind && kdl::ci::str_is_equal(it->name, name))
    {
      return &(*it);
    }
  }
  return nullptr;
}

const FgdBlock* FgdDocument::findClassByName(const std::string_view name) const
{
  for (auto it = m_blocks.rbegin(); it != m_blocks.rend(); ++it)
  {
    if (
      it->kind != FgdBlock::Kind::Include && kdl::ci::str_is_equal(it->name, name))
    {
      return &(*it);
    }
  }
  return nullptr;
}

std::string_view FgdDocument::blockText(const FgdBlock& block) const
{
  return std::string_view{m_text}.substr(block.start, block.end - block.start);
}

std::string_view FgdDocument::blockTextWithMeta(const FgdBlock& block) const
{
  return std::string_view{m_text}.substr(block.metaStart, block.end - block.metaStart);
}

Result<FgdDocument> FgdDocument::upsertClass(
  const FgdBlock::Kind kind,
  const std::string_view name,
  const std::string_view newBlockText) const
{
  const auto cleaned = stripTrailingLineEndings(newBlockText);
  const auto* existing = findClass(kind, name);
  if (existing == nullptr)
  {
    existing = findClassByName(name);
  }

  std::string updated;
  if (existing != nullptr)
  {
    updated.reserve(m_text.size() - (existing->end - existing->metaStart) + cleaned.size());
    updated.append(m_text.data(), existing->metaStart);
    updated.append(cleaned);
    updated.append(m_text.data() + existing->end, m_text.size() - existing->end);
  }
  else
  {
    updated = m_text;
    if (!updated.empty())
    {
      if (!updated.ends_with('\n'))
      {
        updated.append(m_eol);
      }
      // Ensure a blank separator line before appended class
      const auto endsWithBlank =
        updated.ends_with("\n\n") || updated.ends_with("\r\n\r\n");
      if (!endsWithBlank)
      {
        updated.append(m_eol);
      }
    }
    updated.append(cleaned);
    updated.append(m_eol);
  }

  return parse(std::move(updated));
}

Result<FgdDocument> FgdDocument::removeClass(
  const FgdBlock::Kind kind, const std::string_view name) const
{
  const auto* existing = findClass(kind, name);
  if (existing == nullptr)
  {
    return *this;
  }

  size_t removeStart = existing->metaStart;
  size_t removeEnd = existing->end;

  // Consume trailing newline(s) up to one blank line
  int removedNewlines = 0;
  while (removeEnd < m_text.size() && removedNewlines < 2)
  {
    if (m_text[removeEnd] == '\r' && removeEnd + 1u < m_text.size()
        && m_text[removeEnd + 1u] == '\n')
    {
      removeEnd += 2u;
      ++removedNewlines;
    }
    else if (m_text[removeEnd] == '\n')
    {
      ++removeEnd;
      ++removedNewlines;
    }
    else
    {
      break;
    }
  }

  std::string updated;
  updated.reserve(m_text.size() - (removeEnd - removeStart));
  updated.append(m_text.data(), removeStart);
  updated.append(m_text.data() + removeEnd, m_text.size() - removeEnd);
  return parse(std::move(updated));
}

Result<FgdDocument> FgdDocument::withInclude(const std::string_view relativePath) const
{
  const auto normalizedTarget = normalizeIncludePath(relativePath);
  for (const auto& inc : includes())
  {
    if (kdl::ci::str_is_equal(normalizeIncludePath(inc), normalizedTarget))
    {
      return *this;
    }
  }

  const auto includeLine = fmt::format("@include \"{}\"{}", normalizedTarget, m_eol);

  // Place @include before the first class block (after any existing @include lines)
  size_t insertPos = 0u;
  bool foundInclude = false;
  bool foundClass = false;
  size_t firstClassStart = m_text.size();

  for (const auto& block : m_blocks)
  {
    if (block.kind == FgdBlock::Kind::Include)
    {
      foundInclude = true;
      insertPos = block.end;
      if (insertPos < m_text.size() && m_text[insertPos] == '\r')
      {
        ++insertPos;
      }
      if (insertPos < m_text.size() && m_text[insertPos] == '\n')
      {
        ++insertPos;
      }
    }
    else if (!foundClass)
    {
      foundClass = true;
      firstClassStart = block.metaStart;
      break;
    }
  }

  if (!foundInclude)
  {
    insertPos = foundClass ? firstClassStart : m_text.size();
  }

  std::string updated;
  updated.reserve(m_text.size() + includeLine.size() + m_eol.size());
  updated.append(m_text.data(), insertPos);
  if (insertPos > 0u && m_text[insertPos - 1u] != '\n')
  {
    updated.append(m_eol);
  }
  updated.append(includeLine);
  if (!foundInclude && foundClass && insertPos < m_text.size())
  {
    updated.append(m_eol);
  }
  updated.append(m_text.data() + insertPos, m_text.size() - insertPos);

  return parse(std::move(updated));
}

} // namespace tb::mdl
