#include "org_view_internal.hpp"
#include "ftxui-org/latex_unicode.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

#include "ftxui-kitty/screen/string.hpp"

namespace ftxui_org::view_detail {

namespace {

bool IsAsciiDigit(char c) {
  return c >= '0' && c <= '9';
}

bool IsPlanningLineText(std::string_view line) {
  const std::string_view t = TrimAsciiWs(line);
  return StartsWithIgnoreCaseAscii(t, "SCHEDULED:") ||
         StartsWithIgnoreCaseAscii(t, "DEADLINE:") ||
         StartsWithIgnoreCaseAscii(t, "CLOSED:");
}

bool MatchPlanningTimestamp(std::string_view line,
                            size_t pos,
                            size_t& end_out,
                            bool& active_out) {
  if (pos + 12 > line.size()) {
    return false;
  }
  const char open = line[pos];
  if (open != '<' && open != '[') {
    return false;
  }
  const char close = (open == '<') ? '>' : ']';
  if (!IsAsciiDigit(line[pos + 1]) || !IsAsciiDigit(line[pos + 2]) ||
      !IsAsciiDigit(line[pos + 3]) || !IsAsciiDigit(line[pos + 4]) ||
      line[pos + 5] != '-' || !IsAsciiDigit(line[pos + 6]) ||
      !IsAsciiDigit(line[pos + 7]) || line[pos + 8] != '-' ||
      !IsAsciiDigit(line[pos + 9]) || !IsAsciiDigit(line[pos + 10])) {
    return false;
  }
  for (size_t i = pos + 11; i < line.size(); ++i) {
    if (line[i] == close) {
      end_out = i + 1;
      active_out = (open == '<');
      return true;
    }
    if (line[i] == open || line[i] == '\r' || line[i] == '\n') {
      return false;
    }
  }
  return false;
}

int FindPlanningLineForHeadline(const OrgSnapshot& snap, int headline_line) {
  if (headline_line < 0 || headline_line + 1 >= snap.LineCount() ||
      !std::binary_search(snap.headline_lines.begin(),
                          snap.headline_lines.end(), headline_line)) {
    return -1;
  }
  const int next = headline_line + 1;
  const std::string_view next_sv = snap.LineText(next);
  if (IsPlanningLineText(next_sv)) {
    return next;
  }
  if (EqualsIgnoreCaseAscii(TrimAsciiWs(next_sv), ":PROPERTIES:")) {
    for (int q = next + 1; q < snap.LineCount(); ++q) {
      const std::string_view q_sv = snap.LineText(q);
      if (!q_sv.empty() && q_sv.front() == '*') {
        return -1;
      }
      if (EqualsIgnoreCaseAscii(TrimAsciiWs(q_sv), ":END:")) {
        if (q + 1 < snap.LineCount() &&
            IsPlanningLineText(snap.LineText(q + 1))) {
          return q + 1;
        }
        return -1;
      }
    }
  }
  return -1;
}

std::optional<InlineScheduledInfo> ParseScheduledOnPlanningLine(
    const OrgSnapshot& snap,
    int headline_line,
    int planning_line) {
  const std::string_view line = snap.LineText(planning_line);
  if (!IsPlanningLineText(line)) {
    return std::nullopt;
  }
  const uint32_t line_base =
      snap.line_starts[static_cast<size_t>(planning_line)];
  const uint32_t line_end = snap.line_ends[static_cast<size_t>(planning_line)];
  size_t pos = 0;
  while (pos < line.size()) {
    while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) {
      ++pos;
    }
    if (pos >= line.size()) {
      break;
    }
    const std::string_view tail = line.substr(pos);
    size_t kw_len = 0;
    bool is_scheduled = false;
    if (StartsWithIgnoreCaseAscii(tail, "SCHEDULED:")) {
      kw_len = 10;
      is_scheduled = true;
    } else if (StartsWithIgnoreCaseAscii(tail, "DEADLINE:")) {
      kw_len = 9;
    } else if (StartsWithIgnoreCaseAscii(tail, "CLOSED:")) {
      kw_len = 7;
    } else {
      break;
    }
    size_t ts_s = pos + kw_len;
    if (ts_s < line.size() && line[ts_s] != ' ' && line[ts_s] != '\t' &&
        line[ts_s] != '<' && line[ts_s] != '[') {
      break;
    }
    while (ts_s < line.size() && (line[ts_s] == ' ' || line[ts_s] == '\t')) {
      ++ts_s;
    }
    size_t ts_e = 0;
    bool active = false;
    if (!MatchPlanningTimestamp(line, ts_s, ts_e, active)) {
      break;
    }
    if (is_scheduled) {
      const bool has_before =
          line.substr(0, pos).find_first_not_of(" \t") !=
          std::string_view::npos;
      const bool has_after =
          line.substr(ts_e).find_first_not_of(" \t") != std::string_view::npos;
      InlineScheduledInfo info;
      info.headline_line = headline_line;
      info.planning_line = planning_line;
      info.keyword = std::string(line.substr(pos, kw_len));
      info.timestamp = std::string(line.substr(ts_s, ts_e - ts_s));
      info.active = active;
      if (!has_before && !has_after) {
        info.hides_whole_line = true;
        info.remove_start = line_base;
        info.remove_end = line_end;
      } else {
        size_t rem_s = pos;
        size_t rem_e = ts_e;
        if (has_after) {
          while (rem_e < line.size() &&
                 (line[rem_e] == ' ' || line[rem_e] == '\t')) {
            ++rem_e;
          }
        } else {
          while (rem_s > 0 &&
                 (line[rem_s - 1] == ' ' || line[rem_s - 1] == '\t')) {
            --rem_s;
          }
        }
        info.remove_start = line_base + static_cast<uint32_t>(rem_s);
        info.remove_end = line_base + static_cast<uint32_t>(rem_e);
      }
      return info;
    }
    pos = ts_e;
  }
  return std::nullopt;
}

TextReplacement MakeWithScheduledSuffix(uint32_t start_byte,
                                        uint32_t end_byte,
                                        std::string lead_text,
                                        HighlightKind lead_kind,
                                        const InlineScheduledInfo& sched) {
  const HighlightKind ts_kind = sched.active ? HighlightKind::TimestampActive
                                             : HighlightKind::TimestampInactive;
  TextReplacement rep;
  rep.start_byte = start_byte;
  rep.end_byte = end_byte;
  rep.kind = lead_kind;
  rep.text = lead_text + " " + sched.keyword + " " + sched.timestamp;
  rep.pieces = {
      {std::move(lead_text), lead_kind, false},
      {" ", lead_kind, true},
      {sched.keyword, HighlightKind::PlanningKeyword, false},
      {" ", HighlightKind::PlanningKeyword, true},
      {sched.timestamp, ts_kind, false},
  };
  return rep;
}

bool IsRoleHighlight(HighlightKind kind) {
  switch (kind) {
    case HighlightKind::RoleUser:
    case HighlightKind::RoleAssistant:
    case HighlightKind::RoleSystem:
    case HighlightKind::RoleMerge:
    case HighlightKind::RoleStep:
    case HighlightKind::RoleTool:
    case HighlightKind::RoleSummary:
      return true;
    default:
      return false;
  }
}

bool IsStatusHighlight(HighlightKind kind) {
  switch (kind) {
    case HighlightKind::TodoKeyword:
    case HighlightKind::DoneKeyword:
    case HighlightKind::StatusThinking:
    case HighlightKind::StatusStreaming:
    case HighlightKind::StatusRunning:
    case HighlightKind::StatusWaiting:
    case HighlightKind::StatusError:
      return true;
    default:
      return false;
  }
}

void ShiftLineSet(std::unordered_set<int>& lines,
                  int edit_line,
                  bool at_line_start,
                  int line_delta) {
  if (line_delta == 0 || lines.empty()) {
    return;
  }
  std::unordered_set<int> shifted;
  shifted.reserve(lines.size());
  for (int ln : lines) {
    if (at_line_start && line_delta > 0 && ln >= edit_line) {
      shifted.insert(ln + line_delta);
    } else if (ln <= edit_line) {
      shifted.insert(ln);
    } else if (ln + line_delta > edit_line) {
      shifted.insert(ln + line_delta);
    }
  }
  lines.swap(shifted);
}

}  // namespace

int MediaMaxRowsFor(const LinkSpan& link) {
  return link.attr_width_px > 0 ? kMaxAttrMediaRows : kDefaultMaxMediaRows;
}

bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

bool StartsWithIgnoreCaseAscii(std::string_view s, std::string_view prefix) {
  return s.size() >= prefix.size() &&
         EqualsIgnoreCaseAscii(s.substr(0, prefix.size()), prefix);
}

std::string_view TrimAsciiWs(std::string_view sv) {
  while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) {
    sv.remove_suffix(1);
  }
  return sv;
}

std::optional<InlineScheduledInfo> FindScheduledForHeadline(
    const OrgSnapshot& snap,
    int headline_line) {
  const int planning_line = FindPlanningLineForHeadline(snap, headline_line);
  if (planning_line < 0) {
    return std::nullopt;
  }
  return ParseScheduledOnPlanningLine(snap, headline_line, planning_line);
}

std::optional<InlineScheduledInfo> FindScheduledForPlanningLine(
    const OrgSnapshot& snap,
    int line) {
  if (line <= 0 || line >= snap.LineCount() ||
      !IsPlanningLineText(snap.LineText(line))) {
    return std::nullopt;
  }
  if (std::binary_search(snap.headline_lines.begin(), snap.headline_lines.end(),
                         line - 1)) {
    return ParseScheduledOnPlanningLine(snap, line - 1, line);
  }
  if (line >= 3 &&
      EqualsIgnoreCaseAscii(TrimAsciiWs(snap.LineText(line - 1)), ":END:")) {
    for (int q = line - 2; q >= 1; --q) {
      const std::string_view q_sv = snap.LineText(q);
      if (!q_sv.empty() && q_sv.front() == '*') {
        return std::nullopt;
      }
      if (EqualsIgnoreCaseAscii(TrimAsciiWs(q_sv), ":PROPERTIES:")) {
        if (FindPlanningLineForHeadline(snap, q - 1) == line) {
          return ParseScheduledOnPlanningLine(snap, q - 1, line);
        }
        return std::nullopt;
      }
    }
  }
  return std::nullopt;
}

std::vector<TextReplacement> BuildLineReplacements(
    const OrgSnapshot& snap,
    int line,
    bool conceal_links,
    bool pretty_math,
    bool decorate_headlines,
    bool collapse_stars,
    const InlineScheduledInfo* inline_sched) {
  std::vector<TextReplacement> out;
  if ((!conceal_links && !pretty_math && !decorate_headlines &&
       !collapse_stars && inline_sched == nullptr) ||
      line < 0 || line >= snap.LineCount()) {
    return out;
  }
  const uint32_t line_start = snap.line_starts[static_cast<size_t>(line)];
  const uint32_t line_end = snap.line_ends[static_cast<size_t>(line)];
  if (inline_sched != nullptr && inline_sched->planning_line == line &&
      inline_sched->remove_end > inline_sched->remove_start) {
    out.push_back({inline_sched->remove_start, inline_sched->remove_end, {},
                   HighlightKind::PlanningKeyword, {}});
  }
  const bool attach_sched_here =
      inline_sched != nullptr && inline_sched->headline_line == line;
  if ((decorate_headlines || collapse_stars || attach_sched_here) &&
      std::binary_search(snap.headline_lines.begin(), snap.headline_lines.end(),
                         line)) {
    auto it = std::lower_bound(
        snap.highlights.begin(), snap.highlights.end(), line_start,
        [](const HighlightSpan& h, uint32_t offset) {
          return h.start_byte < offset;
        });
    uint32_t stars_end = line_start;
    while (stars_end < line_end && snap.source[stars_end] == '*') {
      ++stars_end;
    }
    HighlightKind star_kind = HighlightKind::Headline1;
    if (it != snap.highlights.end() && it->start_byte == line_start) {
      star_kind = it->kind;
    }
    bool attached_sched = false;
    for (auto hit = it;
         (decorate_headlines || (attach_sched_here && !attached_sched)) &&
         hit != snap.highlights.end() && hit->start_byte < line_end;
         ++hit) {
      if (hit->end_byte <= hit->start_byte || hit->end_byte > line_end) {
        continue;
      }
      const bool is_role = IsRoleHighlight(hit->kind);
      const bool is_status = !is_role && IsStatusHighlight(hit->kind);
      if (!is_role && !is_status) {
        continue;
      }
      const std::string_view raw =
          std::string_view(snap.source)
              .substr(hit->start_byte, hit->end_byte - hit->start_byte);
      std::string display(raw);
      const bool can_wrap = decorate_headlines && !raw.empty() &&
                            raw.front() != '{' && raw.front() != '[' &&
                            raw.front() != '$';
      if (can_wrap) {
        display.clear();
        display.reserve(raw.size() + 2);
        display.push_back(is_role ? '{' : '[');
        display.append(raw);
        display.push_back(is_role ? '}' : ']');
      }
      if (is_role && attach_sched_here && !attached_sched) {
        out.push_back(MakeWithScheduledSuffix(hit->start_byte, hit->end_byte,
                                              std::move(display), hit->kind,
                                              *inline_sched));
        attached_sched = true;
      } else if (can_wrap) {
        out.push_back(
            {hit->start_byte, hit->end_byte, std::move(display), hit->kind, {}});
      }
    }
    const bool do_collapse = collapse_stars && stars_end > line_start + 1;
    if (stars_end > line_start &&
        (do_collapse || (attach_sched_here && !attached_sched))) {
      std::string stars_text =
          do_collapse ? std::string("*")
                      : snap.source.substr(line_start, stars_end - line_start);
      if (attach_sched_here && !attached_sched) {
        out.push_back(MakeWithScheduledSuffix(line_start, stars_end,
                                              std::move(stars_text), star_kind,
                                              *inline_sched));
      } else {
        out.push_back(
            {line_start, stars_end, std::move(stars_text), star_kind, {}});
      }
    }
  }
  if (conceal_links) {
    auto it = std::lower_bound(
        snap.links.begin(), snap.links.end(), line_start,
        [](const LinkSpan& link, uint32_t offset) {
          return link.start_byte < offset;
        });
    for (; it != snap.links.end(); ++it) {
      const auto& link = *it;
      if (link.start_byte >= line_end) {
        break;
      }
      if (link.line != line || link.end_byte <= line_start) {
        continue;
      }
      const uint32_t s = link.start_byte;
      const uint32_t e = link.end_byte;
      if (e - s < 4 || snap.source[s] != '[' || snap.source[s + 1] != '[' ||
          snap.source[e - 2] != ']' || snap.source[e - 1] != ']') {
        continue;
      }
      if (!link.label.empty()) {
        const uint32_t label_start =
            s + 2 + static_cast<uint32_t>(link.target.size()) + 2;
        if (label_start < e - 2) {
          out.push_back({s, label_start, {}, HighlightKind::Link, {}});
          out.push_back({e - 2, e, {}, HighlightKind::Link, {}});
        }
      } else if (e - 2 > s + 2) {
        out.push_back({s, s + 2, {}, HighlightKind::Link, {}});
        out.push_back({e - 2, e, {}, HighlightKind::Link, {}});
      }
    }
  }
  if (pretty_math) {
    auto it = std::lower_bound(
        snap.formulas.begin(), snap.formulas.end(), line_start,
        [](const FormulaSpan& f, uint32_t offset) {
          return f.start_byte < offset;
        });
    for (; it != snap.formulas.end(); ++it) {
      const auto& f = *it;
      if (f.start_byte >= line_end) {
        break;
      }
      if (f.line != line || f.end_line != line || f.end_byte <= line_start ||
          f.tex.empty()) {
        continue;
      }
      std::string rendered = RenderLatexInline(f.tex);
      if (!rendered.empty()) {
        out.push_back({f.start_byte, f.end_byte, std::move(rendered),
                       HighlightKind::Formula, {}});
      }
    }
  }
  if (out.size() > 1) {
    std::sort(out.begin(), out.end(),
              [](const TextReplacement& a, const TextReplacement& b) {
                return a.start_byte < b.start_byte;
              });
  }
  return out;
}

const FormulaSpan* FindStandaloneDisplayFormulaAt(const OrgSnapshot& snap,
                                                  int line) {
  auto is_ascii_ws = [](std::string_view sv) {
    return sv.find_first_not_of(" \t") == std::string_view::npos;
  };
  auto it = std::lower_bound(
      snap.formulas.begin(), snap.formulas.end(), line,
      [](const FormulaSpan& f, int target_line) { return f.line < target_line; });
  for (; it != snap.formulas.end(); ++it) {
    const auto& f = *it;
    if (f.line > line) {
      break;
    }
    if (!f.display || f.line != line || f.tex.empty() ||
        f.end_line >= snap.LineCount()) {
      continue;
    }
    const uint32_t first_start = snap.line_starts[static_cast<size_t>(f.line)];
    const uint32_t last_end = snap.line_ends[static_cast<size_t>(f.end_line)];
    const std::string_view before =
        std::string_view(snap.source)
            .substr(first_start, f.start_byte - first_start);
    const std::string_view after =
        std::string_view(snap.source).substr(f.end_byte, last_end - f.end_byte);
    if (is_ascii_ws(before) && is_ascii_ws(after)) {
      return &f;
    }
  }
  return nullptr;
}

bool IsOrgTableLine(std::string_view line) {
  const std::string_view t = TrimAsciiWs(line);
  return !t.empty() && t.front() == '|';
}

bool IsOrgTableSeparatorLine(std::string_view line) {
  const std::string_view t = TrimAsciiWs(line);
  if (t.empty() || t.front() != '|') {
    return false;
  }
  bool has_dash = false;
  for (char c : t) {
    if (c == '-') {
      has_dash = true;
    } else if (c != '|' && c != '+' && c != ' ' && c != '\t') {
      return false;
    }
  }
  return has_dash;
}

int LeadingIndentCols(std::string_view line) {
  int col = 0;
  for (char c : line) {
    if (c == ' ') {
      ++col;
    } else if (c == '\t') {
      col += kTabWidth - (col % kTabWidth);
    } else {
      break;
    }
  }
  return col;
}

std::vector<ByteRange> SplitOrgTableCells(std::string_view line,
                                          uint32_t line_base) {
  std::vector<ByteRange> cells;
  size_t i = 0;
  while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
    ++i;
  }
  if (i >= line.size() || line[i] != '|') {
    return cells;
  }
  ++i;
  size_t end = line.size();
  while (end > i && (line[end - 1] == ' ' || line[end - 1] == '\t')) {
    --end;
  }
  if (end > i && line[end - 1] == '|') {
    --end;
  }
  auto find_next_bar = [&](size_t from) -> size_t {
    for (size_t p = from; p < end; ++p) {
      const char c = line[p];
      if (c == '\\' && p + 1 < end && line[p + 1] == '|') {
        ++p;
        continue;
      }
      if (c == '~' || c == '=' || c == '`') {
        const size_t close = line.find(c, p + 1);
        if (close != std::string_view::npos && close < end) {
          p = close;
          continue;
        }
      }
      if (c == '|') {
        return p;
      }
    }
    return end;
  };
  while (i <= end) {
    const size_t seg_end = find_next_bar(i);
    size_t cs = i;
    size_t ce = seg_end;
    while (cs < ce && (line[cs] == ' ' || line[cs] == '\t')) {
      ++cs;
    }
    while (ce > cs && (line[ce - 1] == ' ' || line[ce - 1] == '\t')) {
      --ce;
    }
    cells.emplace_back(line_base + static_cast<uint32_t>(cs),
                       line_base + static_cast<uint32_t>(ce));
    if (seg_end >= end) {
      break;
    }
    i = seg_end + 1;
  }
  return cells;
}

std::string RepeatUtf8(std::string_view glyph, int count) {
  if (count <= 0) {
    return {};
  }
  std::string out;
  out.reserve(glyph.size() * static_cast<size_t>(count));
  for (int i = 0; i < count; ++i) {
    out.append(glyph);
  }
  return out;
}

std::string StylizeTableChars(std::string_view raw, bool is_separator) {
  std::string out;
  out.reserve(raw.size() * 2);
  for (char c : raw) {
    if (c == '|') {
      out.append("│");
    } else if (is_separator && c == '-') {
      out.append("─");
    } else if (is_separator && c == '+') {
      out.append("┼");
    } else {
      out.push_back(c);
    }
  }
  return out;
}

std::vector<GlyphSlice> ScanLineGlyphs(
    std::string_view line,
    uint32_t line_base,
    const std::vector<TextReplacement>& replacements) {
  std::vector<GlyphSlice> out;
  size_t i = 0;
  size_t ri = 0;
  int col = 0;
  while (i < line.size()) {
    const uint32_t abs = line_base + static_cast<uint32_t>(i);
    while (ri < replacements.size() && replacements[ri].end_byte <= abs) {
      ++ri;
    }
    if (ri < replacements.size() && abs >= replacements[ri].start_byte &&
        abs < replacements[ri].end_byte) {
      if (!replacements[ri].text.empty()) {
        const int w = std::max(0, ftxui::string_width(replacements[ri].text));
        out.push_back({replacements[ri].start_byte, replacements[ri].end_byte,
                       w, false, false});
        col += w;
      }
      i = std::min(line.size(),
                   static_cast<size_t>(replacements[ri].end_byte - line_base));
      continue;
    }
    const unsigned char b0 = static_cast<unsigned char>(line[i]);
    if (b0 == '\t') {
      const int w = kTabWidth - (col % kTabWidth);
      out.push_back({abs, abs + 1, w, true, true});
      col += w;
      ++i;
      continue;
    }
    size_t len = 1;
    if ((b0 & 0xE0) == 0xC0) len = 2;
    else if ((b0 & 0xF0) == 0xE0) len = 3;
    else if ((b0 & 0xF8) == 0xF0) len = 4;
    len = std::min(len, line.size() - i);
    const std::string_view cp = line.substr(i, len);
    const int w = std::max(0, ftxui::string_width(std::string(cp)));
    out.push_back(
        {abs, abs + static_cast<uint32_t>(len), w, cp == " ", false});
    col += w;
    i += len;
  }
  return out;
}

BlockLineRole ClassifyBlockContentLine(const OrgSnapshot& snap, int line) {
  if (snap.blocks.empty()) {
    return BlockLineRole::None;
  }
  auto it = std::upper_bound(
      snap.blocks.begin(), snap.blocks.end(), line,
      [](int target, const CodeBlockSpan& blk) {
        return target < blk.start_line;
      });
  if (it == snap.blocks.begin()) {
    return BlockLineRole::None;
  }
  --it;
  if (line >= it->content_start_line && line <= it->content_end_line) {
    if (it->block_type == "quote" || it->block_type == "verse") {
      return BlockLineRole::Quote;
    }
    if (it->block_type == "center") {
      return BlockLineRole::Center;
    }
    return BlockLineRole::CodeOrOther;
  }
  return BlockLineRole::None;
}

bool IsHrLine(const OrgSnapshot& snap, int line) {
  return std::binary_search(snap.hr_lines.begin(), snap.hr_lines.end(), line);
}

std::vector<CookieMatch> FindCookiesOnLine(const OrgSnapshot& snap, int line) {
  std::vector<CookieMatch> out;
  if (line < 0 || line >= snap.LineCount()) {
    return out;
  }
  const std::string& s = snap.source;
  const uint32_t line_start = snap.line_starts[static_cast<size_t>(line)];
  const uint32_t line_end = snap.line_ends[static_cast<size_t>(line)];
  uint32_t i = line_start;
  while (i < line_end) {
    const char c = s[i];
    if (c == '[' && i + 1 < line_end && s[i + 1] == '[') {
      const size_t close = s.find("]]", i + 2);
      if (close != std::string::npos && close + 2 <= line_end) {
        i = static_cast<uint32_t>(close + 2);
        continue;
      }
    }
    if (c == '~' || c == '=' || c == '`') {
      const bool b_ok = (i == line_start || s[i - 1] == ' ' ||
                         s[i - 1] == '\t' || s[i - 1] == '(');
      if (b_ok) {
        const size_t close = s.find(c, i + 1);
        if (close != std::string::npos && close < line_end) {
          i = static_cast<uint32_t>(close + 1);
          continue;
        }
      }
    }
    if (c == '[') {
      uint32_t p = i + 1;
      while (p < line_end && s[p] >= '0' && s[p] <= '9') {
        ++p;
      }
      if (p + 1 < line_end && s[p] == '%' && s[p + 1] == ']') {
        out.push_back({i, p + 2, true});
        i = p + 2;
        continue;
      }
      if (p < line_end && s[p] == '/') {
        ++p;
        while (p < line_end && s[p] >= '0' && s[p] <= '9') {
          ++p;
        }
        if (p < line_end && s[p] == ']') {
          out.push_back({i, p + 1, false});
          i = p + 1;
          continue;
        }
      }
    }
    ++i;
  }
  return out;
}

std::string ExpandSliceTabs(std::string_view raw, int start_col) {
  if (raw.find('\t') == std::string_view::npos) {
    return std::string(raw);
  }
  std::string out;
  out.reserve(raw.size() + 8);
  int col = start_col;
  for (size_t i = 0; i < raw.size();) {
    const unsigned char b0 = static_cast<unsigned char>(raw[i]);
    if (b0 == '\t') {
      const int spaces = kTabWidth - (col % kTabWidth);
      out.append(static_cast<size_t>(spaces), ' ');
      col += spaces;
      ++i;
      continue;
    }
    size_t len = 1;
    if ((b0 & 0xE0) == 0xC0) len = 2;
    else if ((b0 & 0xF0) == 0xE0) len = 3;
    else if ((b0 & 0xF8) == 0xF0) len = 4;
    len = std::min(len, raw.size() - i);
    const std::string_view cp = raw.substr(i, len);
    out.append(cp);
    col += std::max(0, ftxui::string_width(std::string(cp)));
    i += len;
  }
  return out;
}

std::string NormalizeNewlines(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r') {
      out.push_back('\n');
      if (i + 1 < text.size() && text[i + 1] == '\n') {
        ++i;
      }
    } else {
      out.push_back(text[i]);
    }
  }
  return out;
}

uint32_t PrevUtf8Offset(std::string_view s, uint32_t pos, uint32_t min_pos) {
  if (pos <= min_pos) {
    return min_pos;
  }
  uint32_t i = pos - 1;
  while (i > min_pos && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) {
    --i;
  }
  return i;
}

uint32_t NextUtf8Offset(std::string_view s, uint32_t pos, uint32_t max_pos) {
  if (pos >= max_pos) {
    return max_pos;
  }
  uint32_t i = pos + 1;
  while (i < max_pos && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) {
    ++i;
  }
  return i;
}

uint32_t ClampUtf8Boundary(std::string_view s,
                           uint32_t pos,
                           uint32_t min_pos,
                           uint32_t max_pos) {
  pos = std::clamp(pos, min_pos, max_pos);
  while (pos > min_pos && pos < s.size() &&
         (static_cast<unsigned char>(s[pos]) & 0xC0) == 0x80) {
    --pos;
  }
  return pos;
}

bool IsWordByte(unsigned char c) {
  return std::isalnum(c) != 0 || c == '_' || c >= 0x80;
}

void ShiftLineSetForRange(std::unordered_set<int>& lines,
                          int edit_line,
                          int old_end_line,
                          bool is_replace,
                          bool at_line_start,
                          bool replacement_empty,
                          int line_delta) {
  if (!is_replace) {
    ShiftLineSet(lines, edit_line, at_line_start, line_delta);
    return;
  }
  if (line_delta == 0 || lines.empty()) {
    return;
  }
  const int new_end_line = old_end_line + line_delta;
  const bool deleted_full_prefix =
      at_line_start && replacement_empty && new_end_line < edit_line;
  const int keep_max =
      deleted_full_prefix
          ? (edit_line - 1)
          : std::max(edit_line, std::min(old_end_line, new_end_line));
  std::unordered_set<int> shifted;
  shifted.reserve(lines.size());
  for (int ln : lines) {
    if (ln <= keep_max) {
      shifted.insert(ln);
    } else if (ln > old_end_line) {
      const int nl = ln + line_delta;
      if (deleted_full_prefix ? (nl >= edit_line) : (nl > edit_line)) {
        shifted.insert(nl);
      }
    }
  }
  lines.swap(shifted);
}

VisualRow MakeTextRow(int source_line,
                      uint32_t byte_start,
                      uint32_t byte_end,
                      bool continuation,
                      bool is_fold_header,
                      bool is_folded,
                      int guide_levels,
                      int indent_cols,
                      uint64_t guide_present_mask,
                      uint64_t guide_readonly_mask) {
  VisualRow r;
  r.source_line = source_line;
  r.byte_start = byte_start;
  r.byte_end = byte_end;
  r.continuation = continuation;
  r.is_fold_header = is_fold_header;
  r.is_folded = is_folded;
  r.guide_levels = guide_levels;
  r.guide_present_mask = guide_present_mask;
  r.guide_readonly_mask = guide_readonly_mask;
  r.indent_cols = indent_cols;
  return r;
}

int WrapLineGlyphsToRows(int source_line,
                         uint32_t line_end,
                         const std::vector<GlyphSlice>& glyphs,
                         int wrap_limit,
                         bool is_header,
                         bool is_folded,
                         int guides,
                         int indent_cols,
                         uint64_t present_mask,
                         uint64_t ro_mask,
                         std::vector<VisualRow>& out) {
  size_t row_first = 0;
  int cur_w = 0;
  size_t last_break_glyph = std::string::npos;
  bool seen_non_space = false;
  bool continuation = false;

  for (size_t i = 0; i < glyphs.size(); ++i) {
    const int gw = glyphs[i].width;
    if (cur_w + gw > wrap_limit && i > row_first) {
      if (last_break_glyph != std::string::npos &&
          last_break_glyph > row_first) {
        out.push_back(MakeTextRow(source_line, glyphs[row_first].byte_start,
                                  glyphs[last_break_glyph].byte_start,
                                  continuation, !continuation && is_header,
                                  false, guides, indent_cols, present_mask,
                                  ro_mask));
        row_first = last_break_glyph + 1;
        cur_w = 0;
        seen_non_space = false;
        for (size_t k = row_first; k < i; ++k) {
          cur_w += glyphs[k].width;
          if (!glyphs[k].is_space) seen_non_space = true;
        }
        last_break_glyph = std::string::npos;
        continuation = true;
        if (cur_w + gw > wrap_limit && i > row_first) {
          out.push_back(MakeTextRow(source_line, glyphs[row_first].byte_start,
                                    glyphs[i].byte_start, true, false, false,
                                    guides, indent_cols, present_mask,
                                    ro_mask));
          row_first = i;
          cur_w = 0;
          seen_non_space = false;
        }
      } else {
        out.push_back(MakeTextRow(source_line, glyphs[row_first].byte_start,
                                  glyphs[i].byte_start, continuation,
                                  !continuation && is_header, false, guides,
                                  indent_cols, present_mask, ro_mask));
        row_first = i;
        cur_w = 0;
        last_break_glyph = std::string::npos;
        seen_non_space = false;
        continuation = true;
      }
    }
    if (glyphs[i].is_space) {
      if (seen_non_space) {
        last_break_glyph = i;
      }
    } else {
      seen_non_space = true;
    }
    cur_w += gw;
  }

  const uint32_t tail_start =
      row_first < glyphs.size() ? glyphs[row_first].byte_start : line_end;
  out.push_back(MakeTextRow(source_line, tail_start, line_end, continuation,
                            !continuation && is_header, is_folded, guides,
                            indent_cols, present_mask, ro_mask));
  return cur_w;
}

}  // namespace ftxui_org::view_detail
