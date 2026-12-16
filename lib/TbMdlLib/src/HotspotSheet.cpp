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

#include "mdl/HotspotSheet.h"

#include "base/Logger.h"
#include "gl/Material.h"
#include "gl/MaterialManager.h"

#include "kd/string_compare.h"
#include "kd/string_format.h"
#include "kd/string_utils.h"

#include "vm/from_chars.h"

#include <fmt/format.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <random>
#include <sstream>
#include <unordered_set>

namespace tb::mdl
{
namespace
{

std::string escapeQuoted(std::string_view value)
{
  auto out = std::string{};
  out.reserve(value.size());
  for (const char ch : value)
  {
    if (ch == '\\' || ch == '"')
    {
      out.push_back('\\');
      out.push_back(ch);
    }
    else if (ch == '\n')
    {
      out += "\\n";
    }
    else if (ch == '\r')
    {
      continue;
    }
    else
    {
      out.push_back(ch);
    }
  }
  return out;
}

std::string formatDouble(const double v)
{
  if (std::abs(v) <= 9.0e18 && std::abs(v - std::round(v)) < 1e-9)
  {
    return fmt::format("{}", static_cast<long long>(std::llround(v)));
  }
  return fmt::format("{:.6g}", v);
}

std::vector<std::string> splitSemicolonList(std::string_view value)
{
  auto result = std::vector<std::string>{};
  for (const auto& raw : kdl::str_split(value, ";"))
  {
    auto trimmed = kdl::str_trim(raw);
    if (!trimmed.empty())
    {
      result.push_back(std::move(trimmed));
    }
  }
  return result;
}

std::string joinSemicolonList(const std::vector<std::string>& items)
{
  auto out = std::string{};
  for (size_t i = 0; i < items.size(); ++i)
  {
    if (i > 0)
    {
      out.push_back(';');
    }
    out += items[i];
  }
  return out;
}

Result<std::vector<std::pair<std::string, std::string>>> parseEntityBlock(
  std::string_view text)
{
  size_t pos = 0;
  const auto skipWsAndComments = [&]() {
    while (pos < text.size())
    {
      const char c = text[pos];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
      {
        ++pos;
      }
      else if (c == '/' && pos + 1 < text.size() && text[pos + 1] == '/')
      {
        pos += 2;
        while (pos < text.size() && text[pos] != '\n')
        {
          ++pos;
        }
      }
      else
      {
        break;
      }
    }
  };

  const auto readQuoted = [&]() -> Result<std::string> {
    skipWsAndComments();
    if (pos >= text.size() || text[pos] != '"')
    {
      return Error{"Expected quoted string in hotspot file"};
    }
    ++pos;
    auto out = std::string{};
    while (pos < text.size())
    {
      const char c = text[pos++];
      if (c == '"')
      {
        return out;
      }
      if (c == '\\' && pos < text.size())
      {
        const char esc = text[pos++];
        if (esc == 'n')
        {
          out.push_back('\n');
        }
        else if (esc == 't')
        {
          out.push_back('\t');
        }
        else
        {
          out.push_back(esc);
        }
      }
      else
      {
        out.push_back(c);
      }
    }
    return Error{"Unterminated quoted string in hotspot file"};
  };

  skipWsAndComments();
  if (pos >= text.size() || text[pos] != '{')
  {
    return Error{"Hotspot file must start with '{'"};
  }
  ++pos;

  auto pairs = std::vector<std::pair<std::string, std::string>>{};
  while (true)
  {
    skipWsAndComments();
    if (pos >= text.size())
    {
      return Error{"Unexpected end of hotspot file before '}'"};
    }
    if (text[pos] == '}')
    {
      ++pos;
      break;
    }

    auto key = readQuoted();
    if (key.is_error())
    {
      return std::get<Error>(key.error());
    }
    auto value = readQuoted();
    if (value.is_error())
    {
      return std::get<Error>(value.error());
    }
    pairs.emplace_back(std::move(key.value()), std::move(value.value()));
  }

  return pairs;
}

std::string serializeIslandValue(const HotspotIsland& island)
{
  const auto tagStr = island.tag.empty() ? std::string{"-"} : island.tag;
  auto line = fmt::format(
    "{} {} {} {} {} {} {} {} {} {} {}",
    island.x,
    island.y,
    island.width,
    island.height,
    hotspotIslandKindToString(island.kind),
    formatDouble(island.worldWidth),
    formatDouble(island.worldHeight),
    island.allowTurns ? 1 : 0,
    island.allowMirror ? 1 : 0,
    formatDouble(island.weight),
    tagStr);
  if (!island.name.empty())
  {
    line += ' ';
    line += island.name;
  }
  return line;
}

std::string_view trimAscii(std::string_view sv)
{
  while (!sv.empty()
         && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r'
             || sv.front() == '\n'))
  {
    sv.remove_prefix(1);
  }
  while (!sv.empty()
         && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r'
             || sv.back() == '\n'))
  {
    sv.remove_suffix(1);
  }
  return sv;
}

std::optional<uint32_t> parseStrictUInt32(std::string_view sv, const bool trim = false)
{
  if (trim)
  {
    sv = trimAscii(sv);
  }
  if (sv.empty() || sv.front() < '0' || sv.front() > '9')
  {
    return std::nullopt;
  }
  uint32_t val = 0;
  const auto* begin = sv.data();
  const auto* end = sv.data() + sv.size();
  const auto res = std::from_chars(begin, end, val, 10);
  if (res.ec != std::errc{} || res.ptr != end)
  {
    return std::nullopt;
  }
  return val;
}

std::optional<int> parseStrictInt(std::string_view sv, const bool trim = true)
{
  if (trim)
  {
    sv = trimAscii(sv);
  }
  if (sv.empty())
  {
    return std::nullopt;
  }
  int val = 0;
  const auto* begin = sv.data();
  const auto* end = sv.data() + sv.size();
  const auto res = std::from_chars(begin, end, val, 10);
  if (res.ec != std::errc{} || res.ptr != end)
  {
    return std::nullopt;
  }
  return val;
}

std::optional<double> parseStrictFiniteDouble(std::string_view sv, const bool trim = true)
{
  if (trim)
  {
    sv = trimAscii(sv);
  }
  if (sv.empty())
  {
    return std::nullopt;
  }
  double val = 0.0;
  const auto* begin = sv.data();
  const auto* end = sv.data() + sv.size();
  const auto res = vm::from_chars(begin, end, val);
  if (res.ec != std::errc{} || res.ptr != end || !std::isfinite(val))
  {
    return std::nullopt;
  }
  return val;
}

std::string percentEncodeSnapshotField(std::string_view sv)
{
  auto out = std::string{};
  out.reserve(sv.size());
  constexpr char Hex[] = "0123456789ABCDEF";
  for (const unsigned char ch : sv)
  {
    if (
      ch == '%' || ch == ',' || ch == ';' || ch == '|' || ch == ':' || ch == '/'
      || ch == '\n' || ch == '\r' || ch < 0x20)
    {
      out.push_back('%');
      out.push_back(Hex[(ch >> 4) & 0x0Fu]);
      out.push_back(Hex[ch & 0x0Fu]);
    }
    else
    {
      out.push_back(static_cast<char>(ch));
    }
  }
  return out;
}

std::string percentDecodeSnapshotField(std::string_view sv)
{
  auto hexVal = [](const char c) -> int {
    if (c >= '0' && c <= '9')
    {
      return c - '0';
    }
    if (c >= 'A' && c <= 'F')
    {
      return 10 + (c - 'A');
    }
    if (c >= 'a' && c <= 'f')
    {
      return 10 + (c - 'a');
    }
    return -1;
  };
  auto out = std::string{};
  out.reserve(sv.size());
  for (size_t i = 0; i < sv.size(); ++i)
  {
    if (sv[i] == '%' && i + 2u < sv.size())
    {
      const int hi = hexVal(sv[i + 1u]);
      const int lo = hexVal(sv[i + 2u]);
      if (hi >= 0 && lo >= 0)
      {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2u;
        continue;
      }
    }
    out.push_back(sv[i]);
  }
  return out;
}

Result<HotspotIsland> parseIslandValue(const uint32_t id, std::string_view value)
{
  auto tokens = std::vector<std::string_view>{};
  tokens.reserve(11u);
  size_t pos = 0;
  const auto isSpace = [](const char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
  };
  while (tokens.size() < 11u)
  {
    while (pos < value.size() && isSpace(value[pos]))
    {
      ++pos;
    }
    if (pos >= value.size())
    {
      return Error{fmt::format("Malformed island_{} entry", id)};
    }
    const size_t start = pos;
    while (pos < value.size() && !isSpace(value[pos]))
    {
      ++pos;
    }
    tokens.push_back(value.substr(start, pos - start));
  }

  const auto x = parseStrictInt(tokens[0], false);
  const auto y = parseStrictInt(tokens[1], false);
  const auto w = parseStrictInt(tokens[2], false);
  const auto h = parseStrictInt(tokens[3], false);
  const auto parsedKind = parseHotspotIslandKind(tokens[4]);
  const auto worldW = parseStrictFiniteDouble(tokens[5], false);
  const auto worldH = parseStrictFiniteDouble(tokens[6], false);
  const auto turnsInt = parseStrictInt(tokens[7], false);
  const auto mirrorInt = parseStrictInt(tokens[8], false);
  const auto weight = parseStrictFiniteDouble(tokens[9], false);
  const auto tagStr = tokens[10];

  if (
    !x || !y || !w || !h || !worldW || !worldH || !turnsInt || !mirrorInt || !weight
    || *worldW < 0.0 || *worldH < 0.0 || *weight < 0.0)
  {
    return Error{fmt::format("Malformed island_{} entry", id)};
  }
  if (!parsedKind)
  {
    return Error{fmt::format("Unknown island kind '{}' in island_{}", tokens[4], id)};
  }

  auto island = HotspotIsland{};
  island.id = id;
  island.x = *x;
  island.y = *y;
  island.width = *w;
  island.height = *h;
  island.kind = *parsedKind;
  island.worldWidth = *worldW;
  island.worldHeight = *worldH;
  island.allowTurns = *turnsInt != 0;
  island.allowMirror = *mirrorInt != 0;
  island.weight = *weight;
  island.tag = (tagStr == "-") ? std::string{} : std::string{tagStr};
  island.name = std::string{trimAscii(value.substr(pos))};
  return island;
}

std::string serializePolygonVertices(
  const std::vector<vm::vec2i>& verts, const char pairSep, const char vertSep)
{
  auto out = std::string{};
  for (size_t i = 0; i < verts.size(); ++i)
  {
    if (i > 0)
    {
      out.push_back(vertSep);
    }
    out += fmt::format("{}{}{}", verts[i].x(), pairSep, verts[i].y());
  }
  return out;
}

std::vector<vm::vec2i> parsePolygonVertices(
  std::string_view value, std::string_view pairSep, std::string_view vertSep)
{
  auto verts = std::vector<vm::vec2i>{};
  for (const auto& token : kdl::str_split(value, vertSep))
  {
    const auto trimmed = trimAscii(token);
    if (trimmed.empty())
    {
      continue;
    }
    const auto coords = kdl::str_split(trimmed, pairSep);
    if (coords.size() != 2u)
    {
      return {};
    }
    const auto x = parseStrictInt(coords[0]);
    const auto y = parseStrictInt(coords[1]);
    if (!x || !y)
    {
      return {};
    }
    verts.emplace_back(*x, *y);
  }
  return verts;
}

std::string serializeSnapshotValue(const HotspotLayoutSnapshot& snap)
{
  const auto savedField =
    snap.saved.empty() ? std::string{"-"} : percentEncodeSnapshotField(snap.saved);
  auto out = std::string{};
  if (snap.looseMode.has_value() && snap.density.has_value())
  {
    out = fmt::format(
      "{}|{}|{}|{}|{}|{}",
      savedField,
      snap.imageWidth,
      snap.imageHeight,
      snap.inset,
      *snap.looseMode ? 1 : 0,
      formatDouble(*snap.density));
  }
  else if (snap.looseMode.has_value())
  {
    out = fmt::format(
      "{}|{}|{}|{}|{}",
      savedField,
      snap.imageWidth,
      snap.imageHeight,
      snap.inset,
      *snap.looseMode ? 1 : 0);
  }
  else if (snap.density.has_value())
  {
    out = fmt::format(
      "{}|{}|{}|{}|-|{}",
      savedField,
      snap.imageWidth,
      snap.imageHeight,
      snap.inset,
      formatDouble(*snap.density));
  }
  else
  {
    out = fmt::format(
      "{}|{}|{}|{}",
      savedField,
      snap.imageWidth,
      snap.imageHeight,
      snap.inset);
  }
  for (const auto& island : snap.islands)
  {
    const auto polyField =
      island.isPolygon() ? serializePolygonVertices(island.vertices, ':', '/')
                         : std::string{"-"};
    const auto sourceMatField =
      island.sourceMaterial.empty()
        ? std::string{"-"}
        : percentEncodeSnapshotField(island.sourceMaterial);
    out += fmt::format(
      ";{},{},{},{},{},{},{},{},{},{}",
      island.id,
      island.x,
      island.y,
      island.width,
      island.height,
      hotspotIslandKindToString(island.kind),
      polyField,
      formatDouble(island.worldWidth),
      formatDouble(island.worldHeight),
      sourceMatField);
  }
  return out;
}

std::optional<HotspotLayoutSnapshot> parseSnapshotValue(std::string_view value)
{
  const auto semiPos = value.find(';');
  const auto header = semiPos == std::string_view::npos ? value : value.substr(0, semiPos);
  const auto headerParts = kdl::str_split(header, "|");
  if (headerParts.size() < 4u)
  {
    return std::nullopt;
  }

  auto snap = HotspotLayoutSnapshot{};
  snap.saved =
    (headerParts[0] == "-") ? std::string{} : percentDecodeSnapshotField(headerParts[0]);
  const auto imgW = parseStrictInt(headerParts[1]);
  const auto imgH = parseStrictInt(headerParts[2]);
  const auto ins = parseStrictInt(headerParts[3]);
  if (!imgW || !imgH || !ins || *imgW <= 0 || *imgH <= 0 || *ins < 0)
  {
    return std::nullopt;
  }
  snap.imageWidth = *imgW;
  snap.imageHeight = *imgH;
  snap.inset = *ins;
  if (headerParts.size() >= 5u && headerParts[4] != "-")
  {
    if (const auto lm = parseStrictInt(headerParts[4]))
    {
      snap.looseMode = (*lm != 0);
    }
  }
  if (headerParts.size() >= 6u && headerParts[5] != "-")
  {
    if (const auto dens = parseStrictFiniteDouble(headerParts[5]); dens && *dens > 0.0)
    {
      snap.density = *dens;
    }
  }

  if (semiPos != std::string_view::npos)
  {
    const auto rest = value.substr(semiPos + 1);
    for (const auto& entry : kdl::str_split(rest, ";"))
    {
      const auto fields = kdl::str_split(entry, ",");
      if (fields.size() < 6u)
      {
        continue;
      }
      const auto id = parseStrictUInt32(fields[0], true);
      const auto x = parseStrictInt(fields[1]);
      const auto y = parseStrictInt(fields[2]);
      const auto w = parseStrictInt(fields[3]);
      const auto h = parseStrictInt(fields[4]);
      if (!id || !x || !y || !w || !h)
      {
        continue;
      }
      auto island = HotspotIsland{};
      island.id = *id;
      island.x = *x;
      island.y = *y;
      island.width = *w;
      island.height = *h;
      if (const auto k = parseHotspotIslandKind(fields[5]))
      {
        island.kind = *k;
      }
      if (fields.size() >= 7u && !fields[6].empty() && fields[6] != "-")
      {
        auto verts = canonicalizeHotspotPolygon(parsePolygonVertices(fields[6], ":", "/"));
        if (verts.size() >= 3u)
        {
          island.vertices = std::move(verts);
          island.syncBoundsFromVertices();
        }
      }
      if (fields.size() >= 10u)
      {
        if (const auto ww = parseStrictFiniteDouble(fields[7]); ww && *ww >= 0.0)
        {
          island.worldWidth = *ww;
        }
        if (const auto wh = parseStrictFiniteDouble(fields[8]); wh && *wh >= 0.0)
        {
          island.worldHeight = *wh;
        }
        if (fields[9] != "-")
        {
          island.sourceMaterial = percentDecodeSnapshotField(fields[9]);
        }
      }
      snap.islands.push_back(std::move(island));
    }
  }
  return snap;
}

int64_t cross2i(const vm::vec2i& a, const vm::vec2i& b, const vm::vec2i& c)
{
  const int64_t abx = static_cast<int64_t>(b.x()) - a.x();
  const int64_t aby = static_cast<int64_t>(b.y()) - a.y();
  const int64_t acx = static_cast<int64_t>(c.x()) - a.x();
  const int64_t acy = static_cast<int64_t>(c.y()) - a.y();
  return abx * acy - aby * acx;
}

bool pointOnSegmenti(const vm::vec2i& p, const vm::vec2i& a, const vm::vec2i& b)
{
  if (cross2i(a, b, p) != 0)
  {
    return false;
  }
  return p.x() >= std::min(a.x(), b.x()) && p.x() <= std::max(a.x(), b.x())
         && p.y() >= std::min(a.y(), b.y()) && p.y() <= std::max(a.y(), b.y());
}

bool segmentsTouchOrIntersecti(
  const vm::vec2i& a, const vm::vec2i& b, const vm::vec2i& c, const vm::vec2i& d)
{
  const int64_t o1 = cross2i(a, b, c);
  const int64_t o2 = cross2i(a, b, d);
  const int64_t o3 = cross2i(c, d, a);
  const int64_t o4 = cross2i(c, d, b);

  if (((o1 > 0 && o2 < 0) || (o1 < 0 && o2 > 0))
      && ((o3 > 0 && o4 < 0) || (o3 < 0 && o4 > 0)))
  {
    return true;
  }
  if (o1 == 0 && pointOnSegmenti(c, a, b))
  {
    return true;
  }
  if (o2 == 0 && pointOnSegmenti(d, a, b))
  {
    return true;
  }
  if (o3 == 0 && pointOnSegmenti(a, c, d))
  {
    return true;
  }
  if (o4 == 0 && pointOnSegmenti(b, c, d))
  {
    return true;
  }
  return false;
}

bool segmentsProperlyCrossi(
  const vm::vec2i& a, const vm::vec2i& b, const vm::vec2i& c, const vm::vec2i& d)
{
  const int64_t o1 = cross2i(a, b, c);
  const int64_t o2 = cross2i(a, b, d);
  const int64_t o3 = cross2i(c, d, a);
  const int64_t o4 = cross2i(c, d, b);
  return ((o1 > 0 && o2 < 0) || (o1 < 0 && o2 > 0))
         && ((o3 > 0 && o4 < 0) || (o3 < 0 && o4 > 0));
}

double pointToSegmentDistSq(
  const vm::vec2d& p, const vm::vec2d& a, const vm::vec2d& b)
{
  const double abx = b.x() - a.x();
  const double aby = b.y() - a.y();
  const double lenSq = abx * abx + aby * aby;
  if (lenSq <= 1e-18)
  {
    const double dx = p.x() - a.x();
    const double dy = p.y() - a.y();
    return dx * dx + dy * dy;
  }
  const double t = std::clamp(((p.x() - a.x()) * abx + (p.y() - a.y()) * aby) / lenSq, 0.0, 1.0);
  const double px = a.x() + t * abx;
  const double py = a.y() + t * aby;
  const double dx = p.x() - px;
  const double dy = p.y() - py;
  return dx * dx + dy * dy;
}

bool pointOnPolygonBoundary(const vm::vec2d& pt, const std::vector<vm::vec2i>& verts)
{
  const size_t n = verts.size();
  for (size_t i = 0; i < n; ++i)
  {
    const auto a = vm::vec2d{static_cast<double>(verts[i].x()), static_cast<double>(verts[i].y())};
    const auto b = vm::vec2d{
      static_cast<double>(verts[(i + 1) % n].x()),
      static_cast<double>(verts[(i + 1) % n].y())};
    if (pointToSegmentDistSq(pt, a, b) <= 1e-12)
    {
      return true;
    }
  }
  return false;
}

bool pointStrictlyInPolygon(const vm::vec2d& pt, const std::vector<vm::vec2i>& verts)
{
  return !pointOnPolygonBoundary(pt, verts) && pointInHotspotPolygon(pt, verts);
}

bool anyEdgeSubMidpointInside(
  const std::vector<vm::vec2i>& polyA, const std::vector<vm::vec2i>& polyB)
{
  const size_t na = polyA.size();
  const size_t nb = polyB.size();
  auto ts = std::vector<double>{};
  for (size_t i = 0; i < na; ++i)
  {
    const auto a0 = vm::vec2d{
      static_cast<double>(polyA[i].x()), static_cast<double>(polyA[i].y())};
    const auto a1 = vm::vec2d{
      static_cast<double>(polyA[(i + 1) % na].x()),
      static_cast<double>(polyA[(i + 1) % na].y())};
    const double dx = a1.x() - a0.x();
    const double dy = a1.y() - a0.y();
    const double lenSq = dx * dx + dy * dy;
    if (lenSq <= 1e-18)
    {
      continue;
    }

    ts.clear();
    ts.push_back(0.0);
    ts.push_back(1.0);
    for (size_t j = 0; j < nb; ++j)
    {
      const auto b0 = vm::vec2d{
        static_cast<double>(polyB[j].x()), static_cast<double>(polyB[j].y())};
      const auto b1 = vm::vec2d{
        static_cast<double>(polyB[(j + 1) % nb].x()),
        static_cast<double>(polyB[(j + 1) % nb].y())};
      const double ex = b1.x() - b0.x();
      const double ey = b1.y() - b0.y();
      const double denom = dx * ey - dy * ex;
      if (std::abs(denom) > 1e-12)
      {
        const double qpx = b0.x() - a0.x();
        const double qpy = b0.y() - a0.y();
        const double t = (qpx * ey - qpy * ex) / denom;
        const double u = (qpx * dy - qpy * dx) / denom;
        if (t > 1e-9 && t < 1.0 - 1e-9 && u >= -1e-9 && u <= 1.0 + 1e-9)
        {
          ts.push_back(t);
        }
      }
      else
      {
        // Collinear/parallel: project endpoints of b onto segment a
        for (const auto& bp : {b0, b1})
        {
          const double t = ((bp.x() - a0.x()) * dx + (bp.y() - a0.y()) * dy) / lenSq;
          if (t > 1e-9 && t < 1.0 - 1e-9)
          {
            ts.push_back(t);
          }
        }
      }
    }
    std::ranges::sort(ts);
    for (size_t k = 0; k + 1 < ts.size(); ++k)
    {
      if (ts[k + 1] - ts[k] <= 1e-9)
      {
        continue;
      }
      const double midT = 0.5 * (ts[k] + ts[k + 1]);
      const auto midPt = vm::vec2d{a0.x() + midT * dx, a0.y() + midT * dy};
      if (pointStrictlyInPolygon(midPt, polyB))
      {
        return true;
      }
    }
  }
  return false;
}

} // namespace

vm::vec2i hotspotLayoutDimensions(const HotspotLayoutPreset preset)
{
  switch (preset)
  {
  case HotspotLayoutPreset::L2048x2048:
    return {2048, 2048};
  case HotspotLayoutPreset::L2048x1024:
    return {2048, 1024};
  case HotspotLayoutPreset::L1024x2048:
    return {1024, 2048};
  case HotspotLayoutPreset::L4096x4096:
    return {4096, 4096};
  case HotspotLayoutPreset::L4096x2048:
    return {4096, 2048};
  case HotspotLayoutPreset::L2048x4096:
    return {2048, 4096};
  }
  return {2048, 2048};
}

std::string hotspotLayoutLabel(const HotspotLayoutPreset preset)
{
  switch (preset)
  {
  case HotspotLayoutPreset::L2048x2048:
    return "2048 x 2048";
  case HotspotLayoutPreset::L2048x1024:
    return "2048 x 1024";
  case HotspotLayoutPreset::L1024x2048:
    return "1024 x 2048";
  case HotspotLayoutPreset::L4096x4096:
    return "4096 x 4096";
  case HotspotLayoutPreset::L4096x2048:
    return "4096 x 2048";
  case HotspotLayoutPreset::L2048x4096:
    return "2048 x 4096";
  }
  return "2048 x 2048";
}

bool is4096FamilyLayout(const int width, const int height)
{
  return width > 2048 || height > 2048;
}

std::optional<HotspotLayoutPreset> hotspotLayoutPresetForSize(
  const int width, const int height)
{
  if (width == 2048 && height == 2048)
  {
    return HotspotLayoutPreset::L2048x2048;
  }
  if (width == 2048 && height == 1024)
  {
    return HotspotLayoutPreset::L2048x1024;
  }
  if (width == 1024 && height == 2048)
  {
    return HotspotLayoutPreset::L1024x2048;
  }
  if (width == 4096 && height == 4096)
  {
    return HotspotLayoutPreset::L4096x4096;
  }
  if (width == 4096 && height == 2048)
  {
    return HotspotLayoutPreset::L4096x2048;
  }
  if (width == 2048 && height == 4096)
  {
    return HotspotLayoutPreset::L2048x4096;
  }
  return std::nullopt;
}

std::string hotspotIslandKindToString(const HotspotIslandKind kind)
{
  switch (kind)
  {
  case HotspotIslandKind::Island:
    return "island";
  case HotspotIslandKind::TrimU:
    return "trim_u";
  case HotspotIslandKind::TrimV:
    return "trim_v";
  }
  return "island";
}

std::optional<HotspotIslandKind> parseHotspotIslandKind(std::string_view token)
{
  if (kdl::ci::str_is_equal(token, "island"))
  {
    return HotspotIslandKind::Island;
  }
  if (kdl::ci::str_is_equal(token, "trim_u") || kdl::ci::str_is_equal(token, "trimu"))
  {
    return HotspotIslandKind::TrimU;
  }
  if (kdl::ci::str_is_equal(token, "trim_v") || kdl::ci::str_is_equal(token, "trimv"))
  {
    return HotspotIslandKind::TrimV;
  }
  return std::nullopt;
}

int snapTexelCoord(const int value, const int snap)
{
  if (snap <= 1)
  {
    return value;
  }
  return static_cast<int>(std::llround(static_cast<double>(value) / snap)) * snap;
}

std::string foldHotspotDescription(std::string_view description)
{
  auto folded = std::string{};
  folded.reserve(description.size());
  bool prevSpace = false;
  for (const char ch : description)
  {
    if (ch == '\r' || ch == '\n' || ch == '\t' || ch == ' ')
    {
      if (!prevSpace && !folded.empty())
      {
        folded.push_back(' ');
        prevSpace = true;
      }
    }
    else
    {
      folded.push_back(ch);
      prevSpace = false;
    }
  }
  while (!folded.empty() && folded.back() == ' ')
  {
    folded.pop_back();
  }

  // Limit to HotspotDescriptionMaxLength UTF-8 code points
  size_t codePoints = 0;
  size_t bytePos = 0;
  while (bytePos < folded.size() && codePoints < HotspotDescriptionMaxLength)
  {
    const auto c = static_cast<unsigned char>(folded[bytePos]);
    size_t step = 1;
    if ((c & 0xE0u) == 0xC0u)
    {
      step = 2;
    }
    else if ((c & 0xF0u) == 0xE0u)
    {
      step = 3;
    }
    else if ((c & 0xF8u) == 0xF0u)
    {
      step = 4;
    }
    bytePos = std::min(bytePos + step, folded.size());
    ++codePoints;
  }
  folded.resize(bytePos);
  return folded;
}

std::vector<std::string> allSheetMaterials(const HotspotSheet& sheet)
{
  auto result = std::vector<std::string>{};
  auto seen = std::unordered_set<std::string>{};
  const auto addUnique = [&](const std::string& mat) {
    if (mat.empty())
    {
      return;
    }
    const auto key = kdl::str_to_lower(mat);
    if (seen.insert(key).second)
    {
      result.push_back(mat);
    }
  };

  for (const auto& mat : sheet.materials)
  {
    addUnique(mat);
  }
  for (const auto& island : sheet.islands)
  {
    addUnique(island.sourceMaterial);
  }
  return result;
}

uint32_t generateRandomHotspotSeed()
{
  thread_local std::mt19937 rng{[]() {
    std::random_device rd;
    std::seed_seq seq{rd(), rd(), rd(), rd()};
    return std::mt19937{seq};
  }()};
  uint32_t s = rng() & 0x7FFFFFFFu;
  if (s == 0u)
  {
    s = 1u;
  }
  return s;
}

uint64_t effectiveHotspotIslandSeed(const HotspotIsland& island)
{
  if (island.seed != 0u)
  {
    return static_cast<uint64_t>(island.seed);
  }
  auto mix64 = [](uint64_t h, const uint64_t v) {
    constexpr uint64_t Prime = 1099511628211ull;
    for (int i = 0; i < 8; ++i)
    {
      h ^= static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
      h *= Prime;
    }
    return h;
  };
  uint64_t h = 0x524547494F4E5344ull;
  h = mix64(h, static_cast<uint64_t>(island.id));
  h = mix64(
    h,
    (static_cast<uint64_t>(static_cast<uint32_t>(island.x)) << 32)
      | static_cast<uint64_t>(static_cast<uint32_t>(island.y)));
  h = mix64(
    h,
    (static_cast<uint64_t>(static_cast<uint32_t>(island.width)) << 32)
      | static_cast<uint64_t>(static_cast<uint32_t>(island.height)));
  return h == 0ull ? 1ull : h;
}

vm::vec2d islandWorldSize(const HotspotIsland& island, const double sheetDensity)
{
  const double d = sheetDensity > 1e-6 ? sheetDensity : HotspotDefaultDensity;
  const double w = island.worldWidth > 1e-6 ? island.worldWidth : (island.width / d);
  const double h = island.worldHeight > 1e-6 ? island.worldHeight : (island.height / d);
  return {w, h};
}

std::vector<vm::vec2i> HotspotIsland::effectivePolygon() const
{
  if (isPolygon())
  {
    return vertices;
  }
  return {
    {x, y},
    {x + width, y},
    {x + width, y + height},
    {x, y + height},
  };
}

void HotspotIsland::syncBoundsFromVertices()
{
  if (vertices.size() < 3u)
  {
    return;
  }
  int minX = vertices.front().x();
  int maxX = vertices.front().x();
  int minY = vertices.front().y();
  int maxY = vertices.front().y();
  for (const auto& v : vertices)
  {
    minX = std::min(minX, v.x());
    maxX = std::max(maxX, v.x());
    minY = std::min(minY, v.y());
    maxY = std::max(maxY, v.y());
  }
  x = minX;
  y = minY;
  width = std::max(1, maxX - minX);
  height = std::max(1, maxY - minY);
}

int64_t hotspotPolygonSignedArea2(const std::vector<vm::vec2i>& verts)
{
  if (verts.size() < 3u)
  {
    return 0;
  }
  int64_t area2 = 0;
  const size_t n = verts.size();
  for (size_t i = 0; i < n; ++i)
  {
    const auto& a = verts[i];
    const auto& b = verts[(i + 1) % n];
    area2 += static_cast<int64_t>(a.x()) * b.y() - static_cast<int64_t>(b.x()) * a.y();
  }
  return area2;
}

std::vector<vm::vec2i> canonicalizeHotspotPolygon(std::vector<vm::vec2i> verts)
{
  bool changed = true;
  while (changed && verts.size() >= 3u)
  {
    changed = false;
    // Strip consecutive duplicates (including wrap-around)
    auto dedup = std::vector<vm::vec2i>{};
    dedup.reserve(verts.size());
    for (const auto& v : verts)
    {
      if (dedup.empty() || dedup.back() != v)
      {
        dedup.push_back(v);
      }
      else
      {
        changed = true;
      }
    }
    while (dedup.size() > 1u && dedup.front() == dedup.back())
    {
      dedup.pop_back();
      changed = true;
    }
    verts = std::move(dedup);
    if (verts.size() < 3u)
    {
      break;
    }

    // Strip strictly collinear redundant vertices along edges
    auto cleaned = std::vector<vm::vec2i>{};
    cleaned.reserve(verts.size());
    const size_t n = verts.size();
    for (size_t i = 0; i < n; ++i)
    {
      const auto& prev = verts[(i + n - 1) % n];
      const auto& curr = verts[i];
      const auto& next = verts[(i + 1) % n];
      const int64_t c = cross2i(prev, curr, next);
      const int64_t d1x = static_cast<int64_t>(curr.x()) - prev.x();
      const int64_t d1y = static_cast<int64_t>(curr.y()) - prev.y();
      const int64_t d2x = static_cast<int64_t>(next.x()) - curr.x();
      const int64_t d2y = static_cast<int64_t>(next.y()) - curr.y();
      if (c == 0 && (d1x * d2x + d1y * d2y) >= 0)
      {
        changed = true;
        continue;
      }
      cleaned.push_back(curr);
    }
    verts = std::move(cleaned);
  }

  if (verts.size() >= 3u && hotspotPolygonSignedArea2(verts) < 0)
  {
    std::ranges::reverse(verts);
  }
  return verts;
}

bool isSimpleHotspotPolygon(const std::vector<vm::vec2i>& verts)
{
  const size_t n = verts.size();
  if (n < 3u || hotspotPolygonSignedArea2(verts) == 0)
  {
    return false;
  }
  for (size_t i = 0; i < n; ++i)
  {
    for (size_t j = i + 1; j < n; ++j)
    {
      if (verts[i] == verts[j])
      {
        return false;
      }
    }
  }
  for (size_t i = 0; i < n; ++i)
  {
    const auto& a = verts[i];
    const auto& b = verts[(i + 1) % n];
    if (a == b)
    {
      return false;
    }
    for (size_t j = i + 1; j < n; ++j)
    {
      const bool adjacent = (j == (i + 1) % n) || (i == (j + 1) % n);
      if (adjacent)
      {
        // Reject 180-degree folded backtracking edge
        const auto& c = verts[(j + 1) % n];
        if (j == (i + 1) % n && cross2i(a, b, c) == 0)
        {
          const int64_t d1x = static_cast<int64_t>(b.x()) - a.x();
          const int64_t d1y = static_cast<int64_t>(b.y()) - a.y();
          const int64_t d2x = static_cast<int64_t>(c.x()) - b.x();
          const int64_t d2y = static_cast<int64_t>(c.y()) - b.y();
          if (d1x * d2x + d1y * d2y < 0)
          {
            return false;
          }
        }
        continue;
      }
      const auto& c = verts[j];
      const auto& d = verts[(j + 1) % n];
      if (segmentsTouchOrIntersecti(a, b, c, d))
      {
        return false;
      }
    }
  }
  return true;
}

bool isConvexHotspotPolygon(const std::vector<vm::vec2i>& verts)
{
  if (!isSimpleHotspotPolygon(verts))
  {
    return false;
  }
  const size_t n = verts.size();
  int sign = 0;
  for (size_t i = 0; i < n; ++i)
  {
    const int64_t c = cross2i(verts[i], verts[(i + 1) % n], verts[(i + 2) % n]);
    if (c == 0)
    {
      continue;
    }
    const int s = c > 0 ? 1 : -1;
    if (sign == 0)
    {
      sign = s;
    }
    else if (sign != s)
    {
      return false;
    }
  }
  return sign != 0;
}

bool pointInHotspotPolygon(const vm::vec2d& pt, const std::vector<vm::vec2i>& verts)
{
  const size_t n = verts.size();
  if (n < 3u)
  {
    return false;
  }
  bool inside = false;
  for (size_t i = 0, j = n - 1; i < n; j = i++)
  {
    const double xi = static_cast<double>(verts[i].x());
    const double yi = static_cast<double>(verts[i].y());
    const double xj = static_cast<double>(verts[j].x());
    const double yj = static_cast<double>(verts[j].y());
    const bool intersect =
      ((yi > pt.y()) != (yj > pt.y()))
      && (pt.x() < (xj - xi) * (pt.y() - yi) / (yj - yi) + xi);
    if (intersect)
    {
      inside = !inside;
    }
  }
  return inside;
}

vm::vec2d hotspotPolygonVisualCenter(const std::vector<vm::vec2i>& verts)
{
  const size_t n = verts.size();
  if (n == 0u)
  {
    return {0.0, 0.0};
  }
  if (n < 3u)
  {
    double sx = 0.0;
    double sy = 0.0;
    for (const auto& v : verts)
    {
      sx += v.x();
      sy += v.y();
    }
    return {sx / static_cast<double>(n), sy / static_cast<double>(n)};
  }

  // Exact polygon area centroid
  double signedArea2 = 0.0;
  double cx = 0.0;
  double cy = 0.0;
  double minX = verts[0].x();
  double maxX = verts[0].x();
  double minY = verts[0].y();
  double maxY = verts[0].y();
  for (size_t i = 0; i < n; ++i)
  {
    const double x0 = static_cast<double>(verts[i].x());
    const double y0 = static_cast<double>(verts[i].y());
    const double x1 = static_cast<double>(verts[(i + 1) % n].x());
    const double y1 = static_cast<double>(verts[(i + 1) % n].y());
    const double cr = x0 * y1 - x1 * y0;
    signedArea2 += cr;
    cx += (x0 + x1) * cr;
    cy += (y0 + y1) * cr;
    minX = std::min(minX, x0);
    maxX = std::max(maxX, x0);
    minY = std::min(minY, y0);
    maxY = std::max(maxY, y0);
  }
  if (std::abs(signedArea2) > 1e-6)
  {
    const auto centroid = vm::vec2d{cx / (3.0 * signedArea2), cy / (3.0 * signedArea2)};
    if (pointStrictlyInPolygon(centroid, verts))
    {
      return centroid;
    }
  }

  // Concave fallback: sample horizontal scanlines at vertex-midpoint Y levels and pick
  // the interior chord midpoint with largest clearance to the polygon boundary.
  auto ys = std::vector<double>{};
  ys.reserve(n + 2u);
  for (const auto& v : verts)
  {
    ys.push_back(static_cast<double>(v.y()));
  }
  std::ranges::sort(ys);
  auto probeYs = std::vector<double>{0.5 * (minY + maxY)};
  for (size_t i = 0; i + 1 < ys.size(); ++i)
  {
    if (ys[i + 1] - ys[i] > 1e-6)
    {
      probeYs.push_back(0.5 * (ys[i] + ys[i + 1]));
    }
  }

  auto bestPt = vm::vec2d{0.5 * (minX + maxX), 0.5 * (minY + maxY)};
  double bestClearanceSq = -1.0;
  auto xs = std::vector<double>{};
  for (const double py : probeYs)
  {
    xs.clear();
    for (size_t i = 0; i < n; ++i)
    {
      const double x0 = static_cast<double>(verts[i].x());
      const double y0 = static_cast<double>(verts[i].y());
      const double x1 = static_cast<double>(verts[(i + 1) % n].x());
      const double y1 = static_cast<double>(verts[(i + 1) % n].y());
      if ((y0 > py) != (y1 > py))
      {
        xs.push_back(x0 + (py - y0) * (x1 - x0) / (y1 - y0));
      }
    }
    std::ranges::sort(xs);
    for (size_t k = 0; k + 1 < xs.size(); k += 2)
    {
      const auto cand = vm::vec2d{0.5 * (xs[k] + xs[k + 1]), py};
      if (!pointInHotspotPolygon(cand, verts))
      {
        continue;
      }
      double minDistSq = std::numeric_limits<double>::max();
      for (size_t i = 0; i < n; ++i)
      {
        const auto a = vm::vec2d{
          static_cast<double>(verts[i].x()), static_cast<double>(verts[i].y())};
        const auto b = vm::vec2d{
          static_cast<double>(verts[(i + 1) % n].x()),
          static_cast<double>(verts[(i + 1) % n].y())};
        minDistSq = std::min(minDistSq, pointToSegmentDistSq(cand, a, b));
      }
      if (minDistSq > bestClearanceSq)
      {
        bestClearanceSq = minDistSq;
        bestPt = cand;
      }
    }
  }
  return bestPt;
}

bool hotspotIslandsOverlap(const HotspotIsland& a, const HotspotIsland& b)
{
  const int64_t ax1 = static_cast<int64_t>(a.x);
  const int64_t ay1 = static_cast<int64_t>(a.y);
  const int64_t ax2 = ax1 + static_cast<int64_t>(a.width);
  const int64_t ay2 = ay1 + static_cast<int64_t>(a.height);
  const int64_t bx1 = static_cast<int64_t>(b.x);
  const int64_t by1 = static_cast<int64_t>(b.y);
  const int64_t bx2 = bx1 + static_cast<int64_t>(b.width);
  const int64_t by2 = by1 + static_cast<int64_t>(b.height);
  if (!(ax1 < bx2 && ax2 > bx1 && ay1 < by2 && ay2 > by1))
  {
    return false;
  }
  if (!a.isPolygon() && !b.isPolygon())
  {
    return true;
  }

  const auto pa = a.effectivePolygon();
  const auto pb = b.effectivePolygon();
  if (pa.size() < 3u || pb.size() < 3u)
  {
    return false;
  }

  // 1. Any pair of edges strictly crossing implies interior overlap.
  for (size_t i = 0; i < pa.size(); ++i)
  {
    const auto& a0 = pa[i];
    const auto& a1 = pa[(i + 1) % pa.size()];
    for (size_t j = 0; j < pb.size(); ++j)
    {
      const auto& b0 = pb[j];
      const auto& b1 = pb[(j + 1) % pb.size()];
      if (segmentsProperlyCrossi(a0, a1, b0, b1))
      {
        return true;
      }
    }
  }

  // 2. Any vertex strictly inside the other polygon.
  for (const auto& v : pa)
  {
    if (pointStrictlyInPolygon({static_cast<double>(v.x()), static_cast<double>(v.y())}, pb))
    {
      return true;
    }
  }
  for (const auto& v : pb)
  {
    if (pointStrictlyInPolygon({static_cast<double>(v.x()), static_cast<double>(v.y())}, pa))
    {
      return true;
    }
  }

  // 3. Any sub-segment midpoint of an edge strictly inside the other polygon.
  if (anyEdgeSubMidpointInside(pa, pb) || anyEdgeSubMidpointInside(pb, pa))
  {
    return true;
  }

  // 4. Visual centers (catches coincident/identical polygons whose boundaries match).
  if (
    pointStrictlyInPolygon(hotspotPolygonVisualCenter(pa), pb)
    || pointStrictlyInPolygon(hotspotPolygonVisualCenter(pb), pa))
  {
    return true;
  }

  return false;
}

Result<HotspotSheet> parseHotspotSheet(std::string_view text)
{
  auto pairsResult = parseEntityBlock(text);
  if (pairsResult.is_error())
  {
    return std::get<Error>(pairsResult.error());
  }

  auto sheet = HotspotSheet{};
  bool hasVersion = false;
  auto islandMats = std::unordered_map<uint32_t, std::string>{};
  auto islandPolys = std::unordered_map<uint32_t, std::vector<vm::vec2i>>{};
  auto islandSeeds = std::unordered_map<uint32_t, uint32_t>{};
  auto seenIslandIds = std::unordered_set<uint32_t>{};
  auto previousMap = std::vector<std::pair<uint32_t, HotspotLayoutSnapshot>>{};
  uint32_t maxId = 0;

  for (const auto& [key, val] : pairsResult.value())
  {
    if (key == "_tb_hotspot_version")
    {
      const auto ver = parseStrictInt(val);
      if (!ver)
      {
        return Error{fmt::format("Invalid _tb_hotspot_version '{}'", val)};
      }
      sheet.version = *ver;
      hasVersion = true;
      if (sheet.version > HotspotFormatVersion)
      {
        return Error{fmt::format(
          "Unsupported hotspot sheet version {} (this editor supports version {})",
          sheet.version,
          HotspotFormatVersion)};
      }
      if (sheet.version < 1)
      {
        return Error{fmt::format("Invalid hotspot sheet version {}", sheet.version)};
      }
    }
    else if (key == "_name")
    {
      sheet.name = val;
    }
    else if (key == "_tags")
    {
      sheet.tags = splitSemicolonList(val);
    }
    else if (key == "_description")
    {
      sheet.description = foldHotspotDescription(val);
    }
    else if (key == "_saved")
    {
      sheet.saved = val;
    }
    else if (key == "_materials")
    {
      sheet.materials = splitSemicolonList(val);
    }
    else if (key == "_mode")
    {
      sheet.looseMode = !kdl::ci::str_is_equal(val, "atlas");
    }
    else if (key == "_image")
    {
      const auto parts = kdl::str_split(val, " \t\r\n");
      if (parts.size() != 2u)
      {
        return Error{fmt::format("Invalid _image dimensions '{}'", val)};
      }
      const auto w = parseStrictInt(parts[0], false);
      const auto h = parseStrictInt(parts[1], false);
      if (!w || !h || *w <= 0 || *h <= 0)
      {
        return Error{fmt::format("Invalid _image dimensions '{}'", val)};
      }
      sheet.imageWidth = *w;
      sheet.imageHeight = *h;
    }
    else if (key == "_density")
    {
      const auto dens = parseStrictFiniteDouble(val);
      if (!dens || *dens <= 0.0)
      {
        return Error{fmt::format("Invalid _density '{}'", val)};
      }
      sheet.density = *dens;
    }
    else if (key == "_tolerance")
    {
      const auto tol = parseStrictFiniteDouble(val);
      if (!tol || *tol <= 0.0)
      {
        return Error{fmt::format("Invalid _tolerance '{}'", val)};
      }
      sheet.tolerance = *tol;
    }
    else if (key == "_snap")
    {
      const auto snap = parseStrictInt(val);
      if (!snap)
      {
        return Error{fmt::format("Invalid _snap '{}'", val)};
      }
      sheet.snap = std::max(1, *snap);
    }
    else if (key == "_inset")
    {
      const auto ins = parseStrictInt(val);
      if (!ins)
      {
        return Error{fmt::format("Invalid _inset '{}'", val)};
      }
      sheet.inset = std::max(0, *ins);
    }
    else if (key == "_next_island_id")
    {
      const auto nextId = parseStrictUInt32(val, true);
      if (!nextId)
      {
        return Error{fmt::format("Invalid _next_island_id '{}'", val)};
      }
      sheet.nextIslandId = *nextId;
    }
    else if (key.starts_with("island_mat_"))
    {
      if (const auto id = parseStrictUInt32(std::string_view{key}.substr(11), false))
      {
        islandMats[*id] = val;
      }
      else
      {
        sheet.unknownKeys.emplace_back(key, val);
      }
    }
    else if (key.starts_with("island_poly_"))
    {
      if (const auto id = parseStrictUInt32(std::string_view{key}.substr(12), false))
      {
        auto verts = canonicalizeHotspotPolygon(parsePolygonVertices(val, ",", " "));
        if (verts.size() >= 3u)
        {
          islandPolys[*id] = std::move(verts);
        }
        else
        {
          return Error{fmt::format("Malformed island_poly_{} entry", *id)};
        }
      }
      else
      {
        sheet.unknownKeys.emplace_back(key, val);
      }
    }
    else if (key.starts_with("island_seed_"))
    {
      const auto id = parseStrictUInt32(std::string_view{key}.substr(12), false);
      const auto seed = parseStrictUInt32(val, true);
      if (id && seed)
      {
        islandSeeds[*id] = *seed;
      }
      else if (id)
      {
        return Error{fmt::format("Invalid island_seed_{} '{}'", *id, val)};
      }
      else
      {
        sheet.unknownKeys.emplace_back(key, val);
      }
    }
    else if (key.starts_with("island_"))
    {
      if (const auto id = parseStrictUInt32(std::string_view{key}.substr(7), false))
      {
        if (!seenIslandIds.insert(*id).second)
        {
          return Error{fmt::format("Duplicate island id {}", *id)};
        }
        auto island = parseIslandValue(*id, val);
        if (island.is_error())
        {
          return std::get<Error>(island.error());
        }
        maxId = std::max(maxId, *id);
        sheet.islands.push_back(std::move(island.value()));
      }
      else
      {
        sheet.unknownKeys.emplace_back(key, val);
      }
    }
    else if (key.starts_with("_previous_"))
    {
      if (const auto idx = parseStrictUInt32(std::string_view{key}.substr(10), false))
      {
        if (auto snap = parseSnapshotValue(val))
        {
          previousMap.emplace_back(*idx, std::move(*snap));
        }
        else
        {
          sheet.unknownKeys.emplace_back(key, val);
        }
      }
      else
      {
        sheet.unknownKeys.emplace_back(key, val);
      }
    }
    else
    {
      sheet.unknownKeys.emplace_back(key, val);
    }
  }

  if (!hasVersion)
  {
    return Error{"Missing _tb_hotspot_version key in hotspot file"};
  }

  std::ranges::sort(
    sheet.islands, [](const auto& lhs, const auto& rhs) { return lhs.id < rhs.id; });
  for (auto& island : sheet.islands)
  {
    if (const auto it = islandMats.find(island.id); it != islandMats.end())
    {
      island.sourceMaterial = it->second;
    }
    if (const auto it = islandPolys.find(island.id); it != islandPolys.end())
    {
      island.vertices = it->second;
      island.syncBoundsFromVertices();
    }
    if (const auto it = islandSeeds.find(island.id); it != islandSeeds.end())
    {
      island.seed = it->second;
    }
  }

  const uint32_t minNextId =
    (maxId < std::numeric_limits<uint32_t>::max()) ? (maxId + 1u)
                                                   : std::numeric_limits<uint32_t>::max();
  sheet.nextIslandId = std::max(sheet.nextIslandId, minNextId);

  std::ranges::sort(
    previousMap, [](const auto& lhs, const auto& rhs) { return lhs.first < rhs.first; });
  for (auto& [_, snap] : previousMap)
  {
    sheet.previousLayouts.push_back(std::move(snap));
  }

  if (allSheetMaterials(sheet).empty())
  {
    return Error{"No material"};
  }

  return sheet;
}

std::string serializeHotspotSheet(const HotspotSheet& sheet)
{
  auto out = std::string{};
  out += "{\n";
  const auto writeKey = [&](std::string_view key, std::string_view val) {
    out += fmt::format("\"{}\" \"{}\"\n", escapeQuoted(key), escapeQuoted(val));
  };

  writeKey("_tb_hotspot_version", fmt::format("{}", sheet.version));
  if (!sheet.name.empty())
  {
    writeKey("_name", sheet.name);
  }
  if (!sheet.tags.empty())
  {
    writeKey("_tags", joinSemicolonList(sheet.tags));
  }
  if (const auto desc = foldHotspotDescription(sheet.description); !desc.empty())
  {
    writeKey("_description", desc);
  }
  if (!sheet.saved.empty())
  {
    writeKey("_saved", sheet.saved);
  }
  if (!sheet.materials.empty())
  {
    writeKey("_materials", joinSemicolonList(sheet.materials));
  }
  writeKey("_mode", sheet.looseMode ? "loose" : "atlas");
  writeKey("_image", fmt::format("{} {}", sheet.imageWidth, sheet.imageHeight));
  writeKey("_density", formatDouble(sheet.density));
  writeKey("_tolerance", formatDouble(sheet.tolerance));
  writeKey("_snap", fmt::format("{}", sheet.snap));
  writeKey("_inset", fmt::format("{}", sheet.inset));

  uint32_t maxId = 0;
  auto sortedIslands = sheet.islands;
  std::ranges::sort(
    sortedIslands, [](const auto& lhs, const auto& rhs) { return lhs.id < rhs.id; });
  for (const auto& island : sortedIslands)
  {
    maxId = std::max(maxId, island.id);
  }
  const uint32_t minNextId =
    (maxId < std::numeric_limits<uint32_t>::max()) ? (maxId + 1u)
                                                   : std::numeric_limits<uint32_t>::max();
  const auto nextId = std::max(sheet.nextIslandId, minNextId);
  writeKey("_next_island_id", fmt::format("{}", nextId));

  for (const auto& island : sortedIslands)
  {
    writeKey(fmt::format("island_{}", island.id), serializeIslandValue(island));
    if (!island.sourceMaterial.empty())
    {
      writeKey(fmt::format("island_mat_{}", island.id), island.sourceMaterial);
    }
    if (island.isPolygon())
    {
      writeKey(
        fmt::format("island_poly_{}", island.id),
        serializePolygonVertices(island.vertices, ',', ' '));
    }
    if (island.seed != 0u)
    {
      writeKey(fmt::format("island_seed_{}", island.id), fmt::format("{}", island.seed));
    }
  }

  for (size_t i = 0; i < sheet.previousLayouts.size(); ++i)
  {
    writeKey(
      fmt::format("_previous_{}", i), serializeSnapshotValue(sheet.previousLayouts[i]));
  }

  for (const auto& [k, v] : sheet.unknownKeys)
  {
    writeKey(k, v);
  }

  out += "}\n";
  return out;
}

std::vector<std::string> validateHotspotSheet(
  const HotspotSheet& sheet, const gl::MaterialManager* materialManager)
{
  auto errors = std::vector<std::string>{};
  const auto addUnique = [&](std::string msg) {
    if (std::ranges::find(errors, msg) == errors.end())
    {
      errors.push_back(std::move(msg));
    }
  };

  const auto mats = allSheetMaterials(sheet);
  if (mats.empty())
  {
    addUnique("No material");
  }

  bool hasAnyTrim = false;
  auto seenIds = std::unordered_set<uint32_t>{};
  for (const auto& island : sheet.islands)
  {
    if (!seenIds.insert(island.id).second)
    {
      addUnique("Duplicate island id");
    }
    if (
      island.kind == HotspotIslandKind::TrimU || island.kind == HotspotIslandKind::TrimV)
    {
      hasAnyTrim = true;
    }

    if (island.isPolygon())
    {
      if (!isSimpleHotspotPolygon(island.vertices))
      {
        addUnique("A polygon island is degenerate or self-intersecting");
      }
      if (island.kind != HotspotIslandKind::Island)
      {
        addUnique("Polygonal islands cannot be tiling trims");
      }
      for (const auto& v : island.vertices)
      {
        if (v.x() < 0 || v.y() < 0 || v.x() > sheet.imageWidth || v.y() > sheet.imageHeight)
        {
          addUnique("An island leaves the image");
          break;
        }
      }
    }

    if (
      island.width <= 0 || island.height <= 0 || island.x < 0 || island.y < 0
      || static_cast<int64_t>(island.x) + static_cast<int64_t>(island.width)
           > static_cast<int64_t>(sheet.imageWidth)
      || static_cast<int64_t>(island.y) + static_cast<int64_t>(island.height)
           > static_cast<int64_t>(sheet.imageHeight))
    {
      addUnique("An island leaves the image");
    }

    if (
      island.kind == HotspotIslandKind::TrimU
      && (island.x != 0 || island.width != sheet.imageWidth))
    {
      addUnique("A tiling trim must span the full width (or height)");
    }
    if (
      island.kind == HotspotIslandKind::TrimV
      && (island.y != 0 || island.height != sheet.imageHeight))
    {
      addUnique("A tiling trim must span the full width (or height)");
    }
  }

  for (size_t i = 0; i < sheet.islands.size(); ++i)
  {
    for (size_t j = i + 1; j < sheet.islands.size(); ++j)
    {
      if (hotspotIslandsOverlap(sheet.islands[i], sheet.islands[j]))
      {
        addUnique("Islands overlap");
        break;
      }
    }
  }

  if (materialManager)
  {
    for (const auto& matName : mats)
    {
      if (const auto* mat = materialManager->material(matName))
      {
        if (mat->hasStageTransform())
        {
          addUnique(
            "The material has a stage with its own texture transform "
            "(scroll/translate/scale/centerScale/shear/rotate)");
        }
        if (hasAnyTrim && mat->hasClampedStage())
        {
          addUnique("A stage clamps its texture; tiling trims are not possible");
        }
      }
    }
  }

  return errors;
}

std::vector<HotspotIsland> scaledIslandsForTextureSize(
  const HotspotSheet& sheet, const vm::vec2f& loadedSize, Logger* logger)
{
  const int loadedW = static_cast<int>(std::lround(loadedSize.x()));
  const int loadedH = static_cast<int>(std::lround(loadedSize.y()));
  if (
    loadedW <= 1 || loadedH <= 1 || sheet.imageWidth <= 0 || sheet.imageHeight <= 0
    || (loadedW == sheet.imageWidth && loadedH == sheet.imageHeight))
  {
    return sheet.islands;
  }

  const double sx = static_cast<double>(loadedW) / static_cast<double>(sheet.imageWidth);
  const double sy = static_cast<double>(loadedH) / static_cast<double>(sheet.imageHeight);
  if (logger)
  {
    logger->info() << fmt::format(
      "Hotspot sheet '{}' authored for {}x{} scaled to loaded editor image {}x{}",
      sheet.name,
      sheet.imageWidth,
      sheet.imageHeight,
      loadedW,
      loadedH);
  }

  auto scaled = sheet.islands;
  for (auto& island : scaled)
  {
    if (island.isPolygon())
    {
      for (auto& v : island.vertices)
      {
        v = vm::vec2i{
          static_cast<int>(std::llround(v.x() * sx)),
          static_cast<int>(std::llround(v.y() * sy))};
      }
      island.syncBoundsFromVertices();
    }
    else
    {
      island.x = static_cast<int>(std::llround(island.x * sx));
      island.y = static_cast<int>(std::llround(island.y * sy));
      island.width = std::max(1, static_cast<int>(std::llround(island.width * sx)));
      island.height = std::max(1, static_cast<int>(std::llround(island.height * sy)));
    }
  }
  return scaled;
}

bool HotspotSessionState::isIslandEnabled(
  const std::string& sheetKey, const uint32_t islandId) const
{
  const auto it = m_disabledIslandsBySheetKey.find(sheetKey);
  if (it == m_disabledIslandsBySheetKey.end())
  {
    return true;
  }
  return !it->second.contains(islandId);
}

void HotspotSessionState::setIslandEnabled(
  const std::string& sheetKey, const uint32_t islandId, const bool enabled)
{
  if (enabled)
  {
    if (auto it = m_disabledIslandsBySheetKey.find(sheetKey);
        it != m_disabledIslandsBySheetKey.end())
    {
      it->second.erase(islandId);
      if (it->second.empty())
      {
        m_disabledIslandsBySheetKey.erase(it);
      }
    }
  }
  else
  {
    m_disabledIslandsBySheetKey[sheetKey].insert(islandId);
  }
}

bool HotspotSessionState::toggleIslandEnabled(
  const std::string& sheetKey, const uint32_t islandId)
{
  const bool next = !isIslandEnabled(sheetKey, islandId);
  setIslandEnabled(sheetKey, islandId, next);
  return next;
}

void HotspotSessionState::resetSheetRegions(const std::string& sheetKey)
{
  m_disabledIslandsBySheetKey.erase(sheetKey);
}

size_t HotspotSessionState::disabledIslandCount(const std::string& sheetKey) const
{
  const auto it = m_disabledIslandsBySheetKey.find(sheetKey);
  return it != m_disabledIslandsBySheetKey.end() ? it->second.size() : 0u;
}

size_t HotspotSessionState::disabledIslandCount(
  const std::string& sheetKey, const HotspotSheet& sheet) const
{
  const auto it = m_disabledIslandsBySheetKey.find(sheetKey);
  if (it == m_disabledIslandsBySheetKey.end() || it->second.empty())
  {
    return 0u;
  }
  return static_cast<size_t>(std::ranges::count_if(
    sheet.islands, [&](const auto& isl) { return it->second.contains(isl.id); }));
}

bool HotspotSessionState::isIslandRandomRotation(
  const std::string& sheetKey, const uint32_t islandId) const
{
  const auto it = m_randomRotationIslandsBySheetKey.find(sheetKey);
  if (it == m_randomRotationIslandsBySheetKey.end())
  {
    return false;
  }
  return it->second.contains(islandId);
}

void HotspotSessionState::setIslandRandomRotation(
  const std::string& sheetKey, const uint32_t islandId, const bool enabled)
{
  if (enabled)
  {
    m_randomRotationIslandsBySheetKey[sheetKey].insert(islandId);
  }
  else
  {
    if (auto it = m_randomRotationIslandsBySheetKey.find(sheetKey);
        it != m_randomRotationIslandsBySheetKey.end())
    {
      it->second.erase(islandId);
      if (it->second.empty())
      {
        m_randomRotationIslandsBySheetKey.erase(it);
      }
    }
  }
}

bool HotspotSessionState::toggleIslandRandomRotation(
  const std::string& sheetKey, const uint32_t islandId)
{
  const bool next = !isIslandRandomRotation(sheetKey, islandId);
  setIslandRandomRotation(sheetKey, islandId, next);
  return next;
}

size_t HotspotSessionState::randomRotationIslandCount(const std::string& sheetKey) const
{
  const auto it = m_randomRotationIslandsBySheetKey.find(sheetKey);
  return it != m_randomRotationIslandsBySheetKey.end() ? it->second.size() : 0u;
}

uint64_t HotspotSessionState::applicationCounter() const
{
  return m_applicationCounter;
}

uint64_t HotspotSessionState::advanceApplicationCounter()
{
  return ++m_applicationCounter;
}

std::optional<uint32_t> HotspotSessionState::lastCycledIslandId(
  const std::string& sheetKey) const
{
  const auto it = m_lastCycledIslandBySheetKey.find(sheetKey);
  return it != m_lastCycledIslandBySheetKey.end() ? std::optional<uint32_t>{it->second}
                                                  : std::nullopt;
}

void HotspotSessionState::setLastCycledIslandId(
  const std::string& sheetKey, const uint32_t islandId)
{
  m_lastCycledIslandBySheetKey[sheetKey] = islandId;
}

const std::string& HotspotSessionState::selectedSheetKey() const
{
  return m_selectedSheetKey;
}

void HotspotSessionState::setSelectedSheetKey(std::string sheetKey)
{
  m_selectedSheetKey = std::move(sheetKey);
}

bool HotspotSessionState::allowTurns() const
{
  return m_allowTurns;
}

void HotspotSessionState::setAllowTurns(const bool allowTurns)
{
  m_allowTurns = allowTurns;
}

bool HotspotSessionState::treatAdjoiningAsOne() const
{
  return m_treatAdjoiningAsOne;
}

void HotspotSessionState::setTreatAdjoiningAsOne(const bool treatAdjoiningAsOne)
{
  m_treatAdjoiningAsOne = treatAdjoiningAsOne;
}

std::string HotspotSessionState::lastUsedSheetForMaterial(
  std::string_view materialName) const
{
  const auto it = m_lastUsedSheetByMaterial.find(materialName);
  return it != m_lastUsedSheetByMaterial.end() ? it->second : std::string{};
}

void HotspotSessionState::setLastUsedSheetForMaterial(
  std::string_view materialName, const std::string& sheetKey)
{
  const auto it = m_lastUsedSheetByMaterial.find(materialName);
  if (sheetKey.empty())
  {
    if (it != m_lastUsedSheetByMaterial.end())
    {
      m_lastUsedSheetByMaterial.erase(it);
    }
  }
  else if (it != m_lastUsedSheetByMaterial.end())
  {
    it->second = sheetKey;
  }
  else
  {
    m_lastUsedSheetByMaterial.emplace(kdl::str_to_lower(materialName), sheetKey);
  }
}

void HotspotSessionState::clear()
{
  m_disabledIslandsBySheetKey.clear();
  m_randomRotationIslandsBySheetKey.clear();
  m_lastCycledIslandBySheetKey.clear();
  m_applicationCounter = 0;
  m_selectedSheetKey.clear();
  m_lastUsedSheetByMaterial.clear();
  m_allowTurns = true;
  m_treatAdjoiningAsOne = true;
}

} // namespace tb::mdl
