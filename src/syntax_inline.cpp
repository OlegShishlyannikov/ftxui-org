#include "syntax_internal.hpp"

#include <algorithm>
#include <cctype>
#include <optional>
#include <utility>

namespace ftxui_org::detail {

namespace {

LinkKind ClassifyLink(std::string_view target) {
  if (target.starts_with("id:")) return LinkKind::Id;
  if (target.starts_with("file:")) return LinkKind::File;
  if (target.starts_with("http://") || target.starts_with("https://")) {
    return LinkKind::Url;
  }
  if (target.size() >= 2 && target.front() == '*') {
    return LinkKind::Heading;
  }
  return LinkKind::Other;
}

int ParseAttrWidthPx(std::string_view value) {
  const std::string low = ToLowerAscii(value);
  const size_t key = low.find(":width");
  if (key == std::string::npos) {
    return 0;
  }
  size_t i = key + 6;
  if (i >= value.size() || (value[i] != ' ' && value[i] != '\t')) {
    return 0;
  }
  while (i < value.size() && (value[i] == ' ' || value[i] == '\t')) {
    ++i;
  }
  int result = 0;
  bool any_digit = false;
  while (i < value.size() &&
         std::isdigit(static_cast<unsigned char>(value[i]))) {
    any_digit = true;
    const int d = value[i] - '0';
    if (result > 100000) {
      return 100000;
    }
    result = result * 10 + d;
    ++i;
  }
  if (!any_digit || result <= 0) {
    return 0;
  }
  // Ignore percentage widths such as ":width 50%".
  if (i < value.size() && value[i] == '%') {
    return 0;
  }
  return result;
}

bool IsEmphasisBoundaryBefore(const std::string& src, uint32_t pos) {
  if (pos == 0) return true;
  const char c = src[pos - 1];
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '-' ||
         c == '(' || c == '{' || c == '\'' || c == '"';
}

bool IsEmphasisBoundaryAfter(const std::string& src, uint32_t pos) {
  if (pos >= src.size()) return true;
  const char c = src[pos];
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '-' ||
         c == '.' || c == ',' || c == ';' || c == ':' || c == '!' ||
         c == '?' || c == '\'' || c == '"' || c == ')' || c == '}' ||
         c == '[';
}

std::optional<HighlightKind> MarkerHighlight(char marker) {
  switch (marker) {
    case '*':
      return HighlightKind::Bold;
    case '/':
      return HighlightKind::Italic;
    case '_':
      return HighlightKind::Underline;
    case '~':
    case '=':
    case '`':
      return HighlightKind::CodeInline;
    case '+':
      return HighlightKind::Strike;
    default:
      return std::nullopt;
  }
}

bool IsAsciiDigit(char c) {
  return c >= '0' && c <= '9';
}

uint32_t LineLimitFrom(const std::string& s, uint32_t pos, uint32_t limit) {
  const size_t nl = s.find('\n', pos);
  return (nl == std::string::npos)
             ? limit
             : std::min<uint32_t>(limit, static_cast<uint32_t>(nl));
}

bool TryParseTimestampAt(const std::string& s,
                         uint32_t pos,
                         uint32_t limit,
                         uint32_t& end_out,
                         bool& active_out) {
  if (pos + 11 >= limit) {
    return false;
  }
  const char open = s[pos];
  if (open != '<' && open != '[') {
    return false;
  }
  const char close = (open == '<') ? '>' : ']';
  // Require YYYY-MM-DD directly after delimiter.
  if (!IsAsciiDigit(s[pos + 1]) || !IsAsciiDigit(s[pos + 2]) ||
      !IsAsciiDigit(s[pos + 3]) || !IsAsciiDigit(s[pos + 4]) ||
      s[pos + 5] != '-' || !IsAsciiDigit(s[pos + 6]) ||
      !IsAsciiDigit(s[pos + 7]) || s[pos + 8] != '-' ||
      !IsAsciiDigit(s[pos + 9]) || !IsAsciiDigit(s[pos + 10])) {
    return false;
  }
  const char after_date = s[pos + 11];
  if (after_date != close && after_date != ' ') {
    return false;
  }
  uint32_t p = pos + 11;
  while (p < limit) {
    const char c = s[p];
    if (c == close) {
      end_out = p + 1;
      active_out = (open == '<');
      return true;
    }
    if (c == open || c == '\n' || c == '\r') {
      return false;
    }
    ++p;
  }
  return false;
}

bool TryParseCookieAt(const std::string& s,
                      uint32_t pos,
                      uint32_t limit,
                      uint32_t& end_out) {
  if (pos + 2 >= limit || s[pos] != '[') {
    return false;
  }
  uint32_t p = pos + 1;
  while (p < limit && IsAsciiDigit(s[p])) {
    ++p;
  }
  if (p >= limit) {
    return false;
  }
  if (s[p] == '%') {
    if (p + 1 < limit && s[p + 1] == ']') {
      end_out = p + 2;
      return true;
    }
    return false;
  }
  if (s[p] == '/') {
    ++p;
    while (p < limit && IsAsciiDigit(s[p])) {
      ++p;
    }
    if (p < limit && s[p] == ']') {
      end_out = p + 1;
      return true;
    }
  }
  return false;
}

bool TryScanSingleCharDelim(const std::string& s,
                            uint32_t& i,
                            uint32_t limit,
                            char marker,
                            HighlightKind kind,
                            std::vector<HighlightSpan>& highlights_out) {
  if (i + 2 >= limit || !IsEmphasisBoundaryBefore(s, i) || s[i + 1] == ' ' ||
      s[i + 1] == '\t' || s[i + 1] == '\n' || s[i + 1] == marker) {
    return false;
  }
  const uint32_t line_lim = LineLimitFrom(s, i, limit);
  size_t close = i + 1;
  while (close < line_lim) {
    close = s.find(marker, close);
    if (close == std::string::npos || close >= line_lim) {
      return false;
    }
    if (close > i + 1 && s[close - 1] != ' ' && s[close - 1] != '\t' &&
        IsEmphasisBoundaryAfter(s, static_cast<uint32_t>(close + 1))) {
      const uint32_t end = static_cast<uint32_t>(close + 1);
      highlights_out.push_back({i, end, kind});
      i = end;
      return true;
    }
    ++close;
  }
  return false;
}

bool TryScanBracketLink(const OrgSnapshot& snap,
                        uint32_t& i,
                        uint32_t limit,
                        std::vector<LinkSpan>& links_out,
                        std::vector<HighlightSpan>& highlights_out) {
  const std::string& s = snap.source;
  if (i + 3 >= limit || s[i] != '[' || s[i + 1] != '[') {
    return false;
  }
  const uint32_t line_lim = LineLimitFrom(s, i, limit);
  const size_t close = s.find("]]", i + 2);
  if (close == std::string::npos || close + 2 > line_lim) {
    return false;
  }
  const uint32_t link_end = static_cast<uint32_t>(close + 2);
  const std::string_view inner = Slice(s, i + 2, static_cast<uint32_t>(close));
  const size_t split = inner.find("][");
  LinkSpan link;
  link.line = LineForByte(snap, i);
  link.start_byte = i;
  link.end_byte = link_end;
  if (split != std::string_view::npos) {
    link.target = std::string(inner.substr(0, split));
    link.label = std::string(inner.substr(split + 2));
  } else {
    link.target = std::string(inner);
  }
  link.kind = ClassifyLink(link.target);
  links_out.push_back(std::move(link));
  highlights_out.push_back({i, link_end, HighlightKind::Link});
  i = link_end;
  return true;
}

bool TryScanBareUrl(const OrgSnapshot& snap,
                    uint32_t& i,
                    uint32_t limit,
                    std::vector<LinkSpan>& links_out,
                    std::vector<HighlightSpan>& highlights_out) {
  const std::string& s = snap.source;
  if (!((i + 8 < limit && std::string_view(s).substr(i, 8) == "https://") ||
        (i + 7 < limit && std::string_view(s).substr(i, 7) == "http://"))) {
    return false;
  }
  uint32_t end = i;
  while (end < limit) {
    const char c = s[end];
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '<' ||
        c == '>' || c == '"' || c == '\'' || c == ')' || c == ']') {
      break;
    }
    ++end;
  }
  while (end > i && (s[end - 1] == '.' || s[end - 1] == ',' ||
                     s[end - 1] == ';' || s[end - 1] == ':')) {
    --end;
  }
  if (end <= i + 7) {
    return false;
  }
  LinkSpan link;
  link.line = LineForByte(snap, i);
  link.start_byte = i;
  link.end_byte = end;
  link.kind = LinkKind::Url;
  link.target = std::string(Slice(s, i, end));
  links_out.push_back(std::move(link));
  highlights_out.push_back({i, end, HighlightKind::Link});
  i = end;
  return true;
}

bool TryScanLatexFormula(
    const OrgSnapshot& snap,
    uint32_t& i,
    uint32_t limit,
    std::vector<FormulaSpan>& formulas_out,
    std::vector<HighlightSpan>& highlights_out,
    std::vector<std::pair<int, int>>* multiline_out) {
  const std::string& s = snap.source;
  if (s[i] != '$' || (i > 0 && s[i - 1] == '\\')) {
    return false;
  }
  if (i + 4 < limit && s[i + 1] == '$') {
    size_t close = i + 2;
    bool found = false;
    while (close + 1 < limit) {
      close = s.find("$$", close);
      if (close == std::string::npos || close + 2 > limit) {
        break;
      }
      if (s[close - 1] != '\\') {
        found = true;
        break;
      }
      close += 2;
    }
    if (found) {
      const uint32_t f_end = static_cast<uint32_t>(close + 2);
      const std::string_view tex =
          TrimAsciiAndNewlines(Slice(s, i + 2, static_cast<uint32_t>(close)));
      if (!tex.empty()) {
        FormulaSpan span;
        span.line = LineForByte(snap, i);
        span.end_line = LineForByte(snap, f_end - 1);
        span.start_byte = i;
        span.end_byte = f_end;
        span.display = true;
        span.tex = std::string(tex);
        if (multiline_out && span.end_line > span.line) {
          multiline_out->emplace_back(span.line, span.end_line);
        }
        formulas_out.push_back(std::move(span));
        highlights_out.push_back({i, f_end, HighlightKind::Formula});
        i = f_end;
        return true;
      }
    }
    return false;
  }

  if (i + 2 < limit && s[i + 1] != '$' && s[i + 1] != ' ' &&
      s[i + 1] != '\t' && s[i + 1] != '\n' && s[i + 1] != '\r' &&
      (IsEmphasisBoundaryBefore(s, i) || s[i - 1] == '[')) {
    const uint32_t line_lim = LineLimitFrom(s, i, limit);
    size_t close = i + 1;
    bool found = false;
    while (close < line_lim) {
      close = s.find('$', close);
      if (close == std::string::npos || close >= line_lim) {
        break;
      }
      if (s[close - 1] == '\\') {
        ++close;
        continue;
      }
      // Unescaped '$' cannot occur inside inline LaTeX math, so if the
      // first unescaped '$' fails closing checks (e.g. currency "$5 and
      // $10"), abort rather than pairing with a later '$' on the line.
      const uint32_t after = static_cast<uint32_t>(close + 1);
      if (close > i + 1 && s[close - 1] != ' ' && s[close - 1] != '\t' &&
          (IsEmphasisBoundaryAfter(s, after) || s[after] == ']')) {
        found = true;
      }
      break;
    }
    if (found) {
      const uint32_t f_end = static_cast<uint32_t>(close + 1);
      const std::string_view tex =
          TrimAscii(Slice(s, i + 1, static_cast<uint32_t>(close)));
      if (!tex.empty()) {
        FormulaSpan span;
        span.line = LineForByte(snap, i);
        span.end_line = span.line;
        span.start_byte = i;
        span.end_byte = f_end;
        span.display = false;
        span.tex = std::string(tex);
        formulas_out.push_back(std::move(span));
        highlights_out.push_back({i, f_end, HighlightKind::Formula});
        i = f_end;
        return true;
      }
    }
  }
  return false;
}

bool TryScanEmphasis(const std::string& s,
                     uint32_t& i,
                     uint32_t limit,
                     std::vector<HighlightSpan>& highlights_out) {
  const char marker = s[i];
  // Support **bold** Markdown shorthand alongside Org *bold*.
  if (marker == '*' && i + 4 < limit && s[i + 1] == '*' &&
      IsEmphasisBoundaryBefore(s, i) && s[i + 2] != ' ' && s[i + 2] != '\t' &&
      s[i + 2] != '\n' && s[i + 2] != '*') {
    const uint32_t line_lim = LineLimitFrom(s, i, limit);
    const size_t close = s.find("**", i + 2);
    if (close != std::string::npos && close > i + 2 &&
        close + 2 <= line_lim && s[close - 1] != ' ' &&
        IsEmphasisBoundaryAfter(s, static_cast<uint32_t>(close + 2))) {
      const uint32_t end = static_cast<uint32_t>(close + 2);
      highlights_out.push_back({i, end, HighlightKind::Bold});
      i = end;
      return true;
    }
  }
  if (const auto kind = MarkerHighlight(marker); kind.has_value()) {
    return TryScanSingleCharDelim(s, i, limit, marker, *kind, highlights_out);
  }
  return false;
}

}  // namespace

std::string ToLowerAscii(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (char c : sv) {
    out.push_back(
        static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  return out;
}

std::string ToUpperAscii(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (char c : sv) {
    out.push_back(
        static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
  }
  return out;
}

std::string_view Slice(const std::string& src, uint32_t start, uint32_t end) {
  if (start >= src.size() || end <= start) {
    return {};
  }
  end = std::min<uint32_t>(end, static_cast<uint32_t>(src.size()));
  return std::string_view(src).substr(start, end - start);
}

std::string_view NodeSlice(const std::string& src, TSNode node) {
  return Slice(src, ts_node_start_byte(node), ts_node_end_byte(node));
}

std::string_view TrimAscii(std::string_view sv) {
  while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) {
    sv.remove_suffix(1);
  }
  return sv;
}

std::string_view TrimAsciiAndNewlines(std::string_view sv) {
  while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' ||
                         sv.front() == '\r' || sv.front() == '\n')) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' ||
                         sv.back() == '\r' || sv.back() == '\n')) {
    sv.remove_suffix(1);
  }
  return sv;
}

std::string_view LeadingIndent(std::string_view line) noexcept {
  size_t i = 0;
  while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
    ++i;
  }
  return line.substr(0, i);
}

void BuildLineTable(OrgSnapshot& snap) {
  snap.line_starts.clear();
  snap.line_ends.clear();
  const std::string& s = snap.source;
  uint32_t start = 0;
  const uint32_t n = static_cast<uint32_t>(s.size());
  while (start <= n) {
    const size_t nl = s.find('\n', start);
    const bool eof = (nl == std::string::npos);
    const uint32_t end = eof ? n : static_cast<uint32_t>(nl);
    if (eof && start == n && !snap.line_starts.empty()) {
      break;
    }
    uint32_t visible_end = end;
    if (visible_end > start && s[visible_end - 1] == '\r') {
      --visible_end;
    }
    snap.line_starts.push_back(start);
    snap.line_ends.push_back(visible_end);
    if (eof) {
      break;
    }
    start = end + 1;
  }
  if (snap.line_starts.empty()) {
    snap.line_starts.push_back(0);
    snap.line_ends.push_back(0);
  }
}

int LineForByte(const OrgSnapshot& snap, uint32_t byte) {
  auto it =
      std::upper_bound(snap.line_starts.begin(), snap.line_starts.end(), byte);
  if (it == snap.line_starts.begin()) {
    return 0;
  }
  return static_cast<int>((it - snap.line_starts.begin()) - 1);
}

TSPoint PointForByte(const OrgSnapshot& snap, uint32_t byte) {
  if (byte >= snap.source.size() && !snap.source.empty() &&
      snap.source.back() == '\n') {
    return TSPoint{static_cast<uint32_t>(snap.line_starts.size()), 0};
  }
  const int row = LineForByte(snap, byte);
  const uint32_t line_start = snap.line_starts[static_cast<size_t>(row)];
  const uint32_t col = byte >= line_start ? (byte - line_start) : 0;
  return TSPoint{static_cast<uint32_t>(row), col};
}

TSPoint AdvancePoint(TSPoint start, std::string_view text) {
  uint32_t row = start.row;
  uint32_t col = start.column;
  for (char c : text) {
    if (c == '\n') {
      ++row;
      col = 0;
    } else {
      ++col;
    }
  }
  return TSPoint{row, col};
}

TSInputEdit MakeInputEdit(const OrgSnapshot& snap,
                          uint32_t start_byte,
                          uint32_t old_end_byte,
                          std::string_view replacement) {
  const TSPoint start_pt = PointForByte(snap, start_byte);
  const TSPoint old_end_pt = PointForByte(snap, old_end_byte);
  const TSPoint new_end_pt = AdvancePoint(start_pt, replacement);
  TSInputEdit edit{};
  edit.start_byte = start_byte;
  edit.old_end_byte = old_end_byte;
  edit.new_end_byte = start_byte + static_cast<uint32_t>(replacement.size());
  edit.start_point = start_pt;
  edit.old_end_point = old_end_pt;
  edit.new_end_point = new_end_pt;
  return edit;
}

int InclusiveEndLine(const OrgSnapshot& snap,
                     TSNode node,
                     bool trim_blank_lines) {
  const uint32_t start_b = ts_node_start_byte(node);
  uint32_t end_b = ts_node_end_byte(node);
  if (end_b <= start_b || snap.source.empty()) {
    return LineForByte(snap, start_b);
  }
  end_b = std::min<uint32_t>(end_b, static_cast<uint32_t>(snap.source.size()));
  while (end_b > start_b &&
         (snap.source[end_b - 1] == '\n' || snap.source[end_b - 1] == '\r')) {
    --end_b;
  }
  int line = LineForByte(snap, end_b > start_b ? end_b - 1 : start_b);
  const int start_line = LineForByte(snap, start_b);
  if (trim_blank_lines) {
    while (line > start_line && TrimAscii(snap.LineText(line)).empty()) {
      --line;
    }
  }
  return line;
}

bool IsGlobalOrAttrDirectiveLine(std::string_view line) {
  const std::string_view trimmed = TrimAscii(line);
  if (!trimmed.starts_with("#+")) {
    return false;
  }
  const size_t colon = trimmed.find(':', 2);
  if (colon == std::string_view::npos) {
    return false;
  }
  const std::string key = ToUpperAscii(trimmed.substr(2, colon - 2));
  return key == "TODO" || key == "SEQ_TODO" || key == "TYP_TODO" ||
         key == "ATTR_ORG";
}

bool IsInlineOnlyHighlightKind(HighlightKind k) noexcept {
  switch (k) {
    case HighlightKind::CodeInline:
    case HighlightKind::Link:
    case HighlightKind::PlanningKeyword:
    case HighlightKind::TimestampActive:
    case HighlightKind::TimestampInactive:
    case HighlightKind::Cookie:
    case HighlightKind::Formula:
    case HighlightKind::Bold:
    case HighlightKind::Italic:
    case HighlightKind::Underline:
    case HighlightKind::Strike:
      return true;
    default:
      return false;
  }
}

bool HasStructuralLineSyntax(std::string_view trimmed) noexcept {
  if (trimmed.empty()) {
    return false;
  }
  const char c0 = trimmed.front();
  if (c0 == '*' || c0 == '#' || c0 == ':' || c0 == '|' || c0 == '-' ||
      c0 == '+' || c0 == '[') {
    return true;
  }
  if (c0 >= '0' && c0 <= '9') {
    size_t i = 0;
    while (i < trimmed.size() && trimmed[i] >= '0' && trimmed[i] <= '9') {
      ++i;
    }
    if (i < trimmed.size() && (trimmed[i] == '.' || trimmed[i] == ')')) {
      return true;
    }
  }
  if (trimmed.starts_with("SCHEDULED:") || trimmed.starts_with("DEADLINE:") ||
      trimmed.starts_with("CLOSED:")) {
    return true;
  }
  if (trimmed.find('$') != std::string_view::npos ||
      trimmed.find('\\') != std::string_view::npos ||
      trimmed.find("[fn:") != std::string_view::npos) {
    return true;
  }
  return false;
}

bool IsHighlightBefore(const HighlightSpan& a,
                       const HighlightSpan& b) noexcept {
  if (a.start_byte != b.start_byte) {
    return a.start_byte < b.start_byte;
  }
  return (a.end_byte - a.start_byte) > (b.end_byte - b.start_byte);
}

void SortSnapshotVectors(OrgSnapshot& snap,
                         bool sort_blocks,
                         bool sort_highlights) {
  auto sort_unique_ints = [](std::vector<int>& vec) {
    std::sort(vec.begin(), vec.end());
    vec.erase(std::unique(vec.begin(), vec.end()), vec.end());
  };
  sort_unique_ints(snap.headline_lines);
  sort_unique_ints(snap.new_thread_lines);
  sort_unique_ints(snap.hr_lines);

  if (sort_blocks) {
    std::sort(snap.blocks.begin(), snap.blocks.end(),
              [](const CodeBlockSpan& a, const CodeBlockSpan& b) {
                return a.start_line < b.start_line;
              });
  }
  std::sort(snap.folds.begin(), snap.folds.end(),
            [](const FoldRegion& a, const FoldRegion& b) {
              if (a.start_line != b.start_line) {
                return a.start_line < b.start_line;
              }
              return a.end_line > b.end_line;
            });
  std::sort(snap.links.begin(), snap.links.end(),
            [](const LinkSpan& a, const LinkSpan& b) {
              return a.start_byte < b.start_byte;
            });
  std::sort(snap.formulas.begin(), snap.formulas.end(),
            [](const FormulaSpan& a, const FormulaSpan& b) {
              return a.start_byte < b.start_byte;
            });
  snap.formulas.erase(
      std::unique(snap.formulas.begin(), snap.formulas.end(),
                  [](const FormulaSpan& a, const FormulaSpan& b) {
                    return a.start_byte == b.start_byte;
                  }),
      snap.formulas.end());
  std::sort(snap.checkboxes.begin(), snap.checkboxes.end(),
            [](const CheckboxSpan& a, const CheckboxSpan& b) {
              return a.state_byte < b.state_byte;
            });
  if (sort_highlights) {
    std::stable_sort(snap.highlights.begin(), snap.highlights.end(),
                     IsHighlightBefore);
  }
}

TodoKeywordSet CollectTodoKeywords(const OrgSnapshot& snap,
                                   bool* has_attr_org_out) {
  TodoKeywordSet out;
  bool found_attr_org = false;
  std::string in_block_kind;
  const int n = snap.LineCount();
  for (int line = 0; line < n; ++line) {
    const std::string_view trimmed = TrimAscii(snap.LineText(line));
    if (!in_block_kind.empty()) {
      if (trimmed.size() >= 6 &&
          ToUpperAscii(trimmed.substr(0, 6)) == "#+END_") {
        const std::string_view tail = TrimAscii(trimmed.substr(6));
        if (ToUpperAscii(tail) == in_block_kind) {
          in_block_kind.clear();
        }
      }
      continue;
    }
    if (!trimmed.starts_with("#+")) {
      continue;
    }
    if (trimmed.size() >= 8 &&
        ToUpperAscii(trimmed.substr(0, 8)) == "#+BEGIN_") {
      const std::string_view rest = trimmed.substr(8);
      size_t sep = 0;
      while (sep < rest.size() && rest[sep] != ' ' && rest[sep] != '\t') {
        ++sep;
      }
      if (sep > 0) {
        in_block_kind = ToUpperAscii(rest.substr(0, sep));
      }
      continue;
    }
    const size_t colon = trimmed.find(':', 2);
    if (colon == std::string_view::npos) {
      continue;
    }
    const std::string key = ToUpperAscii(trimmed.substr(2, colon - 2));
    if (key == "ATTR_ORG") {
      found_attr_org = true;
      continue;
    }
    if (key != "TODO" && key != "SEQ_TODO" && key != "TYP_TODO") {
      continue;
    }
    const std::string_view rest = trimmed.substr(colon + 1);
    std::vector<std::string> entries;
    bool saw_bar = false;
    bool in_done = false;
    size_t i = 0;
    while (i < rest.size()) {
      while (i < rest.size() && (rest[i] == ' ' || rest[i] == '\t')) {
        ++i;
      }
      if (i >= rest.size()) {
        break;
      }
      size_t j = i;
      while (j < rest.size() && rest[j] != ' ' && rest[j] != '\t') {
        ++j;
      }
      std::string_view tok = rest.substr(i, j - i);
      i = j;
      if (tok == "|") {
        saw_bar = true;
        in_done = true;
        continue;
      }
      if (const size_t paren = tok.find('('); paren != std::string_view::npos) {
        tok = tok.substr(0, paren);
      }
      if (tok.empty()) {
        continue;
      }
      if (saw_bar) {
        (in_done ? out.done : out.todo).emplace_back(tok);
      } else {
        entries.emplace_back(tok);
      }
    }
    if (!saw_bar && !entries.empty()) {
      for (size_t k = 0; k + 1 < entries.size(); ++k) {
        out.todo.push_back(std::move(entries[k]));
      }
      out.done.push_back(std::move(entries.back()));
    } else if (saw_bar) {
      for (auto& e : entries) {
        out.todo.push_back(std::move(e));
      }
    }
  }
  if (out.todo.empty() && out.done.empty()) {
    out.todo.emplace_back("TODO");
    out.done.emplace_back("DONE");
  }
  if (has_attr_org_out) {
    *has_attr_org_out = found_attr_org;
  }
  return out;
}

int ExtractAttrOrgWidth(const OrgSnapshot& snap, TSNode directive_node) {
  const TSNode dname = ts_node_child_by_field_name(directive_node, "name", 4);
  const TSNode dval = ts_node_child_by_field_name(directive_node, "value", 5);
  if (ts_node_is_null(dname) || ts_node_is_null(dval)) {
    return 0;
  }
  if (ToUpperAscii(TrimAscii(NodeSlice(snap.source, dname))) != "ATTR_ORG") {
    return 0;
  }
  return ParseAttrWidthPx(NodeSlice(snap.source, dval));
}

bool TryParseFootnoteAt(std::string_view src,
                        uint32_t pos,
                        uint32_t line_lim,
                        uint32_t& out_end,
                        std::string& out_name) {
  if (pos + 5 > line_lim || src.substr(pos, 4) != "[fn:") {
    return false;
  }
  uint32_t p = pos + 4;
  while (p < line_lim) {
    const unsigned char c = static_cast<unsigned char>(src[p]);
    if (c == ']') {
      break;
    }
    if (!std::isalnum(c) && c != '_' && c != '-' && c < 0x80) {
      return false;
    }
    ++p;
  }
  if (p >= line_lim || src[p] != ']' || p == pos + 4) {
    return false;
  }
  out_name.assign(src.substr(pos + 4, p - (pos + 4)));
  out_end = p + 1;
  return true;
}

void TryRecordFormulaNode(const OrgSnapshot& snap,
                          uint32_t start,
                          uint32_t end,
                          std::vector<FormulaSpan>& formulas_out,
                          std::vector<HighlightSpan>& highlights_out,
                          std::vector<std::pair<int, int>>& multiline_out) {
  while (end > start &&
         (snap.source[end - 1] == '\n' || snap.source[end - 1] == '\r')) {
    --end;
  }
  if (end <= start) {
    return;
  }
  const int start_line = LineForByte(snap, start);
  const int end_line = LineForByte(snap, end - 1);
  if (end_line > start_line) {
    multiline_out.emplace_back(start_line, end_line);
  }
  const std::string_view raw = Slice(snap.source, start, end);
  bool display = false;
  std::string_view inner;
  if (raw.size() > 4 && raw.starts_with("$$") && raw.ends_with("$$")) {
    display = true;
    inner = raw.substr(2, raw.size() - 4);
  } else if (raw.size() > 4 && raw.starts_with("\\[") && raw.ends_with("\\]")) {
    display = true;
    inner = raw.substr(2, raw.size() - 4);
  } else if (raw.size() > 4 && raw.starts_with("\\(") && raw.ends_with("\\)")) {
    display = false;
    inner = raw.substr(2, raw.size() - 4);
  } else if (raw.size() > 2 && raw.starts_with('$') && raw.ends_with('$')) {
    display = false;
    inner = raw.substr(1, raw.size() - 2);
  } else if (raw.starts_with("\\begin{")) {
    display = true;
    inner = raw;
  } else {
    highlights_out.push_back({start, end, HighlightKind::Formula});
    return;
  }
  const std::string_view tex = TrimAsciiAndNewlines(inner);
  highlights_out.push_back({start, end, HighlightKind::Formula});
  if (!tex.empty()) {
    FormulaSpan span;
    span.line = start_line;
    span.end_line = end_line;
    span.start_byte = start;
    span.end_byte = end;
    span.display = display;
    span.tex = std::string(tex);
    formulas_out.push_back(std::move(span));
  }
}

void ScanDescriptionTerm(const OrgSnapshot& snap,
                         uint32_t term_start,
                         uint32_t line_end,
                         std::vector<HighlightSpan>& highlights_out) {
  const std::string& s = snap.source;
  while (term_start < line_end &&
         (s[term_start] == ' ' || s[term_start] == '\t')) {
    ++term_start;
  }
  if (term_start >= line_end) {
    return;
  }
  uint32_t i = term_start;
  while (i + 2 < line_end) {
    const char c = s[i];
    if (c == '[' && i + 1 < line_end && s[i + 1] == '[') {
      const size_t close = s.find("]]", i + 2);
      if (close != std::string::npos && close + 2 <= line_end) {
        i = static_cast<uint32_t>(close + 2);
        continue;
      }
    }
    if ((c == '~' || c == '=' || c == '`') && IsEmphasisBoundaryBefore(s, i)) {
      const size_t close = s.find(c, i + 1);
      if (close != std::string::npos && close < line_end) {
        i = static_cast<uint32_t>(close + 1);
        continue;
      }
    }
    if ((c == ' ' || c == '\t') && s[i + 1] == ':' && s[i + 2] == ':' &&
        (i + 3 == line_end || s[i + 3] == ' ' || s[i + 3] == '\t')) {
      uint32_t term_end = i;
      while (term_end > term_start &&
             (s[term_end - 1] == ' ' || s[term_end - 1] == '\t')) {
        --term_end;
      }
      if (term_end > term_start) {
        highlights_out.push_back(
            {term_start, term_end, HighlightKind::DescTerm});
        highlights_out.push_back({i + 1, i + 3, HighlightKind::Bullet});
      }
      return;
    }
    ++i;
  }
}

void ScanInlineRange(const OrgSnapshot& snap,
                     uint32_t range_start,
                     uint32_t range_end,
                     bool scan_emphasis,
                     bool scan_meta,
                     std::vector<LinkSpan>& links_out,
                     std::vector<FormulaSpan>& formulas_out,
                     std::vector<HighlightSpan>& highlights_out,
                     std::vector<std::pair<int, int>>* multiline_out) {
  const std::string& s = snap.source;
  const uint32_t limit =
      std::min<uint32_t>(range_end, static_cast<uint32_t>(s.size()));
  uint32_t i = range_start;
  while (i < limit) {
    // Inline code / verbatim spans take precedence over links and footnotes so
    // snippets like ~[fn:1]~ remain plain code rather than clickable links.
    if (scan_emphasis) {
      const char marker = s[i];
      if ((marker == '~' || marker == '=' || marker == '`') &&
          TryScanSingleCharDelim(s, i, limit, marker, HighlightKind::CodeInline,
                                 highlights_out)) {
        continue;
      }
    }

    if (TryScanBracketLink(snap, i, limit, links_out, highlights_out)) {
      continue;
    }
    if (TryScanBareUrl(snap, i, limit, links_out, highlights_out)) {
      continue;
    }

    // Org named footnote reference or definition: [fn:name].
    if (s[i] == '[') {
      const uint32_t line_lim = LineLimitFrom(s, i, limit);
      uint32_t fn_end = 0;
      std::string fn_name;
      if (TryParseFootnoteAt(s, i, line_lim, fn_end, fn_name)) {
        const bool at_col0 = (i == 0 || s[i - 1] == '\n');
        const bool ws_or_eof =
            (fn_end >= s.size() || s[fn_end] == ' ' || s[fn_end] == '\t' ||
             s[fn_end] == '\r' || s[fn_end] == '\n');
        LinkSpan link;
        link.line = LineForByte(snap, i);
        link.start_byte = i;
        link.end_byte = fn_end;
        link.kind = (at_col0 && ws_or_eof) ? LinkKind::FootnoteDef
                                           : LinkKind::FootnoteRef;
        link.target = std::move(fn_name);
        links_out.push_back(std::move(link));
        highlights_out.push_back({i, fn_end, HighlightKind::Link});
        i = fn_end;
        continue;
      }
    }

    // Planning keywords: SCHEDULED:, DEADLINE:, CLOSED:.
    if (scan_meta &&
        (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t' || s[i - 1] == '\n' ||
         s[i - 1] == '\r')) {
      const std::string_view tail = Slice(s, i, limit);
      uint32_t kw_len = 0;
      if (tail.starts_with("SCHEDULED:")) {
        kw_len = 10;
      } else if (tail.starts_with("DEADLINE:")) {
        kw_len = 9;
      } else if (tail.starts_with("CLOSED:")) {
        kw_len = 7;
      }
      if (kw_len > 0) {
        const uint32_t kw_end = i + kw_len;
        if (kw_end >= limit || s[kw_end] == ' ' || s[kw_end] == '\t' ||
            s[kw_end] == '<' || s[kw_end] == '[' || s[kw_end] == '\r' ||
            s[kw_end] == '\n') {
          highlights_out.push_back({i, kw_end, HighlightKind::PlanningKeyword});
          i = kw_end;
          continue;
        }
      }
    }

    // Active (<YYYY-MM-DD...>) and inactive ([YYYY-MM-DD...]) Org timestamps.
    if (scan_meta && (s[i] == '<' || s[i] == '[')) {
      uint32_t ts_end = 0;
      bool active = false;
      if (TryParseTimestampAt(s, i, limit, ts_end, active)) {
        highlights_out.push_back(
            {i, ts_end,
             active ? HighlightKind::TimestampActive
                    : HighlightKind::TimestampInactive});
        i = ts_end;
        continue;
      }
    }

    // Progress cookies: [1/3], [/], [33%], [%].
    if (scan_meta && s[i] == '[') {
      uint32_t cookie_end = 0;
      if (TryParseCookieAt(s, i, limit, cookie_end)) {
        highlights_out.push_back({i, cookie_end, HighlightKind::Cookie});
        i = cookie_end;
        continue;
      }
    }

    if (scan_emphasis &&
        TryScanLatexFormula(snap, i, limit, formulas_out, highlights_out,
                            multiline_out)) {
      continue;
    }

    if (scan_emphasis && TryScanEmphasis(s, i, limit, highlights_out)) {
      continue;
    }

    ++i;
  }
}

}  // namespace ftxui_org::detail
