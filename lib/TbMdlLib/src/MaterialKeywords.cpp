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

#include "mdl/MaterialKeywords.h"

#include "base/Error.h"
#include "base/Macros.h"
#include "el/EvaluationContext.h"
#include "el/ParseExpression.h"
#include "el/Types.h"
#include "el/Value.h"
#include "mdl/IdTech4MaterialName.h"
#include "mdl/MaterialAssembler.h"

#include "kd/reflection_impl.h"
#include "kd/result.h"
#include "kd/string_compare.h"
#include "kd/string_format.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace tb::mdl
{
namespace
{

// clang-format off
constexpr auto NonMaterialDeclTypes = std::to_array<std::string_view>({
  "table", "skin", "entityDef", "sound", "mapDef", "fx", "particle",
  "articulatedFigure", "pda", "email", "video", "audio", "model", "export",
});

// Top-level directives from RBDOOM-3-BFG idMaterial::ParseMaterial that are excluded from
// the keyword table and consume arguments on the remainder of their line. Skipping their
// line arguments prevents a path or argument such as `diffusemap stone` or
// `qer_editorimage glass` from matching a bare surface type or flag keyword.
constexpr auto SkippedLineDirectives = std::to_array<std::string_view>({
  "diffusemap", "basecolormap", "specularmap", "rmaomap", "reflectionmap", "pbrmap",
  "bumpmap", "normalmap", "emissivemap",
  "diffusemap2", "basecolormap2", "specularmap2", "rmaomap2", "reflectionmap2", "pbrmap2",
  "bumpmap2", "normalmap2", "emissivemap2",
  "qer_editorimage", "lightFalloffImage", "guisurf", "deform", "decalInfo", "renderbump",
});
// clang-format on

std::string trimCopy(const std::string_view sv)
{
  size_t b = 0;
  while (b < sv.size() && std::isspace(static_cast<unsigned char>(sv[b])))
  {
    ++b;
  }
  size_t e = sv.size();
  while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1])))
  {
    --e;
  }
  return std::string{sv.substr(b, e - b)};
}

std::string escapeElString(const std::string_view sv)
{
  return "\"" + kdl::str_escape(sv, "\\\"") + "\"";
}

bool isWhitespaceByte(const char c)
{
  const auto u = static_cast<unsigned char>(c);
  return u <= ' ' || u >= 0x80;
}

bool isDigit(const char c)
{
  return c >= '0' && c <= '9';
}

bool isLetter(const char c)
{
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool isNameChar(const char c)
{
  return isLetter(c) || isDigit(c) || c == '_' || c == '/' || c == '\\' || c == ':'
         || c == '.';
}

enum class TokenKind
{
  Name,
  Number,
  String,
  Punct,
  Eof,
};

struct Token
{
  TokenKind kind = TokenKind::Eof;
  std::string_view text;
  size_t rawStart = 0;
  size_t rawEnd = 0;
  size_t line = 0;
};

struct LexDiagnostics
{
  bool hasUnclosedBlockComment = false;
  bool hasUnclosedString = false;
};

void skipWhitespaceAndComments(
  const std::string_view str,
  size_t& pos,
  size_t& line,
  LexDiagnostics* diag = nullptr)
{
  while (pos < str.size())
  {
    const auto c = str[pos];
    if (isWhitespaceByte(c))
    {
      if (c == '\n')
      {
        ++line;
      }
      ++pos;
    }
    else if (c == '/' && pos + 1 < str.size() && str[pos + 1] == '/')
    {
      pos += 2;
      while (pos < str.size() && str[pos] != '\n')
      {
        ++pos;
      }
    }
    else if (c == '/' && pos + 1 < str.size() && str[pos + 1] == '*')
    {
      pos += 2;
      auto closed = false;
      while (pos < str.size())
      {
        if (str[pos] == '\n')
        {
          ++line;
        }
        if (str[pos] == '*' && pos + 1 < str.size() && str[pos + 1] == '/')
        {
          pos += 2;
          closed = true;
          break;
        }
        ++pos;
      }
      if (!closed && diag)
      {
        diag->hasUnclosedBlockComment = true;
      }
    }
    else
    {
      break;
    }
  }
}

std::vector<Token> tokenizeDecl(
  const std::string_view str, LexDiagnostics* diag = nullptr)
{
  auto tokens = std::vector<Token>{};
  tokens.reserve(str.size() / 4 + 1);
  size_t pos = 0;
  size_t line = 0;

  while (true)
  {
    skipWhitespaceAndComments(str, pos, line, diag);
    if (pos >= str.size())
    {
      tokens.push_back(Token{TokenKind::Eof, {}, str.size(), str.size(), line});
      return tokens;
    }

    const auto start = pos;
    const auto tokLine = line;
    const auto c = str[pos];
    const auto next = (pos + 1 < str.size()) ? str[pos + 1] : '\0';

    if (c == '"' || c == '\'')
    {
      const auto quote = c;
      ++pos;
      const auto textStart = pos;
      while (pos < str.size() && str[pos] != quote && str[pos] != '\n')
      {
        ++pos;
      }
      const auto textEnd = pos;
      if (pos < str.size() && str[pos] == quote)
      {
        ++pos;
      }
      else if (diag)
      {
        diag->hasUnclosedString = true;
      }
      tokens.push_back(Token{
        TokenKind::String, str.substr(textStart, textEnd - textStart), start, pos, tokLine});
    }
    else if (isDigit(c) || (c == '.' && isDigit(next)))
    {
      while (pos < str.size())
      {
        const auto ch = str[pos];
        if (isDigit(ch) || ch == '.')
        {
          ++pos;
        }
        else if (
          (ch == 'e' || ch == 'E') && pos + 1 < str.size()
          && (isDigit(str[pos + 1])
              || ((str[pos + 1] == '+' || str[pos + 1] == '-') && pos + 2 < str.size()
                  && isDigit(str[pos + 2]))))
        {
          ++pos;
          if (pos < str.size() && (str[pos] == '+' || str[pos] == '-'))
          {
            ++pos;
          }
        }
        else if (isLetter(ch))
        {
          ++pos;
        }
        else
        {
          break;
        }
      }
      tokens.push_back(
        Token{TokenKind::Number, str.substr(start, pos - start), start, pos, tokLine});
    }
    else if (isLetter(c) || c == '_' || c == '/' || c == '\\' || c == '.')
    {
      ++pos;
      while (pos < str.size() && isNameChar(str[pos]))
      {
        ++pos;
      }
      tokens.push_back(
        Token{TokenKind::Name, str.substr(start, pos - start), start, pos, tokLine});
    }
    else
    {
      ++pos;
      tokens.push_back(Token{TokenKind::Punct, str.substr(start, 1), start, pos, tokLine});
    }
  }
}

struct ParsedDeclBlock
{
  std::string name;
  size_t nameRawStart = 0;
  size_t nameRawEnd = 0;
  size_t openBraceTokIndex = 0;
  size_t closeBraceTokIndex = 0;
  bool valid = false;
  std::string error;
};

ParsedDeclBlock parseSingleMaterialDeclBlock(const std::vector<Token>& tokens)
{
  auto out = ParsedDeclBlock{};
  if (tokens.empty() || tokens[0].kind == TokenKind::Eof)
  {
    out.error = "Material declaration is empty.";
    return out;
  }

  // Locate the first opening '{'
  size_t openIdx = 0;
  while (tokens[openIdx].kind != TokenKind::Eof
         && !(tokens[openIdx].kind == TokenKind::Punct && tokens[openIdx].text == "{"))
  {
    if (tokens[openIdx].kind == TokenKind::Punct && tokens[openIdx].text == "}")
    {
      out.error = "Unexpected '}' before opening '{'.";
      return out;
    }
    ++openIdx;
  }
  if (tokens[openIdx].kind == TokenKind::Eof)
  {
    out.error = "Missing opening '{' in material declaration.";
    return out;
  }
  if (openIdx == 0)
  {
    out.error = "Missing material name before '{'.";
    return out;
  }

  size_t headerStart = 0;
  if (
    tokens[0].kind == TokenKind::Name
    && std::ranges::any_of(NonMaterialDeclTypes, [&](const auto& t) {
         return kdl::ci::str_is_equal(tokens[0].text, t);
       }))
  {
    out.error = fmt::format(
      "Expected a material declaration, not '{}'.", tokens[0].text);
    return out;
  }
  if (
    openIdx >= 2 && tokens[0].kind == TokenKind::Name
    && kdl::ci::str_is_equal(tokens[0].text, "material"))
  {
    headerStart = 1;
  }

  // id Tech 4 reads a single name token before '{'; names containing '-' or other
  // punctuation must be quoted.
  if (headerStart + 1 != openIdx)
  {
    auto allAdjacent = true;
    for (size_t k = headerStart + 1; k < openIdx; ++k)
    {
      if (tokens[k].rawStart != tokens[k - 1].rawEnd)
      {
        allAdjacent = false;
        break;
      }
    }
    if (allAdjacent && tokens[headerStart].kind != TokenKind::String)
    {
      out.error =
        "Material names containing '-' or other punctuation must be enclosed in double quotes.";
    }
    else
    {
      out.error = "Unexpected extra tokens on the material name line.";
    }
    return out;
  }

  const auto& nameTok = tokens[headerStart];
  if (
    nameTok.kind != TokenKind::Name && nameTok.kind != TokenKind::String
    && nameTok.kind != TokenKind::Number)
  {
    out.error = "Invalid material name before '{'.";
    return out;
  }

  out.name = std::string{nameTok.text};
  out.nameRawStart = nameTok.rawStart;
  out.nameRawEnd = nameTok.rawEnd;

  // Verify brace balance from openIdx to EOF
  int depth = 1;
  size_t closeIdx = 0;
  bool foundClose = false;
  for (size_t i = openIdx + 1; tokens[i].kind != TokenKind::Eof; ++i)
  {
    if (tokens[i].kind == TokenKind::Punct && tokens[i].text == "{")
    {
      if (foundClose)
      {
        out.error = "Unexpected extra tokens after closing '}'.";
        return out;
      }
      ++depth;
    }
    else if (tokens[i].kind == TokenKind::Punct && tokens[i].text == "}")
    {
      if (foundClose || depth <= 0)
      {
        out.error = "Unbalanced braces: extra closing '}'.";
        return out;
      }
      --depth;
      if (depth == 0)
      {
        closeIdx = i;
        foundClose = true;
      }
    }
    else if (foundClose)
    {
      out.error = "Unexpected tokens after closing '}'.";
      return out;
    }
  }

  if (!foundClose || depth != 0)
  {
    out.error = "Unbalanced braces: missing closing '}'.";
    return out;
  }

  out.openBraceTokIndex = openIdx;
  out.closeBraceTokIndex = closeIdx;
  out.valid = true;
  return out;
}

bool isSkippedLineDirective(const std::string_view word)
{
  for (const auto directive : SkippedLineDirectives)
  {
    if (kdl::ci::str_is_equal(word, directive))
    {
      return true;
    }
  }
  if (
    kdl::ci::str_is_prefix(word, "dmap_") || kdl::ci::str_is_prefix(word, "qer_")
    || kdl::ci::str_is_prefix(word, "q3map_"))
  {
    return true;
  }
  return false;
}

std::optional<size_t> matchTableEntry(
  const std::string_view word, const std::vector<MaterialKeywordDef>& table)
{
  for (size_t i = 0; i < table.size(); ++i)
  {
    const auto& kw = table[i];
    if (kw.kind == MaterialKeywordKind::BareChoice)
    {
      for (const auto& choice : kw.choices)
      {
        if (!choice.empty() && kdl::ci::str_is_equal(word, choice))
        {
          return i;
        }
      }
    }
    else if (!kw.name.empty() && kdl::ci::str_is_equal(word, kw.name))
    {
      return i;
    }
  }
  return std::nullopt;
}

bool isExpressionOperatorToken(const Token& tok)
{
  if (tok.kind == TokenKind::Punct && tok.text.size() == 1u)
  {
    const auto ch = tok.text[0];
    return ch == '+' || ch == '-' || ch == '*' || ch == '%' || ch == '<' || ch == '>'
           || ch == '=' || ch == '&' || ch == '|' || ch == '!';
  }
  return tok.kind == TokenKind::Name && tok.text == "/";
}

struct KeywordOccurrence
{
  size_t tableIndex = 0;
  size_t kwStart = 0;
  size_t kwEnd = 0;
  size_t argStart = 0;
  size_t argEnd = 0;
  size_t fullStart = 0;
  size_t fullEnd = 0;
  size_t line = 0;
  std::string matchedWord;
  std::string argText;
};

struct ScannedDecl
{
  ParsedDeclBlock block;
  std::vector<Token> tokens;
  std::vector<KeywordOccurrence> occurrences;
};

ScannedDecl scanDeclKeywords(
  const std::string_view declText, const std::vector<MaterialKeywordDef>& table)
{
  auto scanned = ScannedDecl{};
  scanned.tokens = tokenizeDecl(declText);
  scanned.block = parseSingleMaterialDeclBlock(scanned.tokens);
  if (!scanned.block.valid)
  {
    return scanned;
  }

  const auto& tokens = scanned.tokens;
  const auto closeIdx = scanned.block.closeBraceTokIndex;

  size_t i = scanned.block.openBraceTokIndex + 1;
  while (i < closeIdx)
  {
    const auto& tok = tokens[i];
    if (tok.kind == TokenKind::Punct && tok.text == "{")
    {
      // Skip nested stage block { ... }
      int nestedDepth = 1;
      ++i;
      while (i < closeIdx && nestedDepth > 0)
      {
        if (tokens[i].kind == TokenKind::Punct && tokens[i].text == "{")
        {
          ++nestedDepth;
        }
        else if (tokens[i].kind == TokenKind::Punct && tokens[i].text == "}")
        {
          --nestedDepth;
        }
        ++i;
      }
      continue;
    }

    if (tok.kind != TokenKind::Name)
    {
      ++i;
      continue;
    }

    if (const auto tableIdx = matchTableEntry(tok.text, table))
    {
      const auto& kw = table[*tableIdx];
      auto occ = KeywordOccurrence{};
      occ.tableIndex = *tableIdx;
      occ.kwStart = tok.rawStart;
      occ.kwEnd = tok.rawEnd;
      occ.argStart = tok.rawEnd;
      occ.argEnd = tok.rawEnd;
      occ.fullStart = tok.rawStart;
      occ.fullEnd = tok.rawEnd;
      occ.line = tok.line;
      occ.matchedWord = std::string{tok.text};

      ++i;
      switch (kw.kind)
      {
      case MaterialKeywordKind::Flag:
        break;
      case MaterialKeywordKind::BareChoice:
        occ.argText = occ.matchedWord;
        break;
      case MaterialKeywordKind::Choice:
        if (
          i < closeIdx && tokens[i].line == tok.line
          && !(tokens[i].kind == TokenKind::Punct
               && (tokens[i].text == "{" || tokens[i].text == "}")))
        {
          if (
            tokens[i].kind == TokenKind::Punct
            && (tokens[i].text == "-" || tokens[i].text == "+") && i + 1 < closeIdx
            && tokens[i + 1].line == tok.line && tokens[i + 1].kind == TokenKind::Number)
          {
            occ.argStart = tokens[i].rawStart;
            occ.argEnd = tokens[i + 1].rawEnd;
            occ.fullEnd = occ.argEnd;
            occ.argText =
              trimCopy(declText.substr(occ.argStart, occ.argEnd - occ.argStart));
            i += 2;
          }
          else
          {
            occ.argStart = tokens[i].rawStart;
            occ.argEnd = tokens[i].rawEnd;
            occ.fullEnd = occ.argEnd;
            occ.argText = std::string{tokens[i].text};
            ++i;
          }
        }
        break;
      case MaterialKeywordKind::Numbers:
      {
        size_t firstArgIdx = i;
        size_t lastArgIdx = i;
        while (i < closeIdx && tokens[i].line == tok.line)
        {
          if (tokens[i].kind == TokenKind::Number)
          {
            lastArgIdx = i + 1;
            ++i;
          }
          else if (
            tokens[i].kind == TokenKind::Punct
            && (tokens[i].text == "-" || tokens[i].text == "+"))
          {
            if (
              i + 1 < closeIdx && tokens[i + 1].line == tok.line
              && tokens[i + 1].kind == TokenKind::Number)
            {
              lastArgIdx = i + 2;
              i += 2;
            }
            else if (
              i + 1 < closeIdx && tokens[i + 1].line == tok.line
              && tokens[i + 1].kind == TokenKind::Name && tokens[i + 1].text == ".")
            {
              lastArgIdx = i + 2;
              i += 2;
              break;
            }
            else
            {
              lastArgIdx = i + 1;
              ++i;
              break;
            }
          }
          else if (tokens[i].kind == TokenKind::Name && tokens[i].text == ".")
          {
            lastArgIdx = i + 1;
            ++i;
            break;
          }
          else if (
            tokens[i].kind == TokenKind::Punct && tokens[i].text == ","
            && lastArgIdx > firstArgIdx && i + 1 < closeIdx
            && tokens[i + 1].line == tok.line
            && (tokens[i + 1].kind == TokenKind::Number
                || (tokens[i + 1].kind == TokenKind::Name && tokens[i + 1].text == ".")
                || (tokens[i + 1].kind == TokenKind::Punct
                    && (tokens[i + 1].text == "-" || tokens[i + 1].text == "+"))))
          {
            ++i;
          }
          else
          {
            break;
          }
        }
        if (lastArgIdx > firstArgIdx)
        {
          occ.argStart = tokens[firstArgIdx].rawStart;
          occ.argEnd = tokens[lastArgIdx - 1].rawEnd;
          occ.fullEnd = occ.argEnd;
          occ.argText = trimCopy(declText.substr(occ.argStart, occ.argEnd - occ.argStart));
        }
        break;
      }
      case MaterialKeywordKind::FreeText:
      {
        if (kdl::ci::str_is_equal(kw.name, "description"))
        {
          if (
            i < closeIdx && tokens[i].line == tok.line
            && !(tokens[i].kind == TokenKind::Punct
                 && (tokens[i].text == "{" || tokens[i].text == "}")))
          {
            occ.argStart = tokens[i].rawStart;
            occ.argEnd = tokens[i].rawEnd;
            occ.fullEnd = occ.argEnd;
            occ.argText =
              trimCopy(declText.substr(occ.argStart, occ.argEnd - occ.argStart));
            ++i;
          }
          break;
        }

        size_t firstArgIdx = i;
        size_t lastArgIdx = i;
        int parenDepth = 0;
        int bracketDepth = 0;
        while (i < closeIdx && tokens[i].line == tok.line)
        {
          const auto& argTok = tokens[i];
          if (
            argTok.kind == TokenKind::Punct
            && (argTok.text == "{" || argTok.text == "}"))
          {
            break;
          }
          if (
            i > firstArgIdx && parenDepth == 0 && bracketDepth == 0
            && argTok.kind == TokenKind::Name
            && !isExpressionOperatorToken(tokens[i - 1])
            && (matchTableEntry(argTok.text, table).has_value()
                || isSkippedLineDirective(argTok.text)))
          {
            break;
          }
          if (argTok.kind == TokenKind::Punct)
          {
            if (argTok.text == "(")
            {
              ++parenDepth;
            }
            else if (argTok.text == ")" && parenDepth > 0)
            {
              --parenDepth;
            }
            else if (argTok.text == "[")
            {
              ++bracketDepth;
            }
            else if (argTok.text == "]" && bracketDepth > 0)
            {
              --bracketDepth;
            }
          }
          lastArgIdx = i + 1;
          ++i;
        }
        if (lastArgIdx > firstArgIdx)
        {
          occ.argStart = tokens[firstArgIdx].rawStart;
          occ.argEnd = tokens[lastArgIdx - 1].rawEnd;
          occ.fullEnd = occ.argEnd;
          occ.argText = trimCopy(declText.substr(occ.argStart, occ.argEnd - occ.argStart));
        }
        break;
      }
      }

      scanned.occurrences.push_back(std::move(occ));
      continue;
    }

    if (isSkippedLineDirective(tok.text))
    {
      const auto dirLine = tok.line;
      ++i;
      while (i < closeIdx && tokens[i].line == dirLine)
      {
        if (
          tokens[i].kind == TokenKind::Punct
          && (tokens[i].text == "{" || tokens[i].text == "}"))
        {
          break;
        }
        ++i;
      }
      continue;
    }

    ++i;
  }

  return scanned;
}

std::string_view detectEol(const std::string_view text)
{
  return text.find("\r\n") != std::string_view::npos ? "\r\n" : "\n";
}

bool isHSpace(const char c)
{
  return c == ' ' || c == '\t';
}

bool isAllHSpace(const std::string_view sv)
{
  return std::ranges::all_of(sv, isHSpace);
}

size_t findLineStart(const std::string_view text, const size_t pos)
{
  auto p = pos;
  while (p > 0 && text[p - 1] != '\n')
  {
    --p;
  }
  return p;
}

size_t findLineEndBeforeEol(const std::string_view text, const size_t pos)
{
  auto p = pos;
  while (p < text.size() && text[p] != '\n' && text[p] != '\r')
  {
    ++p;
  }
  return p;
}

size_t findLineEndAfterEol(const std::string_view text, const size_t pos)
{
  auto p = findLineEndBeforeEol(text, pos);
  if (p < text.size() && text[p] == '\r')
  {
    ++p;
  }
  if (p < text.size() && text[p] == '\n')
  {
    ++p;
  }
  return p;
}

std::string detectBlockIndent(
  const std::string_view declText, const size_t openBracePos, const size_t closeBracePos)
{
  auto linePos = findLineEndAfterEol(declText, openBracePos);
  const auto closeLineStart = findLineStart(declText, closeBracePos);
  while (linePos < closeLineStart)
  {
    const auto lineEnd = findLineEndBeforeEol(declText, linePos);
    const auto lineView = declText.substr(linePos, lineEnd - linePos);
    if (!isAllHSpace(lineView))
    {
      size_t indentLen = 0;
      while (indentLen < lineView.size() && isHSpace(lineView[indentLen]))
      {
        ++indentLen;
      }
      if (indentLen > 0)
      {
        return std::string{lineView.substr(0, indentLen)};
      }
    }
    const auto nextLine = findLineEndAfterEol(declText, linePos);
    if (nextLine <= linePos)
    {
      break;
    }
    linePos = nextLine;
  }
  return "\t";
}

struct InsertPoint
{
  size_t pos = 0;
  bool beforeInlineToken = false;
};

InsertPoint findKeywordInsertPoint(
  const std::string_view declText,
  const std::vector<Token>& tokens,
  const size_t anchorPos,
  const size_t closeBraceRawStart)
{
  size_t tokIdx = 0;
  while (tokIdx < tokens.size() && tokens[tokIdx].kind != TokenKind::Eof
         && tokens[tokIdx].rawStart < anchorPos)
  {
    ++tokIdx;
  }

  auto p = anchorPos;
  while (true)
  {
    const auto limit = (tokIdx < tokens.size())
                         ? std::min(tokens[tokIdx].rawStart, closeBraceRawStart)
                         : closeBraceRawStart;

    while (p < limit)
    {
      const auto c = declText[p];
      if (c == '\r')
      {
        ++p;
        if (p < declText.size() && declText[p] == '\n')
        {
          ++p;
        }
        if (p <= closeBraceRawStart)
        {
          return InsertPoint{p, false};
        }
        return InsertPoint{closeBraceRawStart, true};
      }
      if (c == '\n')
      {
        ++p;
        if (p <= closeBraceRawStart)
        {
          return InsertPoint{p, false};
        }
        return InsertPoint{closeBraceRawStart, true};
      }
      if (c == '/' && p + 1 < limit && declText[p + 1] == '/')
      {
        p += 2;
        while (p < limit && declText[p] != '\r' && declText[p] != '\n')
        {
          ++p;
        }
        continue;
      }
      if (c == '/' && p + 1 < limit && declText[p + 1] == '*')
      {
        p += 2;
        while (p < limit)
        {
          if (declText[p] == '*' && p + 1 < limit && declText[p + 1] == '/')
          {
            p += 2;
            break;
          }
          ++p;
        }
        continue;
      }
      ++p;
    }

    if (
      tokIdx >= tokens.size() || tokens[tokIdx].kind == TokenKind::Eof
      || tokens[tokIdx].rawStart >= closeBraceRawStart)
    {
      return InsertPoint{closeBraceRawStart, true};
    }

    const auto& tok = tokens[tokIdx];
    if (tok.kind == TokenKind::Punct && (tok.text == "{" || tok.text == "}"))
    {
      return InsertPoint{tok.rawStart, true};
    }

    p = tok.rawEnd;
    ++tokIdx;
  }
}

void removeOccurrenceInPlace(std::string& text, const size_t fullStart, const size_t fullEnd)
{
  const auto lineStart = findLineStart(text, fullStart);
  const auto lineEnd = findLineEndBeforeEol(text, fullEnd);
  const auto lineEndWithEol = findLineEndAfterEol(text, fullEnd);

  const auto before = std::string_view{text}.substr(lineStart, fullStart - lineStart);
  const auto after = std::string_view{text}.substr(fullEnd, lineEnd - fullEnd);

  if (isAllHSpace(before) && isAllHSpace(after))
  {
    text.erase(lineStart, lineEndWithEol - lineStart);
    return;
  }

  auto delStart = fullStart;
  auto delEnd = fullEnd;

  const auto beforeEndsWithSpace = !before.empty() && isHSpace(before.back());
  const auto afterStartsWithSpace = !after.empty() && isHSpace(after.front());

  if (afterStartsWithSpace && (isAllHSpace(before) || beforeEndsWithSpace))
  {
    while (delEnd < lineEnd && isHSpace(text[delEnd]))
    {
      ++delEnd;
    }
  }
  else if (!isAllHSpace(before) && beforeEndsWithSpace && isAllHSpace(after))
  {
    while (delStart > lineStart && isHSpace(text[delStart - 1]))
    {
      --delStart;
    }
  }
  else if (afterStartsWithSpace)
  {
    while (delEnd < lineEnd && isHSpace(text[delEnd]))
    {
      ++delEnd;
    }
  }

  text.erase(delStart, delEnd - delStart);
}

bool sameKeywordEntry(const MaterialKeywordDef& lhs, const MaterialKeywordDef& rhs)
{
  if (lhs.kind == MaterialKeywordKind::BareChoice && rhs.kind == MaterialKeywordKind::BareChoice)
  {
    return kdl::ci::str_is_equal(lhs.name, rhs.name);
  }
  if (lhs.kind != MaterialKeywordKind::BareChoice && rhs.kind != MaterialKeywordKind::BareChoice)
  {
    return kdl::ci::str_is_equal(lhs.name, rhs.name);
  }
  return false;
}

std::vector<std::string> nonEmptyStrings(const std::vector<std::string>& items)
{
  auto out = std::vector<std::string>{};
  out.reserve(items.size());
  for (const auto& s : items)
  {
    if (!s.empty())
    {
      out.push_back(s);
    }
  }
  return out;
}

Result<MaterialKeywordDef> parseKeywordEntry(
  el::EvaluationContext& context, const el::Value& val, const size_t index)
{
  if (!val.hasType(el::ValueType::Map))
  {
    return Error{fmt::format("Material keyword entry {} must be a map", index)};
  }

  auto readRequiredString = [&](const std::string& key) -> Result<std::string> {
    if (!val.contains(context, key))
    {
      return Error{fmt::format("Material keyword entry {} is missing '{}'", index, key)};
    }
    const auto field = val.at(context, key);
    if (!field.hasType(el::ValueType::String))
    {
      return Error{
        fmt::format("Material keyword entry {} field '{}' must be a string", index, key)};
    }
    const auto& s = field.stringValue(context);
    if (s.empty())
    {
      return Error{
        fmt::format("Material keyword entry {} field '{}' must not be empty", index, key)};
    }
    return s;
  };

  auto readOptionalString = [&](const std::string& key) -> Result<std::string> {
    if (!val.contains(context, key))
    {
      return std::string{};
    }
    const auto field = val.at(context, key);
    if (!field.hasType(el::ValueType::String))
    {
      return Error{
        fmt::format("Material keyword entry {} field '{}' must be a string", index, key)};
    }
    return field.stringValue(context);
  };

  auto nameRes = readRequiredString("name");
  if (nameRes.is_error())
  {
    return std::get<Error>(std::move(nameRes).error());
  }
  auto groupRes = readRequiredString("group");
  if (groupRes.is_error())
  {
    return std::get<Error>(std::move(groupRes).error());
  }
  auto kindStrRes = readRequiredString("kind");
  if (kindStrRes.is_error())
  {
    return std::get<Error>(std::move(kindStrRes).error());
  }
  const auto parsedKind = parseMaterialKeywordKind(kindStrRes.value());
  if (!parsedKind)
  {
    return Error{fmt::format(
      "Material keyword entry {} has unknown kind '{}'", index, kindStrRes.value())};
  }

  auto defaultRes = readOptionalString("default");
  if (defaultRes.is_error())
  {
    return std::get<Error>(std::move(defaultRes).error());
  }
  auto descRes = readOptionalString("description");
  if (descRes.is_error())
  {
    return std::get<Error>(std::move(descRes).error());
  }

  auto choices = std::vector<std::string>{};
  if (val.contains(context, "choices"))
  {
    const auto choicesVal = val.at(context, "choices");
    if (!choicesVal.hasType(el::ValueType::Array))
    {
      return Error{
        fmt::format("Material keyword entry {} field 'choices' must be an array", index)};
    }
    for (const auto& item : choicesVal.arrayValue(context))
    {
      if (!item.hasType(el::ValueType::String) || item.stringValue(context).empty())
      {
        return Error{fmt::format(
          "Material keyword entry {} 'choices' must contain non-empty strings", index)};
      }
      choices.push_back(item.stringValue(context));
    }
  }

  if (
    (*parsedKind == MaterialKeywordKind::Choice
     || *parsedKind == MaterialKeywordKind::BareChoice)
    && choices.empty())
  {
    return Error{fmt::format(
      "Material keyword entry {} ('{}') requires non-empty 'choices'",
      index,
      nameRes.value())};
  }

  return MaterialKeywordDef{
    .name = std::move(nameRes).value(),
    .group = std::move(groupRes).value(),
    .kind = *parsedKind,
    .defaultArg = std::move(defaultRes).value(),
    .choices = std::move(choices),
    .description = std::move(descRes).value(),
  };
}

Result<MaterialKeywordConfig> toMaterialKeywordConfig(
  el::EvaluationContext& context, const el::ExpressionNode& expression)
{
  const auto root = expression.evaluate(context);
  if (!root.hasType(el::ValueType::Map))
  {
    return Error{"Material keyword config must be a map"};
  }

  if (!root.contains(context, "version"))
  {
    return Error{"Material keyword config is missing 'version'"};
  }
  const auto versionVal = root.at(context, "version");
  if (!versionVal.hasType(el::ValueType::Number) || versionVal.numberValue(context) != 1.0)
  {
    return Error{"Unsupported material keyword config version"};
  }

  if (!root.contains(context, "keywords"))
  {
    return Error{"Material keyword config is missing 'keywords'"};
  }
  const auto keywordsVal = root.at(context, "keywords");
  if (!keywordsVal.hasType(el::ValueType::Array))
  {
    return Error{"Material keyword config 'keywords' must be an array"};
  }

  auto config = MaterialKeywordConfig{};
  const auto& arr = keywordsVal.arrayValue(context);
  config.keywords.reserve(arr.size());
  for (size_t i = 0; i < arr.size(); ++i)
  {
    auto entryRes = parseKeywordEntry(context, arr[i], i);
    if (entryRes.is_error())
    {
      return std::get<Error>(std::move(entryRes).error());
    }
    config.keywords.push_back(std::move(entryRes).value());
  }
  return config;
}

} // namespace

kdl_reflect_impl(MaterialKeywordDef);
kdl_reflect_impl(MaterialKeywordConfig);
kdl_reflect_impl(MaterialKeywordState);
kdl_reflect_impl(MoveMaterialTextResult);

std::string_view materialKeywordKindName(const MaterialKeywordKind kind)
{
  switch (kind)
  {
  case MaterialKeywordKind::Flag:
    return "flag";
  case MaterialKeywordKind::Numbers:
    return "numbers";
  case MaterialKeywordKind::Choice:
    return "choice";
  case MaterialKeywordKind::BareChoice:
    return "bareChoice";
  case MaterialKeywordKind::FreeText:
    return "text";
    switchDefault();
  }
}

std::ostream& operator<<(std::ostream& lhs, const MaterialKeywordKind rhs)
{
  lhs << materialKeywordKindName(rhs);
  return lhs;
}

std::optional<MaterialKeywordKind> parseMaterialKeywordKind(const std::string_view name)
{
  if (kdl::ci::str_is_equal(name, "flag"))
  {
    return MaterialKeywordKind::Flag;
  }
  if (kdl::ci::str_is_equal(name, "numbers"))
  {
    return MaterialKeywordKind::Numbers;
  }
  if (kdl::ci::str_is_equal(name, "choice"))
  {
    return MaterialKeywordKind::Choice;
  }
  if (kdl::ci::str_is_equal(name, "bareChoice"))
  {
    return MaterialKeywordKind::BareChoice;
  }
  if (kdl::ci::str_is_equal(name, "text"))
  {
    return MaterialKeywordKind::FreeText;
  }
  return std::nullopt;
}

const std::vector<MaterialKeywordDef>& defaultMaterialKeywords()
{
  static const auto table = []() {
    auto sortChoices = nonEmptyStrings(materialSortOrders());
    if (std::ranges::none_of(sortChoices, [](const auto& s) {
          return kdl::ci::str_is_equal(s, "portalSky");
        }))
    {
      sortChoices.emplace_back("portalSky");
    }
    // The assembler's own list (excluding orthogonal `ricochet`, which is its own flag),
    // then the further surface types and aliases the engine's table knows
    // (neo/renderer/Material.cpp, surfTypeTable and FindSurfaceTypeByName, commit 5d1c353f).
    auto surfaceChoices = nonEmptyStrings(materialSurfaceTypes());
    std::erase_if(surfaceChoices, [](const auto& s) {
      return kdl::ci::str_is_equal(s, "ricochet");
    });
    for (const auto* engineSurfaceType :
         {"concrete", "brick",   "ceramic", "gravel",  "carpet", "plaster",    "rock",
          "base",     "sheetmetal", "grate", "dirt",   "snow",   "mud",
          "ice",      "sand",    "foliage", "rubber", "cloth",   "tile",
          "asphalt",  "drywall", "vent",    "bone",   "wax"})
    {
      if (std::ranges::none_of(surfaceChoices, [&](const auto& existing) {
            return kdl::ci::str_is_equal(existing, engineSurfaceType);
          }))
      {
        surfaceChoices.emplace_back(engineSurfaceType);
      }
    }

    auto list = std::vector<MaterialKeywordDef>{};
    const auto addFlag = [&](std::string group, std::string name, std::string desc) {
      list.push_back(MaterialKeywordDef{
        .name = std::move(name),
        .group = std::move(group),
        .kind = MaterialKeywordKind::Flag,
        .defaultArg = {},
        .choices = {},
        .description = std::move(desc),
      });
    };
    const auto addNumbers = [&](
                              std::string group,
                              std::string name,
                              std::string defaultArg,
                              std::string desc) {
      list.push_back(MaterialKeywordDef{
        .name = std::move(name),
        .group = std::move(group),
        .kind = MaterialKeywordKind::Numbers,
        .defaultArg = std::move(defaultArg),
        .choices = {},
        .description = std::move(desc),
      });
    };
    const auto addText = [&](
                           std::string group,
                           std::string name,
                           std::string defaultArg,
                           std::string desc) {
      list.push_back(MaterialKeywordDef{
        .name = std::move(name),
        .group = std::move(group),
        .kind = MaterialKeywordKind::FreeText,
        .defaultArg = std::move(defaultArg),
        .choices = {},
        .description = std::move(desc),
      });
    };
    const auto addChoice = [&](
                             std::string group,
                             std::string name,
                             std::vector<std::string> choices,
                             std::string desc) {
      const auto def = choices.empty() ? std::string{} : choices.front();
      list.push_back(MaterialKeywordDef{
        .name = std::move(name),
        .group = std::move(group),
        .kind = MaterialKeywordKind::Choice,
        .defaultArg = def,
        .choices = std::move(choices),
        .description = std::move(desc),
      });
    };
    const auto addBareChoice = [&](
                                 std::string group,
                                 std::string name,
                                 std::vector<std::string> choices,
                                 std::string desc) {
      const auto def = choices.empty() ? std::string{} : choices.front();
      list.push_back(MaterialKeywordDef{
        .name = std::move(name),
        .group = std::move(group),
        .kind = MaterialKeywordKind::BareChoice,
        .defaultArg = def,
        .choices = std::move(choices),
        .description = std::move(desc),
      });
    };

    // 1. Reflection
    addFlag("Reflection", "ssr", "Opt-in to screen-space reflections");
    addFlag("Reflection", "ppr", "Opt-in to pixel-projected planar reflections");

    // 2. Emissive and glow
    addText("Emissive and glow", "emissive", "1.0", "Emissive intensity multiplier or expression");
    addText(
      "Emissive and glow",
      "emissiveMask",
      "gloss 1.0",
      "Emissive mask mode: none|gloss|rough|spec [strength 0..1]");
    addFlag("Emissive and glow", "glow", "Enable bloom on ambient stages");
    addFlag("Emissive and glow", "noGlow", "Suppress bloom on all stages");

    // 3. Shading model
    addFlag("Shading model", "unlit", "Bypass lighting calculations");
    addNumbers(
      "Shading model",
      "forward",
      "",
      "Opt into forward shading pass with optional tag (0..255)");
    addNumbers(
      "Shading model",
      "anisotropy",
      "0.5",
      "Anisotropic GGX tangent roughness bias (-1..1)");
    addNumbers(
      "Shading model",
      "retroreflective",
      "1.0 1.0 0.0",
      "Retroreflective lobe: [weight] [falloff] [dispersion] (0..1)");
    addText(
      "Shading model",
      "slot",
      "pom 0.04 8 16 1.0",
      "_rmaod alpha slot mode: offset [depth] | pom [depth min max shadow] | curvature [concave convex] | caustics [strength] | sss [strength bleed]");
    addNumbers(
      "Shading model",
      "caustics",
      "1.0",
      "Water/transmitter surface caustics amplitude (0..4, implies noShadows)");
    addNumbers(
      "Shading model",
      "subsurface",
      "0.5 0.5 0.5 1.0 0.0",
      "Kulla-Conty subsurface profile: <Cr> <Cg> <Cb> <mfp> [g]");
    addText(
      "Shading model",
      "transmission",
      "thin 0.75 0.25",
      "Thin-shell transmission: <skin|leaf|thin|glass> [strength] [thickness]");
    addNumbers(
      "Shading model",
      "decalNormals",
      "",
      "Normal-decal blend mode with optional roughness override (0..1)");
    addText(
      "Shading model",
      "dualHeightBlend",
      "alpha 0.15 0.0",
      "Dual-layer height blend: [red|alpha] [sharpness 0.01..0.45] [bias -1..1]");
    addNumbers(
      "Shading model",
      "dualLayerScale",
      "1.0 1.0",
      "Second layer UV scale: <sx> [sy]");
    addNumbers(
      "Shading model",
      "dualLayerDiffuseColor",
      "1.0 1.0 1.0",
      "Second layer diffuse color tint: <r> <g> <b>");
    addNumbers(
      "Shading model",
      "dualLayerSpecularColor",
      "1.0 1.0 1.0",
      "Second layer specular color tint: <r> <g> <b>");
    addFlag("Shading model", "mikktspace", "Generate MikkTSpace tangents");
    addFlag(
      "Shading model",
      "unsmoothedTangents",
      "Do not smooth tangent vectors across shared vertices");

    // 4. Shadows and AO
    addFlag("Shadows and AO", "noShadows", "Surface casts no shadows");
    addFlag("Shadows and AO", "noSelfShadow", "Surface does not shadow its own entity");
    addFlag(
      "Shadows and AO", "forceShadows", "Allow nodraw surfaces to cast shadows");
    addFlag("Shadows and AO", "aoNoReceive", "Exclude surface from receiving GTAO");
    addFlag("Shadows and AO", "aoNoCast", "Exclude surface from casting GTAO occlusion");
    addFlag("Shadows and AO", "shadowProxy", "Shadow-only proxy surface");
    addFlag("Shadows and AO", "occlusion", "Software depth-buffer visibility blocker");

    // 5. Surface
    addFlag("Surface", "twoSided", "Render both front and back faces");
    addFlag("Surface", "backSided", "Render back faces only (disables shadows)");
    addFlag("Surface", "translucent", "Translucent surface coverage");
    addFlag("Surface", "forceOpaque", "Force opaque surface coverage");
    addNumbers(
      "Surface",
      "polygonOffset",
      "",
      "Polygon depth offset toward viewer ([offset], default 1)");
    addBareChoice(
      "Surface",
      "surfaceType",
      surfaceChoices,
      "Surface collision and footstep material type");
    addFlag(
      "Surface",
      "ricochet",
      "Projectiles ricochet off this surface (combinable with any surface type)");
    addChoice("Surface", "sort", std::move(sortChoices), "Material draw sort order");
    addFlag("Surface", "noOverlays", "Prevent decals and overlays on this surface");
    addFlag(
      "Surface",
      "forceOverlays",
      "Allow overlays on translucent or non-opaque surfaces");
    addFlag("Surface", "clamp", "Default stage texture wrap to clamp");
    addFlag("Surface", "zeroclamp", "Default stage texture wrap to zero-clamp");
    addFlag(
      "Surface", "alphazeroclamp", "Default stage texture wrap to alpha-zero-clamp");
    addFlag("Surface", "solid", "Solid brush contents");
    addFlag("Surface", "nonsolid", "Non-solid brush contents");
    addFlag("Surface", "water", "Water volume contents");
    addFlag("Surface", "playerclip", "Blocks player movement");
    addFlag("Surface", "monsterclip", "Blocks monster movement");
    addFlag("Surface", "moveableclip", "Blocks moveable physics objects");
    addFlag("Surface", "ikclip", "Blocks IK traces");
    addFlag("Surface", "blood", "Blood surface or volume");
    addFlag("Surface", "trigger", "Trigger volume");
    addFlag("Surface", "aassolid", "Solid for AAS navigation");
    addFlag("Surface", "aasobstacle", "Dynamic AAS obstacle");
    addFlag("Surface", "flashlight_trigger", "Triggered by flashlight");
    addFlag("Surface", "nullNormal", "Suppress specular bump normal");
    addFlag("Surface", "areaportal", "Area portal divider");
    addFlag("Surface", "qer_nocarve", "Prevent CSG carving in editor");
    addFlag("Surface", "discrete", "Keep surface separate from BSP merges");
    addFlag("Surface", "noFragment", "Do not fragment decals or windings");
    addFlag("Surface", "slick", "Low-friction slick surface");
    addFlag("Surface", "collision", "Collision-only surface");
    addFlag("Surface", "noimpact", "Projectiles disappear without impact");
    addFlag("Surface", "nodamage", "Prevents falling damage");
    addFlag("Surface", "ladder", "Climbable ladder surface");
    addFlag("Surface", "nosteps", "Suppress footstep sounds");
    addFlag("Surface", "noacoustic", "Exclude surface from acoustic geometry");
    addFlag("Surface", "acousticTransparent", "Acoustic rays pass through (alias for noacoustic)");
    addFlag("Surface", "acousticThin", "Thin single-plane acoustic barrier");
    addFlag("Surface", "twoSidedAcoustic", "Two-sided thin acoustic barrier");

    // 6. Lights and portals
    addFlag("Lights and portals", "fogLight", "Fog volume light shader");
    addFlag("Lights and portals", "blendLight", "Blend light shader");
    addFlag("Lights and portals", "ambientLight", "Ambient light shader");
    addFlag("Lights and portals", "mirror", "Planar mirror subview");
    addFlag("Lights and portals", "directPortal", "Direct portal subview");
    addFlag("Lights and portals", "portalSky", "Portal sky surface");
    addFlag("Lights and portals", "noFog", "Surface ignores fog lights");
    addFlag("Lights and portals", "noPortalFog", "Fog light does not fog portals");
    addFlag("Lights and portals", "suppressInSubview", "Hidden in mirror and remote subviews");

    // 7. Other
    addText("Other", "description", "\"\"", "Material description text");
    addNumbers(
      "Other", "softParticle", "16", "Soft particle depth fade distance (>= 1)");
    addFlag("Other", "noSoftParticle", "Disable soft particle depth fade");
    addFlag("Other", "origin", "Brush origin marker");
    addChoice(
      "Other", "stereoeye", {"left", "right"}, "Restrict rendering to one stereo eye");
    addNumbers("Other", "spectrum", "1", "Light/surface spectrum matching channel");
    addFlag("Other", "lod1", "Material LOD level 1");
    addFlag("Other", "lod2", "Material LOD level 2");
    addFlag("Other", "lod3", "Material LOD level 3");
    addFlag("Other", "lod4", "Material LOD level 4");
    addFlag("Other", "persistentLOD", "Persist LOD selection across frames");

    return list;
  }();

  return table;
}

MaterialKeywordConfig defaultMaterialKeywordConfig()
{
  return MaterialKeywordConfig{defaultMaterialKeywords()};
}

el::Value toValue(const MaterialKeywordConfig& config)
{
  auto keywordArray = el::ArrayType{};
  keywordArray.reserve(config.keywords.size());
  for (const auto& kw : config.keywords)
  {
    auto entry = el::MapType{
      {"group", el::Value{kw.group}},
      {"name", el::Value{kw.name}},
      {"kind", el::Value{std::string{materialKeywordKindName(kw.kind)}}},
    };
    if (!kw.defaultArg.empty())
    {
      entry.emplace("default", el::Value{kw.defaultArg});
    }
    if (!kw.choices.empty())
    {
      auto choiceArr = el::ArrayType{};
      choiceArr.reserve(kw.choices.size());
      for (const auto& c : kw.choices)
      {
        choiceArr.emplace_back(c);
      }
      entry.emplace("choices", el::Value{std::move(choiceArr)});
    }
    if (!kw.description.empty())
    {
      entry.emplace("description", el::Value{kw.description});
    }
    keywordArray.emplace_back(std::move(entry));
  }

  return el::Value{el::MapType{
    {"version", el::Value{1.0}},
    {"keywords", el::Value{std::move(keywordArray)}},
  }};
}

std::string serializeMaterialKeywordConfig(const MaterialKeywordConfig& config)
{
  auto out = std::ostringstream{};
  out << "{\n";
  out << "  \"version\": 1,\n";
  out << "  \"keywords\": [\n";
  for (size_t i = 0; i < config.keywords.size(); ++i)
  {
    const auto& kw = config.keywords[i];
    out << "    { \"group\": " << escapeElString(kw.group)
        << ", \"name\": " << escapeElString(kw.name)
        << ", \"kind\": " << escapeElString(materialKeywordKindName(kw.kind));
    if (!kw.defaultArg.empty())
    {
      out << ", \"default\": " << escapeElString(kw.defaultArg);
    }
    if (!kw.choices.empty())
    {
      out << ", \"choices\": [";
      for (size_t c = 0; c < kw.choices.size(); ++c)
      {
        if (c > 0)
        {
          out << ", ";
        }
        out << escapeElString(kw.choices[c]);
      }
      out << "]";
    }
    if (!kw.description.empty())
    {
      out << ", \"description\": " << escapeElString(kw.description);
    }
    out << " }";
    if (i + 1 < config.keywords.size())
    {
      out << ",";
    }
    out << "\n";
  }
  out << "  ]\n";
  out << "}\n";
  return out.str();
}

Result<MaterialKeywordConfig> parseMaterialKeywordConfig(const std::string_view str)
{
  auto input = str;
  constexpr auto utf8Bom = std::string_view{"\xEF\xBB\xBF", 3};
  if (input.starts_with(utf8Bom))
  {
    input.remove_prefix(utf8Bom.size());
  }
  return el::parseExpression(el::ParseMode::Strict, input)
         | kdl::and_then([&](const auto& expression) {
             return el::withEvaluationContext([&](auto& context) {
               return toMaterialKeywordConfig(context, expression);
             });
           });
}

std::vector<MaterialKeywordState> readMaterialKeywords(
  const std::string_view declText, const std::vector<MaterialKeywordDef>& table)
{
  auto states = std::vector<MaterialKeywordState>(table.size());
  const auto scanned = scanDeclKeywords(declText, table);
  if (!scanned.block.valid)
  {
    return states;
  }

  for (const auto& occ : scanned.occurrences)
  {
    if (occ.tableIndex < states.size())
    {
      states[occ.tableIndex].present = true;
      states[occ.tableIndex].argText = occ.argText;
    }
  }
  return states;
}

std::string setMaterialKeyword(
  const std::string_view declText,
  const MaterialKeywordDef& keyword,
  const bool enabled,
  const std::string_view argText,
  const std::vector<MaterialKeywordDef>& table)
{
  // Build an effective table that definitely contains `keyword` so callers can pass a
  // custom keyword even if not in `table`.
  auto effectiveTable = table;
  auto targetTableIdx = std::optional<size_t>{};
  for (size_t i = 0; i < effectiveTable.size(); ++i)
  {
    if (sameKeywordEntry(effectiveTable[i], keyword))
    {
      targetTableIdx = i;
      break;
    }
  }
  if (!targetTableIdx)
  {
    targetTableIdx = effectiveTable.size();
    effectiveTable.push_back(keyword);
  }

  const auto scanned = scanDeclKeywords(declText, effectiveTable);
  if (!scanned.block.valid)
  {
    return std::string{declText};
  }

  auto matchingOccs = std::vector<const KeywordOccurrence*>{};
  for (const auto& occ : scanned.occurrences)
  {
    if (occ.tableIndex == *targetTableIdx)
    {
      matchingOccs.push_back(&occ);
    }
  }

  const auto desiredArg = trimCopy(argText);
  const auto effectiveEnabled =
    enabled
    && !(keyword.kind == MaterialKeywordKind::BareChoice && desiredArg.empty());

  if (!effectiveEnabled)
  {
    if (matchingOccs.empty())
    {
      return std::string{declText};
    }

    auto out = std::string{declText};
    for (auto it = matchingOccs.rbegin(); it != matchingOccs.rend(); ++it)
    {
      removeOccurrenceInPlace(out, (*it)->fullStart, (*it)->fullEnd);
    }
    return out;
  }

  // Enabling or updating an existing occurrence
  if (!matchingOccs.empty())
  {
    const auto& lastOcc = *matchingOccs.back();
    if (keyword.kind == MaterialKeywordKind::Flag)
    {
      return std::string{declText};
    }
    if (keyword.kind == MaterialKeywordKind::BareChoice)
    {
      if (kdl::ci::str_is_equal(lastOcc.matchedWord, desiredArg))
      {
        return std::string{declText};
      }
      auto out = std::string{declText};
      out.replace(lastOcc.kwStart, lastOcc.kwEnd - lastOcc.kwStart, desiredArg);
      return out;
    }

    const auto sameArg = (keyword.kind == MaterialKeywordKind::Choice)
                           ? kdl::ci::str_is_equal(lastOcc.argText, desiredArg)
                           : (lastOcc.argText == desiredArg);
    if (sameArg)
    {
      return std::string{declText};
    }

    auto out = std::string{declText};
    if (desiredArg.empty())
    {
      if (lastOcc.argEnd > lastOcc.kwEnd)
      {
        out.erase(lastOcc.kwEnd, lastOcc.argEnd - lastOcc.kwEnd);
      }
    }
    else if (lastOcc.argStart < lastOcc.argEnd)
    {
      out.replace(lastOcc.argStart, lastOcc.argEnd - lastOcc.argStart, desiredArg);
    }
    else
    {
      out.insert(lastOcc.kwEnd, " " + desiredArg);
    }
    return out;
  }

  // Adding a new keyword
  auto formatted = std::string{};
  if (keyword.kind == MaterialKeywordKind::Flag)
  {
    formatted = keyword.name;
  }
  else if (keyword.kind == MaterialKeywordKind::BareChoice)
  {
    formatted = desiredArg;
  }
  else if (desiredArg.empty())
  {
    formatted = keyword.name;
  }
  else
  {
    formatted = keyword.name + " " + desiredArg;
  }

  const auto eol = detectEol(declText);
  const auto& openTok = scanned.tokens[scanned.block.openBraceTokIndex];
  const auto& closeTok = scanned.tokens[scanned.block.closeBraceTokIndex];
  const auto indent = detectBlockIndent(declText, openTok.rawStart, closeTok.rawStart);

  // Single-line block like `textures/foo {}` or `textures/foo { }`
  if (openTok.line == closeTok.line)
  {
    auto out = std::string{};
    out.reserve(declText.size() + indent.size() + formatted.size() + 8u);
    out.append(declText.substr(0, openTok.rawEnd));
    out.append(eol);
    out.append(indent);
    out.append(formatted);
    out.append(eol);
    const auto between =
      declText.substr(openTok.rawEnd, closeTok.rawStart - openTok.rawEnd);
    if (!isAllHSpace(between))
    {
      out.append(indent);
      out.append(trimCopy(between));
      out.append(eol);
    }
    out.append(declText.substr(closeTok.rawStart));
    return out;
  }

  // Insert after the last existing top-level keyword of the same group, or right after `{`
  const KeywordOccurrence* lastSameGroup = nullptr;
  for (const auto& occ : scanned.occurrences)
  {
    if (
      occ.tableIndex < effectiveTable.size()
      && kdl::ci::str_is_equal(effectiveTable[occ.tableIndex].group, keyword.group))
    {
      lastSameGroup = &occ;
    }
  }

  const auto anchorPos = lastSameGroup ? lastSameGroup->fullEnd : openTok.rawEnd;
  const auto insertPoint =
    findKeywordInsertPoint(declText, scanned.tokens, anchorPos, closeTok.rawStart);
  if (insertPoint.beforeInlineToken)
  {
    auto out = std::string{};
    out.reserve(declText.size() + indent.size() + formatted.size() + 8u);
    out.append(declText.substr(0, insertPoint.pos));
    out.append(eol);
    out.append(indent);
    out.append(formatted);
    out.append(eol);
    out.append(declText.substr(insertPoint.pos));
    return out;
  }

  const auto insertPos = insertPoint.pos;
  const auto needsLeadingEol = (insertPos > 0 && declText[insertPos - 1] != '\n');

  auto out = std::string{};
  out.reserve(declText.size() + indent.size() + formatted.size() + 6u);
  out.append(declText.substr(0, insertPos));
  if (needsLeadingEol)
  {
    out.append(eol);
  }
  out.append(indent);
  out.append(formatted);
  out.append(eol);
  out.append(declText.substr(insertPos));
  return out;
}

Result<void> validateEditedMaterialDecl(
  const std::string_view expectedDeclPath, const std::string_view editedDeclText)
{
  auto diag = LexDiagnostics{};
  const auto tokens = tokenizeDecl(editedDeclText, &diag);
  if (diag.hasUnclosedBlockComment)
  {
    return Error{"Unclosed '/*' block comment in material declaration."};
  }
  if (diag.hasUnclosedString)
  {
    return Error{"Unclosed string quote in material declaration."};
  }

  const auto block = parseSingleMaterialDeclBlock(tokens);
  if (!block.valid)
  {
    return Error{block.error};
  }

  const auto& closeTok = tokens[block.closeBraceTokIndex];
  for (size_t p = closeTok.rawEnd; p < editedDeclText.size(); ++p)
  {
    const auto c = editedDeclText[p];
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
    {
      return Error{"Unexpected comment or text after closing '}'."};
    }
  }

  if (
    canonicalIdTech4DeclName(block.name) != canonicalIdTech4DeclName(expectedDeclPath))
  {
    return Error{fmt::format(
      "Material name cannot be changed here (expected '{}', found '{}').",
      expectedDeclPath,
      block.name)};
  }

  return kdl::void_success;
}

Result<std::string> validateNewMaterialDeclPath(const std::string_view rawDeclPath)
{
  const auto trimmed = trimCopy(rawDeclPath);
  if (trimmed.empty())
  {
    return Error{"Material name must not be empty."};
  }
  if (trimmed.find('\\') != std::string::npos)
  {
    return Error{"Material name must use forward slashes ('/'), not backslashes."};
  }
  if (trimmed.front() == '/' || trimmed.back() == '/')
  {
    return Error{"Material name must not start or end with '/'."};
  }

  auto normalized = std::string{};
  size_t pos = 0;
  while (pos <= trimmed.size())
  {
    const auto slash = trimmed.find('/', pos);
    const auto seg = (slash == std::string::npos)
                       ? std::string_view{trimmed}.substr(pos)
                       : std::string_view{trimmed}.substr(pos, slash - pos);
    if (seg.empty())
    {
      return Error{"Material name contains an empty path segment."};
    }
    const auto cleanSeg = sanitizeMaterialIdentifier(seg);
    if (cleanSeg.empty() || !kdl::ci::str_is_equal(seg, cleanSeg))
    {
      return Error{fmt::format(
        "Invalid material name segment '{}': use letters, digits, and single underscores.",
        seg)};
    }
    if (!normalized.empty())
    {
      normalized.push_back('/');
    }
    normalized.append(cleanSeg);

    if (slash == std::string::npos)
    {
      break;
    }
    pos = slash + 1;
  }

  return normalized;
}

std::string makeEmptyMaterialDeclText(const std::string_view declPath)
{
  return fmt::format("{}\n{{\n}}\n", declPath);
}

Result<std::string> addNewMaterialToMtrText(
  const std::string_view mtrText, const std::string_view newDeclPath)
{
  auto validNameRes = validateNewMaterialDeclPath(newDeclPath);
  if (validNameRes.is_error())
  {
    return std::get<Error>(std::move(validNameRes).error());
  }
  const auto& cleanName = validNameRes.value();

  if (materialDeclText(mtrText, cleanName).has_value())
  {
    return Error{
      fmt::format("A material named '{}' already exists in this file.", cleanName)};
  }

  return upsertMaterialDecl(mtrText, cleanName, makeEmptyMaterialDeclText(cleanName));
}

Result<std::string> duplicateMaterialInMtrText(
  const std::string_view mtrText,
  const std::string_view sourceDeclPath,
  const std::string_view newDeclPath)
{
  auto validNameRes = validateNewMaterialDeclPath(newDeclPath);
  if (validNameRes.is_error())
  {
    return std::get<Error>(std::move(validNameRes).error());
  }
  const auto& cleanName = validNameRes.value();

  const auto sourceDecl = materialDeclText(mtrText, sourceDeclPath);
  if (!sourceDecl.has_value())
  {
    return Error{fmt::format("Material '{}' was not found in this file.", sourceDeclPath)};
  }
  if (materialDeclText(mtrText, cleanName).has_value())
  {
    return Error{
      fmt::format("A material named '{}' already exists in this file.", cleanName)};
  }

  const auto tokens = tokenizeDecl(*sourceDecl);
  const auto block = parseSingleMaterialDeclBlock(tokens);
  if (!block.valid)
  {
    return Error{fmt::format("Could not parse '{}': {}", sourceDeclPath, block.error)};
  }

  auto copyDecl = *sourceDecl;
  copyDecl.replace(block.nameRawStart, block.nameRawEnd - block.nameRawStart, cleanName);
  return upsertMaterialDecl(mtrText, cleanName, copyDecl);
}

Result<std::string> deleteMaterialFromMtrText(
  const std::string_view mtrText, const std::string_view declPath)
{
  if (!materialDeclText(mtrText, declPath).has_value())
  {
    return Error{fmt::format("Material '{}' was not found in this file.", declPath)};
  }
  return removeMaterialDecl(mtrText, declPath);
}

Result<MoveMaterialTextResult> moveMaterialBetweenMtrTexts(
  const std::string_view sourceMtrText,
  const std::string_view targetMtrText,
  const std::string_view declPath)
{
  const auto sourceDecl = materialDeclText(sourceMtrText, declPath);
  if (!sourceDecl.has_value())
  {
    return Error{
      fmt::format("Material '{}' was not found in the source file.", declPath)};
  }
  if (materialDeclText(targetMtrText, declPath).has_value())
  {
    return Error{
      fmt::format("The target file already contains a material named '{}'.", declPath)};
  }

  return MoveMaterialTextResult{
    .updatedSourceText = removeMaterialDecl(sourceMtrText, declPath),
    .updatedTargetText = upsertMaterialDecl(targetMtrText, declPath, *sourceDecl),
  };
}

Result<void> moveMaterialBetweenMtrFiles(
  const std::filesystem::path& sourceMtrPath,
  const std::filesystem::path& targetMtrPath,
  const std::string_view declPath)
{
  auto ec = std::error_code{};
  if (std::filesystem::equivalent(sourceMtrPath, targetMtrPath, ec) && !ec)
  {
    return Error{"Source and target .mtr files are the same file."};
  }

  auto sourceReadRes = readMtrTextFile(sourceMtrPath);
  if (sourceReadRes.is_error())
  {
    return std::get<Error>(std::move(sourceReadRes).error());
  }

  auto targetText = std::string{};
  ec.clear();
  if (std::filesystem::is_regular_file(targetMtrPath, ec))
  {
    auto targetReadRes = readMtrTextFile(targetMtrPath);
    if (targetReadRes.is_error())
    {
      return std::get<Error>(std::move(targetReadRes).error());
    }
    targetText = std::move(targetReadRes).value();
  }

  auto moveRes =
    moveMaterialBetweenMtrTexts(sourceReadRes.value(), targetText, declPath);
  if (moveRes.is_error())
  {
    return std::get<Error>(std::move(moveRes).error());
  }

  // Write the target file FIRST so that a failure leaves the material intact in source.
  if (auto writeTargetRes =
        writeMtrTextFileAtomic(targetMtrPath, moveRes.value().updatedTargetText);
      writeTargetRes.is_error())
  {
    return std::get<Error>(std::move(writeTargetRes).error());
  }

  if (auto writeSourceRes =
        writeMtrTextFileAtomic(sourceMtrPath, moveRes.value().updatedSourceText);
      writeSourceRes.is_error())
  {
    return std::get<Error>(std::move(writeSourceRes).error());
  }

  return kdl::void_success;
}

} // namespace tb::mdl
