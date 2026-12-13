#include "ftxui-org/org_view.hpp"
#include "ftxui-org/latex_unicode.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <utility>

#include "ftxui-kitty/component/component.hpp"
#include "ftxui-kitty/component/event.hpp"
#include "ftxui-kitty/component/mouse.hpp"
#include "ftxui-kitty/dom/node.hpp"
#include "ftxui-kitty/screen/box.hpp"
#include "ftxui-kitty/screen/color.hpp"
#include "ftxui-kitty/screen/screen.hpp"
#include "ftxui-kitty/screen/string.hpp"
#include "ftxui-kitty/util/autoreset.hpp"

namespace ftxui_org {

namespace {

constexpr int kTabWidth = 4;
constexpr int kDefaultMaxMediaRows = 16;
constexpr int kMaxAttrMediaRows = 40;

int MediaMaxRowsFor(const LinkSpan& link) {
  return link.attr_width_px > 0 ? kMaxAttrMediaRows : kDefaultMaxMediaRows;
}

// Renders a vertical slice [first_row, first_row + slice_rows) of a child
// element (kittyImage) using FTXUI's stencil intersection so inline media clips
// cleanly row-by-row at both top and bottom viewport edges.
class SlicedMediaNode final : public ftxui::Node {
 public:
  SlicedMediaNode(ftxui::Element child,
                  int cols,
                  int first_row,
                  int slice_rows,
                  int total_rows)
      : child_(std::move(child)),
        cols_(std::max(1, cols)),
        first_row_(std::max(0, first_row)),
        slice_rows_(std::max(1, slice_rows)),
        total_rows_(std::max(1, total_rows)) {}

  void ComputeRequirement() override {
    if (child_) {
      child_->ComputeRequirement();
    }
    requirement_.min_x = cols_;
    requirement_.min_y = slice_rows_;
  }

  void SetBox(ftxui::Box box) override {
    box_ = box;
    if (!child_) {
      return;
    }
    ftxui::Box child_box;
    child_box.x_min = box.x_min;
    child_box.x_max = box.x_min + cols_ - 1;
    child_box.y_min = box.y_min - first_row_;
    child_box.y_max = child_box.y_min + total_rows_ - 1;
    child_->SetBox(child_box);
  }

  void Render(ftxui::Screen& screen) override {
    if (!child_) {
      return;
    }
    const ftxui::AutoReset<ftxui::Box> stencil(
        &screen.stencil, ftxui::Box::Intersection(box_, screen.stencil));
    child_->Render(screen);
  }

 private:
  ftxui::Element child_;
  int cols_;
  int first_row_;
  int slice_rows_;
  int total_rows_;
};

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

bool IsAsciiDigit(char c) {
  return c >= '0' && c <= '9';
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

struct InlineScheduledInfo {
  int headline_line = -1;
  int planning_line = -1;
  uint32_t remove_start = 0;
  uint32_t remove_end = 0;
  std::string keyword;
  std::string timestamp;
  bool active = true;
  bool hides_whole_line = false;
};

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

struct GlyphSlice {
  uint32_t byte_start = 0;
  uint32_t byte_end = 0;
  int width = 0;
  bool is_space = false;
  bool is_tab = false;
};

using ByteRange = std::pair<uint32_t, uint32_t>;

struct StyledPiece {
  std::string text;
  HighlightKind kind = HighlightKind::Formula;
  bool inherit_line_style = false;
};

struct TextReplacement {
  uint32_t start_byte = 0;
  uint32_t end_byte = 0;
  std::string text;  // Empty conceals [start_byte, end_byte).
  HighlightKind kind = HighlightKind::Formula;
  std::vector<StyledPiece> pieces;
};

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
      return true;
    default:
      return false;
  }
}

std::vector<TextReplacement> BuildLineReplacements(
    const OrgSnapshot& snap,
    int line,
    bool conceal_links,
    bool pretty_math,
    bool decorate_headlines = false,
    bool collapse_stars = false,
    const InlineScheduledInfo* inline_sched = nullptr) {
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
    for (const auto& link : snap.links) {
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
    for (const auto& f : snap.formulas) {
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
  for (const auto& f : snap.formulas) {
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
        std::string_view(snap.source).substr(first_start, f.start_byte - first_start);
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

// Decode UTF-8 byte ranges for one source line (applying link concealments and
// inline Unicode formula replacements) so wrapped VisualRows preserve exact
// byte offsets into OrgSnapshot::source for highlight & click lookup.
std::vector<GlyphSlice> ScanLineGlyphs(
    std::string_view line,
    uint32_t line_base,
    const std::vector<TextReplacement>& replacements = {}) {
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
        out.push_back(
            {replacements[ri].start_byte, replacements[ri].end_byte, w, false, false});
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
    out.push_back({abs, abs + static_cast<uint32_t>(len), w, cp == " ", false});
    col += w;
    i += len;
  }
  return out;
}

enum class BlockLineRole {
  None,
  CodeOrOther,
  Quote,
  Center,
};

BlockLineRole ClassifyBlockContentLine(const OrgSnapshot& snap, int line) {
  for (const auto& blk : snap.blocks) {
    if (line >= blk.content_start_line && line <= blk.content_end_line) {
      if (blk.block_type == "quote" || blk.block_type == "verse") {
        return BlockLineRole::Quote;
      }
      if (blk.block_type == "center") {
        return BlockLineRole::Center;
      }
      return BlockLineRole::CodeOrOther;
    }
  }
  return BlockLineRole::None;
}

bool IsHrLine(const OrgSnapshot& snap, int line) {
  return std::binary_search(snap.hr_lines.begin(), snap.hr_lines.end(), line);
}

struct CookieMatch {
  uint32_t start_byte = 0;
  uint32_t end_byte = 0;
  bool is_percent = false;
};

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
  for (char c : raw) {
    if (c == '\t') {
      const int spaces = kTabWidth - (col % kTabWidth);
      out.append(static_cast<size_t>(spaces), ' ');
      col += spaces;
    } else {
      out.push_back(c);
      if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) {
        ++col;
      }
    }
  }
  return out;
}

ftxui::Element ApplyHighlight(ftxui::Element el, HighlightKind kind) {
  using namespace ftxui;
  switch (kind) {
    case HighlightKind::Headline1:
      return std::move(el) | bold | color(Color::CyanLight);
    case HighlightKind::Headline2:
      return std::move(el) | bold | color(Color::BlueLight);
    case HighlightKind::Headline3:
      return std::move(el) | bold | color(Color::GreenLight);
    case HighlightKind::Headline4:
      return std::move(el) | bold | color(Color::YellowLight);
    case HighlightKind::Tag:
    case HighlightKind::Directive:
    case HighlightKind::DrawerDelim:
    case HighlightKind::PropertyValue:
    case HighlightKind::BlockDelim:
    case HighlightKind::Table:
      return std::move(el) | dim;
    case HighlightKind::PropertyKey:
      return std::move(el) | dim | color(Color::GrayLight);
    case HighlightKind::ThinkingBody:
      return std::move(el) | dim | italic;
    case HighlightKind::CodeBody:
      return std::move(el) | color(Color::GrayLight);
    case HighlightKind::CodeKeyword:
      return std::move(el) | color(Color::MagentaLight);
    case HighlightKind::CodeType:
      return std::move(el) | color(Color::Cyan);
    case HighlightKind::CodeFunction:
      return std::move(el) | color(Color::BlueLight);
    case HighlightKind::CodeString:
      return std::move(el) | color(Color::Green);
    case HighlightKind::CodeNumber:
      return std::move(el) | color(Color::Yellow);
    case HighlightKind::CodeConstant:
      return std::move(el) | color(Color::YellowLight);
    case HighlightKind::CodeComment:
      return std::move(el) | dim | italic;
    case HighlightKind::CodeProperty:
      return std::move(el) | color(Color::CyanLight);
    case HighlightKind::CodeOperator:
      return std::move(el) | color(Color::GrayLight);
    case HighlightKind::CodeTag:
      return std::move(el) | color(Color::BlueLight);
    case HighlightKind::CodeAttr:
      return std::move(el) | color(Color::YellowLight);
    case HighlightKind::DiffAdd:
      return std::move(el) | color(Color::Green);
    case HighlightKind::DiffDel:
      return std::move(el) | color(Color::Red);
    case HighlightKind::DiffHunk:
      return std::move(el) | color(Color::Cyan);
    case HighlightKind::DiffHeader:
      return std::move(el) | bold | dim;
    case HighlightKind::Link:
      return std::move(el) | underlined | color(Color::Cyan);
    case HighlightKind::Checkbox:
      return std::move(el) | bold | color(Color::YellowLight);
    case HighlightKind::Bold:
      return std::move(el) | bold;
    case HighlightKind::Italic:
      return std::move(el) | italic;
    case HighlightKind::Underline:
      return std::move(el) | underlined;
    case HighlightKind::CodeInline:
      return std::move(el) | color(Color::YellowLight);
    case HighlightKind::Strike:
      return std::move(el) | strikethrough | dim;
    case HighlightKind::Bullet:
      return std::move(el) | color(Color::GrayLight);
    case HighlightKind::Comment:
      return std::move(el) | dim | italic | color(Color::RGB(122, 130, 142));
    case HighlightKind::QuoteBody:
      return std::move(el) | italic | color(Color::RGB(190, 200, 214));
    case HighlightKind::CenterBody:
      return std::move(el) | color(Color::RGB(215, 222, 232));
    case HighlightKind::DescTerm:
      return std::move(el) | bold | color(Color::White);
    case HighlightKind::RoleUser:
      return std::move(el) | bold | color(Color::RGB(52, 211, 153));
    case HighlightKind::RoleAssistant:
      return std::move(el) | bold | color(Color::RGB(192, 132, 252));
    case HighlightKind::RoleSystem:
      return std::move(el) | bold | color(Color::RGB(148, 163, 184));
    case HighlightKind::RoleMerge:
      return std::move(el) | bold | color(Color::RGB(244, 114, 182));
    case HighlightKind::RoleStep:
      return std::move(el) | bold | color(Color::RGB(129, 140, 248));
    case HighlightKind::RoleTool:
      return std::move(el) | bold | color(Color::RGB(251, 146, 60));
    case HighlightKind::RoleSummary:
      return std::move(el) | bold | color(Color::RGB(250, 204, 21));
    case HighlightKind::TodoKeyword:
      return std::move(el) | bold | color(Color::RGB(248, 113, 113));
    case HighlightKind::DoneKeyword:
      return std::move(el) | bold | color(Color::RGB(134, 239, 172));
    case HighlightKind::StatusThinking:
      return std::move(el) | bold | color(Color::RGB(251, 191, 36));
    case HighlightKind::StatusStreaming:
      return std::move(el) | bold | color(Color::RGB(56, 189, 248));
    case HighlightKind::StatusRunning:
      return std::move(el) | bold | color(Color::RGB(45, 212, 191));
    case HighlightKind::StatusWaiting:
      return std::move(el) | bold | color(Color::RGB(253, 186, 116));
    case HighlightKind::PriorityA:
      return std::move(el) | bold | color(Color::RedLight);
    case HighlightKind::PriorityB:
      return std::move(el) | bold | color(Color::YellowLight);
    case HighlightKind::PriorityC:
      return std::move(el) | color(Color::Cyan);
    case HighlightKind::TimestampActive:
      return std::move(el) | color(Color::RGB(125, 211, 252));
    case HighlightKind::TimestampInactive:
      return std::move(el) | dim | color(Color::RGB(148, 163, 184));
    case HighlightKind::PlanningKeyword:
      return std::move(el) | bold | dim | color(Color::MagentaLight);
    case HighlightKind::Cookie:
      return std::move(el) | bold | color(Color::RGB(167, 139, 250));
    case HighlightKind::Formula:
      return std::move(el) | color(Color::RGB(244, 184, 228));
  }
  return el;
}

int Priority(HighlightKind kind) {
  switch (kind) {
    case HighlightKind::CodeProperty:
      return 4;
    case HighlightKind::Link:
    case HighlightKind::Checkbox:
    case HighlightKind::RoleUser:
    case HighlightKind::RoleAssistant:
    case HighlightKind::RoleSystem:
    case HighlightKind::RoleMerge:
    case HighlightKind::RoleStep:
    case HighlightKind::RoleTool:
    case HighlightKind::RoleSummary:
    case HighlightKind::TodoKeyword:
    case HighlightKind::DoneKeyword:
    case HighlightKind::StatusThinking:
    case HighlightKind::StatusStreaming:
    case HighlightKind::StatusRunning:
    case HighlightKind::StatusWaiting:
    case HighlightKind::PriorityA:
    case HighlightKind::PriorityB:
    case HighlightKind::PriorityC:
    case HighlightKind::Cookie:
    case HighlightKind::CodeComment:
    case HighlightKind::CodeString:
      return 3;
    case HighlightKind::Bold:
    case HighlightKind::Italic:
    case HighlightKind::Underline:
    case HighlightKind::CodeInline:
    case HighlightKind::Strike:
    case HighlightKind::DescTerm:
    case HighlightKind::TimestampActive:
    case HighlightKind::TimestampInactive:
    case HighlightKind::PlanningKeyword:
    case HighlightKind::Formula:
    case HighlightKind::Tag:
    case HighlightKind::Bullet:
    case HighlightKind::Table:
    case HighlightKind::PropertyKey:
    case HighlightKind::CodeKeyword:
    case HighlightKind::CodeType:
    case HighlightKind::CodeFunction:
    case HighlightKind::CodeNumber:
    case HighlightKind::CodeConstant:
    case HighlightKind::CodeOperator:
    case HighlightKind::CodeTag:
    case HighlightKind::CodeAttr:
      return 2;
    default:
      return 1;
  }
}

constexpr int8_t kSelectionKind = 125;
constexpr int8_t kCaretKind = 126;
constexpr int8_t kActiveLinkKind = 127;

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

ftxui::Color GuideColorForLevel(int level) {
  switch ((std::max(1, level) - 1) % 4) {
    case 0:
      return ftxui::Color::CyanLight;
    case 1:
      return ftxui::Color::BlueLight;
    case 2:
      return ftxui::Color::GreenLight;
    default:
      return ftxui::Color::YellowLight;
  }
}

void AppendIndentGuides(ftxui::Elements& parts,
                        int guide_levels,
                        int indent_step,
                        uint64_t readonly_mask,
                        int level_offset) {
  if (guide_levels <= 0 || indent_step <= 0) {
    return;
  }
  const std::string unit =
      "┃" + std::string(static_cast<size_t>(indent_step - 1), ' ');
  for (int level = 1; level <= guide_levels; ++level) {
    const int abs_level = level_offset + level;
    const bool ro = (abs_level - 1 < 64) &&
                    ((readonly_mask & (uint64_t{1} << (abs_level - 1))) != 0);
    const ftxui::Color col =
        ro ? ftxui::Color::RGB(140, 146, 158) : GuideColorForLevel(abs_level);
    parts.push_back(ftxui::text(unit) | ftxui::bold | ftxui::color(col));
  }
}

ftxui::Element RenderIndentPrefix(int guide_levels,
                                  int indent_step,
                                  uint64_t readonly_mask,
                                  int level_offset) {
  ftxui::Elements parts;
  parts.reserve(static_cast<size_t>(std::max(0, guide_levels)));
  AppendIndentGuides(parts, guide_levels, indent_step, readonly_mask,
                     level_offset);
  return ftxui::hbox(std::move(parts));
}

void AppendRawStyledByteSlice(
    const OrgSnapshot& snap,
    uint32_t slice_start,
    uint32_t slice_end,
    size_t first_hl_idx,
    const LinkSpan* active_link,
    const LinkSpan* hovered_link,
    std::optional<uint32_t> caret_byte,
    std::optional<std::pair<uint32_t, uint32_t>> selection,
    bool pretty_table_chars,
    bool is_table_separator,
    ftxui::Elements& parts,
    int& col) {
  using namespace ftxui;
  if (slice_end <= slice_start) {
    return;
  }
  const Color sel_bg = Color::RGB(52, 86, 128);
  const uint32_t len = slice_end - slice_start;
  std::vector<int8_t> kind_per_byte(len, -1);
  std::vector<int8_t> prio_per_byte(len, 0);
  for (size_t i = first_hl_idx; i < snap.highlights.size(); ++i) {
    const auto& hl = snap.highlights[i];
    if (hl.start_byte >= slice_end) {
      break;
    }
    if (hl.end_byte <= slice_start) {
      continue;
    }
    const uint32_t a = std::max(hl.start_byte, slice_start) - slice_start;
    const uint32_t b = std::min(hl.end_byte, slice_end) - slice_start;
    const int8_t p = static_cast<int8_t>(Priority(hl.kind));
    const int8_t k = static_cast<int8_t>(hl.kind);
    for (uint32_t x = a; x < b; ++x) {
      if (p >= prio_per_byte[x]) {
        prio_per_byte[x] = p;
        kind_per_byte[x] = k;
      }
    }
  }
  if (active_link && active_link->end_byte > slice_start &&
      active_link->start_byte < slice_end) {
    const uint32_t a =
        std::max(active_link->start_byte, slice_start) - slice_start;
    const uint32_t b =
        std::min(active_link->end_byte, slice_end) - slice_start;
    for (uint32_t x = a; x < b; ++x) {
      kind_per_byte[x] = kActiveLinkKind;
    }
  }
  if (hovered_link && hovered_link->end_byte > slice_start &&
      hovered_link->start_byte < slice_end) {
    const uint32_t a =
        std::max(hovered_link->start_byte, slice_start) - slice_start;
    const uint32_t b =
        std::min(hovered_link->end_byte, slice_end) - slice_start;
    for (uint32_t x = a; x < b; ++x) {
      kind_per_byte[x] = kActiveLinkKind;
    }
  }
  if (selection.has_value() && selection->second > slice_start &&
      selection->first < slice_end) {
    const uint32_t a =
        std::max(selection->first, slice_start) - slice_start;
    const uint32_t b =
        std::min(selection->second, slice_end) - slice_start;
    for (uint32_t x = a; x < b; ++x) {
      kind_per_byte[x] = kSelectionKind;
    }
  }
  if (caret_byte.has_value() && *caret_byte >= slice_start &&
      *caret_byte < slice_end) {
    const uint32_t cb_start = *caret_byte - slice_start;
    const uint32_t cb_end =
        NextUtf8Offset(snap.source, *caret_byte, slice_end) - slice_start;
    for (uint32_t x = cb_start; x < cb_end; ++x) {
      kind_per_byte[x] = kCaretKind;
    }
  }

  uint32_t pos = 0;
  while (pos < len) {
    const int8_t k = kind_per_byte[pos];
    uint32_t end = pos + 1;
    while (end < len && kind_per_byte[end] == k) {
      ++end;
    }
    const std::string_view raw =
        std::string_view(snap.source).substr(slice_start + pos, end - pos);
    std::string expanded = ExpandSliceTabs(raw, col);
    if (pretty_table_chars &&
        (is_table_separator || k == static_cast<int8_t>(HighlightKind::Table))) {
      expanded = StylizeTableChars(expanded, is_table_separator);
    }
    col += ftxui::string_width(expanded);
    Element seg = text(std::move(expanded));
    if (k == kCaretKind) {
      seg = std::move(seg) | inverted;
    } else if (k == kSelectionKind) {
      seg = std::move(seg) | bgcolor(sel_bg) | color(Color::White);
    } else if (k == kActiveLinkKind) {
      seg = std::move(seg) | bgcolor(Color::RGB(0, 180, 195)) |
            color(Color::RGB(12, 16, 22)) | bold | underlined;
    } else if (k >= 0) {
      seg = ApplyHighlight(std::move(seg), static_cast<HighlightKind>(k));
    } else if (pretty_table_chars && is_table_separator) {
      seg = std::move(seg) | dim;
    }
    parts.push_back(std::move(seg));
    pos = end;
  }
}

void AppendStyledByteSlice(
    const OrgSnapshot& snap,
    uint32_t slice_start,
    uint32_t slice_end,
    size_t first_hl_idx,
    const std::vector<TextReplacement>& replacements,
    const LinkSpan* active_link,
    const LinkSpan* hovered_link,
    std::optional<uint32_t> caret_byte,
    std::optional<std::pair<uint32_t, uint32_t>> selection,
    bool pretty_table_chars,
    bool is_table_separator,
    ftxui::Elements& parts,
    int& col) {
  uint32_t cur = slice_start;
  for (const auto& rep : replacements) {
    if (rep.start_byte >= slice_end) {
      break;
    }
    if (rep.end_byte <= cur) {
      continue;
    }
    if (rep.start_byte > cur) {
      AppendRawStyledByteSlice(snap, cur, rep.start_byte, first_hl_idx,
                               active_link, hovered_link, caret_byte, selection,
                               pretty_table_chars, is_table_separator, parts,
                               col);
    }
    if (!rep.text.empty() && rep.start_byte >= cur) {
      if (!rep.pieces.empty()) {
        for (const auto& piece : rep.pieces) {
          if (piece.text.empty()) {
            continue;
          }
          col += ftxui::string_width(piece.text);
          parts.push_back(
              piece.inherit_line_style
                  ? ftxui::text(piece.text)
                  : ApplyHighlight(ftxui::text(piece.text), piece.kind));
        }
      } else {
        col += ftxui::string_width(rep.text);
        parts.push_back(ApplyHighlight(ftxui::text(rep.text), rep.kind));
      }
    }
    cur = std::min(slice_end, rep.end_byte);
  }
  if (cur < slice_end) {
    AppendRawStyledByteSlice(snap, cur, slice_end, first_hl_idx, active_link,
                             hovered_link, caret_byte, selection,
                             pretty_table_chars, is_table_separator, parts,
                             col);
  }
}

ftxui::Element RenderStyledRow(
    const OrgSnapshot& snap,
    const VisualRow& row,
    size_t first_hl_idx,
    int row_limit,
    const std::vector<TextReplacement>& replacements,
    std::string_view media_suffix,
    int indent_step,
    int level_offset,
    const LinkSpan* active_link = nullptr,
    const LinkSpan* hovered_link = nullptr,
    std::optional<uint32_t> caret_byte = std::nullopt,
    std::optional<std::pair<uint32_t, uint32_t>> selection = std::nullopt,
    bool is_last_text_row_of_line = true) {
  using namespace ftxui;
  const Color sel_bg = Color::RGB(52, 86, 128);
  const bool nl_selected = is_last_text_row_of_line && selection.has_value() &&
                           selection->first <= row.byte_end &&
                           selection->second > row.byte_end;
  Elements parts;
  AppendIndentGuides(parts, row.guide_levels, indent_step,
                     row.guide_readonly_mask, level_offset);
  if (row.is_hr) {
    parts.push_back(text(RepeatUtf8("─", std::max(1, row_limit))) | dim);
    parts.push_back(filler());
    return hbox(std::move(parts));
  }
  if (row.is_quote && row_limit > 4) {
    parts.push_back(text("▎ ") | dim | color(Color::Cyan));
  }
  if (row.left_pad_cols > 0) {
    parts.push_back(text(std::string(static_cast<size_t>(row.left_pad_cols), ' ')));
  }
  if (row.byte_end <= row.byte_start) {
    if (caret_byte.has_value()) {
      parts.push_back(text(" ") | inverted);
    } else if (nl_selected) {
      parts.push_back(text(" ") | bgcolor(sel_bg));
    } else if (row.is_folded) {
      parts.push_back(text("...") | dim);
    } else if (parts.empty()) {
      // Ensure blank unindented rows keep height 1 inside vbox.
      parts.push_back(text(""));
    }
    parts.push_back(filler());
    return hbox(std::move(parts));
  }
  int col = 0;
  AppendStyledByteSlice(snap, row.byte_start, row.byte_end, first_hl_idx,
                        replacements, active_link, hovered_link, caret_byte,
                        selection, row.pretty_table_chars,
                        row.is_table_separator, parts, col);
  const bool caret_at_eol =
      caret_byte.has_value() && *caret_byte == row.byte_end;
  if (caret_at_eol) {
    parts.push_back(text(" ") | inverted);
  } else if (nl_selected) {
    parts.push_back(text(" ") | bgcolor(sel_bg));
  }
  if (row.is_folded) {
    parts.push_back(text("...") | dim);
  }
  if (!media_suffix.empty()) {
    parts.push_back(text(std::string(media_suffix)) | dim);
  }
  // Keep styled segments (e.g. underlined links, strikethrough) at their own
  // text width even when the row is stretched via xflex for full-width focus bg.
  parts.push_back(filler());
  return hbox(std::move(parts));
}

VisualRow MakeTextRow(int source_line,
                      uint32_t byte_start,
                      uint32_t byte_end,
                      bool continuation,
                      bool is_fold_header,
                      bool is_folded,
                      int guide_levels = 0,
                      int indent_cols = 0,
                      uint64_t guide_readonly_mask = 0) {
  VisualRow r;
  r.source_line = source_line;
  r.byte_start = byte_start;
  r.byte_end = byte_end;
  r.continuation = continuation;
  r.is_fold_header = is_fold_header;
  r.is_folded = is_folded;
  r.guide_levels = guide_levels;
  r.guide_readonly_mask = guide_readonly_mask;
  r.indent_cols = indent_cols;
  return r;
}

}  // namespace

OrgViewModel::OrgViewModel(OrgViewOptions options) : options_(options) {
  syntax_.Parse("");
}

void OrgViewModel::SetSource(std::string source, bool apply_default_folds) {
  syntax_.Parse(std::move(source));
  folded_lines_.clear();
  body_folded_lines_.clear();
  highlighted_lines_.clear();
  folded_media_lines_.clear();
  readonly_headline_lines_.clear();
  indent_base_level_ = 1;
  global_fold_stage_ = 0;
  cursor_line_ = 0;
  cursor_visual_ = 0;
  selected_link_line_ = -1;
  selected_link_idx_ = 0;
  ClearHoveredLink();
  scroll_y_ = 0;
  pin_cursor_ = true;
  editing_ = false;
  edit_start_ = 0;
  edit_end_ = 0;
  edit_caret_ = 0;
  edit_anchor_.reset();
  edit_preferred_col_ = -1;
  ClearEditHistory();
  if (apply_default_folds) {
    ApplyDefaultFolds();
  }
  layout_dirty_ = true;
}

void OrgViewModel::SetMediaHooks(MediaHooks hooks) {
  media_hooks_ = std::move(hooks);
  last_visible_media_.clear();
  layout_dirty_ = true;
}

void OrgViewModel::SetReadonlyHeadlineLines(std::unordered_set<int> lines) {
  readonly_headline_lines_ = std::move(lines);
  layout_dirty_ = true;
}

void OrgViewModel::SetBodyFoldedLines(std::unordered_set<int> lines) {
  body_folded_lines_ = std::move(lines);
  layout_dirty_ = true;
}

void OrgViewModel::ClearBodyFoldedLines() {
  if (!body_folded_lines_.empty()) {
    body_folded_lines_.clear();
    layout_dirty_ = true;
  }
}

bool OrgViewModel::IsLineBodyFolded(int source_line) const {
  return body_folded_lines_.contains(source_line) &&
         !folded_lines_.contains(source_line) &&
         SectionBodyHideRange(source_line).has_value();
}

void OrgViewModel::SetHighlightedLines(std::unordered_set<int> lines) {
  highlighted_lines_ = std::move(lines);
}

void OrgViewModel::ClearHighlightedLines() {
  highlighted_lines_.clear();
}

void OrgViewModel::SetIndentBaseLevel(int base_level) {
  const int clamped = std::max(1, base_level);
  if (indent_base_level_ != clamped) {
    indent_base_level_ = clamped;
    layout_dirty_ = true;
  }
}

void OrgViewModel::SetInlineMediaEnabled(bool enabled) {
  if (inline_media_enabled_ == enabled) {
    return;
  }
  inline_media_enabled_ = enabled;
  layout_dirty_ = true;
  if (!enabled && media_hooks_.on_visible_changed &&
      !last_visible_media_.empty()) {
    last_visible_media_.clear();
    media_hooks_.on_visible_changed(last_visible_media_);
  }
}

std::optional<LinkSpan> OrgViewModel::MediaLinkAtLine(int source_line) const {
  if (!media_hooks_.is_media_link) {
    return std::nullopt;
  }
  for (const auto& link : syntax_.Snapshot().links) {
    if (link.line == source_line && link.kind == LinkKind::File &&
        media_hooks_.is_media_link(link)) {
      return link;
    }
  }
  return std::nullopt;
}

bool OrgViewModel::IsAnimatedMediaAtLine(int source_line, int width) const {
  if (!inline_media_enabled_ || !media_hooks_.resolve ||
      folded_media_lines_.contains(source_line)) {
    return false;
  }
  const auto link = MediaLinkAtLine(source_line);
  if (!link.has_value()) {
    return false;
  }
  int indent_cols = 0;
  for (const auto& r : rows_) {
    if (r.source_line == source_line) {
      indent_cols = r.indent_cols;
      break;
    }
  }
  const ResolvedMedia res = media_hooks_.resolve(
      *link, std::max(1, width - indent_cols), MediaMaxRowsFor(*link));
  return res.is_animated && res.image != nullptr;
}

bool OrgViewModel::ToggleMediaFoldAtLine(int source_line) {
  if (!MediaLinkAtLine(source_line).has_value()) {
    return false;
  }
  if (!folded_media_lines_.erase(source_line)) {
    folded_media_lines_.insert(source_line);
  }
  layout_dirty_ = true;
  pin_cursor_ = true;
  return true;
}

bool OrgViewModel::TogglePlayMediaAtCursor() {
  if (!inline_media_enabled_ || !media_hooks_.on_toggle_play ||
      folded_media_lines_.contains(cursor_line_)) {
    return false;
  }
  const auto link = MediaLinkAtLine(cursor_line_);
  if (!link.has_value()) {
    return false;
  }
  media_hooks_.on_toggle_play(*link);
  return true;
}

bool OrgViewModel::ToggleMuteMediaAtCursor() {
  if (!inline_media_enabled_ || !media_hooks_.on_toggle_mute ||
      folded_media_lines_.contains(cursor_line_)) {
    return false;
  }
  const auto link = MediaLinkAtLine(cursor_line_);
  if (!link.has_value()) {
    return false;
  }
  media_hooks_.on_toggle_mute(*link);
  return true;
}

bool OrgViewModel::SeekMediaAtCursor(double delta_seconds) {
  if (!inline_media_enabled_ || !media_hooks_.on_seek ||
      folded_media_lines_.contains(cursor_line_)) {
    return false;
  }
  const auto link = MediaLinkAtLine(cursor_line_);
  if (!link.has_value()) {
    return false;
  }
  media_hooks_.on_seek(*link, delta_seconds);
  return true;
}

void OrgViewModel::ReplaceRange(uint32_t start_byte,
                                uint32_t old_end_byte,
                                std::string_view replacement) {
  const auto& before = syntax_.Snapshot();
  const uint32_t sz = static_cast<uint32_t>(before.source.size());
  const uint32_t s = std::min(start_byte, sz);
  const uint32_t e = std::clamp(old_end_byte, s, sz);
  const int edit_line = LineForByte(s);
  const bool at_line_start =
      edit_line >= 0 &&
      edit_line < static_cast<int>(before.line_starts.size()) &&
      before.line_starts[static_cast<size_t>(edit_line)] == s;
  const int old_nl = static_cast<int>(
      std::count(before.source.begin() + static_cast<std::ptrdiff_t>(s),
                 before.source.begin() + static_cast<std::ptrdiff_t>(e), '\n'));
  const int new_nl =
      static_cast<int>(std::count(replacement.begin(), replacement.end(), '\n'));
  const bool is_replace = (s < e);
  const int old_end_line = is_replace ? LineForByte(e - 1) : edit_line;
  const bool replacement_empty = replacement.empty();
  const int line_delta = new_nl - old_nl;
  ShiftLineSetForRange(folded_lines_, edit_line, old_end_line, is_replace,
                       at_line_start, replacement_empty, line_delta);
  ShiftLineSetForRange(body_folded_lines_, edit_line, old_end_line, is_replace,
                       at_line_start, replacement_empty, line_delta);
  ShiftLineSetForRange(highlighted_lines_, edit_line, old_end_line, is_replace,
                       at_line_start, replacement_empty, line_delta);
  ShiftLineSetForRange(folded_media_lines_, edit_line, old_end_line, is_replace,
                       at_line_start, replacement_empty, line_delta);
  ShiftLineSetForRange(readonly_headline_lines_, edit_line, old_end_line,
                       is_replace, at_line_start, replacement_empty,
                       line_delta);
  const int shift_after = is_replace ? old_end_line : edit_line;
  if (selected_link_line_ > shift_after && line_delta != 0) {
    selected_link_line_ += line_delta;
  }
  ClearHoveredLink();
  syntax_.ReplaceRange(s, e, replacement);
  if (is_replace) {
    const int prune_end = std::max(edit_line, old_end_line + line_delta);
    auto prune_invalid = [&](std::unordered_set<int>& set) {
      for (auto it = set.begin(); it != set.end();) {
        if (*it >= edit_line && *it <= prune_end && !FindFoldStartingAt(*it)) {
          it = set.erase(it);
        } else {
          ++it;
        }
      }
    };
    prune_invalid(folded_lines_);
    prune_invalid(body_folded_lines_);
  }
  const int max_line = std::max(0, syntax_.Snapshot().LineCount() - 1);
  if (cursor_line_ > shift_after && line_delta != 0) {
    cursor_line_ += line_delta;
  }
  cursor_line_ = std::clamp(cursor_line_, 0, max_line);
  layout_dirty_ = true;
}

void OrgViewModel::ApplyDefaultFolds() {
  for (const auto& f : syntax_.Snapshot().folds) {
    if (f.kind == FoldKind::PropertyDrawer &&
        options_.collapse_properties_by_default) {
      folded_lines_.insert(f.start_line);
    } else if (f.kind == FoldKind::Drawer) {
      const bool is_thinking = EqualsIgnoreCaseAscii(f.name, "THINKING");
      if ((is_thinking && options_.collapse_thinking_by_default) ||
          (!is_thinking && options_.collapse_extra_drawers_by_default)) {
        folded_lines_.insert(f.start_line);
      }
    }
  }
}

const FoldRegion* OrgViewModel::FindFoldStartingAt(int source_line) const {
  const auto& folds = syntax_.Snapshot().folds;
  for (const auto& f : folds) {
    if (f.start_line == source_line) {
      return &f;
    }
    if (f.start_line > source_line) {
      break;
    }
  }
  return nullptr;
}

std::optional<std::pair<int, int>> OrgViewModel::SectionBodyHideRange(
    int start_line) const {
  const FoldRegion* f = FindFoldStartingAt(start_line);
  if (!f || f->kind != FoldKind::Section) {
    return std::nullopt;
  }
  const auto& heads = syntax_.Snapshot().headline_lines;
  const auto it = std::upper_bound(heads.begin(), heads.end(), start_line);
  if (it == heads.end() || *it > f->end_line) {
    return std::nullopt;
  }
  const int lo = start_line + 1;
  const int hi = *it - 1;
  if (hi < lo) {
    return std::nullopt;
  }
  return std::make_pair(lo, hi);
}

std::vector<int> OrgViewModel::BuildHiddenMask() const {
  const auto& snap = syntax_.Snapshot();
  const int n = snap.LineCount();
  std::vector<int> diff(static_cast<size_t>(n + 1), 0);
  for (const auto& f : snap.folds) {
    if (!folded_lines_.contains(f.start_line)) {
      continue;
    }
    const int lo = std::clamp(f.start_line + 1, 0, n);
    const int hi = std::clamp(f.end_line + 1, 0, n);
    if (hi > lo) {
      diff[static_cast<size_t>(lo)] += 1;
      diff[static_cast<size_t>(hi)] -= 1;
    }
  }
  for (int start_line : body_folded_lines_) {
    if (folded_lines_.contains(start_line)) {
      continue;
    }
    if (const auto range = SectionBodyHideRange(start_line)) {
      const int lo = std::clamp(range->first, 0, n);
      const int hi = std::clamp(range->second + 1, 0, n);
      if (hi > lo) {
        diff[static_cast<size_t>(lo)] += 1;
        diff[static_cast<size_t>(hi)] -= 1;
      }
    }
  }
  if (options_.inline_scheduled) {
    for (int hl : snap.headline_lines) {
      if (const auto sched = FindScheduledForHeadline(snap, hl);
          sched && sched->hides_whole_line &&
          IsInlineScheduledActive(sched->headline_line, sched->planning_line)) {
        const int pl = sched->planning_line;
        if (pl >= 0 && pl < n) {
          diff[static_cast<size_t>(pl)] += 1;
          diff[static_cast<size_t>(pl + 1)] -= 1;
        }
      }
    }
  }
  std::vector<int> hidden(static_cast<size_t>(n), 0);
  int depth = 0;
  for (int i = 0; i < n; ++i) {
    depth += diff[static_cast<size_t>(i)];
    hidden[static_cast<size_t>(i)] = depth > 0 ? 1 : 0;
  }
  return hidden;
}

bool OrgViewModel::IsLineHidden(int source_line) const {
  for (const auto& f : syntax_.Snapshot().folds) {
    if (f.start_line < source_line && source_line <= f.end_line &&
        folded_lines_.contains(f.start_line)) {
      return true;
    }
  }
  for (int start_line : body_folded_lines_) {
    if (folded_lines_.contains(start_line)) {
      continue;
    }
    if (const auto range = SectionBodyHideRange(start_line)) {
      if (source_line >= range->first && source_line <= range->second) {
        return true;
      }
    }
  }
  if (options_.inline_scheduled) {
    if (const auto sched =
            FindScheduledForPlanningLine(syntax_.Snapshot(), source_line);
        sched && sched->hides_whole_line &&
        IsInlineScheduledActive(sched->headline_line, sched->planning_line)) {
      return true;
    }
  }
  return false;
}

bool OrgViewModel::LineOverlapsEdit(int source_line) const {
  if (!editing_) {
    return false;
  }
  const auto& snap = syntax_.Snapshot();
  if (source_line < 0 || source_line >= snap.LineCount()) {
    return false;
  }
  const uint32_t base = snap.line_starts[static_cast<size_t>(source_line)];
  const uint32_t end = snap.line_ends[static_cast<size_t>(source_line)];
  return base <= edit_end_ && end >= edit_start_;
}

bool OrgViewModel::ShouldConcealLine(int source_line) const {
  return options_.descriptive_links && !LineOverlapsEdit(source_line);
}

bool OrgViewModel::ShouldRenderMathOnLine(int source_line) const {
  return options_.pretty_math && !LineOverlapsEdit(source_line);
}

bool OrgViewModel::ShouldDecorateHeadlineOnLine(int source_line) const {
  return options_.pretty_headline_badges && !LineOverlapsEdit(source_line);
}

bool OrgViewModel::ShouldCollapseHeadlineStarsOnLine(int source_line) const {
  return options_.org_indent && options_.collapse_headline_stars &&
         !LineOverlapsEdit(source_line);
}

bool OrgViewModel::IsInlineScheduledActive(int headline_line,
                                           int planning_line) const {
  return options_.inline_scheduled && !LineOverlapsEdit(headline_line) &&
         !LineOverlapsEdit(planning_line);
}

void OrgViewModel::EnsureLayout(int width) {
  const int limit = std::max(1, width);
  const bool editing_toggled = (editing_ != last_layout_editing_);
  if (!layout_dirty_ && layout_width_ == limit && !editing_toggled) {
    return;
  }
  layout_dirty_ = false;
  layout_width_ = limit;
  last_layout_editing_ = editing_;
  rows_.clear();
  table_rows_.clear();
  math_lines_.clear();

  const auto& snap = syntax_.Snapshot();
  const int line_count = snap.LineCount();
  const auto hidden = BuildHiddenMask();
  const int step = options_.org_indent ? std::max(0, options_.indent_step) : 0;
  const int max_levels = step > 0 ? std::max(0, (limit - 16) / step) : 0;
  std::vector<int> heading_level(static_cast<size_t>(line_count), 0);
  if (step > 0) {
    for (int hl : snap.headline_lines) {
      if (hl >= 0 && hl < line_count) {
        const std::string_view line_text = snap.LineText(hl);
        int stars = 0;
        while (stars < static_cast<int>(line_text.size()) &&
               line_text[static_cast<size_t>(stars)] == '*') {
          ++stars;
        }
        heading_level[static_cast<size_t>(hl)] = stars;
      }
    }
  }
  int cur_level = 0;
  uint64_t active_ro_mask = 0;

  auto emit_media_rows = [&](int line, uint32_t end, bool is_folded, int guides,
                             int indent_cols, uint64_t ro_mask,
                             int row_limit) {
    if (!inline_media_enabled_ || !media_hooks_.resolve || is_folded ||
        folded_media_lines_.contains(line)) {
      return;
    }
    if (const auto mlink = MediaLinkAtLine(line)) {
      const ResolvedMedia res =
          media_hooks_.resolve(*mlink, row_limit, MediaMaxRowsFor(*mlink));
      if (res.image && res.rows > 0 && res.cols > 0) {
        for (int mr = 0; mr < res.rows; ++mr) {
          VisualRow mrow;
          mrow.source_line = line;
          mrow.byte_start = end;
          mrow.byte_end = end;
          mrow.continuation = true;
          mrow.guide_levels = guides;
          mrow.guide_readonly_mask = ro_mask;
          mrow.indent_cols = indent_cols;
          mrow.media_row = mr;
          mrow.media_total = res.rows;
          mrow.media_cols = res.cols;
          mrow.media_key = mlink->target;
          rows_.push_back(std::move(mrow));
        }
      }
    }
  };

  for (int line = 0; line < line_count; ++line) {
    if (hidden[static_cast<size_t>(line)]) {
      continue;
    }
    const uint32_t base = snap.line_starts[static_cast<size_t>(line)];
    const uint32_t end = snap.line_ends[static_cast<size_t>(line)];
    const FoldRegion* fold = FindFoldStartingAt(line);
    const bool is_header = (fold != nullptr);
    const bool is_folded =
        is_header && (folded_lines_.contains(line) ||
                      (body_folded_lines_.contains(line) &&
                       SectionBodyHideRange(line).has_value()));
    const int hl_level = heading_level[static_cast<size_t>(line)];
    const bool in_edit_range = LineOverlapsEdit(line);

    int raw_guides = cur_level;
    if (hl_level > 0) {
      cur_level = hl_level;
      raw_guides = hl_level - 1;
      const int bit = hl_level - 1;
      if (bit < 64) {
        active_ro_mask &= (uint64_t{1} << bit) - 1;
        if (readonly_headline_lines_.contains(line)) {
          active_ro_mask |= (uint64_t{1} << bit);
        }
      }
    } else if (end <= base && !in_edit_range && raw_guides > 0 && step > 0) {
      int next_vis = line + 1;
      while (next_vis < line_count &&
             (hidden[static_cast<size_t>(next_vis)] ||
              snap.line_ends[static_cast<size_t>(next_vis)] <=
                  snap.line_starts[static_cast<size_t>(next_vis)])) {
        ++next_vis;
      }
      if (next_vis >= line_count) {
        raw_guides = 0;
      } else if (heading_level[static_cast<size_t>(next_vis)] > 0) {
        raw_guides = std::min(
            raw_guides, heading_level[static_cast<size_t>(next_vis)] - 1);
      }
    }
    const int shifted = std::max(0, raw_guides - (indent_base_level_ - 1));
    const int guides = step > 0 ? std::clamp(shifted, 0, max_levels) : 0;
    const int indent_cols = guides * step;
    const int row_limit = std::max(1, limit - indent_cols);
    const BlockLineRole blk_role =
        in_edit_range ? BlockLineRole::None
                      : ClassifyBlockContentLine(snap, line);

    if (end <= base) {
      VisualRow empty = MakeTextRow(line, base, base, false, is_header,
                                    is_folded, guides, indent_cols,
                                    active_ro_mask);
      empty.is_quote = (blk_role == BlockLineRole::Quote);
      rows_.push_back(std::move(empty));
      continue;
    }

    if (!in_edit_range && IsHrLine(snap, line)) {
      VisualRow hr_row = MakeTextRow(line, base, end, false, is_header,
                                     is_folded, guides, indent_cols,
                                     active_ro_mask);
      hr_row.is_hr = true;
      rows_.push_back(std::move(hr_row));
      continue;
    }

    if (ShouldRenderMathOnLine(line) && !is_folded &&
        blk_role == BlockLineRole::None) {
      if (const FormulaSpan* df = FindStandaloneDisplayFormulaAt(snap, line)) {
        bool span_ok = true;
        for (int fl = df->line; fl <= df->end_line; ++fl) {
          if (LineOverlapsEdit(fl) ||
              (fl > df->line && hidden[static_cast<size_t>(fl)])) {
            span_ok = false;
            break;
          }
        }
        if (span_ok) {
          std::vector<std::string> rendered = RenderLatexBlock(df->tex);
          int max_w = 0;
          for (const auto& ml : rendered) {
            max_w = std::max(max_w, ftxui::string_width(ml));
          }
          if (!rendered.empty() && max_w > 0 && max_w <= row_limit) {
            const int pad = (row_limit >= max_w + 2) ? 2 : 0;
            const uint32_t span_end =
                snap.line_ends[static_cast<size_t>(df->end_line)];
            for (size_t mi = 0; mi < rendered.size(); ++mi) {
              const int idx = static_cast<int>(math_lines_.size());
              math_lines_.push_back(std::move(rendered[mi]));
              VisualRow mrow = MakeTextRow(df->line, base, span_end, mi > 0,
                                           false, false, guides, indent_cols,
                                           active_ro_mask);
              mrow.math_line_idx = idx;
              mrow.left_pad_cols = pad;
              rows_.push_back(std::move(mrow));
            }
            line = df->end_line;
            continue;
          }
        }
      }
    }

    const std::string_view line_sv = snap.LineText(line);
    const bool table_line = options_.pretty_tables && !in_edit_range &&
                            hl_level == 0 && !is_folded &&
                            blk_role == BlockLineRole::None &&
                            IsOrgTableLine(line_sv);
    if (table_line) {
      struct ParsedRow {
        int line = 0;
        bool is_sep = false;
        std::vector<ByteRange> cells;
        std::vector<int> widths;
      };
      std::vector<ParsedRow> run;
      int min_lead = LeadingIndentCols(line_sv);
      size_t num_cols = 0;
      int scan = line;
      while (scan < line_count && !hidden[static_cast<size_t>(scan)] &&
             heading_level[static_cast<size_t>(scan)] == 0 &&
             !LineOverlapsEdit(scan) &&
             ClassifyBlockContentLine(snap, scan) == BlockLineRole::None &&
             IsOrgTableLine(snap.LineText(scan))) {
        const std::string_view sv = snap.LineText(scan);
        min_lead = std::min(min_lead, LeadingIndentCols(sv));
        ParsedRow pr;
        pr.line = scan;
        pr.is_sep = IsOrgTableSeparatorLine(sv);
        if (!pr.is_sep) {
          const uint32_t lbase = snap.line_starts[static_cast<size_t>(scan)];
          pr.cells = SplitOrgTableCells(sv, lbase);
          const auto replacements = BuildLineReplacements(
              snap, scan, ShouldConcealLine(scan),
              ShouldRenderMathOnLine(scan));
          pr.widths.reserve(pr.cells.size());
          for (const auto& [cs, ce] : pr.cells) {
            const auto cglyphs = ScanLineGlyphs(
                std::string_view(snap.source).substr(cs, ce - cs), cs,
                replacements);
            int w = 0;
            for (const auto& g : cglyphs) {
              w += g.width;
            }
            pr.widths.push_back(w);
          }
          num_cols = std::max(num_cols, pr.cells.size());
        }
        run.push_back(std::move(pr));
        ++scan;
      }
      std::vector<int> col_widths(num_cols, 0);
      for (const auto& pr : run) {
        for (size_t c = 0; c < pr.widths.size(); ++c) {
          col_widths[c] = std::max(col_widths[c], pr.widths[c]);
        }
      }
      int total_w = 1;
      for (int cw : col_widths) {
        total_w += cw + 3;
      }
      if (num_cols > 0 && total_w <= row_limit) {
        const int table_pad =
            (min_lead > 0 && min_lead + total_w <= row_limit) ? min_lead : 0;
        for (size_t ri = 0; ri < run.size(); ++ri) {
          const auto& pr = run[ri];
          const uint32_t lb = snap.line_starts[static_cast<size_t>(pr.line)];
          const uint32_t le = snap.line_ends[static_cast<size_t>(pr.line)];
          TableRowLayout tr;
          tr.is_separator = pr.is_sep;
          tr.is_first = (ri == 0);
          tr.is_last = (ri + 1 == run.size());
          tr.col_widths = col_widths;
          if (!pr.is_sep) {
            int col_x = 2;  // Immediately after "│ ".
            tr.cells.reserve(num_cols);
            for (size_t c = 0; c < num_cols; ++c) {
              TableCellLayout cell;
              if (c < pr.cells.size()) {
                cell.byte_start = pr.cells[c].first;
                cell.byte_end = pr.cells[c].second;
                cell.content_width = pr.widths[c];
              } else {
                cell.byte_start = le;
                cell.byte_end = le;
                cell.content_width = 0;
              }
              cell.content_col = col_x;
              cell.col_width = col_widths[c];
              tr.cells.push_back(cell);
              col_x += col_widths[c] + 3;
            }
          }
          const int tr_idx = static_cast<int>(table_rows_.size());
          table_rows_.push_back(std::move(tr));
          VisualRow vrow = MakeTextRow(pr.line, lb, le, false, false, false,
                                       guides, indent_cols, active_ro_mask);
          vrow.table_row_idx = tr_idx;
          vrow.left_pad_cols = table_pad;
          vrow.is_table_separator = pr.is_sep;
          rows_.push_back(std::move(vrow));
          emit_media_rows(pr.line, le, false, guides, indent_cols,
                          active_ro_mask, row_limit);
        }
        line = scan - 1;
        continue;
      }
    }

    const bool is_quote = (blk_role == BlockLineRole::Quote);
    const int quote_pad = (is_quote && row_limit > 4) ? 2 : 0;
    const int wrap_limit = std::max(1, row_limit - quote_pad);
    const bool is_sep_fallback = table_line && IsOrgTableSeparatorLine(line_sv);
    std::optional<InlineScheduledInfo> inline_sched;
    if (options_.inline_scheduled) {
      inline_sched = FindScheduledForHeadline(snap, line);
      if (!inline_sched) {
        inline_sched = FindScheduledForPlanningLine(snap, line);
      }
      if (inline_sched &&
          !IsInlineScheduledActive(inline_sched->headline_line,
                                   inline_sched->planning_line)) {
        inline_sched.reset();
      }
    }
    const auto replacements = BuildLineReplacements(
        snap, line, ShouldConcealLine(line), ShouldRenderMathOnLine(line),
        ShouldDecorateHeadlineOnLine(line),
        ShouldCollapseHeadlineStarsOnLine(line),
        inline_sched ? &*inline_sched : nullptr);
    const auto glyphs = ScanLineGlyphs(line_sv, base, replacements);
    const size_t first_row_idx = rows_.size();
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
          rows_.push_back(MakeTextRow(line, glyphs[row_first].byte_start,
                                      glyphs[last_break_glyph].byte_start,
                                      continuation, !continuation && is_header,
                                      false, guides, indent_cols,
                                      active_ro_mask));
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
            rows_.push_back(MakeTextRow(line, glyphs[row_first].byte_start,
                                        glyphs[i].byte_start, true, false,
                                        false, guides, indent_cols,
                                        active_ro_mask));
            row_first = i;
            cur_w = 0;
            seen_non_space = false;
          }
        } else {
          rows_.push_back(MakeTextRow(line, glyphs[row_first].byte_start,
                                      glyphs[i].byte_start, continuation,
                                      !continuation && is_header, false, guides,
                                      indent_cols, active_ro_mask));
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
        row_first < glyphs.size() ? glyphs[row_first].byte_start : end;
    rows_.push_back(MakeTextRow(line, tail_start, end, continuation,
                                !continuation && is_header, is_folded, guides,
                                indent_cols, active_ro_mask));
    for (size_t ri = first_row_idx; ri < rows_.size(); ++ri) {
      rows_[ri].is_quote = is_quote;
      rows_[ri].pretty_table_chars = table_line;
      rows_[ri].is_table_separator = is_sep_fallback;
    }
    if (blk_role == BlockLineRole::Center &&
        rows_.size() == first_row_idx + 1 && cur_w < wrap_limit) {
      rows_[first_row_idx].left_pad_cols = (wrap_limit - cur_w) / 2;
    }

    emit_media_rows(line, end, is_folded, guides, indent_cols, active_ro_mask,
                    row_limit);
  }

  if (rows_.empty()) {
    rows_.push_back(MakeTextRow(0, 0, 0, false, false, false));
  }
  SyncCursorFromLine();
}

void OrgViewModel::SyncCursorFromLine() {
  if (rows_.empty()) {
    cursor_visual_ = 0;
    cursor_line_ = 0;
    return;
  }
  // If cursor_visual_ already points at cursor_line_, stay on that wrapped row.
  if (cursor_visual_ >= 0 &&
      cursor_visual_ < static_cast<int>(rows_.size()) &&
      rows_[static_cast<size_t>(cursor_visual_)].source_line == cursor_line_ &&
      rows_[static_cast<size_t>(cursor_visual_)].media_row < 0) {
    return;
  }
  int best = 0;
  for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
    const auto& r = rows_[static_cast<size_t>(i)];
    if (r.media_row >= 0) {
      continue;
    }
    if (r.source_line <= cursor_line_) {
      best = i;
    } else {
      break;
    }
  }
  cursor_visual_ = best;
  cursor_line_ = rows_[static_cast<size_t>(best)].source_line;
}

void OrgViewModel::EnsureCursorVisible(int viewport_rows) {
  const int vp = std::max(1, viewport_rows);
  if (cursor_visual_ < scroll_y_) {
    scroll_y_ = cursor_visual_;
  } else if (cursor_visual_ >= scroll_y_ + vp) {
    scroll_y_ = cursor_visual_ - vp + 1;
  }
  const int max_scroll = std::max(0, static_cast<int>(rows_.size()) - vp);
  scroll_y_ = std::clamp(scroll_y_, 0, max_scroll);
}

const std::vector<VisualRow>& OrgViewModel::Rows(int width) {
  EnsureLayout(width);
  return rows_;
}

int OrgViewModel::TotalVisualRows(int width) {
  EnsureLayout(width);
  return static_cast<int>(rows_.size());
}

void OrgViewModel::SetScrollY(int y, int width, int viewport_rows) {
  EnsureLayout(width);
  const int vp = std::max(1, viewport_rows);
  const int max_scroll = std::max(0, static_cast<int>(rows_.size()) - vp);
  const int next = std::clamp(y, 0, max_scroll);
  if (next != scroll_y_) {
    scroll_y_ = next;
    ClearHoveredLink();
  }
  pin_cursor_ = false;
}

void OrgViewModel::ScrollBy(int delta, int width, int viewport_rows) {
  SetScrollY(scroll_y_ + delta, width, viewport_rows);
}

void OrgViewModel::MoveCursor(int delta_visual, int width, int viewport_rows) {
  EnsureLayout(width);
  const int n = static_cast<int>(rows_.size());
  if (n == 0) {
    return;
  }
  const int dir = (delta_visual >= 0) ? 1 : -1;
  int next = std::clamp(cursor_visual_ + delta_visual, 0, n - 1);
  // Step straight over interior rows of an inline media block with arrow keys.
  while (next >= 0 && next < n &&
         rows_[static_cast<size_t>(next)].media_row >= 0) {
    next += dir;
  }
  if (next < 0 || next >= n) {
    // Media sits at the very edge of the document: still allow gentle scroll so
    // keyboard-only navigation can expose the clipped edge of the frame.
    const int vp = std::max(1, viewport_rows);
    const int max_scroll = std::max(0, n - vp);
    scroll_y_ = std::clamp(scroll_y_ + delta_visual, 0, max_scroll);
    pin_cursor_ = false;
    return;
  }
  cursor_visual_ = next;
  cursor_line_ = rows_[static_cast<size_t>(cursor_visual_)].source_line;
  SyncSelectedLinkToVisualRow();
  pin_cursor_ = true;
  EnsureCursorVisible(viewport_rows);
}

bool OrgViewModel::MoveToAdjacentHeading(int direction,
                                         int width,
                                         int viewport_rows) {
  if (direction == 0) {
    return false;
  }
  EnsureLayout(width);
  const auto& heads = syntax_.Snapshot().headline_lines;
  const int n = static_cast<int>(rows_.size());
  if (n == 0 || heads.empty()) {
    return false;
  }
  const int step = (direction > 0) ? 1 : -1;
  for (int i = cursor_visual_ + step; i >= 0 && i < n; i += step) {
    const VisualRow& row = rows_[static_cast<size_t>(i)];
    if (row.media_row >= 0 || row.continuation ||
        row.source_line == cursor_line_) {
      continue;
    }
    if (std::binary_search(heads.begin(), heads.end(), row.source_line)) {
      cursor_visual_ = i;
      cursor_line_ = row.source_line;
      pin_cursor_ = true;
      EnsureCursorVisible(viewport_rows);
      return true;
    }
  }
  return false;
}

bool OrgViewModel::MoveToAdjacentBlankLine(int direction,
                                           int width,
                                           int viewport_rows) {
  if (direction == 0) {
    return false;
  }
  EnsureLayout(width);
  const int n = static_cast<int>(rows_.size());
  if (n == 0) {
    return false;
  }
  const auto& snap = syntax_.Snapshot();
  auto is_blank = [&](int source_line) {
    for (char c : snap.LineText(source_line)) {
      if (c != ' ' && c != '\t' && c != '\r') {
        return false;
      }
    }
    return true;
  };
  const int step = (direction > 0) ? 1 : -1;
  int target = -1;
  int edge = cursor_visual_;
  for (int i = cursor_visual_ + step; i >= 0 && i < n; i += step) {
    const VisualRow& row = rows_[static_cast<size_t>(i)];
    if (row.media_row >= 0) {
      continue;
    }
    edge = i;
    if (!row.continuation && row.source_line != cursor_line_ &&
        is_blank(row.source_line)) {
      target = i;
      break;
    }
  }
  if (target < 0) {
    target = edge;
  }
  if (target == cursor_visual_) {
    return false;
  }
  cursor_visual_ = target;
  cursor_line_ = rows_[static_cast<size_t>(target)].source_line;
  SyncSelectedLinkToVisualRow();
  pin_cursor_ = true;
  EnsureCursorVisible(viewport_rows);
  return true;
}

void OrgViewModel::PageMove(int delta_rows, int width, int viewport_rows) {
  EnsureLayout(width);
  const int vp = std::max(1, viewport_rows);
  const int max_scroll = std::max(0, static_cast<int>(rows_.size()) - vp);
  scroll_y_ = std::clamp(scroll_y_ + delta_rows, 0, max_scroll);
  const int max_idx = std::max(0, static_cast<int>(rows_.size()) - 1);
  cursor_visual_ = std::clamp(cursor_visual_ + delta_rows, 0, max_idx);
  cursor_line_ = rows_[static_cast<size_t>(cursor_visual_)].source_line;
  pin_cursor_ = false;
}

void OrgViewModel::JumpTop() {
  cursor_line_ = 0;
  cursor_visual_ = 0;
  selected_link_line_ = -1;
  selected_link_idx_ = 0;
  ClearHoveredLink();
  scroll_y_ = 0;
  pin_cursor_ = true;
  editing_ = false;
  edit_start_ = 0;
  edit_end_ = 0;
  edit_caret_ = 0;
  edit_anchor_.reset();
  edit_preferred_col_ = -1;
  ClearEditHistory();
}

void OrgViewModel::JumpBottom(int width, int viewport_rows) {
  EnsureLayout(width);
  const int n = static_cast<int>(rows_.size());
  int idx = std::max(0, n - 1);
  while (idx > 0 && rows_[static_cast<size_t>(idx)].media_row >= 0) {
    --idx;
  }
  cursor_visual_ = idx;
  cursor_line_ = rows_[static_cast<size_t>(cursor_visual_)].source_line;
  const int vp = std::max(1, viewport_rows);
  scroll_y_ = std::max(0, n - vp);
  pin_cursor_ = false;
}

void OrgViewModel::SelectVisualRow(int visual_row, int width) {
  EnsureLayout(width);
  if (rows_.empty()) return;
  int clamped = std::clamp(visual_row, 0, static_cast<int>(rows_.size()) - 1);
  while (clamped > 0 && rows_[static_cast<size_t>(clamped)].media_row >= 0) {
    --clamped;
  }
  cursor_visual_ = clamped;
  cursor_line_ = rows_[static_cast<size_t>(clamped)].source_line;
  SyncSelectedLinkToVisualRow();
}

void OrgViewModel::SyncSelectedLinkToVisualRow() {
  if (cursor_visual_ < 0 || cursor_visual_ >= static_cast<int>(rows_.size())) {
    return;
  }
  const VisualRow& row = rows_[static_cast<size_t>(cursor_visual_)];
  if (row.media_row >= 0) {
    return;
  }
  const auto links = LinksAtLine(cursor_line_);
  if (links.empty()) {
    return;
  }
  const int count = static_cast<int>(links.size());
  const int cur =
      (selected_link_line_ == cursor_line_) ? std::clamp(selected_link_idx_, 0, count - 1) : 0;
  const auto overlaps = [&](const LinkSpan& l) {
    return l.end_byte > row.byte_start && l.start_byte < row.byte_end;
  };
  if (overlaps(links[static_cast<size_t>(cur)])) {
    selected_link_line_ = cursor_line_;
    selected_link_idx_ = cur;
    return;
  }
  for (int i = 0; i < count; ++i) {
    if (overlaps(links[static_cast<size_t>(i)])) {
      selected_link_line_ = cursor_line_;
      selected_link_idx_ = i;
      return;
    }
  }
}

bool OrgViewModel::ToggleFoldAtLine(int source_line) {
  const FoldRegion* fold = FindFoldStartingAt(source_line);
  if (!fold) {
    return false;
  }
  const bool had_body_fold = IsLineBodyFolded(source_line);
  body_folded_lines_.erase(source_line);
  if (had_body_fold) {
    layout_dirty_ = true;
    pin_cursor_ = true;
    return true;
  }
  if (!folded_lines_.erase(source_line)) {
    folded_lines_.insert(source_line);
  }
  layout_dirty_ = true;
  pin_cursor_ = true;
  return true;
}

bool OrgViewModel::ToggleFoldAtCursor() {
  if (ToggleFoldAtLine(cursor_line_)) {
    return true;
  }
  if (inline_media_enabled_ && ToggleMediaFoldAtLine(cursor_line_)) {
    return true;
  }
  // If cursor rests inside (or on the closing line of) a drawer or block, fold
  // that innermost enclosing container and move cursor onto its header line.
  const FoldRegion* enclosing = nullptr;
  for (const auto& f : syntax_.Snapshot().folds) {
    if (f.kind == FoldKind::Section || f.kind == FoldKind::ListItem) {
      continue;
    }
    if (f.start_line < cursor_line_ && cursor_line_ <= f.end_line) {
      if (!enclosing || f.start_line > enclosing->start_line) {
        enclosing = &f;
      }
    }
  }
  if (!enclosing) {
    return false;
  }
  cursor_line_ = enclosing->start_line;
  return ToggleFoldAtLine(enclosing->start_line);
}

void OrgViewModel::SetLineFolded(int source_line, bool folded) {
  if (!FindFoldStartingAt(source_line)) {
    return;
  }
  body_folded_lines_.erase(source_line);
  if (folded) {
    folded_lines_.insert(source_line);
  } else {
    folded_lines_.erase(source_line);
  }
  layout_dirty_ = true;
}

void OrgViewModel::SetPropertiesFolded(bool folded) {
  for (const auto& f : syntax_.Snapshot().folds) {
    if (f.kind == FoldKind::PropertyDrawer ||
        (f.kind == FoldKind::Drawer &&
         !EqualsIgnoreCaseAscii(f.name, "THINKING"))) {
      if (folded) {
        folded_lines_.insert(f.start_line);
      } else {
        folded_lines_.erase(f.start_line);
      }
    }
  }
  layout_dirty_ = true;
}

void OrgViewModel::SetDrawerFolded(std::string_view drawer_name, bool folded) {
  for (const auto& f : syntax_.Snapshot().folds) {
    if (f.kind == FoldKind::Drawer &&
        EqualsIgnoreCaseAscii(f.name, drawer_name)) {
      if (folded) {
        folded_lines_.insert(f.start_line);
      } else {
        folded_lines_.erase(f.start_line);
      }
    }
  }
  layout_dirty_ = true;
}

void OrgViewModel::SetChildSectionsFolded(bool folded) {
  for (const auto& f : syntax_.Snapshot().folds) {
    if (f.kind == FoldKind::Section && f.start_line > 0) {
      if (folded) {
        folded_lines_.insert(f.start_line);
      } else {
        folded_lines_.erase(f.start_line);
      }
    }
  }
  if (folded) {
    body_folded_lines_.clear();
  }
  layout_dirty_ = true;
}

void OrgViewModel::GlobalFoldCycle() {
  const auto& folds = syntax_.Snapshot().folds;
  folded_lines_.clear();
  body_folded_lines_.clear();
  if (global_fold_stage_ == 0) {
    for (const auto& f : folds) {
      folded_lines_.insert(f.start_line);
    }
  } else if (global_fold_stage_ == 1) {
    for (const auto& f : folds) {
      if (f.kind != FoldKind::Section || f.level >= 2) {
        folded_lines_.insert(f.start_line);
      }
    }
  } else if (global_fold_stage_ == 2) {
    for (const auto& f : folds) {
      if (f.kind != FoldKind::Section && f.kind != FoldKind::ListItem) {
        folded_lines_.insert(f.start_line);
      }
    }
  }
  global_fold_stage_ = (global_fold_stage_ + 1) % 4;
  layout_dirty_ = true;
  pin_cursor_ = true;
}

int OrgViewModel::LineForByte(uint32_t byte) const {
  const auto& starts = syntax_.Snapshot().line_starts;
  if (starts.empty()) {
    return 0;
  }
  auto it = std::upper_bound(starts.begin(), starts.end(), byte);
  if (it == starts.begin()) {
    return 0;
  }
  return static_cast<int>((it - starts.begin()) - 1);
}

bool OrgViewModel::RevealAndJumpToByte(uint32_t byte,
                                       int width,
                                       int viewport_rows) {
  const auto& snap = syntax_.Snapshot();
  if (snap.LineCount() <= 0) {
    return false;
  }
  const int target_line = LineForByte(byte);
  for (const auto& f : snap.folds) {
    if (f.start_line < target_line && target_line <= f.end_line) {
      if (folded_lines_.erase(f.start_line) > 0) {
        layout_dirty_ = true;
      }
    }
  }
  for (auto it = body_folded_lines_.begin(); it != body_folded_lines_.end();) {
    const auto range = SectionBodyHideRange(*it);
    if (range && target_line >= range->first && target_line <= range->second) {
      it = body_folded_lines_.erase(it);
      layout_dirty_ = true;
    } else {
      ++it;
    }
  }
  EnsureLayout(width);
  int target_vrow = 0;
  for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
    const auto& r = rows_[static_cast<size_t>(i)];
    if (r.source_line == target_line) {
      target_vrow = i;
      if (byte >= r.byte_start && (byte < r.byte_end || r.byte_start == r.byte_end)) {
        break;
      }
    } else if (r.source_line > target_line) {
      break;
    }
  }
  cursor_visual_ = target_vrow;
  cursor_line_ = rows_[static_cast<size_t>(target_vrow)].source_line;
  pin_cursor_ = true;
  EnsureCursorVisible(viewport_rows);
  return true;
}

std::optional<OrgViewModel::VisibleLineHit> OrgViewModel::FindVisibleRowForLine(
    int source_line,
    int width) {
  EnsureLayout(width);
  if (rows_.empty()) {
    return std::nullopt;
  }
  const auto it = std::lower_bound(
      rows_.begin(), rows_.end(), source_line,
      [](const VisualRow& r, int line) { return r.source_line < line; });
  if (it != rows_.end() && it->source_line == source_line) {
    return VisibleLineHit{static_cast<int>(it - rows_.begin()), false};
  }
  // Hidden inside a folded parent container: anchor at the closest visible
  // preceding header line that encloses source_line.
  int best_line = -1;
  for (const auto& f : syntax_.Snapshot().folds) {
    if (f.start_line < source_line && source_line <= f.end_line &&
        folded_lines_.contains(f.start_line) && !IsLineHidden(f.start_line)) {
      best_line = std::max(best_line, f.start_line);
    }
  }
  for (int start_line : body_folded_lines_) {
    if (folded_lines_.contains(start_line) || IsLineHidden(start_line)) {
      continue;
    }
    if (const auto range = SectionBodyHideRange(start_line);
        range && source_line >= range->first && source_line <= range->second) {
      best_line = std::max(best_line, start_line);
    }
  }
  if (best_line < 0) {
    return std::nullopt;
  }
  const auto bit = std::lower_bound(
      rows_.begin(), rows_.end(), best_line,
      [](const VisualRow& r, int line) { return r.source_line < line; });
  if (bit != rows_.end() && bit->source_line == best_line) {
    return VisibleLineHit{static_cast<int>(bit - rows_.begin()), true};
  }
  return std::nullopt;
}

std::vector<LinkSpan> OrgViewModel::LinksAtLine(int source_line) const {
  std::vector<LinkSpan> out;
  for (const auto& link : syntax_.Snapshot().links) {
    if (link.line == source_line) {
      out.push_back(link);
    }
  }
  return out;
}

std::optional<LinkSpan> OrgViewModel::LinkAtLine(int source_line) const {
  for (const auto& link : syntax_.Snapshot().links) {
    if (link.line == source_line) {
      return link;
    }
  }
  return std::nullopt;
}

std::optional<LinkSpan> OrgViewModel::SelectedLinkAtCursor() const {
  const auto links = LinksAtLine(cursor_line_);
  if (links.empty()) {
    return std::nullopt;
  }
  const int count = static_cast<int>(links.size());
  const int idx = (selected_link_line_ == cursor_line_)
                      ? std::clamp(selected_link_idx_, 0, count - 1)
                      : 0;
  return links[static_cast<size_t>(idx)];
}

void OrgViewModel::SelectLinkAt(int source_line, uint32_t start_byte) {
  const auto links = LinksAtLine(source_line);
  for (size_t i = 0; i < links.size(); ++i) {
    if (links[i].start_byte == start_byte) {
      selected_link_line_ = source_line;
      selected_link_idx_ = static_cast<int>(i);
      return;
    }
  }
}

bool OrgViewModel::CycleLinkAtCursor(int direction,
                                     int width,
                                     int viewport_rows) {
  if (direction == 0) {
    return false;
  }
  const auto links = LinksAtLine(cursor_line_);
  const int count = static_cast<int>(links.size());
  if (count <= 1) {
    return false;
  }
  const int cur = (selected_link_line_ == cursor_line_)
                      ? std::clamp(selected_link_idx_, 0, count - 1)
                      : 0;
  const int next = cur + (direction > 0 ? 1 : -1);
  if (next < 0 || next >= count) {
    return false;
  }
  selected_link_line_ = cursor_line_;
  selected_link_idx_ = next;
  const auto& target_link = links[static_cast<size_t>(next)];
  EnsureLayout(width);
  for (int i = 0; i < static_cast<int>(rows_.size()); ++i) {
    const VisualRow& r = rows_[static_cast<size_t>(i)];
    if (r.source_line == cursor_line_ && r.media_row < 0 &&
        target_link.end_byte > r.byte_start &&
        target_link.start_byte < r.byte_end) {
      cursor_visual_ = i;
      pin_cursor_ = true;
      EnsureCursorVisible(viewport_rows);
      break;
    }
  }
  return true;
}

bool OrgViewModel::ClearHoveredLink() {
  if (hovered_link_line_ < 0) {
    return false;
  }
  hovered_link_line_ = -1;
  hovered_link_start_ = 0;
  hovered_link_end_ = 0;
  return true;
}

bool OrgViewModel::SetHoveredLinkAtVisualPos(int visual_row,
                                             int col,
                                             int width) {
  const auto link = LinkAtVisualPos(visual_row, col, width);
  if (!link || (editing_ && link->end_byte > edit_start_ &&
                link->start_byte < edit_end_)) {
    return ClearHoveredLink();
  }
  if (hovered_link_line_ == link->line &&
      hovered_link_start_ == link->start_byte &&
      hovered_link_end_ == link->end_byte) {
    return false;
  }
  hovered_link_line_ = link->line;
  hovered_link_start_ = link->start_byte;
  hovered_link_end_ = link->end_byte;
  return true;
}

std::optional<LinkSpan> OrgViewModel::LinkAtVisualPos(int visual_row,
                                                      int col,
                                                      int width) {
  EnsureLayout(width);
  if (visual_row < 0 || visual_row >= static_cast<int>(rows_.size()) ||
      col < 0) {
    return std::nullopt;
  }
  const VisualRow& row = rows_[static_cast<size_t>(visual_row)];
  const int row_limit = std::max(1, layout_width_ - row.indent_cols);
  const int quote_pad = (row.is_quote && row_limit > 4) ? 2 : 0;
  const int prefix_cols = row.indent_cols + quote_pad + row.left_pad_cols;
  if (row.media_row >= 0 || row.math_line_idx >= 0 || row.is_hr ||
      col < prefix_cols) {
    return std::nullopt;
  }
  col -= prefix_cols;
  const auto& snap = syntax_.Snapshot();
  std::optional<InlineScheduledInfo> inline_sched;
  if (options_.inline_scheduled) {
    inline_sched = FindScheduledForHeadline(snap, row.source_line);
    if (!inline_sched) {
      inline_sched = FindScheduledForPlanningLine(snap, row.source_line);
    }
    if (inline_sched &&
        !IsInlineScheduledActive(inline_sched->headline_line,
                                 inline_sched->planning_line)) {
      inline_sched.reset();
    }
  }
  const auto replacements =
      BuildLineReplacements(snap, row.source_line,
                            ShouldConcealLine(row.source_line),
                            ShouldRenderMathOnLine(row.source_line),
                            ShouldDecorateHeadlineOnLine(row.source_line),
                            ShouldCollapseHeadlineStarsOnLine(row.source_line),
                            inline_sched ? &*inline_sched : nullptr);
  uint32_t hit_byte = row.byte_end;
  if (row.table_row_idx >= 0 &&
      row.table_row_idx < static_cast<int>(table_rows_.size())) {
    const TableRowLayout& tr =
        table_rows_[static_cast<size_t>(row.table_row_idx)];
    if (tr.is_separator) {
      return std::nullopt;
    }
    for (const auto& cell : tr.cells) {
      if (col >= cell.content_col &&
          col < cell.content_col + cell.content_width) {
        const int rel_col = col - cell.content_col;
        const auto glyphs = ScanLineGlyphs(
            std::string_view(snap.source)
                .substr(cell.byte_start, cell.byte_end - cell.byte_start),
            cell.byte_start, replacements);
        int x = 0;
        for (const auto& g : glyphs) {
          if (rel_col >= x && rel_col < x + std::max(1, g.width)) {
            hit_byte = g.byte_start;
            break;
          }
          x += g.width;
        }
        break;
      }
    }
  } else {
    const auto glyphs = ScanLineGlyphs(
        std::string_view(snap.source)
            .substr(row.byte_start, row.byte_end - row.byte_start),
        row.byte_start, replacements);
    int x = 0;
    for (const auto& g : glyphs) {
      if (col >= x && col < x + std::max(1, g.width)) {
        hit_byte = g.byte_start;
        break;
      }
      x += g.width;
    }
  }
  if (hit_byte >= row.byte_end) {
    return std::nullopt;
  }
  for (const auto& link : snap.links) {
    if (hit_byte >= link.start_byte && hit_byte < link.end_byte) {
      return link;
    }
  }
  return std::nullopt;
}

std::optional<CheckboxSpan> OrgViewModel::CheckboxAtLine(int source_line) const {
  for (const auto& cb : syntax_.Snapshot().checkboxes) {
    if (cb.line == source_line) {
      return cb;
    }
  }
  return std::nullopt;
}

std::optional<CodeBlockSpan> OrgViewModel::CodeBlockAtLine(
    int source_line) const {
  for (const auto& blk : syntax_.Snapshot().blocks) {
    if (source_line >= blk.start_line && source_line <= blk.end_line) {
      return blk;
    }
  }
  return std::nullopt;
}

bool OrgViewModel::ToggleCheckboxAtCursor(const OrgViewCallbacks& callbacks) {
  const auto& snap = syntax_.Snapshot();
  const std::vector<CheckboxSpan> cbs = snap.checkboxes;
  int target_idx = -1;
  const int count = static_cast<int>(cbs.size());
  for (int i = 0; i < count; ++i) {
    if (cbs[static_cast<size_t>(i)].line == cursor_line_) {
      target_idx = i;
      break;
    }
  }
  if (target_idx < 0) {
    return false;
  }

  std::vector<FoldRegion> list_folds;
  for (const auto& f : snap.folds) {
    if (f.kind == FoldKind::ListItem) {
      list_folds.push_back(f);
    }
  }
  auto find_cb_on_line = [&](int line) -> int {
    const auto it = std::lower_bound(
        cbs.begin(), cbs.end(), line,
        [](const CheckboxSpan& c, int ln) { return c.line < ln; });
    if (it != cbs.end() && it->line == line) {
      return static_cast<int>(it - cbs.begin());
    }
    return -1;
  };

  std::vector<int> parent(static_cast<size_t>(count), -1);
  for (int i = 0; i < count; ++i) {
    const int line = cbs[static_cast<size_t>(i)].line;
    int best_idx = -1;
    int best_start = -1;
    for (const auto& f : list_folds) {
      if (f.start_line < line && line <= f.end_line &&
          f.start_line > best_start) {
        const int anc = find_cb_on_line(f.start_line);
        if (anc >= 0) {
          best_start = f.start_line;
          best_idx = anc;
        }
      }
    }
    parent[static_cast<size_t>(i)] = best_idx;
  }

  std::vector<char> states(static_cast<size_t>(count));
  for (int i = 0; i < count; ++i) {
    states[static_cast<size_t>(i)] = cbs[static_cast<size_t>(i)].state;
  }
  const char cur_state = states[static_cast<size_t>(target_idx)];
  const char next = (cur_state == 'X' || cur_state == 'x') ? ' ' : 'X';
  states[static_cast<size_t>(target_idx)] = next;

  // Cascade down when toggling a parent checkbox directly.
  for (int i = 0; i < count; ++i) {
    int p = parent[static_cast<size_t>(i)];
    while (p >= 0) {
      if (p == target_idx) {
        states[static_cast<size_t>(i)] = next;
        break;
      }
      p = parent[static_cast<size_t>(p)];
    }
  }

  // Recompute enclosing ancestor checkboxes bottom-up ('X', ' ', or '-').
  for (int anc = parent[static_cast<size_t>(target_idx)]; anc >= 0;
       anc = parent[static_cast<size_t>(anc)]) {
    bool any_checked = false;
    bool any_unchecked = false;
    bool any_partial = false;
    for (int i = 0; i < count; ++i) {
      if (parent[static_cast<size_t>(i)] != anc) {
        continue;
      }
      const char st = states[static_cast<size_t>(i)];
      if (st == 'X' || st == 'x') {
        any_checked = true;
      } else if (st == '-') {
        any_partial = true;
      } else {
        any_unchecked = true;
      }
    }
    if (any_partial || (any_checked && any_unchecked)) {
      states[static_cast<size_t>(anc)] = '-';
    } else if (any_checked) {
      states[static_cast<size_t>(anc)] = 'X';
    } else if (any_unchecked) {
      states[static_cast<size_t>(anc)] = ' ';
    }
  }

  struct PendingEdit {
    uint32_t start = 0;
    uint32_t end = 0;
    std::string replacement;
    int cb_idx = -1;
  };
  std::vector<PendingEdit> edits;
  std::vector<int> changed_lines;
  for (int i = 0; i < count; ++i) {
    const char updated = states[static_cast<size_t>(i)];
    if (updated == cbs[static_cast<size_t>(i)].state) {
      continue;
    }
    const uint32_t pos = cbs[static_cast<size_t>(i)].state_byte;
    edits.push_back({pos, pos + 1, std::string(1, updated), i});
    changed_lines.push_back(cbs[static_cast<size_t>(i)].line);
  }

  // Recompute [done/total] and [pct%] progress cookies on affected list items
  // (including list items without their own checkbox) and enclosing sections.
  std::vector<FoldRegion> section_folds;
  for (const auto& f : snap.folds) {
    if (f.kind == FoldKind::Section) {
      section_folds.push_back(f);
    }
  }
  std::vector<int> enclosing_list(static_cast<size_t>(count), -1);
  std::vector<int> enclosing_section(static_cast<size_t>(count), -1);
  for (int i = 0; i < count; ++i) {
    const int ln = cbs[static_cast<size_t>(i)].line;
    int best_l = -1;
    int best_l_start = -1;
    for (size_t fi = 0; fi < list_folds.size(); ++fi) {
      const auto& f = list_folds[fi];
      if (f.start_line < ln && ln <= f.end_line && f.start_line > best_l_start) {
        best_l_start = f.start_line;
        best_l = static_cast<int>(fi);
      }
    }
    enclosing_list[static_cast<size_t>(i)] = best_l;

    int best_s = -1;
    int best_s_start = -1;
    for (size_t fi = 0; fi < section_folds.size(); ++fi) {
      const auto& f = section_folds[fi];
      if (f.start_line < ln && ln <= f.end_line && f.start_line > best_s_start) {
        best_s_start = f.start_line;
        best_s = static_cast<int>(fi);
      }
    }
    enclosing_section[static_cast<size_t>(i)] = best_s;
  }

  auto queue_line_cookies = [&](int line, int done, int total) {
    if (total <= 0) {
      return;
    }
    for (const auto& cm : FindCookiesOnLine(snap, line)) {
      std::string next_text =
          cm.is_percent
              ? ("[" + std::to_string((done * 100) / total) + "%]")
              : ("[" + std::to_string(done) + "/" + std::to_string(total) + "]");
      const std::string_view cur = std::string_view(snap.source)
                                       .substr(cm.start_byte,
                                               cm.end_byte - cm.start_byte);
      if (cur != next_text) {
        edits.push_back({cm.start_byte, cm.end_byte, std::move(next_text), -1});
      }
    }
  };

  for (size_t fi = 0; fi < list_folds.size(); ++fi) {
    const auto& f = list_folds[fi];
    bool touched = false;
    for (int ln : changed_lines) {
      if (f.start_line <= ln && ln <= f.end_line) {
        touched = true;
        break;
      }
    }
    if (!touched) {
      continue;
    }
    int done = 0;
    int total = 0;
    for (int i = 0; i < count; ++i) {
      if (enclosing_list[static_cast<size_t>(i)] == static_cast<int>(fi)) {
        ++total;
        const char st = states[static_cast<size_t>(i)];
        if (st == 'X' || st == 'x') {
          ++done;
        }
      }
    }
    queue_line_cookies(f.start_line, done, total);
  }

  std::unordered_set<int> affected_sections;
  for (int i = 0; i < count; ++i) {
    if (states[static_cast<size_t>(i)] != cbs[static_cast<size_t>(i)].state &&
        enclosing_section[static_cast<size_t>(i)] >= 0) {
      affected_sections.insert(enclosing_section[static_cast<size_t>(i)]);
    }
  }
  for (int sfi : affected_sections) {
    int done = 0;
    int total = 0;
    for (int i = 0; i < count; ++i) {
      if (enclosing_section[static_cast<size_t>(i)] == sfi &&
          enclosing_list[static_cast<size_t>(i)] == -1) {
        ++total;
        const char st = states[static_cast<size_t>(i)];
        if (st == 'X' || st == 'x') {
          ++done;
        }
      }
    }
    queue_line_cookies(section_folds[static_cast<size_t>(sfi)].start_line, done,
                       total);
  }

  std::sort(edits.begin(), edits.end(),
            [](const PendingEdit& a, const PendingEdit& b) {
              return a.start > b.start;
            });
  edits.erase(std::unique(edits.begin(), edits.end(),
                          [](const PendingEdit& a, const PendingEdit& b) {
                            return a.start == b.start && a.end == b.end;
                          }),
              edits.end());

  for (const auto& ed : edits) {
    if (callbacks.on_replace_text) {
      callbacks.on_replace_text(ed.start, ed.end, ed.replacement);
    } else if (ed.cb_idx >= 0 && ed.replacement.size() == 1 &&
               callbacks.on_toggle_checkbox) {
      callbacks.on_toggle_checkbox(cbs[static_cast<size_t>(ed.cb_idx)],
                                   ed.replacement[0]);
    } else {
      ReplaceRange(ed.start, ed.end, ed.replacement);
    }
  }
  return true;
}

bool OrgViewModel::ActivateAtCursor(const OrgViewCallbacks& callbacks) {
  if (const auto link = SelectedLinkAtCursor()) {
    if (callbacks.on_follow_link) {
      callbacks.on_follow_link(*link);
    }
    return true;
  }
  return ToggleCheckboxAtCursor(callbacks);
}

bool OrgViewModel::CopyBlockAtCursor(const OrgViewCallbacks& callbacks) const {
  const auto blk = CodeBlockAtLine(cursor_line_);
  if (!blk.has_value()) {
    return false;
  }
  if (callbacks.on_copy_block) {
    callbacks.on_copy_block(*blk, syntax_.Snapshot().BlockContent(*blk));
  }
  return true;
}

void OrgViewModel::SyncCursorToCaret(int width, int viewport_rows) {
  EnsureLayout(width);
  if (rows_.empty()) {
    return;
  }
  const int caret_line = LineForByte(edit_caret_);
  int best = -1;
  const int n = static_cast<int>(rows_.size());
  for (int i = 0; i < n; ++i) {
    const VisualRow& r = rows_[static_cast<size_t>(i)];
    if (r.media_row >= 0) {
      continue;
    }
    if (r.source_line == caret_line) {
      if (best < 0) {
        best = i;
      }
      const bool last_on_line =
          (i + 1 >= n) || rows_[static_cast<size_t>(i + 1)].source_line != caret_line ||
          rows_[static_cast<size_t>(i + 1)].media_row >= 0;
      if (edit_caret_ >= r.byte_start &&
          (edit_caret_ < r.byte_end || last_on_line)) {
        best = i;
      }
    } else if (r.source_line > caret_line) {
      break;
    }
  }
  if (best >= 0) {
    cursor_visual_ = best;
    cursor_line_ = rows_[static_cast<size_t>(best)].source_line;
  }
  pin_cursor_ = true;
  EnsureCursorVisible(viewport_rows);
}

int OrgViewModel::CaretVisualColumn() const {
  if (cursor_visual_ < 0 || cursor_visual_ >= static_cast<int>(rows_.size())) {
    return 0;
  }
  const VisualRow& row = rows_[static_cast<size_t>(cursor_visual_)];
  const auto& src = syntax_.Snapshot().source;
  const uint32_t clamped = std::clamp(edit_caret_, row.byte_start, row.byte_end);
  const auto glyphs = ScanLineGlyphs(
      std::string_view(src).substr(row.byte_start, row.byte_end - row.byte_start),
      row.byte_start);
  int x = 0;
  for (const auto& g : glyphs) {
    if (g.byte_start >= clamped) {
      return x;
    }
    x += g.width;
  }
  return x;
}

bool OrgViewModel::BeginInlineEdit(uint32_t range_start,
                                   uint32_t range_end,
                                   uint32_t caret_byte,
                                   int width,
                                   int viewport_rows) {
  const auto& snap = syntax_.Snapshot();
  const uint32_t sz = static_cast<uint32_t>(snap.source.size());
  if (range_start > sz || range_end < range_start) {
    return false;
  }
  edit_start_ = range_start;
  edit_end_ = std::min(range_end, sz);
  edit_caret_ = ClampUtf8Boundary(snap.source, caret_byte, edit_start_, edit_end_);
  edit_anchor_.reset();
  edit_preferred_col_ = -1;
  ClearEditHistory();
  editing_ = true;

  // Unfold any container hiding the caret line so it is immediately editable.
  const int caret_line = LineForByte(edit_caret_);
  for (const auto& f : snap.folds) {
    if (f.start_line < caret_line && caret_line <= f.end_line) {
      folded_lines_.erase(f.start_line);
    }
  }
  layout_dirty_ = true;
  SyncCursorToCaret(width, viewport_rows);
  return true;
}

void OrgViewModel::EndInlineEdit() {
  if (editing_) {
    editing_ = false;
    edit_anchor_.reset();
    edit_preferred_col_ = -1;
    DismissCompletion();
    ClearEditHistory();
    layout_dirty_ = true;
  }
}

void OrgViewModel::SetCompletionProvider(
    std::function<std::vector<CompletionItem>(const CompletionQuery&)>
        provider) {
  completion_provider_ = std::move(provider);
  if (!completion_provider_) {
    DismissCompletion();
  }
}

void OrgViewModel::DismissCompletion() {
  completion_open_ = false;
  completion_items_.clear();
  completion_index_ = 0;
}

void OrgViewModel::UpdateCompletion() {
  if (!editing_ || !completion_provider_ || HasSelection()) {
    DismissCompletion();
    return;
  }
  const auto& snap = syntax_.Snapshot();
  const std::string& src = snap.source;
  const uint32_t caret = std::clamp(edit_caret_, edit_start_, edit_end_);
  uint32_t line_start = caret;
  while (line_start > edit_start_ && src[line_start - 1] != '\n') {
    --line_start;
  }
  CompletionQuery q;
  // 1. Leading slash command on the current line: `/prefix`
  uint32_t first_non_ws = line_start;
  while (first_non_ws < caret &&
         (src[first_non_ws] == ' ' || src[first_non_ws] == '\t')) {
    ++first_non_ws;
  }
  bool matched = false;
  if (first_non_ws < caret && src[first_non_ws] == '/') {
    bool ok = true;
    for (uint32_t i = first_non_ws + 1; i < caret; ++i) {
      const char c = src[i];
      if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_')) {
        ok = false;
        break;
      }
    }
    if (ok) {
      q.trigger = '/';
      q.prefix = src.substr(first_non_ws + 1, caret - (first_non_ws + 1));
      q.replace_start = first_non_ws;
      q.replace_end = caret;
      matched = true;
    }
  }
  // 2. File reference token `@prefix` at line start or after whitespace.
  if (!matched) {
    uint32_t tok_start = caret;
    while (tok_start > line_start && src[tok_start - 1] != ' ' &&
           src[tok_start - 1] != '\t') {
      --tok_start;
    }
    if (tok_start < caret && src[tok_start] == '@') {
      q.trigger = '@';
      q.prefix = src.substr(tok_start + 1, caret - (tok_start + 1));
      q.replace_start = tok_start;
      q.replace_end = caret;
      matched = true;
    }
  }
  if (!matched) {
    DismissCompletion();
    return;
  }
  auto items = completion_provider_(q);
  if (items.empty()) {
    DismissCompletion();
    return;
  }
  if (items.size() > 8) {
    items.resize(8);
  }
  completion_query_ = std::move(q);
  completion_items_ = std::move(items);
  completion_index_ =
      std::clamp(completion_index_, 0,
                 static_cast<int>(completion_items_.size()) - 1);
  completion_open_ = true;
}

void OrgViewModel::ClearEditHistory() {
  undo_stack_.clear();
  redo_stack_.clear();
  edit_break_coalesce_ = true;
}

bool OrgViewModel::HasSelection() const {
  return editing_ && edit_anchor_.has_value() && *edit_anchor_ != edit_caret_;
}

std::pair<uint32_t, uint32_t> OrgViewModel::SelectionRange() const {
  if (!HasSelection()) {
    return {edit_caret_, edit_caret_};
  }
  const uint32_t a = std::clamp(*edit_anchor_, edit_start_, edit_end_);
  const uint32_t b = std::clamp(edit_caret_, edit_start_, edit_end_);
  return a <= b ? std::make_pair(a, b) : std::make_pair(b, a);
}

std::string_view OrgViewModel::SelectedText() const {
  if (!HasSelection()) {
    return {};
  }
  const auto [lo, hi] = SelectionRange();
  const std::string& src = syntax_.Snapshot().source;
  const uint32_t s = std::min(lo, static_cast<uint32_t>(src.size()));
  const uint32_t e = std::clamp(hi, s, static_cast<uint32_t>(src.size()));
  return std::string_view(src).substr(s, e - s);
}

void OrgViewModel::ClearSelection() {
  edit_anchor_.reset();
}

void OrgViewModel::ApplyEditReplace(uint32_t s,
                                    uint32_t e,
                                    std::string_view replacement,
                                    int width,
                                    int viewport_rows,
                                    EditOpKind op_kind) {
  constexpr size_t kMaxUndoSteps = 512;
  const std::string& before_src = syntax_.Snapshot().source;
  const uint32_t rel_s = s - edit_start_;
  std::string removed(before_src.substr(s, e - s));
  const uint32_t caret_before = edit_caret_ - edit_start_;
  std::optional<uint32_t> anchor_before;
  if (edit_anchor_.has_value()) {
    anchor_before = *edit_anchor_ - edit_start_;
  }
  const uint32_t caret_after = rel_s + static_cast<uint32_t>(replacement.size());

  bool merged = false;
  if (!edit_break_coalesce_ && !undo_stack_.empty() && !anchor_before.has_value()) {
    EditRecord& prev = undo_stack_.back();
    if ((op_kind == EditOpKind::InsertWord ||
         op_kind == EditOpKind::InsertSpace) &&
        prev.kind == op_kind && removed.empty() &&
        prev.rel_start + static_cast<uint32_t>(prev.inserted.size()) == rel_s) {
      prev.inserted.append(replacement);
      prev.caret_after = caret_after;
      merged = true;
    } else if (op_kind == EditOpKind::DeleteBack && prev.kind == op_kind &&
               replacement.empty() &&
               rel_s + static_cast<uint32_t>(removed.size()) == prev.rel_start) {
      prev.removed.insert(0, removed);
      prev.rel_start = rel_s;
      prev.caret_after = caret_after;
      merged = true;
    }
  }
  if (!merged) {
    if (undo_stack_.size() >= kMaxUndoSteps) {
      undo_stack_.pop_front();
    }
    undo_stack_.push_back(EditRecord{rel_s, std::move(removed),
                                     std::string(replacement), caret_before,
                                     anchor_before, caret_after, op_kind});
  }
  redo_stack_.clear();
  edit_break_coalesce_ = (op_kind == EditOpKind::Other);

  ReplaceRange(s, e, replacement);
  edit_end_ = static_cast<uint32_t>(
      edit_end_ - (e - s) + static_cast<uint32_t>(replacement.size()));
  edit_caret_ = s + static_cast<uint32_t>(replacement.size());
  edit_anchor_.reset();
  edit_preferred_col_ = -1;
  SyncCursorToCaret(width, viewport_rows);
}

bool OrgViewModel::Undo(int width, int viewport_rows) {
  if (!editing_ || undo_stack_.empty()) {
    return false;
  }
  EditRecord rec = std::move(undo_stack_.back());
  undo_stack_.pop_back();
  const uint32_t s = edit_start_ + rec.rel_start;
  const uint32_t e = s + static_cast<uint32_t>(rec.inserted.size());
  ReplaceRange(s, e, rec.removed);
  edit_end_ = static_cast<uint32_t>(
      edit_end_ - static_cast<uint32_t>(rec.inserted.size()) +
      static_cast<uint32_t>(rec.removed.size()));
  edit_caret_ = edit_start_ + rec.caret_before;
  if (rec.anchor_before.has_value()) {
    edit_anchor_ = edit_start_ + *rec.anchor_before;
  } else {
    edit_anchor_.reset();
  }
  edit_preferred_col_ = -1;
  edit_break_coalesce_ = true;
  redo_stack_.push_back(std::move(rec));
  SyncCursorToCaret(width, viewport_rows);
  return true;
}

bool OrgViewModel::Redo(int width, int viewport_rows) {
  if (!editing_ || redo_stack_.empty()) {
    return false;
  }
  EditRecord rec = std::move(redo_stack_.back());
  redo_stack_.pop_back();
  const uint32_t s = edit_start_ + rec.rel_start;
  const uint32_t e = s + static_cast<uint32_t>(rec.removed.size());
  ReplaceRange(s, e, rec.inserted);
  edit_end_ = static_cast<uint32_t>(
      edit_end_ - static_cast<uint32_t>(rec.removed.size()) +
      static_cast<uint32_t>(rec.inserted.size()));
  edit_caret_ = edit_start_ + rec.caret_after;
  edit_anchor_.reset();
  edit_preferred_col_ = -1;
  edit_break_coalesce_ = true;
  undo_stack_.push_back(std::move(rec));
  SyncCursorToCaret(width, viewport_rows);
  return true;
}

std::pair<int, int> OrgViewModel::EditVisualRowBounds() const {
  const int n = static_cast<int>(rows_.size());
  int first_vrow = -1;
  int last_vrow = -1;
  for (int i = 0; i < n; ++i) {
    const VisualRow& r = rows_[static_cast<size_t>(i)];
    if (r.media_row < 0 && r.byte_end >= edit_start_ &&
        r.byte_start <= edit_end_) {
      if (first_vrow < 0) first_vrow = i;
      last_vrow = i;
    }
  }
  return {first_vrow, last_vrow};
}

void OrgViewModel::SelectAllInEdit(int width, int viewport_rows) {
  if (!editing_) {
    return;
  }
  edit_anchor_ = edit_start_;
  edit_caret_ = edit_end_;
  if (*edit_anchor_ == edit_caret_) {
    edit_anchor_.reset();
  }
  edit_preferred_col_ = -1;
  SyncCursorToCaret(width, viewport_rows);
}

void OrgViewModel::SelectLineAtCaret(int width, int viewport_rows) {
  if (!editing_) {
    return;
  }
  const auto& snap = syntax_.Snapshot();
  const std::string& src = snap.source;
  uint32_t start = edit_start_;
  int target_line = LineForByte(edit_caret_);
  if (HasSelection()) {
    const auto [lo, hi] = SelectionRange();
    const int lo_line = LineForByte(lo);
    const uint32_t lo_ls =
        std::max(edit_start_, snap.line_starts[static_cast<size_t>(lo_line)]);
    if (lo == lo_ls) {
      start = lo;
      target_line = LineForByte(hi);
    } else {
      start = lo_ls;
    }
  } else {
    start = std::max(edit_start_,
                     snap.line_starts[static_cast<size_t>(target_line)]);
  }
  const uint32_t le =
      std::min(edit_end_, snap.line_ends[static_cast<size_t>(target_line)]);
  const uint32_t end = (le < edit_end_ && src[le] == '\n') ? (le + 1) : le;
  edit_anchor_ = start;
  edit_caret_ = end;
  if (*edit_anchor_ == edit_caret_) {
    edit_anchor_.reset();
  }
  edit_preferred_col_ = -1;
  SyncCursorToCaret(width, viewport_rows);
}

void OrgViewModel::InsertTextAtCaret(std::string_view text,
                                     int width,
                                     int viewport_rows) {
  if (!editing_) {
    return;
  }
  const std::string normalized = NormalizeNewlines(text);
  const auto [lo, hi] = SelectionRange();
  ApplyEditReplace(lo, hi, normalized, width, viewport_rows);
}

std::string OrgViewModel::CopySelectionOrLine() const {
  if (!editing_) {
    return {};
  }
  if (HasSelection()) {
    return std::string(SelectedText());
  }
  const auto& snap = syntax_.Snapshot();
  const std::string& src = snap.source;
  const int ln = LineForByte(edit_caret_);
  const uint32_t ls =
      std::max(edit_start_, snap.line_starts[static_cast<size_t>(ln)]);
  const uint32_t le =
      std::min(edit_end_, snap.line_ends[static_cast<size_t>(ln)]);
  std::string out(src.substr(ls, le - ls));
  if (le < edit_end_ && src[le] == '\n') {
    out.push_back('\n');
  }
  return out;
}

std::string OrgViewModel::CutSelectionOrLine(int width, int viewport_rows) {
  if (!editing_) {
    return {};
  }
  if (HasSelection()) {
    const auto [lo, hi] = SelectionRange();
    std::string out(SelectedText());
    ApplyEditReplace(lo, hi, "", width, viewport_rows);
    return out;
  }
  const auto& snap = syntax_.Snapshot();
  const std::string& src = snap.source;
  const int ln = LineForByte(edit_caret_);
  const uint32_t ls =
      std::max(edit_start_, snap.line_starts[static_cast<size_t>(ln)]);
  const uint32_t le =
      std::min(edit_end_, snap.line_ends[static_cast<size_t>(ln)]);
  const bool trailing_nl = (le < edit_end_ && src[le] == '\n');
  const bool leading_nl = (!trailing_nl && ls > edit_start_ && src[ls - 1] == '\n');
  std::string out(src.substr(ls, le - ls));
  if (trailing_nl || leading_nl) {
    out.push_back('\n');
  }
  const uint32_t del_start = leading_nl ? (ls - 1) : ls;
  const uint32_t del_end = trailing_nl ? (le + 1) : le;
  if (del_end > del_start) {
    ApplyEditReplace(del_start, del_end, "", width, viewport_rows);
  }
  return out;
}

bool OrgViewModel::DeleteSelection(int width, int viewport_rows) {
  if (!HasSelection()) {
    return false;
  }
  const auto [lo, hi] = SelectionRange();
  ApplyEditReplace(lo, hi, "", width, viewport_rows);
  return true;
}

std::string_view OrgViewModel::EditedText() const {
  if (!editing_) {
    return {};
  }
  const std::string& src = syntax_.Snapshot().source;
  const uint32_t s = std::min(edit_start_, static_cast<uint32_t>(src.size()));
  const uint32_t e = std::clamp(edit_end_, s, static_cast<uint32_t>(src.size()));
  return std::string_view(src).substr(s, e - s);
}

bool OrgViewModel::MoveCaretToVisualPos(int visual_row,
                                        int col,
                                        int width,
                                        bool extend_selection,
                                        bool clamp_to_edit) {
  if (!editing_) {
    return false;
  }
  EnsureLayout(width);
  const auto& src = syntax_.Snapshot().source;
  uint32_t target = edit_caret_;
  int landed_vrow = visual_row;
  if (clamp_to_edit) {
    const auto [first_vrow, last_vrow] = EditVisualRowBounds();
    if (first_vrow < 0) {
      return false;
    }
    if (visual_row < first_vrow) {
      target = edit_start_;
      landed_vrow = first_vrow;
    } else if (visual_row > last_vrow) {
      target = edit_end_;
      landed_vrow = last_vrow;
    } else {
      while (landed_vrow < last_vrow &&
             rows_[static_cast<size_t>(landed_vrow)].media_row >= 0) {
        ++landed_vrow;
      }
      const VisualRow& row = rows_[static_cast<size_t>(landed_vrow)];
      const int local_col = std::max(0, col - row.indent_cols);
      const auto glyphs = ScanLineGlyphs(
          std::string_view(src).substr(row.byte_start, row.byte_end - row.byte_start),
          row.byte_start);
      target = row.byte_end;
      int x = 0;
      for (const auto& g : glyphs) {
        const int gw = std::max(1, g.width);
        if (local_col < x + gw) {
          target = g.byte_start;
          break;
        }
        x += gw;
      }
    }
  } else {
    if (visual_row < 0 || visual_row >= static_cast<int>(rows_.size())) {
      return false;
    }
    const VisualRow& row = rows_[static_cast<size_t>(visual_row)];
    if (row.media_row >= 0 || row.byte_end < edit_start_ ||
        row.byte_start > edit_end_) {
      return false;
    }
    const int local_col = std::max(0, col - row.indent_cols);
    const auto glyphs = ScanLineGlyphs(
        std::string_view(src).substr(row.byte_start, row.byte_end - row.byte_start),
        row.byte_start);
    target = row.byte_end;
    int x = 0;
    for (const auto& g : glyphs) {
      const int gw = std::max(1, g.width);
      if (local_col < x + gw) {
        target = g.byte_start;
        break;
      }
      x += gw;
    }
  }
  if (extend_selection) {
    if (!edit_anchor_.has_value()) {
      edit_anchor_ = edit_caret_;
    }
  } else {
    edit_anchor_.reset();
  }
  edit_caret_ = ClampUtf8Boundary(src, target, edit_start_, edit_end_);
  if (edit_anchor_.has_value() && *edit_anchor_ == edit_caret_) {
    edit_anchor_.reset();
  }
  edit_preferred_col_ = -1;
  edit_break_coalesce_ = true;
  cursor_visual_ = landed_vrow;
  cursor_line_ = rows_[static_cast<size_t>(landed_vrow)].source_line;
  return true;
}

bool OrgViewModel::HandleEditEvent(const ftxui::Event& event,
                                   int width,
                                   int viewport_rows) {
  using namespace ftxui;
  if (!editing_) {
    return false;
  }
  const std::string& in = event.input();
  const auto move_caret_to = [&](uint32_t target, bool extend) {
    if (extend) {
      if (!edit_anchor_.has_value()) {
        edit_anchor_ = edit_caret_;
      }
    } else {
      edit_anchor_.reset();
    }
    edit_caret_ =
        ClampUtf8Boundary(syntax_.Snapshot().source, target, edit_start_, edit_end_);
    if (edit_anchor_.has_value() && *edit_anchor_ == edit_caret_) {
      edit_anchor_.reset();
    }
    edit_preferred_col_ = -1;
    edit_break_coalesce_ = true;
    SyncCursorToCaret(width, viewport_rows);
  };

  if (HasCompletionPopup()) {
    const int n = static_cast<int>(completion_items_.size());
    if (event == Event::ArrowUp) {
      completion_index_ = (completion_index_ + n - 1) % n;
      return true;
    }
    if (event == Event::ArrowDown) {
      completion_index_ = (completion_index_ + 1) % n;
      return true;
    }
    if (event == Event::Tab || event == Event::Return) {
      const int idx = std::clamp(completion_index_, 0, n - 1);
      const std::string insert = completion_items_[static_cast<size_t>(idx)].insert_text;
      const uint32_t lo = std::clamp(completion_query_.replace_start, edit_start_, edit_end_);
      const uint32_t hi = std::clamp(completion_query_.replace_end, lo, edit_end_);
      DismissCompletion();
      ApplyEditReplace(lo, hi, insert, width, viewport_rows);
      return true;
    }
    if (event == Event::Escape) {
      DismissCompletion();
      return true;
    }
  }

  if (event == Event::CtrlZ) {
    DismissCompletion();
    Undo(width, viewport_rows);
    return true;
  }
  if (event == Event::CtrlU) {
    DismissCompletion();
    Redo(width, viewport_rows);
    return true;
  }
  if (event == Event::CtrlA) {
    DismissCompletion();
    SelectAllInEdit(width, viewport_rows);
    return true;
  }
  if (event == Event::CtrlL) {
    DismissCompletion();
    SelectLineAtCaret(width, viewport_rows);
    return true;
  }
  if (event == Event::Return) {
    DismissCompletion();
    const auto [lo, hi] = SelectionRange();
    ApplyEditReplace(lo, hi, "\n", width, viewport_rows);
    return true;
  }
  if (event == Event::Tab) {
    DismissCompletion();
    const auto [lo, hi] = SelectionRange();
    ApplyEditReplace(lo, hi, "  ", width, viewport_rows);
    return true;
  }
  const std::string& src = syntax_.Snapshot().source;
  if (event == Event::Backspace) {
    if (!DeleteSelection(width, viewport_rows) && edit_caret_ > edit_start_) {
      const uint32_t prev = PrevUtf8Offset(src, edit_caret_, edit_start_);
      ApplyEditReplace(prev, edit_caret_, "", width, viewport_rows,
                       EditOpKind::DeleteBack);
    }
    UpdateCompletion();
    return true;
  }
  if (event == Event::Delete) {
    if (!DeleteSelection(width, viewport_rows) && edit_caret_ < edit_end_) {
      const uint32_t next = NextUtf8Offset(src, edit_caret_, edit_end_);
      ApplyEditReplace(edit_caret_, next, "", width, viewport_rows);
    }
    UpdateCompletion();
    return true;
  }
  const bool shift_left = (in == "\x1b[1;2D");
  const bool shift_right = (in == "\x1b[1;2C");
  const bool shift_up = (in == "\x1b[1;2A");
  const bool shift_down = (in == "\x1b[1;2B");
  const bool ctrl_shift_left = (in == "\x1b[1;6D");
  const bool ctrl_shift_right = (in == "\x1b[1;6C");
  const bool ctrl_shift_up = (in == "\x1b[1;6A");
  const bool ctrl_shift_down = (in == "\x1b[1;6B");
  const bool shift_home = (in == "\x1b[1;2H");
  const bool shift_end = (in == "\x1b[1;2F");
  const bool shift_pgup = (in == "\x1b[5;2~");
  const bool shift_pgdn = (in == "\x1b[6;2~");

  if (event == Event::ArrowLeft || shift_left) {
    if (!shift_left && HasSelection()) {
      move_caret_to(SelectionRange().first, false);
    } else {
      move_caret_to(PrevUtf8Offset(src, edit_caret_, edit_start_), shift_left);
    }
    return true;
  }
  if (event == Event::ArrowRight || shift_right) {
    if (!shift_right && HasSelection()) {
      move_caret_to(SelectionRange().second, false);
    } else {
      move_caret_to(NextUtf8Offset(src, edit_caret_, edit_end_), shift_right);
    }
    return true;
  }
  if (event == Event::ArrowLeftCtrl || ctrl_shift_left) {
    uint32_t p = edit_caret_;
    while (p > edit_start_ &&
           !IsWordByte(static_cast<unsigned char>(
               src[PrevUtf8Offset(src, p, edit_start_)]))) {
      p = PrevUtf8Offset(src, p, edit_start_);
    }
    while (p > edit_start_ &&
           IsWordByte(static_cast<unsigned char>(
               src[PrevUtf8Offset(src, p, edit_start_)]))) {
      p = PrevUtf8Offset(src, p, edit_start_);
    }
    move_caret_to(p, ctrl_shift_left);
    return true;
  }
  if (event == Event::ArrowRightCtrl || ctrl_shift_right) {
    uint32_t p = edit_caret_;
    while (p < edit_end_ && !IsWordByte(static_cast<unsigned char>(src[p]))) {
      p = NextUtf8Offset(src, p, edit_end_);
    }
    while (p < edit_end_ && IsWordByte(static_cast<unsigned char>(src[p]))) {
      p = NextUtf8Offset(src, p, edit_end_);
    }
    move_caret_to(p, ctrl_shift_right);
    return true;
  }
  if (event == Event::Home || shift_home) {
    const auto& snap = syntax_.Snapshot();
    const int ln = LineForByte(edit_caret_);
    move_caret_to(
        std::max(edit_start_, snap.line_starts[static_cast<size_t>(ln)]),
        shift_home);
    return true;
  }
  if (event == Event::End || shift_end) {
    const auto& snap = syntax_.Snapshot();
    const int ln = LineForByte(edit_caret_);
    move_caret_to(std::min(edit_end_, snap.line_ends[static_cast<size_t>(ln)]),
                  shift_end);
    return true;
  }
  if (event == Event::ArrowUpCtrl || event == Event::ArrowDownCtrl ||
      ctrl_shift_up || ctrl_shift_down) {
    const bool down = (event == Event::ArrowDownCtrl || ctrl_shift_down);
    const bool extend = (ctrl_shift_up || ctrl_shift_down);
    const auto& snap = syntax_.Snapshot();
    const int start_line = LineForByte(edit_start_);
    const int end_line = LineForByte(edit_end_);
    const int cur_line = LineForByte(edit_caret_);
    const int step = down ? 1 : -1;
    auto is_blank_line = [&](int ln) {
      const uint32_t ls =
          std::max(edit_start_, snap.line_starts[static_cast<size_t>(ln)]);
      const uint32_t le =
          std::min(edit_end_, snap.line_ends[static_cast<size_t>(ln)]);
      for (uint32_t b = ls; b < le; ++b) {
        if (src[b] != ' ' && src[b] != '\t' && src[b] != '\r') {
          return false;
        }
      }
      return true;
    };
    uint32_t target = down ? edit_end_ : edit_start_;
    for (int ln = cur_line + step; ln >= start_line && ln <= end_line;
         ln += step) {
      if (is_blank_line(ln)) {
        target =
            std::max(edit_start_, snap.line_starts[static_cast<size_t>(ln)]);
        break;
      }
    }
    move_caret_to(target, extend);
    return true;
  }
  if (event == Event::PageUp || event == Event::PageDown || shift_pgup ||
      shift_pgdn) {
    const bool down = (event == Event::PageDown || shift_pgdn);
    const bool extend = (shift_pgup || shift_pgdn);
    EnsureLayout(width);
    const auto [first_vrow, last_vrow] = EditVisualRowBounds();
    if (first_vrow >= 0) {
      const int pref = (edit_preferred_col_ >= 0) ? edit_preferred_col_
                                                  : CaretVisualColumn();
      const int page = std::max(1, viewport_rows - 2);
      const int step = down ? 1 : -1;
      int next_vrow =
          std::clamp(cursor_visual_ + step * page, first_vrow, last_vrow);
      while (next_vrow >= first_vrow && next_vrow <= last_vrow &&
             rows_[static_cast<size_t>(next_vrow)].media_row >= 0) {
        next_vrow += step;
      }
      if (next_vrow < first_vrow || next_vrow > last_vrow) {
        next_vrow = down ? last_vrow : first_vrow;
      }
      const VisualRow& target = rows_[static_cast<size_t>(next_vrow)];
      if (MoveCaretToVisualPos(next_vrow, target.indent_cols + pref, width,
                               extend)) {
        edit_preferred_col_ = pref;
        pin_cursor_ = true;
        EnsureCursorVisible(viewport_rows);
      }
    }
    return true;
  }
  if (event == Event::ArrowUp || event == Event::ArrowDown || shift_up ||
      shift_down) {
    const bool down = (event == Event::ArrowDown || shift_down);
    const bool extend = (shift_up || shift_down);
    EnsureLayout(width);
    const int pref = (edit_preferred_col_ >= 0) ? edit_preferred_col_
                                                : CaretVisualColumn();
    const int step = down ? 1 : -1;
    const int n = static_cast<int>(rows_.size());
    int next_vrow = cursor_visual_ + step;
    while (next_vrow >= 0 && next_vrow < n &&
           rows_[static_cast<size_t>(next_vrow)].media_row >= 0) {
      next_vrow += step;
    }
    if (next_vrow >= 0 && next_vrow < n) {
      const VisualRow& target = rows_[static_cast<size_t>(next_vrow)];
      if (MoveCaretToVisualPos(next_vrow, target.indent_cols + pref, width,
                               extend)) {
        edit_preferred_col_ = pref;
        pin_cursor_ = true;
        EnsureCursorVisible(viewport_rows);
        return true;
      }
    }
    if (!extend) {
      edit_anchor_.reset();
    }
    return false;
  }
  if (event.is_character() && !in.empty()) {
    const bool had_sel = HasSelection();
    const auto [lo, hi] = SelectionRange();
    const bool is_space = (in.size() == 1 && (in[0] == ' ' || in[0] == '\t'));
    const EditOpKind kind =
        had_sel ? EditOpKind::Other
                : (is_space ? EditOpKind::InsertSpace : EditOpKind::InsertWord);
    ApplyEditReplace(lo, hi, in, width, viewport_rows, kind);
    UpdateCompletion();
    return true;
  }
  return false;
}

ftxui::Element OrgViewModel::Render(int width,
                                    int viewport_rows,
                                    bool focused) {
  using namespace ftxui;
  EnsureLayout(width);
  const int vp = std::max(1, viewport_rows);
  if (pin_cursor_) {
    EnsureCursorVisible(vp);
    pin_cursor_ = false;
  } else {
    const int max_scroll = std::max(0, static_cast<int>(rows_.size()) - vp);
    scroll_y_ = std::clamp(scroll_y_, 0, max_scroll);
  }

  const auto& snap = syntax_.Snapshot();
  const int end = std::min(static_cast<int>(rows_.size()), scroll_y_ + vp);
  size_t hl_cursor = 0;
  if (scroll_y_ < end) {
    const uint32_t first_byte = rows_[static_cast<size_t>(scroll_y_)].byte_start;
    while (hl_cursor < snap.highlights.size() &&
           snap.highlights[hl_cursor].end_byte <= first_byte) {
      ++hl_cursor;
    }
  }

  const std::optional<LinkSpan> active_link =
      (focused && !editing_) ? SelectedLinkAtCursor() : std::nullopt;
  const std::optional<std::pair<uint32_t, uint32_t>> active_selection =
      (focused && HasSelection())
          ? std::optional<std::pair<uint32_t, uint32_t>>(SelectionRange())
          : std::nullopt;
  std::unordered_set<std::string> visible_media;
  Elements slice;
  slice.reserve(static_cast<size_t>(std::max(0, end - scroll_y_)));
  int i = scroll_y_;
  while (i < end) {
    const VisualRow& row = rows_[static_cast<size_t>(i)];
    if (row.media_row >= 0) {
      int j = i + 1;
      while (j < end) {
        const VisualRow& next = rows_[static_cast<size_t>(j)];
        if (next.source_line != row.source_line ||
            next.media_key != row.media_key || next.media_row < 0) {
          break;
        }
        ++j;
      }
      const int span_rows = j - i;
      const int indent_step =
          options_.org_indent ? std::max(0, options_.indent_step) : 0;
      const int row_limit = std::max(1, layout_width_ - row.indent_cols);
      Element block_el;
      if (inline_media_enabled_ && media_hooks_.resolve) {
        if (const auto mlink = MediaLinkAtLine(row.source_line)) {
          const ResolvedMedia res =
              media_hooks_.resolve(*mlink, row_limit, MediaMaxRowsFor(*mlink));
          if (res.image && res.rows > 0 && res.cols > 0) {
            if (res.is_animated) {
              visible_media.insert(row.media_key);
            }
            Elements hparts;
            if (row.guide_levels > 0 && indent_step > 0) {
              Elements gutter_rows;
              gutter_rows.reserve(static_cast<size_t>(span_rows));
              for (int k = 0; k < span_rows; ++k) {
                gutter_rows.push_back(RenderIndentPrefix(
                    row.guide_levels, indent_step, row.guide_readonly_mask,
                    indent_base_level_ - 1));
              }
              hparts.push_back(vbox(std::move(gutter_rows)));
            }
            hparts.push_back(std::make_shared<SlicedMediaNode>(
                kittyImage(res.image), res.cols, row.media_row, span_rows,
                res.rows));
            hparts.push_back(filler());
            block_el = hbox(std::move(hparts));
          }
        }
      }
      if (!block_el) {
        Elements blanks;
        for (int k = 0; k < span_rows; ++k) {
          blanks.push_back(
              row.guide_levels > 0 && indent_step > 0
                  ? RenderIndentPrefix(row.guide_levels, indent_step,
                                       row.guide_readonly_mask,
                                       indent_base_level_ - 1)
                  : text(""));
        }
        block_el = vbox(std::move(blanks));
      }
      slice.push_back(std::move(block_el));
      i = j;
      continue;
    }

    while (hl_cursor < snap.highlights.size() &&
           snap.highlights[hl_cursor].end_byte <= row.byte_start) {
      ++hl_cursor;
    }

    std::string media_suffix;
    const bool is_last_text_row =
        (i + 1 >= static_cast<int>(rows_.size())) ||
        rows_[static_cast<size_t>(i + 1)].source_line != row.source_line ||
        rows_[static_cast<size_t>(i + 1)].media_row >= 0;
    if (is_last_text_row && inline_media_enabled_ && !row.is_folded &&
        media_hooks_.resolve) {
      if (const auto mlink = MediaLinkAtLine(row.source_line)) {
        if (folded_media_lines_.contains(row.source_line)) {
          media_suffix = "...";
        } else {
          const ResolvedMedia res = media_hooks_.resolve(
              *mlink, std::max(1, layout_width_ - row.indent_cols),
              MediaMaxRowsFor(*mlink));
          if (res.missing) {
            media_suffix = "  missing";
          } else if (res.is_animated && focused &&
                     cursor_line_ == row.source_line &&
                     !res.status_suffix.empty()) {
            media_suffix = "  " + res.status_suffix;
          }
        }
      }
    }

    const LinkSpan* row_active_link =
        (active_link && row.source_line == cursor_line_) ? &*active_link
                                                         : nullptr;
    LinkSpan hovered_span;
    const LinkSpan* row_hovered_link = nullptr;
    if (focused && row.source_line == hovered_link_line_ &&
        hovered_link_end_ > hovered_link_start_ &&
        !(editing_ && hovered_link_end_ > edit_start_ &&
          hovered_link_start_ < edit_end_)) {
      hovered_span.line = hovered_link_line_;
      hovered_span.start_byte = hovered_link_start_;
      hovered_span.end_byte = hovered_link_end_;
      row_hovered_link = &hovered_span;
    }
    const int indent_step =
        options_.org_indent ? std::max(0, options_.indent_step) : 0;
    const int row_limit = std::max(1, layout_width_ - row.indent_cols);
    std::optional<InlineScheduledInfo> inline_sched;
    if (options_.inline_scheduled) {
      inline_sched = FindScheduledForHeadline(snap, row.source_line);
      if (!inline_sched) {
        inline_sched = FindScheduledForPlanningLine(snap, row.source_line);
      }
      if (inline_sched &&
          !IsInlineScheduledActive(inline_sched->headline_line,
                                   inline_sched->planning_line)) {
        inline_sched.reset();
      }
    }
    const auto replacements =
        BuildLineReplacements(snap, row.source_line,
                              ShouldConcealLine(row.source_line),
                              ShouldRenderMathOnLine(row.source_line),
                              ShouldDecorateHeadlineOnLine(row.source_line),
                              ShouldCollapseHeadlineStarsOnLine(row.source_line),
                              inline_sched ? &*inline_sched : nullptr);
    const std::optional<uint32_t> row_caret =
        (focused && editing_ && caret_visible_ && i == cursor_visual_)
            ? std::optional<uint32_t>(edit_caret_)
            : std::nullopt;
    Element line;
    if (row.math_line_idx >= 0 &&
        row.math_line_idx < static_cast<int>(math_lines_.size())) {
      Elements parts;
      AppendIndentGuides(parts, row.guide_levels, indent_step,
                         row.guide_readonly_mask, indent_base_level_ - 1);
      if (row.left_pad_cols > 0) {
        parts.push_back(
            text(std::string(static_cast<size_t>(row.left_pad_cols), ' ')));
      }
      parts.push_back(ApplyHighlight(
          text(math_lines_[static_cast<size_t>(row.math_line_idx)]),
          HighlightKind::Formula));
      parts.push_back(filler());
      line = hbox(std::move(parts)) | xflex;
    } else if (row.table_row_idx >= 0 &&
               row.table_row_idx < static_cast<int>(table_rows_.size())) {
      const TableRowLayout& tr =
          table_rows_[static_cast<size_t>(row.table_row_idx)];
      Elements parts;
      AppendIndentGuides(parts, row.guide_levels, indent_step,
                         row.guide_readonly_mask, indent_base_level_ - 1);
      if (row.left_pad_cols > 0) {
        parts.push_back(
            text(std::string(static_cast<size_t>(row.left_pad_cols), ' ')));
      }
      if (tr.is_separator) {
        const std::string_view left =
            tr.is_first ? "┌" : (tr.is_last ? "└" : "├");
        const std::string_view mid =
            tr.is_first ? "┬" : (tr.is_last ? "┴" : "┼");
        const std::string_view right =
            tr.is_first ? "┐" : (tr.is_last ? "┘" : "┤");
        std::string border(left);
        for (size_t c = 0; c < tr.col_widths.size(); ++c) {
          if (c > 0) {
            border.append(mid);
          }
          border.append(RepeatUtf8("─", tr.col_widths[c] + 2));
        }
        border.append(right);
        parts.push_back(text(std::move(border)) | dim);
      } else {
        size_t cell_hl = hl_cursor;
        for (const auto& cell : tr.cells) {
          parts.push_back(text("│") | dim);
          parts.push_back(text(" "));
          while (cell_hl < snap.highlights.size() &&
                 snap.highlights[cell_hl].end_byte <= cell.byte_start) {
            ++cell_hl;
          }
          int col = 0;
          AppendStyledByteSlice(snap, cell.byte_start, cell.byte_end, cell_hl,
                                replacements, row_active_link, row_hovered_link,
                                std::nullopt, std::nullopt, false, false, parts,
                                col);
          const int pad = std::max(0, cell.col_width - col);
          parts.push_back(
              text(std::string(static_cast<size_t>(pad + 1), ' ')));
        }
        parts.push_back(text("│") | dim);
      }
      if (!media_suffix.empty()) {
        parts.push_back(text(std::string(media_suffix)) | dim);
      }
      parts.push_back(filler());
      line = hbox(std::move(parts)) | xflex;
    } else {
      line = RenderStyledRow(snap, row, hl_cursor, row_limit, replacements,
                             media_suffix, indent_step, indent_base_level_ - 1,
                             row_active_link, row_hovered_link, row_caret,
                             active_selection, is_last_text_row) |
             xflex;
    }
    const bool is_highlighted = highlighted_lines_.contains(row.source_line);
    if (focused && i == cursor_visual_) {
      const Color row_bg = editing_
                               ? Color::RGB(28, 42, 48)
                               : (is_highlighted ? Color::RGB(56, 52, 36)
                                                 : Color::RGB(38, 42, 52));
      line = std::move(line) | bgcolor(row_bg);
    } else if (is_highlighted) {
      line = std::move(line) | bgcolor(Color::RGB(44, 39, 24));
    }
    slice.push_back(std::move(line));
    ++i;
  }

  if (media_hooks_.on_visible_changed && visible_media != last_visible_media_) {
    last_visible_media_ = std::move(visible_media);
    media_hooks_.on_visible_changed(last_visible_media_);
  }
  Element base_el = vbox(std::move(slice)) | xflex | yflex_grow;
  if (focused && HasCompletionPopup()) {
    const int pop_h = static_cast<int>(completion_items_.size());
    const int caret_y = std::clamp(cursor_visual_ - scroll_y_, 0, vp - 1);
    const int below_space = vp - 1 - caret_y;
    const int top_y = (below_space >= pop_h)
                          ? (caret_y + 1)
                          : std::max(0, caret_y - pop_h);
    const int pop_w = std::clamp(width - 4, 24, 68);
    Elements pop_rows;
    for (size_t idx = 0; idx < completion_items_.size(); ++idx) {
      const auto& item = completion_items_[idx];
      const bool sel = (static_cast<int>(idx) == completion_index_);
      Element row = hbox({
                        text(" " + item.label + " "),
                        filler(),
                        text(item.detail.empty() ? "" : (item.detail + " ")) | dim,
                    }) |
                    size(WIDTH, EQUAL, pop_w);
      if (sel) {
        row = std::move(row) | bold | inverted;
      } else {
        row = std::move(row) | color(Color::GrayLight);
      }
      pop_rows.push_back(std::move(row));
    }
    Elements overlay_rows;
    for (int y = 0; y < top_y; ++y) {
      overlay_rows.push_back(text(""));
    }
    overlay_rows.push_back(hbox({
        text("  "),
        vbox(std::move(pop_rows)) | bgcolor(Color::RGB(24, 27, 36)) | clear_under,
    }));
    return dbox({std::move(base_el), vbox(std::move(overlay_rows))});
  }
  return base_el;
}

ftxui::Component MakeOrgView(OrgViewComponentConfig config) {
  using namespace ftxui;
  auto box = std::make_shared<Box>();
  auto base = Renderer([config, box]() -> Element {
    if (!config.model) {
      return text("");
    }
    const int w = config.width ? config.width()
                               : std::max(1, box->x_max - box->x_min + 1);
    const int h = config.height ? config.height()
                                : std::max(1, box->y_max - box->y_min + 1);
    const bool foc = config.focused ? config.focused() : false;
    return config.model->Render(w, h, foc) | reflect(*box);
  });

  return CatchEvent(base, [config, box](Event event) -> bool {
    if (!config.model) return false;
    const int w = config.width ? config.width()
                               : std::max(1, box->x_max - box->x_min + 1);
    const int h = config.height ? config.height()
                                : std::max(1, box->y_max - box->y_min + 1);

    if (event.is_mouse()) {
      const auto& m = event.mouse();
      if (!box->Contain(m.x, m.y)) {
        return config.model->ClearHoveredLink();
      }
      if (m.motion == Mouse::Moved && m.button == Mouse::None) {
        const bool foc = !config.focused || config.focused();
        if (!foc) {
          return config.model->ClearHoveredLink();
        }
        const int vrow = config.model->ScrollY() + (m.y - box->y_min);
        const int col = m.x - box->x_min;
        return config.model->SetHoveredLinkAtVisualPos(vrow, col, w);
      }
      if (m.button == Mouse::WheelUp) {
        config.model->ScrollBy(-3, w, h);
        return true;
      }
      if (m.button == Mouse::WheelDown) {
        config.model->ScrollBy(3, w, h);
        return true;
      }
      if (m.button == Mouse::Left && m.motion == Mouse::Pressed) {
        const int vrow = config.model->ScrollY() + (m.y - box->y_min);
        const int col = m.x - box->x_min;
        if (config.model->IsEditing()) {
          return config.model->MoveCaretToVisualPos(vrow, col, w);
        }
        const auto& rows = config.model->Rows(w);
        const bool clicked_media =
            (vrow >= 0 && vrow < static_cast<int>(rows.size()) &&
             rows[static_cast<size_t>(vrow)].media_row >= 0);
        const bool same_row = (vrow == config.model->CursorVisualRow());
        // Hit-test links before moving the cursor so descriptive link expansion
        // on the clicked line does not shift coordinates under the pointer.
        const auto clicked_link =
            clicked_media ? std::nullopt
                          : config.model->LinkAtVisualPos(vrow, col, w);
        config.model->SelectVisualRow(vrow, w);
        if (clicked_media) {
          if (config.model->IsAnimatedMediaAtLine(
                  config.model->CursorSourceLine(), w)) {
            config.model->TogglePlayMediaAtCursor();
          }
        } else if (clicked_link) {
          config.model->SelectLinkAt(clicked_link->line,
                                     clicked_link->start_byte);
          if (config.callbacks.on_follow_link) {
            config.callbacks.on_follow_link(*clicked_link);
          }
        } else if (same_row) {
          if (!config.model->ToggleFoldAtCursor()) {
            config.model->ActivateAtCursor(config.callbacks);
          }
        }
        return true;
      }
      return false;
    }

    if (config.focused && !config.focused()) return false;

    if (event == Event::ArrowUp) {
      config.model->MoveCursor(-1, w, h);
      return true;
    }
    if (event == Event::ArrowDown) {
      config.model->MoveCursor(1, w, h);
      return true;
    }
    if (event == Event::ArrowUpCtrl) {
      config.model->MoveToAdjacentBlankLine(-1, w, h);
      return true;
    }
    if (event == Event::ArrowDownCtrl) {
      config.model->MoveToAdjacentBlankLine(1, w, h);
      return true;
    }
    if (event == Event::ArrowLeft) {
      return config.model->CycleLinkAtCursor(-1, w, h);
    }
    if (event == Event::ArrowRight) {
      return config.model->CycleLinkAtCursor(1, w, h);
    }
    if (event == Event::Tab) {
      return config.model->ToggleFoldAtCursor();
    }
    if (event == Event::TabReverse) {
      config.model->GlobalFoldCycle();
      return true;
    }
    if (event == Event::Return) {
      if (config.model->ActivateAtCursor(config.callbacks)) {
        return true;
      }
      return config.model->ToggleFoldAtCursor();
    }
    if (event == Event::AltC || event == Event::Character('y')) {
      return config.model->CopyBlockAtCursor(config.callbacks);
    }
    if (event == Event::Character('m')) {
      return config.model->ToggleMuteMediaAtCursor();
    }
    if (event == Event::Character('[')) {
      return config.model->SeekMediaAtCursor(-5.0);
    }
    if (event == Event::Character(']')) {
      return config.model->SeekMediaAtCursor(5.0);
    }
    return false;
  });
}

VisualRow MakeTextRow(int source_line,
                      uint32_t byte_start,
                      uint32_t byte_end,
                      bool continuation,
                      bool is_fold_header,
                      bool is_folded,
                      int guide_levels = 0,
                      int indent_cols = 0,
                      uint64_t guide_readonly_mask = 0) {
  VisualRow r;
  r.source_line = source_line;
  r.byte_start = byte_start;
  r.byte_end = byte_end;
  r.continuation = continuation;
  r.is_fold_header = is_fold_header;
  r.is_folded = is_folded;
  r.guide_levels = guide_levels;
  r.guide_readonly_mask = guide_readonly_mask;
  r.indent_cols = indent_cols;
  return r;
}

}  // namespace ftxui_org
