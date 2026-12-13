#include "ftxui-org/syntax.hpp"
#include "ftxui-org/code_highlight.hpp"

#include <tree_sitter/api.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <utility>

extern "C" const TSLanguage* tree_sitter_org(void);

namespace ftxui_org {

namespace {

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

void BuildLineTable(OrgSnapshot& snap) {
  snap.line_starts.clear();
  snap.line_ends.clear();
  const std::string& s = snap.source;
  uint32_t start = 0;
  const uint32_t n = static_cast<uint32_t>(s.size());
  while (start <= n) {
    size_t nl = s.find('\n', start);
    const bool eof = (nl == std::string::npos);
    uint32_t end = eof ? n : static_cast<uint32_t>(nl);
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

struct TodoKeywordSet {
  std::vector<std::string> todo;
  std::vector<std::string> done;

  bool IsTodo(std::string_view tok) const {
    return std::find(todo.begin(), todo.end(), tok) != todo.end();
  }
  bool IsDone(std::string_view tok) const {
    return std::find(done.begin(), done.end(), tok) != done.end();
  }
};

std::optional<HighlightKind> ManagedRoleKindFor(std::string_view tok) {
  if (tok == "USER") return HighlightKind::RoleUser;
  if (tok == "ASSISTANT") return HighlightKind::RoleAssistant;
  if (tok == "SYSTEM") return HighlightKind::RoleSystem;
  if (tok == "MERGE") return HighlightKind::RoleMerge;
  if (tok == "STEP") return HighlightKind::RoleStep;
  if (tok == "TOOL") return HighlightKind::RoleTool;
  if (tok == "SUMMARY") return HighlightKind::RoleSummary;
  return std::nullopt;
}

std::optional<HighlightKind> ActiveStatusKindFor(std::string_view tok) {
  if (tok == "THINKING") return HighlightKind::StatusThinking;
  if (tok == "STREAMING") return HighlightKind::StatusStreaming;
  if (tok == "RUNNING") return HighlightKind::StatusRunning;
  if (tok == "WAITING") return HighlightKind::StatusWaiting;
  return std::nullopt;
}

std::optional<HighlightKind> HeadlineStatusKindFor(
    std::string_view tok,
    const TodoKeywordSet& todo_kws) {
  if (const auto active = ActiveStatusKindFor(tok)) {
    return active;
  }
  if (todo_kws.IsTodo(tok)) {
    return HighlightKind::TodoKeyword;
  }
  if (todo_kws.IsDone(tok)) {
    return HighlightKind::DoneKeyword;
  }
  return std::nullopt;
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

TodoKeywordSet CollectTodoKeywords(const OrgSnapshot& snap) {
  TodoKeywordSet out;
  const int n = snap.LineCount();
  for (int line = 0; line < n; ++line) {
    const std::string_view trimmed = TrimAscii(snap.LineText(line));
    if (!trimmed.starts_with("#+")) {
      continue;
    }
    const size_t colon = trimmed.find(':', 2);
    if (colon == std::string_view::npos) {
      continue;
    }
    const std::string key = ToUpperAscii(trimmed.substr(2, colon - 2));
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
  return out;
}

bool IsAsciiDigit(char c) {
  return c >= '0' && c <= '9';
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

void TryRecordFormulaNode(OrgSnapshot& snap, uint32_t start, uint32_t end) {
  while (end > start &&
         (snap.source[end - 1] == '\n' || snap.source[end - 1] == '\r')) {
    --end;
  }
  if (end <= start) {
    return;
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
    snap.highlights.push_back({start, end, HighlightKind::Formula});
    return;
  }
  const std::string_view tex = TrimAsciiAndNewlines(inner);
  snap.highlights.push_back({start, end, HighlightKind::Formula});
  if (!tex.empty()) {
    FormulaSpan span;
    span.line = LineForByte(snap, start);
    span.end_line = LineForByte(snap, end - 1);
    span.start_byte = start;
    span.end_byte = end;
    span.display = display;
    span.tex = std::string(tex);
    snap.formulas.push_back(std::move(span));
  }
}

void ScanDescriptionTerm(OrgSnapshot& snap,
                         uint32_t term_start,
                         uint32_t line_end) {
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
        snap.highlights.push_back(
            {term_start, term_end, HighlightKind::DescTerm});
        snap.highlights.push_back({i + 1, i + 3, HighlightKind::Bullet});
      }
      return;
    }
    ++i;
  }
}

void ScanInlineRange(OrgSnapshot& snap,
                     uint32_t range_start,
                     uint32_t range_end,
                     bool scan_emphasis,
                     bool scan_meta = true) {
  const std::string& s = snap.source;
  const uint32_t limit =
      std::min<uint32_t>(range_end, static_cast<uint32_t>(s.size()));
  uint32_t i = range_start;
  while (i < limit) {
    // Inline code / verbatim spans take precedence over links and footnotes so
    // snippets like ~[fn:1]~ remain plain code rather than clickable links.
    if (scan_emphasis) {
      const char marker = s[i];
      if ((marker == '~' || marker == '=' || marker == '`') && i + 2 < limit &&
          IsEmphasisBoundaryBefore(s, i) && s[i + 1] != ' ' &&
          s[i + 1] != '\t' && s[i + 1] != '\n' && s[i + 1] != marker) {
        const size_t nl = s.find('\n', i);
        const uint32_t line_lim =
            (nl == std::string::npos)
                ? limit
                : std::min<uint32_t>(limit, static_cast<uint32_t>(nl));
        size_t close = i + 1;
        bool found = false;
        while (close < line_lim) {
          close = s.find(marker, close);
          if (close == std::string::npos || close >= line_lim) {
            break;
          }
          if (close > i + 1 && s[close - 1] != ' ' && s[close - 1] != '\t' &&
              IsEmphasisBoundaryAfter(s, static_cast<uint32_t>(close + 1))) {
            found = true;
            break;
          }
          ++close;
        }
        if (found) {
          const uint32_t end = static_cast<uint32_t>(close + 1);
          snap.highlights.push_back({i, end, HighlightKind::CodeInline});
          i = end;
          continue;
        }
      }
    }

    // Org bracket link: [[target]] or [[target][label]] within a single line.
    if (i + 3 < limit && s[i] == '[' && s[i + 1] == '[') {
      const size_t nl = s.find('\n', i);
      const uint32_t line_lim =
          (nl == std::string::npos) ? limit
                                    : std::min<uint32_t>(limit, static_cast<uint32_t>(nl));
      const size_t close = s.find("]]", i + 2);
      if (close != std::string::npos && close + 2 <= line_lim) {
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
        snap.links.push_back(std::move(link));
        snap.highlights.push_back({i, link_end, HighlightKind::Link});
        i = link_end;
        continue;
      }
    }

    // Bare HTTP(S) URL.
    if ((i + 8 < limit && std::string_view(s).substr(i, 8) == "https://") ||
        (i + 7 < limit && std::string_view(s).substr(i, 7) == "http://")) {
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
      if (end > i + 7) {
        LinkSpan link;
        link.line = LineForByte(snap, i);
        link.start_byte = i;
        link.end_byte = end;
        link.kind = LinkKind::Url;
        link.target = std::string(Slice(s, i, end));
        snap.links.push_back(std::move(link));
        snap.highlights.push_back({i, end, HighlightKind::Link});
        i = end;
        continue;
      }
    }

    // Org named footnote reference or definition: [fn:name].
    if (s[i] == '[') {
      const size_t nl = s.find('\n', i);
      const uint32_t line_lim =
          (nl == std::string::npos)
              ? limit
              : std::min<uint32_t>(limit, static_cast<uint32_t>(nl));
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
        snap.links.push_back(std::move(link));
        snap.highlights.push_back({i, fn_end, HighlightKind::Link});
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
          snap.highlights.push_back({i, kw_end, HighlightKind::PlanningKeyword});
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
        snap.highlights.push_back(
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
        snap.highlights.push_back({i, cookie_end, HighlightKind::Cookie});
        i = cookie_end;
        continue;
      }
    }

    // LaTeX formulas: display $$...$$ and inline $...$.
    if (scan_emphasis && s[i] == '$' && (i == 0 || s[i - 1] != '\\')) {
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
            snap.formulas.push_back(std::move(span));
            snap.highlights.push_back({i, f_end, HighlightKind::Formula});
            i = f_end;
            continue;
          }
        }
      } else if (i + 2 < limit && s[i + 1] != '$' && s[i + 1] != ' ' &&
                 s[i + 1] != '\t' && s[i + 1] != '\n' && s[i + 1] != '\r' &&
                 (IsEmphasisBoundaryBefore(s, i) || s[i - 1] == '[')) {
        const size_t nl = s.find('\n', i);
        const uint32_t line_lim =
            (nl == std::string::npos)
                ? limit
                : std::min<uint32_t>(limit, static_cast<uint32_t>(nl));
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
            snap.formulas.push_back(std::move(span));
            snap.highlights.push_back({i, f_end, HighlightKind::Formula});
            i = f_end;
            continue;
          }
        }
      }
    }

    // Single-line Org/Markdown inline emphasis (*bold*, /italic/, _underline_, ~code~, =verb=, `code`, +strike+).
    if (scan_emphasis) {
      const char marker = s[i];
      // Support **bold** Markdown shorthand alongside Org *bold*.
      if (marker == '*' && i + 4 < limit && s[i + 1] == '*' &&
          IsEmphasisBoundaryBefore(s, i) && s[i + 2] != ' ' &&
          s[i + 2] != '\t' && s[i + 2] != '\n' && s[i + 2] != '*') {
        const size_t nl = s.find('\n', i);
        const uint32_t line_lim =
            (nl == std::string::npos) ? limit
                                      : std::min<uint32_t>(limit, static_cast<uint32_t>(nl));
        const size_t close = s.find("**", i + 2);
        if (close != std::string::npos && close > i + 2 &&
            close + 2 <= line_lim && s[close - 1] != ' ' &&
            IsEmphasisBoundaryAfter(s, static_cast<uint32_t>(close + 2))) {
          const uint32_t end = static_cast<uint32_t>(close + 2);
          snap.highlights.push_back({i, end, HighlightKind::Bold});
          i = end;
          continue;
        }
      }
      if (const auto kind = MarkerHighlight(marker);
          kind.has_value() && i + 2 < limit && IsEmphasisBoundaryBefore(s, i) &&
          s[i + 1] != ' ' && s[i + 1] != '\t' && s[i + 1] != '\n' &&
          s[i + 1] != marker) {
        const size_t nl = s.find('\n', i);
        const uint32_t line_lim =
            (nl == std::string::npos) ? limit
                                      : std::min<uint32_t>(limit, static_cast<uint32_t>(nl));
        size_t close = i + 1;
        bool found = false;
        while (close < line_lim) {
          close = s.find(marker, close);
          if (close == std::string::npos || close >= line_lim) {
            break;
          }
          if (close > i + 1 && s[close - 1] != ' ' && s[close - 1] != '\t' &&
              IsEmphasisBoundaryAfter(s, static_cast<uint32_t>(close + 1))) {
            found = true;
            break;
          }
          ++close;
        }
        if (found) {
          const uint32_t end = static_cast<uint32_t>(close + 1);
          snap.highlights.push_back({i, end, *kind});
          i = end;
          continue;
        }
      }
    }

    ++i;
  }
}

HighlightKind HeadlineKindForLevel(int level) {
  switch ((std::max(1, level) - 1) % 4) {
    case 0:
      return HighlightKind::Headline1;
    case 1:
      return HighlightKind::Headline2;
    case 2:
      return HighlightKind::Headline3;
    default:
      return HighlightKind::Headline4;
  }
}

void HighlightLineRange(OrgSnapshot& snap,
                        int first_line,
                        int last_line,
                        HighlightKind kind) {
  const int clamped_first = std::max(0, first_line);
  const int clamped_last = std::min(snap.LineCount() - 1, last_line);
  for (int l = clamped_first; l <= clamped_last; ++l) {
    const uint32_t a = snap.line_starts[static_cast<size_t>(l)];
    const uint32_t b = snap.line_ends[static_cast<size_t>(l)];
    if (b > a) {
      snap.highlights.push_back({a, b, kind});
    }
  }
}

void HighlightDiffLines(OrgSnapshot& snap, int first_line, int last_line) {
  const int clamped_first = std::max(0, first_line);
  const int clamped_last = std::min(snap.LineCount() - 1, last_line);
  for (int l = clamped_first; l <= clamped_last; ++l) {
    const std::string_view text = snap.LineText(l);
    if (text.empty()) continue;
    const uint32_t a = snap.line_starts[static_cast<size_t>(l)];
    const uint32_t b = snap.line_ends[static_cast<size_t>(l)];
    HighlightKind kind = HighlightKind::CodeBody;
    if (text.starts_with("@@")) {
      kind = HighlightKind::DiffHunk;
    } else if (text.starts_with("+++") || text.starts_with("---")) {
      kind = HighlightKind::DiffHeader;
    } else if (text.starts_with('+')) {
      kind = HighlightKind::DiffAdd;
    } else if (text.starts_with('-')) {
      kind = HighlightKind::DiffDel;
    }
    snap.highlights.push_back({a, b, kind});
  }
}

void WalkNode(OrgSnapshot& snap, TSNode node, const TodoKeywordSet& todo_kws) {
  const std::string_view type = ts_node_type(node);

  if (type == "section") {
    const TSNode headline = ts_node_child_by_field_name(node, "headline", 8);
    if (!ts_node_is_null(headline)) {
      const int start_line = LineForByte(snap, ts_node_start_byte(headline));
      const int end_line = InclusiveEndLine(snap, node, /*trim_blank_lines=*/true);
      int level = 1;
      const TSNode stars = ts_node_child_by_field_name(headline, "stars", 5);
      if (!ts_node_is_null(stars)) {
        level = static_cast<int>(TrimAscii(NodeSlice(snap.source, stars)).size());
      }
      if (end_line > start_line) {
        snap.folds.push_back(
            {FoldKind::Section, start_line, end_line, level, ""});
      }
    }
  } else if (type == "headline") {
    int level = 1;
    const TSNode stars = ts_node_child_by_field_name(node, "stars", 5);
    if (!ts_node_is_null(stars)) {
      level = static_cast<int>(TrimAscii(NodeSlice(snap.source, stars)).size());
    }
    const int line = LineForByte(snap, ts_node_start_byte(node));
    snap.headline_lines.push_back(line);
    const TSNode tags = ts_node_child_by_field_name(node, "tags", 4);
    const uint32_t line_start = snap.line_starts[static_cast<size_t>(line)];
    const uint32_t line_end = snap.line_ends[static_cast<size_t>(line)];
    const uint32_t title_end =
        ts_node_is_null(tags) ? line_end : ts_node_start_byte(tags);
    if (title_end > line_start) {
      snap.highlights.push_back(
          {line_start, title_end, HeadlineKindForLevel(level)});
    }
    if (!ts_node_is_null(tags)) {
      snap.highlights.push_back(
          {ts_node_start_byte(tags), line_end, HighlightKind::Tag});
    }
    uint32_t cursor =
        ts_node_is_null(stars) ? line_start : ts_node_end_byte(stars);
    while (cursor < title_end &&
           (snap.source[cursor] == ' ' || snap.source[cursor] == '\t')) {
      ++cursor;
    }
    if (cursor < title_end) {
      uint32_t tok_end = cursor;
      while (tok_end < title_end && snap.source[tok_end] != ' ' &&
             snap.source[tok_end] != '\t') {
        ++tok_end;
      }
      const std::string_view tok = Slice(snap.source, cursor, tok_end);
      if (const auto role_kind = ManagedRoleKindFor(tok)) {
        snap.highlights.push_back({cursor, tok_end, *role_kind});
        cursor = tok_end;
        while (cursor < title_end &&
               (snap.source[cursor] == ' ' || snap.source[cursor] == '\t')) {
          ++cursor;
        }
        if (cursor < title_end) {
          uint32_t st_end = cursor;
          while (st_end < title_end && snap.source[st_end] != ' ' &&
                 snap.source[st_end] != '\t') {
            ++st_end;
          }
          if (const auto st_kind = HeadlineStatusKindFor(
                  Slice(snap.source, cursor, st_end), todo_kws)) {
            snap.highlights.push_back({cursor, st_end, *st_kind});
            cursor = st_end;
          }
        }
      } else if (const auto st_kind = HeadlineStatusKindFor(tok, todo_kws)) {
        snap.highlights.push_back({cursor, tok_end, *st_kind});
        cursor = tok_end;
      }
    }
    while (cursor < title_end &&
           (snap.source[cursor] == ' ' || snap.source[cursor] == '\t')) {
      ++cursor;
    }
    if (cursor + 4 <= title_end && snap.source[cursor] == '[' &&
        snap.source[cursor + 1] == '#' && snap.source[cursor + 3] == ']' &&
        (cursor + 4 == title_end || snap.source[cursor + 4] == ' ' ||
         snap.source[cursor + 4] == '\t')) {
      const char prio = snap.source[cursor + 2];
      if (prio == 'A') {
        snap.highlights.push_back({cursor, cursor + 4, HighlightKind::PriorityA});
      } else if (prio == 'B') {
        snap.highlights.push_back({cursor, cursor + 4, HighlightKind::PriorityB});
      } else if (prio == 'C') {
        snap.highlights.push_back({cursor, cursor + 4, HighlightKind::PriorityC});
      }
    }
    const TSNode item = ts_node_child_by_field_name(node, "item", 4);
    if (!ts_node_is_null(item)) {
      ScanInlineRange(snap, ts_node_start_byte(item), ts_node_end_byte(item),
                      /*scan_emphasis=*/false, /*scan_meta=*/true);
    }
    return;
  } else if (type == "property_drawer") {
    const int start_line = LineForByte(snap, ts_node_start_byte(node));
    const int end_line = InclusiveEndLine(snap, node, /*trim_blank_lines=*/false);
    if (end_line > start_line) {
      snap.folds.push_back(
          {FoldKind::PropertyDrawer, start_line, end_line, 0, "PROPERTIES"});
    }
    HighlightLineRange(snap, start_line, start_line, HighlightKind::DrawerDelim);
    if (end_line > start_line) {
      HighlightLineRange(snap, end_line, end_line, HighlightKind::DrawerDelim);
    }
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
      const TSNode child = ts_node_named_child(node, i);
      if (std::string_view(ts_node_type(child)) != "property") continue;
      const TSNode name = ts_node_child_by_field_name(child, "name", 4);
      const TSNode val = ts_node_child_by_field_name(child, "value", 5);
      const uint32_t key_start = ts_node_start_byte(child);
      const uint32_t key_end =
          ts_node_is_null(name) ? key_start : ts_node_end_byte(name) + 1;
      snap.highlights.push_back(
          {key_start,
           std::min<uint32_t>(key_end, static_cast<uint32_t>(snap.source.size())),
           HighlightKind::PropertyKey});
      if (!ts_node_is_null(val)) {
        snap.highlights.push_back({ts_node_start_byte(val), ts_node_end_byte(val),
                                   HighlightKind::PropertyValue});
        ScanInlineRange(snap, ts_node_start_byte(val), ts_node_end_byte(val),
                        /*scan_emphasis=*/false, /*scan_meta=*/false);
        if (!ts_node_is_null(name) &&
            ToUpperAscii(TrimAscii(NodeSlice(snap.source, name))) == "THREAD" &&
            ToUpperAscii(TrimAscii(NodeSlice(snap.source, val))) == "NEW") {
          TSNode owner = ts_node_parent(node);
          while (!ts_node_is_null(owner)) {
            const std::string_view ot = ts_node_type(owner);
            if (ot == "section") {
              const int sec_line = LineForByte(snap, ts_node_start_byte(owner));
              if (start_line <= sec_line + 2) {
                snap.new_thread_lines.push_back(sec_line);
              }
              break;
            }
            if (ot == "document") {
              break;
            }
            owner = ts_node_parent(owner);
          }
        }
      }
    }
    return;
  } else if (type == "drawer") {
    const TSNode name_node = ts_node_child_by_field_name(node, "name", 4);
    const std::string name =
        ts_node_is_null(name_node)
            ? std::string{}
            : ToUpperAscii(TrimAscii(NodeSlice(snap.source, name_node)));
    const int start_line = ts_node_is_null(name_node)
                               ? LineForByte(snap, ts_node_start_byte(node))
                               : LineForByte(snap, ts_node_start_byte(name_node));
    const int end_line = InclusiveEndLine(snap, node, /*trim_blank_lines=*/false);
    if (end_line > start_line) {
      snap.folds.push_back({FoldKind::Drawer, start_line, end_line, 0, name});
    }
    HighlightLineRange(snap, start_line, start_line, HighlightKind::DrawerDelim);
    if (end_line > start_line) {
      HighlightLineRange(snap, end_line, end_line, HighlightKind::DrawerDelim);
    }
    const HighlightKind body_kind = (name == "THINKING")
                                        ? HighlightKind::ThinkingBody
                                        : HighlightKind::DrawerDelim;
    if (end_line > start_line + 1) {
      HighlightLineRange(snap, start_line + 1, end_line - 1, body_kind);
    }
    return;
  } else if (type == "block" || type == "dynamic_block") {
    const TSNode name_node = ts_node_child_by_field_name(node, "name", 4);
    const TSNode param_node = ts_node_child_by_field_name(node, "parameter", 9);
    const int start_line = ts_node_is_null(name_node)
                               ? LineForByte(snap, ts_node_start_byte(node))
                               : LineForByte(snap, ts_node_start_byte(name_node));
    const int end_line = InclusiveEndLine(snap, node, /*trim_blank_lines=*/false);
    const std::string block_type =
        ts_node_is_null(name_node)
            ? std::string{}
            : ToLowerAscii(TrimAscii(NodeSlice(snap.source, name_node)));
    std::string lang;
    std::string header_args;
    std::string_view raw_params;
    const std::string_view open_line = TrimAscii(snap.LineText(start_line));
    const size_t prefix_len = 8 + block_type.size();  // "#+begin_" + type
    if (!block_type.empty() && open_line.size() > prefix_len &&
        ToLowerAscii(open_line.substr(0, 8)) == "#+begin_" &&
        ToLowerAscii(open_line.substr(8, block_type.size())) == block_type) {
      raw_params = TrimAscii(open_line.substr(prefix_len));
    } else if (!ts_node_is_null(param_node)) {
      raw_params = TrimAscii(NodeSlice(snap.source, param_node));
    }
    if (!raw_params.empty()) {
      size_t sep = 0;
      while (sep < raw_params.size() && raw_params[sep] != ' ' &&
             raw_params[sep] != '\t') {
        ++sep;
      }
      lang = ToLowerAscii(raw_params.substr(0, sep));
      header_args = std::string(TrimAscii(raw_params.substr(sep)));
    }

    if (end_line > start_line) {
      snap.folds.push_back(
          {FoldKind::Block, start_line, end_line, 0, ToUpperAscii(block_type)});
    }
    CodeBlockSpan span;
    span.start_line = start_line;
    span.end_line = end_line;
    span.content_start_line = start_line + 1;
    span.content_end_line = end_line - 1;
    span.block_type = block_type;
    span.language = lang;
    span.header_args = std::move(header_args);
    snap.blocks.push_back(span);

    HighlightLineRange(snap, start_line, start_line, HighlightKind::BlockDelim);
    if (end_line > start_line) {
      HighlightLineRange(snap, end_line, end_line, HighlightKind::BlockDelim);
    }
    if (span.content_end_line >= span.content_start_line) {
      if (block_type == "diff" || (block_type == "src" && lang == "diff")) {
        HighlightDiffLines(snap, span.content_start_line, span.content_end_line);
      } else if (block_type == "quote" || block_type == "verse" ||
                 block_type == "center") {
        const HighlightKind body_kind = (block_type == "center")
                                            ? HighlightKind::CenterBody
                                            : HighlightKind::QuoteBody;
        HighlightLineRange(snap, span.content_start_line, span.content_end_line,
                           body_kind);
        const int first_l = std::max(0, span.content_start_line);
        const int last_l = std::min(snap.LineCount() - 1, span.content_end_line);
        if (last_l >= first_l) {
          ScanInlineRange(snap, snap.line_starts[static_cast<size_t>(first_l)],
                          snap.line_ends[static_cast<size_t>(last_l)],
                          /*scan_emphasis=*/true);
        }
      } else {
        HighlightLineRange(snap, span.content_start_line, span.content_end_line,
                           HighlightKind::CodeBody);
        if (block_type == "src" && !lang.empty()) {
          HighlightCodeRange(lang, snap, span.content_start_line,
                             span.content_end_line, snap.highlights);
        }
      }
    }
    return;
  } else if (type == "directive") {
    const int start_line = LineForByte(snap, ts_node_start_byte(node));
    const int end_line = InclusiveEndLine(snap, node, /*trim_blank_lines=*/false);
    HighlightLineRange(snap, start_line, end_line, HighlightKind::Directive);
    return;
  } else if (type == "comment") {
    const int start_line = LineForByte(snap, ts_node_start_byte(node));
    const int end_line = InclusiveEndLine(snap, node, /*trim_blank_lines=*/false);
    HighlightLineRange(snap, start_line, end_line, HighlightKind::Comment);
    return;
  } else if (type == "formula" || type == "latex_env") {
    TryRecordFormulaNode(snap, ts_node_start_byte(node), ts_node_end_byte(node));
    return;
  } else if (type == "plan" || type == "planning") {
    ScanInlineRange(snap, ts_node_start_byte(node), ts_node_end_byte(node),
                    /*scan_emphasis=*/false, /*scan_meta=*/true);
    return;
  } else if (type == "listitem") {
    const int start_line = LineForByte(snap, ts_node_start_byte(node));
    const int end_line = InclusiveEndLine(snap, node, /*trim_blank_lines=*/true);
    if (end_line > start_line) {
      snap.folds.push_back({FoldKind::ListItem, start_line, end_line, 0, ""});
    }
    bool unordered_bullet = false;
    uint32_t body_start = snap.line_starts[static_cast<size_t>(start_line)];
    const TSNode bullet = ts_node_child_by_field_name(node, "bullet", 6);
    if (!ts_node_is_null(bullet)) {
      const uint32_t b_start = ts_node_start_byte(bullet);
      const uint32_t b_end = ts_node_end_byte(bullet);
      snap.highlights.push_back({b_start, b_end, HighlightKind::Bullet});
      const std::string_view b_txt = TrimAscii(Slice(snap.source, b_start, b_end));
      unordered_bullet = (b_txt == "-" || b_txt == "+" || b_txt == "*");
      body_start = std::max(body_start, b_end);
    }
    const TSNode checkbox = ts_node_child_by_field_name(node, "checkbox", 8);
    if (!ts_node_is_null(checkbox)) {
      const uint32_t cb_start = ts_node_start_byte(checkbox);
      const uint32_t cb_end = ts_node_end_byte(checkbox);
      body_start = std::max(body_start, cb_end);
      if (cb_end - cb_start == 3 && snap.source[cb_start] == '[' &&
          snap.source[cb_start + 2] == ']') {
        const char st = snap.source[cb_start + 1];
        if (st == ' ' || st == '-' || st == 'X' || st == 'x') {
          snap.checkboxes.push_back(
              {LineForByte(snap, cb_start), cb_start + 1, st});
          snap.highlights.push_back({cb_start, cb_end, HighlightKind::Checkbox});
        }
      }
    }
    if (unordered_bullet) {
      ScanDescriptionTerm(snap, body_start,
                          snap.line_ends[static_cast<size_t>(start_line)]);
    }
  } else if (type == "hr") {
    const int line = LineForByte(snap, ts_node_start_byte(node));
    snap.hr_lines.push_back(line);
    HighlightLineRange(snap, line, line, HighlightKind::Table);
    return;
  } else if (type == "cell") {
    const uint32_t start = ts_node_start_byte(node);
    if (start < snap.source.size() && snap.source[start] == '|') {
      snap.highlights.push_back({start, start + 1, HighlightKind::Table});
    }
    const TSNode contents = ts_node_child_by_field_name(node, "contents", 8);
    if (!ts_node_is_null(contents)) {
      ScanInlineRange(snap, ts_node_start_byte(contents),
                      ts_node_end_byte(contents), /*scan_emphasis=*/true);
    }
    return;
  } else if (type == "row") {
    const int line = LineForByte(snap, ts_node_start_byte(node));
    const uint32_t line_end = snap.line_ends[static_cast<size_t>(line)];
    if (line_end > 0 && snap.source[line_end - 1] == '|') {
      snap.highlights.push_back({line_end - 1, line_end, HighlightKind::Table});
    }
  } else if (type == "fndef") {
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
      const TSNode child = ts_node_named_child(node, i);
      if (std::string_view(ts_node_type(child)) == "directive") {
        const int dstart = LineForByte(snap, ts_node_start_byte(child));
        const int dend = InclusiveEndLine(snap, child, /*trim_blank_lines=*/false);
        HighlightLineRange(snap, dstart, dend, HighlightKind::Directive);
      }
    }
    const TSNode label = ts_node_child_by_field_name(node, "label", 5);
    uint32_t def_pos = ts_node_start_byte(node);
    if (!ts_node_is_null(label)) {
      const uint32_t label_start = ts_node_start_byte(label);
      if (label_start >= 4 &&
          Slice(snap.source, label_start - 4, label_start) == "[fn:") {
        def_pos = label_start - 4;
      }
    }
    const int def_line = LineForByte(snap, def_pos);
    const uint32_t def_line_end =
        snap.line_ends[static_cast<size_t>(def_line)];
    uint32_t def_end = 0;
    std::string fn_name;
    if (TryParseFootnoteAt(snap.source, def_pos, def_line_end, def_end,
                           fn_name)) {
      LinkSpan link;
      link.line = def_line;
      link.start_byte = def_pos;
      link.end_byte = def_end;
      link.kind = LinkKind::FootnoteDef;
      link.target = std::move(fn_name);
      snap.links.push_back(std::move(link));
      snap.highlights.push_back({def_pos, def_end, HighlightKind::Link});
    }
    const TSNode desc = ts_node_child_by_field_name(node, "description", 11);
    if (!ts_node_is_null(desc)) {
      WalkNode(snap, desc, todo_kws);
    }
    return;
  } else if (type == "paragraph" || type == "description") {
    uint32_t start = ts_node_start_byte(node);
    const uint32_t end = ts_node_end_byte(node);
    int attr_width_px = 0;
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
      const TSNode child = ts_node_named_child(node, i);
      if (std::string_view(ts_node_type(child)) != "directive") {
        continue;
      }
      const int dstart = LineForByte(snap, ts_node_start_byte(child));
      const int dend = InclusiveEndLine(snap, child, /*trim_blank_lines=*/false);
      HighlightLineRange(snap, dstart, dend, HighlightKind::Directive);
      if (const int w = ExtractAttrOrgWidth(snap, child); w > 0) {
        attr_width_px = w;
      }
      start = std::max(start, ts_node_end_byte(child));
    }
    if (attr_width_px == 0) {
      TSNode prev = ts_node_prev_named_sibling(node);
      while (!ts_node_is_null(prev) &&
             std::string_view(ts_node_type(prev)) == "directive") {
        if (const int w = ExtractAttrOrgWidth(snap, prev); w > 0) {
          attr_width_px = w;
          break;
        }
        prev = ts_node_prev_named_sibling(prev);
      }
    }
    const size_t links_before = snap.links.size();
    ScanInlineRange(snap, start, end, /*scan_emphasis=*/true);
    const int p_first = LineForByte(snap, start);
    const int p_last = InclusiveEndLine(snap, node, /*trim_blank_lines=*/false);
    for (int l = p_first; l <= p_last; ++l) {
      const std::string_view t = TrimAscii(snap.LineText(l));
      if (t.size() >= 5 &&
          t.find_first_not_of('-') == std::string_view::npos) {
        snap.hr_lines.push_back(l);
        HighlightLineRange(snap, l, l, HighlightKind::Table);
      }
    }
    if (attr_width_px > 0) {
      for (size_t i = links_before; i < snap.links.size(); ++i) {
        if (snap.links[i].kind == LinkKind::File) {
          snap.links[i].attr_width_px = attr_width_px;
        }
      }
    }
    return;
  }

  const uint32_t count = ts_node_named_child_count(node);
  for (uint32_t i = 0; i < count; ++i) {
    WalkNode(snap, ts_node_named_child(node, i), todo_kws);
  }
}

}  // namespace

std::string_view OrgSnapshot::LineText(int line) const {
  if (line < 0 || line >= LineCount()) {
    return {};
  }
  const size_t idx = static_cast<size_t>(line);
  return Slice(source, line_starts[idx], line_ends[idx]);
}

std::string OrgSnapshot::BlockContent(const CodeBlockSpan& block) const {
  if (block.content_end_line < block.content_start_line ||
      block.content_start_line >= LineCount()) {
    return {};
  }
  const size_t first = static_cast<size_t>(std::max(0, block.content_start_line));
  const size_t last =
      static_cast<size_t>(std::min(LineCount() - 1, block.content_end_line));
  return std::string(Slice(source, line_starts[first], line_ends[last]));
}

std::string OrgSnapshot::DebugSexp() const {
  return sexp_cache;
}

struct OrgSyntax::Impl {
  TSParser* parser = nullptr;
  TSTree* tree = nullptr;

  Impl() : parser(ts_parser_new()) {
    ts_parser_set_language(parser, tree_sitter_org());
  }

  ~Impl() {
    if (tree) ts_tree_delete(tree);
    if (parser) ts_parser_delete(parser);
  }
};

OrgSyntax::OrgSyntax() : impl_(std::make_unique<Impl>()) {}
OrgSyntax::~OrgSyntax() = default;
OrgSyntax::OrgSyntax(OrgSyntax&&) noexcept = default;
OrgSyntax& OrgSyntax::operator=(OrgSyntax&&) noexcept = default;

const OrgSnapshot& OrgSyntax::Parse(std::string source) {
  snapshot_.source = std::move(source);
  if (impl_->tree) {
    ts_tree_delete(impl_->tree);
    impl_->tree = nullptr;
  }
  impl_->tree = ts_parser_parse_string(
      impl_->parser, nullptr, snapshot_.source.data(),
      static_cast<uint32_t>(snapshot_.source.size()));
  RebuildSnapshot();
  return snapshot_;
}

const OrgSnapshot& OrgSyntax::ReplaceRange(uint32_t start_byte,
                                           uint32_t old_end_byte,
                                           std::string_view replacement) {
  const uint32_t cur_size = static_cast<uint32_t>(snapshot_.source.size());
  start_byte = std::min(start_byte, cur_size);
  old_end_byte = std::clamp(old_end_byte, start_byte, cur_size);

  if (impl_->tree && !snapshot_.line_starts.empty()) {
    const TSPoint start_pt = PointForByte(snapshot_, start_byte);
    const TSPoint old_end_pt = PointForByte(snapshot_, old_end_byte);
    const TSPoint new_end_pt = AdvancePoint(start_pt, replacement);
    TSInputEdit edit{};
    edit.start_byte = start_byte;
    edit.old_end_byte = old_end_byte;
    edit.new_end_byte =
        start_byte + static_cast<uint32_t>(replacement.size());
    edit.start_point = start_pt;
    edit.old_end_point = old_end_pt;
    edit.new_end_point = new_end_pt;
    ts_tree_edit(impl_->tree, &edit);
  }

  snapshot_.source.replace(start_byte, old_end_byte - start_byte, replacement);
  TSTree* next_tree = ts_parser_parse_string(
      impl_->parser, impl_->tree, snapshot_.source.data(),
      static_cast<uint32_t>(snapshot_.source.size()));
  if (impl_->tree) {
    ts_tree_delete(impl_->tree);
  }
  impl_->tree = next_tree;
  RebuildSnapshot();
  return snapshot_;
}

void OrgSyntax::RebuildSnapshot() {
  BuildLineTable(snapshot_);
  snapshot_.headline_lines.clear();
  snapshot_.new_thread_lines.clear();
  snapshot_.hr_lines.clear();
  snapshot_.folds.clear();
  snapshot_.links.clear();
  snapshot_.formulas.clear();
  snapshot_.checkboxes.clear();
  snapshot_.blocks.clear();
  snapshot_.highlights.clear();
  snapshot_.sexp_cache.clear();

  if (!impl_->tree) {
    return;
  }
  const TodoKeywordSet todo_kws = CollectTodoKeywords(snapshot_);
  const TSNode root = ts_tree_root_node(impl_->tree);
  WalkNode(snapshot_, root, todo_kws);

  std::sort(snapshot_.headline_lines.begin(), snapshot_.headline_lines.end());
  snapshot_.headline_lines.erase(
      std::unique(snapshot_.headline_lines.begin(),
                  snapshot_.headline_lines.end()),
      snapshot_.headline_lines.end());
  std::sort(snapshot_.new_thread_lines.begin(),
            snapshot_.new_thread_lines.end());
  snapshot_.new_thread_lines.erase(
      std::unique(snapshot_.new_thread_lines.begin(),
                  snapshot_.new_thread_lines.end()),
      snapshot_.new_thread_lines.end());
  std::sort(snapshot_.hr_lines.begin(), snapshot_.hr_lines.end());
  snapshot_.hr_lines.erase(
      std::unique(snapshot_.hr_lines.begin(), snapshot_.hr_lines.end()),
      snapshot_.hr_lines.end());
  std::sort(snapshot_.folds.begin(), snapshot_.folds.end(),
            [](const FoldRegion& a, const FoldRegion& b) {
              if (a.start_line != b.start_line) {
                return a.start_line < b.start_line;
              }
              return a.end_line > b.end_line;
            });
  std::sort(snapshot_.links.begin(), snapshot_.links.end(),
            [](const LinkSpan& a, const LinkSpan& b) {
              return a.start_byte < b.start_byte;
            });
  std::sort(snapshot_.formulas.begin(), snapshot_.formulas.end(),
            [](const FormulaSpan& a, const FormulaSpan& b) {
              return a.start_byte < b.start_byte;
            });
  snapshot_.formulas.erase(
      std::unique(snapshot_.formulas.begin(), snapshot_.formulas.end(),
                  [](const FormulaSpan& a, const FormulaSpan& b) {
                    return a.start_byte == b.start_byte;
                  }),
      snapshot_.formulas.end());
  std::sort(snapshot_.checkboxes.begin(), snapshot_.checkboxes.end(),
            [](const CheckboxSpan& a, const CheckboxSpan& b) {
              return a.state_byte < b.state_byte;
            });
  std::stable_sort(
      snapshot_.highlights.begin(), snapshot_.highlights.end(),
      [](const HighlightSpan& a, const HighlightSpan& b) {
        if (a.start_byte != b.start_byte) {
          return a.start_byte < b.start_byte;
        }
        return (a.end_byte - a.start_byte) > (b.end_byte - b.start_byte);
      });
}

}  // namespace ftxui_org
