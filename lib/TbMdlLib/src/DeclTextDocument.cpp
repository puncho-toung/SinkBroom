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

#include "mdl/DeclTextDocument.h"

#include "kd/string_compare.h"

#include <cctype>
#include <optional>

namespace tb::mdl
{
namespace
{

std::string detectDeclLineEnding(const std::string_view text)
{
  const auto pos = text.find('\n');
  if (pos != std::string_view::npos && pos > 0u && text[pos - 1u] == '\r')
  {
    return "\r\n";
  }
  return "\n";
}

bool isDeclSpace(const char c)
{
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool isDeclIdentChar(const char c)
{
  const auto uc = static_cast<unsigned char>(c);
  return std::isalnum(uc) != 0 || c == '_' || c == '-' || c == '/' || c == '.' || c == ':';
}

std::string stripDeclTrailingNewlines(const std::string_view sv)
{
  size_t e = sv.size();
  while (e > 0u && (sv[e - 1u] == '\n' || sv[e - 1u] == '\r'))
  {
    --e;
  }
  return std::string{sv.substr(0u, e)};
}

struct TokenCursor
{
  std::string_view text;
  size_t pos = 0u;
  bool unclosedComment = false;
  bool decodeEscapes = false;
  bool unterminatedString = false;

  bool eof() const { return pos >= text.size(); }
  char peek(const size_t off = 0u) const
  {
    return (pos + off < text.size()) ? text[pos + off] : '\0';
  }

  void skipTrivia()
  {
    while (!eof())
    {
      if (isDeclSpace(peek()))
      {
        ++pos;
      }
      else if (peek() == '/' && peek(1u) == '/')
      {
        pos += 2u;
        while (!eof() && peek() != '\n')
        {
          ++pos;
        }
      }
      else if (peek() == '/' && peek(1u) == '*')
      {
        pos += 2u;
        bool closed = false;
        while (!eof())
        {
          if (peek() == '*' && peek(1u) == '/')
          {
            pos += 2u;
            closed = true;
            break;
          }
          ++pos;
        }
        if (!closed)
        {
          unclosedComment = true;
        }
      }
      else
      {
        break;
      }
    }
  }

  std::optional<std::string> readQuotedString()
  {
    if (peek() != '"')
    {
      return std::nullopt;
    }
    ++pos;
    std::string out;
    while (!eof())
    {
      const char c = peek();
      if (decodeEscapes && c == '\\' && pos + 1u < text.size())
      {
        const char next = peek(1u);
        if (next == 'n')
        {
          out.push_back('\n');
        }
        else if (next == 't')
        {
          out.push_back('\t');
        }
        else if (next == '"' || next == '\\')
        {
          out.push_back(next);
        }
        else
        {
          out.push_back(c);
          out.push_back(next);
        }
        pos += 2u;
      }
      else if (c == '"')
      {
        ++pos;
        return out;
      }
      else
      {
        out.push_back(c);
        ++pos;
      }
    }
    unterminatedString = true;
    return std::nullopt;
  }

  std::string readToken()
  {
    skipTrivia();
    if (eof())
    {
      return {};
    }
    if (peek() == '"')
    {
      return readQuotedString().value_or(std::string{});
    }
    if (peek() == '{' || peek() == '}' || peek() == ';')
    {
      const char c = peek();
      ++pos;
      return std::string{1u, c};
    }
    const auto start = pos;
    while (!eof() && !isDeclSpace(peek()) && peek() != '{' && peek() != '}'
           && peek() != '"' && peek() != ';')
    {
      if (peek() == '/' && (peek(1u) == '/' || peek(1u) == '*'))
      {
        break;
      }
      ++pos;
    }
    return std::string{text.substr(start, pos - start)};
  }

  // Skips a single balanced `{ ... }` block starting at `{`.
  bool skipBraceBlock(size_t& outBodyStart, size_t& outBodyEnd)
  {
    if (peek() != '{')
    {
      return false;
    }
    ++pos;
    outBodyStart = pos;
    int depth = 1;
    while (!eof() && depth > 0)
    {
      if (peek() == '/' && peek(1u) == '/')
      {
        pos += 2u;
        while (!eof() && peek() != '\n')
        {
          ++pos;
        }
      }
      else if (peek() == '/' && peek(1u) == '*')
      {
        pos += 2u;
        bool closed = false;
        while (!eof())
        {
          if (peek() == '*' && peek(1u) == '/')
          {
            pos += 2u;
            closed = true;
            break;
          }
          ++pos;
        }
        if (!closed)
        {
          unclosedComment = true;
          return false;
        }
      }
      else if (peek() == '"')
      {
        if (!readQuotedString())
        {
          return false;
        }
      }
      else if (peek() == '{')
      {
        ++depth;
        ++pos;
      }
      else if (peek() == '}')
      {
        --depth;
        if (depth == 0)
        {
          outBodyEnd = pos;
          ++pos;
          return true;
        }
        ++pos;
      }
      else
      {
        ++pos;
      }
    }
    return false;
  }
};

} // namespace

Result<DeclTextDocument> DeclTextDocument::parse(std::string text)
{
  auto doc = DeclTextDocument{};
  doc.m_eol = detectDeclLineEnding(text);
  doc.m_text = std::move(text);

  auto cursor = TokenCursor{doc.m_text, 0u, false, false, false};
  while (!cursor.eof())
  {
    cursor.skipTrivia();
    if (cursor.eof())
    {
      break;
    }

    const auto startPos = cursor.pos;
    const auto tok1 = cursor.readToken();
    if (cursor.unterminatedString)
    {
      return Error{"Unterminated string literal in decl file"};
    }
    if (tok1.empty())
    {
      return Error{"Malformed empty top-level token in decl file"};
    }

    if (tok1 == "{" || tok1 == "}" || tok1 == ";")
    {
      if (tok1 == "{")
      {
        // Anonymous brace block; skip
        --cursor.pos;
        size_t bs = 0u, be = 0u;
        if (!cursor.skipBraceBlock(bs, be))
        {
          doc.m_unterminatedBrace = true;
          break;
        }
      }
      continue;
    }

    cursor.skipTrivia();
    if (cursor.eof())
    {
      break;
    }

    // Either `<type> <name> { ... }` or `<name> { ... }` (implicit decl like materials)
    std::string declType;
    std::string declName;
    if (cursor.peek() == '{')
    {
      declType = "";
      declName = tok1;
    }
    else
    {
      declType = tok1;
      declName = cursor.readToken();
      if (cursor.unterminatedString)
      {
        return Error{"Unterminated string literal in decl header"};
      }
      if (declName.empty())
      {
        return Error{"Malformed empty decl name in decl file"};
      }
      cursor.skipTrivia();
      // Skip optional tokens before '{' (rare, e.g. table flags)
      while (!cursor.eof() && cursor.peek() != '{' && cursor.peek() != '}')
      {
        const auto skipped = cursor.readToken();
        if (cursor.unterminatedString)
        {
          return Error{"Unterminated string literal in decl header"};
        }
        if (skipped.empty())
        {
          break;
        }
        cursor.skipTrivia();
      }
    }

    if (cursor.peek() == '{')
    {
      size_t bodyStart = 0u;
      size_t bodyEnd = 0u;
      if (!cursor.skipBraceBlock(bodyStart, bodyEnd))
      {
        if (cursor.unterminatedString)
        {
          return Error{"Unterminated string literal in decl body"};
        }
        doc.m_unterminatedBrace = true;
        break;
      }
      doc.m_blocks.push_back(DeclBlock{
        std::move(declType),
        std::move(declName),
        startPos,
        bodyStart,
        bodyEnd,
        cursor.pos,
      });
    }
  }

  doc.m_unclosedComment = cursor.unclosedComment;
  return doc;
}

const std::string& DeclTextDocument::text() const
{
  return m_text;
}

std::string_view DeclTextDocument::lineEnding() const
{
  return m_eol;
}

const std::vector<DeclBlock>& DeclTextDocument::blocks() const
{
  return m_blocks;
}

bool DeclTextDocument::unterminatedBrace() const
{
  return m_unterminatedBrace;
}

bool DeclTextDocument::unclosedComment() const
{
  return m_unclosedComment;
}

const DeclBlock* DeclTextDocument::find(
  const std::string_view type, const std::string_view name) const
{
  for (auto it = m_blocks.rbegin(); it != m_blocks.rend(); ++it)
  {
    if (kdl::ci::str_is_equal(it->type, type) && kdl::ci::str_is_equal(it->name, name))
    {
      return &(*it);
    }
  }
  return nullptr;
}

std::string_view DeclTextDocument::body(const DeclBlock& block) const
{
  return std::string_view{m_text}.substr(block.bodyStart, block.bodyEnd - block.bodyStart);
}

std::string_view DeclTextDocument::blockText(const DeclBlock& block) const
{
  return std::string_view{m_text}.substr(block.start, block.end - block.start);
}

Result<DeclTextDocument> DeclTextDocument::upsert(
  const std::string_view type,
  const std::string_view name,
  const std::string_view declText) const
{
  if (m_unterminatedBrace || m_unclosedComment)
  {
    return Error{"Cannot splice into a malformed decl file with unclosed braces or comments"};
  }

  const auto cleaned = stripDeclTrailingNewlines(declText);
  const auto* existing = find(type, name);

  std::string updated;
  if (existing != nullptr)
  {
    updated.reserve(m_text.size() - (existing->end - existing->start) + cleaned.size());
    updated.append(m_text.data(), existing->start);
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
      if (!updated.ends_with("\n\n") && !updated.ends_with("\r\n\r\n"))
      {
        updated.append(m_eol);
      }
    }
    updated.append(cleaned);
    updated.append(m_eol);
  }

  return parse(std::move(updated));
}

Result<DeclTextDocument> DeclTextDocument::remove(
  const std::string_view type, const std::string_view name) const
{
  const auto* existing = find(type, name);
  if (existing == nullptr)
  {
    return *this;
  }

  size_t removeStart = existing->start;
  size_t removeEnd = existing->end;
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

Result<Doom3EntityDef> parseEntityDefBody(
  const std::string_view name, const std::string_view body)
{
  auto def = Doom3EntityDef{};
  def.name = std::string{name};

  auto cursor = TokenCursor{body, 0u, false, false, false};
  while (!cursor.eof())
  {
    cursor.skipTrivia();
    if (cursor.eof())
    {
      break;
    }
    const auto key = cursor.readToken();
    if (cursor.unterminatedString)
    {
      return Error{"Unterminated string literal in entityDef body"};
    }
    if (key.empty())
    {
      break;
    }
    cursor.skipTrivia();
    if (cursor.eof())
    {
      return Error{"Unexpected end of entityDef body after key"};
    }
    const auto value = cursor.readToken();
    if (cursor.unterminatedString)
    {
      return Error{"Unterminated string literal in entityDef body"};
    }
    def.entries.emplace_back(key, value);
  }

  if (cursor.unclosedComment)
  {
    return Error{"Unclosed block comment in entityDef body"};
  }

  return def;
}

Doom3ModelDef parseModelDefBody(
  const std::string_view name, const std::string_view body)
{
  auto model = Doom3ModelDef{};
  model.name = std::string{name};

  auto cursor = TokenCursor{body, 0u, false};
  while (!cursor.eof())
  {
    cursor.skipTrivia();
    if (cursor.eof())
    {
      break;
    }
    const auto tok = cursor.readToken();
    if (tok.empty())
    {
      break;
    }
    if (kdl::ci::str_is_equal(tok, "inherit"))
    {
      model.inherit = cursor.readToken();
    }
    else if (kdl::ci::str_is_equal(tok, "mesh"))
    {
      model.mesh = cursor.readToken();
    }
    else if (kdl::ci::str_is_equal(tok, "anim"))
    {
      const auto animName = cursor.readToken();
      const auto animFile = cursor.readToken();
      if (!animName.empty())
      {
        model.anims.emplace_back(animName, animFile);
      }
      // Skip optional anim frame block `{ ... }`
      cursor.skipTrivia();
      if (cursor.peek() == '{')
      {
        size_t bs = 0u, be = 0u;
        cursor.skipBraceBlock(bs, be);
      }
    }
    else if (tok == "{")
    {
      --cursor.pos;
      size_t bs = 0u, be = 0u;
      cursor.skipBraceBlock(bs, be);
    }
  }

  return model;
}

std::vector<Doom3ScriptObject> scanScriptObjects(
  const std::string_view scriptText, const std::filesystem::path& sourcePath)
{
  const auto isScriptIdentChar = [](const char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
  };

  auto objects = std::vector<Doom3ScriptObject>{};
  auto cursor = TokenCursor{scriptText, 0u, false, true, false};

  while (!cursor.eof())
  {
    cursor.skipTrivia();
    if (cursor.eof())
    {
      break;
    }
    const auto loopStart = cursor.pos;

    if (cursor.peek() == '{')
    {
      size_t bs = 0u, be = 0u;
      if (!cursor.skipBraceBlock(bs, be))
      {
        break;
      }
      continue;
    }

    if (cursor.peek() == '"')
    {
      if (!cursor.readQuotedString())
      {
        break;
      }
      continue;
    }

    if (isScriptIdentChar(cursor.peek()))
    {
      const auto start = cursor.pos;
      while (!cursor.eof() && isScriptIdentChar(cursor.peek()))
      {
        ++cursor.pos;
      }
      const auto word = scriptText.substr(start, cursor.pos - start);
      if (word == "object")
      {
        cursor.skipTrivia();
        const auto nameStart = cursor.pos;
        while (!cursor.eof() && isScriptIdentChar(cursor.peek()))
        {
          ++cursor.pos;
        }
        const auto objName = scriptText.substr(nameStart, cursor.pos - nameStart);
        if (!objName.empty())
        {
          std::string baseName;
          cursor.skipTrivia();
          if (cursor.peek() == ':')
          {
            ++cursor.pos;
            cursor.skipTrivia();
            const auto baseStart = cursor.pos;
            while (!cursor.eof() && isScriptIdentChar(cursor.peek()))
            {
              ++cursor.pos;
            }
            baseName = std::string{scriptText.substr(baseStart, cursor.pos - baseStart)};
          }

          cursor.skipTrivia();
          // Only record actual object declarations (`object foo : bar { ... }`), not
          // forward decls or variable names unless followed by '{' or ';'.
          if (cursor.peek() == '{')
          {
            objects.push_back(Doom3ScriptObject{
              std::string{objName},
              std::move(baseName),
              sourcePath,
            });
            size_t bs = 0u, be = 0u;
            if (!cursor.skipBraceBlock(bs, be))
            {
              break;
            }
          }
        }
      }
    }
    else
    {
      ++cursor.pos;
    }

    if (cursor.pos == loopStart)
    {
      ++cursor.pos;
    }
  }

  return objects;
}

} // namespace tb::mdl
