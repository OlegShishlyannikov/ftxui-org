#include "syntax_internal.hpp"

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <utility>

namespace ftxui_org {

namespace {

inline uint32_t ShiftByte(uint32_t b, int64_t delta) noexcept {
  return static_cast<uint32_t>(static_cast<int64_t>(b) + delta);
}

void FilterShiftLineIndices(std::vector<int>& vec,
                            int first_dirty,
                            int last_old_dirty,
                            int line_delta) {
  size_t w = 0;
  for (int l : vec) {
    if (l < first_dirty) {
      vec[w++] = l;
    } else if (l > last_old_dirty) {
      vec[w++] = l + line_delta;
    }
  }
  vec.resize(w);
}

template <typename T, typename PredBefore, typename PredAfter, typename ShiftFn>
void CompactAndShiftSpans(std::vector<T>& vec,
                          PredBefore is_before,
                          PredAfter is_after,
                          ShiftFn shift_fn) {
  size_t w = 0;
  for (size_t i = 0; i < vec.size(); ++i) {
    if (is_before(vec[i])) {
      if (w != i) {
        vec[w] = std::move(vec[i]);
      }
      ++w;
    } else if (is_after(vec[i])) {
      shift_fn(vec[i]);
      if (w != i) {
        vec[w] = std::move(vec[i]);
      }
      ++w;
    }
  }
  vec.resize(w);
}

}  // namespace

// Fail-closed single-line plain-text edit fast path: avoids invoking
// tree-sitter-org when an edit stays strictly inside a non-structural
// paragraph line without changing blankness or leading indentation.
bool OrgSyntax::Impl::TryFastPlainLineReplace(Impl& impl,
                                              OrgSnapshot& snap,
                                              uint32_t start_byte,
                                              uint32_t old_end_byte,
                                              std::string_view replacement) {
  if (!impl.tree || snap.line_starts.empty()) {
    return false;
  }
  if (replacement.find('\n') != std::string_view::npos ||
      replacement.find('\r') != std::string_view::npos) {
    return false;
  }
  const std::string_view removed =
      detail::Slice(snap.source, start_byte, old_end_byte);
  if (removed.find('\n') != std::string_view::npos ||
      removed.find('\r') != std::string_view::npos) {
    return false;
  }

  const int line = detail::LineForByte(snap, start_byte);
  const size_t lidx = static_cast<size_t>(line);
  const uint32_t old_line_start = snap.line_starts[lidx];
  const uint32_t old_line_end = snap.line_ends[lidx];
  if (start_byte < old_line_start || old_end_byte > old_line_end) {
    return false;
  }

  // Reject lines belonging to any structural Org element.
  if (std::binary_search(snap.headline_lines.begin(), snap.headline_lines.end(),
                         line) ||
      std::binary_search(snap.hr_lines.begin(), snap.hr_lines.end(), line)) {
    return false;
  }
  for (const auto& b : snap.blocks) {
    if (b.start_line <= line && line <= b.end_line) {
      return false;
    }
  }
  for (const auto& f : snap.folds) {
    if (f.kind != FoldKind::Section && f.start_line <= line &&
        line <= f.end_line) {
      return false;
    }
  }
  for (const auto& cb : snap.checkboxes) {
    if (cb.line == line) {
      return false;
    }
  }
  for (const auto& fm : snap.formulas) {
    if (fm.line <= line && line <= fm.end_line) {
      return false;
    }
  }
  for (const auto& [mf_s, mf_e] : impl.multiline_formula_lines) {
    if (mf_s <= line && line <= mf_e) {
      return false;
    }
  }

  // Verify existing highlights on this line are strictly inline-only
  // (automatically rejects directives, comments, single-line list items,
  // tables, drawers, etc.).
  const auto hl_first = std::lower_bound(
      snap.highlights.begin(), snap.highlights.end(), old_line_start,
      [](const HighlightSpan& h, uint32_t b) { return h.start_byte < b; });
  auto hl_after = hl_first;
  while (hl_after != snap.highlights.end() &&
         hl_after->start_byte < old_line_end) {
    if (hl_after->end_byte > old_line_end ||
        !detail::IsInlineOnlyHighlightKind(hl_after->kind)) {
      return false;
    }
    ++hl_after;
  }

  // Construct old and candidate new line text to check blank transitions,
  // leading indentation preservation, and structural prefixes.
  const std::string_view old_line =
      detail::Slice(snap.source, old_line_start, old_line_end);
  const std::string_view old_trimmed = detail::TrimAscii(old_line);
  if (detail::HasStructuralLineSyntax(old_trimmed)) {
    return false;
  }

  std::string new_line;
  new_line.reserve(old_line.size() - (old_end_byte - start_byte) +
                   replacement.size());
  new_line.append(old_line.substr(0, start_byte - old_line_start));
  new_line.append(replacement);
  new_line.append(old_line.substr(old_end_byte - old_line_start));
  const std::string_view new_trimmed = detail::TrimAscii(new_line);

  // Blank <-> non-blank transitions can grow/shrink FoldKind::Section
  // (trim_blank_lines=true) or split/merge paragraphs.
  if (old_trimmed.empty() != new_trimmed.empty()) {
    return false;
  }
  if (detail::LeadingIndent(old_line) != detail::LeadingIndent(new_line)) {
    return false;
  }
  if (detail::HasStructuralLineSyntax(new_trimmed)) {
    return false;
  }
  if (impl.has_attr_org &&
      (old_line.find("[[") != std::string_view::npos ||
       new_line.find("[[") != std::string_view::npos)) {
    return false;
  }

  // Record TSInputEdit for lazy replay onto impl.tree before the next real parse.
  impl.pending_edits.push_back(
      detail::MakeInputEdit(snap, start_byte, old_end_byte, replacement));

  // Mutate source and shift line table in-place.
  const int64_t byte_delta =
      static_cast<int64_t>(replacement.size()) -
      static_cast<int64_t>(old_end_byte - start_byte);
  snap.source.replace(start_byte, old_end_byte - start_byte, replacement);
  snap.sexp_cache.clear();

  const uint32_t new_line_end = ShiftByte(old_line_end, byte_delta);
  snap.line_ends[lidx] = new_line_end;
  if (byte_delta != 0) {
    for (size_t k = lidx + 1; k < snap.line_starts.size(); ++k) {
      snap.line_starts[k] = ShiftByte(snap.line_starts[k], byte_delta);
      snap.line_ends[k] = ShiftByte(snap.line_ends[k], byte_delta);
    }
    for (auto& fm : snap.formulas) {
      if (fm.line > line) {
        fm.start_byte = ShiftByte(fm.start_byte, byte_delta);
        fm.end_byte = ShiftByte(fm.end_byte, byte_delta);
      }
    }
    for (auto& cb : snap.checkboxes) {
      if (cb.line > line) {
        cb.state_byte = ShiftByte(cb.state_byte, byte_delta);
      }
    }
  }

  // Re-scan inline spans strictly on this line.
  std::vector<LinkSpan> new_links;
  std::vector<FormulaSpan> new_formulas;
  std::vector<HighlightSpan> new_highlights;
  if (!new_trimmed.empty()) {
    detail::ScanInlineRange(snap, old_line_start, new_line_end,
                            /*scan_emphasis=*/true, /*scan_meta=*/true,
                            new_links, new_formulas, new_highlights);
    std::stable_sort(new_highlights.begin(), new_highlights.end(),
                     detail::IsHighlightBefore);
  }

  // Splice highlights in-place and shift downstream highlights.
  if (byte_delta != 0) {
    for (auto it = hl_after; it != snap.highlights.end(); ++it) {
      it->start_byte = ShiftByte(it->start_byte, byte_delta);
      it->end_byte = ShiftByte(it->end_byte, byte_delta);
    }
  }
  const size_t old_hl_count = static_cast<size_t>(hl_after - hl_first);
  if (new_highlights.size() == old_hl_count) {
    std::copy(new_highlights.begin(), new_highlights.end(), hl_first);
  } else {
    const size_t hl_pos =
        static_cast<size_t>(hl_first - snap.highlights.begin());
    snap.highlights.erase(hl_first, hl_after);
    snap.highlights.insert(
        snap.highlights.begin() + static_cast<std::ptrdiff_t>(hl_pos),
        new_highlights.begin(), new_highlights.end());
  }

  // Splice links in-place and shift downstream links.
  const auto lk_first = std::lower_bound(
      snap.links.begin(), snap.links.end(), old_line_start,
      [](const LinkSpan& l, uint32_t b) { return l.start_byte < b; });
  auto lk_after = lk_first;
  while (lk_after != snap.links.end() && lk_after->line == line) {
    ++lk_after;
  }
  if (byte_delta != 0) {
    for (auto it = lk_after; it != snap.links.end(); ++it) {
      it->start_byte = ShiftByte(it->start_byte, byte_delta);
      it->end_byte = ShiftByte(it->end_byte, byte_delta);
    }
  }
  const size_t old_lk_count = static_cast<size_t>(lk_after - lk_first);
  if (new_links.size() == old_lk_count) {
    std::move(new_links.begin(), new_links.end(), lk_first);
  } else {
    const size_t lk_pos = static_cast<size_t>(lk_first - snap.links.begin());
    snap.links.erase(lk_first, lk_after);
    snap.links.insert(
        snap.links.begin() + static_cast<std::ptrdiff_t>(lk_pos),
        std::make_move_iterator(new_links.begin()),
        std::make_move_iterator(new_links.end()));
  }

  return true;
}

// Fail-closed fast path for edits strictly inside a :THINKING: drawer body:
// :THINKING: drawers have no inline syntax, links, formulas, or nested folds —
// only ThinkingBody highlights per non-empty body line — so live LLM reasoning
// chunks avoid Tree-sitter reparsing completely.
bool OrgSyntax::Impl::TryFastThinkingDrawerReplace(
    Impl& impl,
    OrgSnapshot& snap,
    uint32_t start_byte,
    uint32_t old_end_byte,
    std::string_view replacement) {
  if (!impl.tree || snap.line_starts.empty()) {
    return false;
  }
  if (replacement.find('\r') != std::string_view::npos) {
    return false;
  }
  const std::string_view removed =
      detail::Slice(snap.source, start_byte, old_end_byte);
  if (removed.find('\r') != std::string_view::npos) {
    return false;
  }

  const int line_count = snap.LineCount();
  const FoldRegion* target_drawer = nullptr;
  bool insert_before_end = false;
  for (const auto& f : snap.folds) {
    if (f.kind != FoldKind::Drawer || f.name != "THINKING" ||
        f.start_line < 0 || f.end_line <= f.start_line ||
        f.end_line >= line_count) {
      continue;
    }
    const uint32_t end_line_start =
        snap.line_starts[static_cast<size_t>(f.end_line)];
    if (start_byte == old_end_byte && start_byte == end_line_start &&
        !replacement.empty() && replacement.back() == '\n') {
      target_drawer = &f;
      insert_before_end = true;
      break;
    }
    if (f.end_line > f.start_line + 1 &&
        start_byte >= snap.line_starts[static_cast<size_t>(f.start_line + 1)] &&
        old_end_byte <= snap.line_ends[static_cast<size_t>(f.end_line - 1)]) {
      target_drawer = &f;
      insert_before_end = false;
      break;
    }
  }
  if (!target_drawer) {
    return false;
  }
  const int d_start = target_drawer->start_line;
  const int d_end = target_drawer->end_line;

  // Fail closed if any unexpected structural element overlaps this drawer.
  auto has_line_in_drawer = [&](const std::vector<int>& lines) {
    auto it = std::lower_bound(lines.begin(), lines.end(), d_start);
    return it != lines.end() && *it <= d_end;
  };
  if (has_line_in_drawer(snap.headline_lines) ||
      has_line_in_drawer(snap.new_thread_lines) ||
      has_line_in_drawer(snap.hr_lines)) {
    return false;
  }
  for (const auto& f : snap.folds) {
    if (&f == target_drawer || f.kind == FoldKind::Section) {
      continue;
    }
    if (f.start_line <= d_end && f.end_line >= d_start) {
      return false;
    }
  }
  for (const auto& b : snap.blocks) {
    if (b.start_line <= d_end && b.end_line >= d_start) {
      return false;
    }
  }
  for (const auto& lk : snap.links) {
    if (lk.line >= d_start && lk.line <= d_end) {
      return false;
    }
  }
  for (const auto& fm : snap.formulas) {
    if (fm.line <= d_end && fm.end_line >= d_start) {
      return false;
    }
  }
  for (const auto& cb : snap.checkboxes) {
    if (cb.line >= d_start && cb.line <= d_end) {
      return false;
    }
  }
  for (const auto& [mf_s, mf_e] : impl.multiline_formula_lines) {
    if (mf_s <= d_end && mf_e >= d_start) {
      return false;
    }
  }

  auto is_safe_thinking_lines = [](std::string_view text,
                                   bool ignore_trailing_empty) {
    size_t pos = 0;
    while (pos <= text.size()) {
      const size_t nl = text.find('\n', pos);
      const bool last = (nl == std::string_view::npos);
      const std::string_view line =
          last ? text.substr(pos) : text.substr(pos, nl - pos);
      if (!(last && ignore_trailing_empty && line.empty())) {
        const std::string_view trimmed = detail::TrimAscii(line);
        if (!trimmed.empty() &&
            (trimmed.front() == '*' || trimmed.front() == ':' ||
             trimmed.starts_with("#+"))) {
          return false;
        }
      }
      if (last) {
        break;
      }
      pos = nl + 1;
    }
    return true;
  };

  int first_line = d_end;
  int last_old_line = d_end - 1;
  uint32_t old_span_start = start_byte;
  uint32_t old_span_end = start_byte;
  if (insert_before_end) {
    if (!is_safe_thinking_lines(replacement, /*ignore_trailing_empty=*/true)) {
      return false;
    }
  } else {
    first_line = detail::LineForByte(snap, start_byte);
    last_old_line = detail::LineForByte(snap, old_end_byte);
    if (first_line <= d_start || last_old_line >= d_end ||
        first_line > last_old_line) {
      return false;
    }
    old_span_start = snap.line_starts[static_cast<size_t>(first_line)];
    old_span_end = snap.line_ends[static_cast<size_t>(last_old_line)];
    std::string candidate;
    candidate.reserve((old_span_end - old_span_start) -
                      (old_end_byte - start_byte) + replacement.size());
    candidate.append(snap.source, old_span_start, start_byte - old_span_start);
    candidate.append(replacement);
    candidate.append(snap.source, old_end_byte, old_span_end - old_end_byte);
    if (!is_safe_thinking_lines(candidate, /*ignore_trailing_empty=*/false)) {
      return false;
    }
  }

  const int old_nl =
      static_cast<int>(std::count(removed.begin(), removed.end(), '\n'));
  const int new_nl =
      static_cast<int>(std::count(replacement.begin(), replacement.end(), '\n'));
  const int line_delta = new_nl - old_nl;
  const int64_t byte_delta =
      static_cast<int64_t>(replacement.size()) -
      static_cast<int64_t>(old_end_byte - start_byte);

  // Record TSInputEdit for lazy replay onto impl.tree before the next parse.
  impl.pending_edits.push_back(
      detail::MakeInputEdit(snap, start_byte, old_end_byte, replacement));

  snap.source.replace(start_byte, old_end_byte - start_byte, replacement);
  snap.sexp_cache.clear();

  const int shift_line_threshold = insert_before_end ? (d_end - 1) : last_old_line;
  int new_hl_first = 0;
  int new_hl_last = -1;
  uint32_t old_hl_start_byte = old_span_start;
  uint32_t old_hl_end_byte = old_span_end;

  if (insert_before_end) {
    std::vector<uint32_t> ins_starts;
    std::vector<uint32_t> ins_ends;
    ins_starts.reserve(static_cast<size_t>(new_nl));
    ins_ends.reserve(static_cast<size_t>(new_nl));
    uint32_t cur = start_byte;
    const uint32_t end_lim = start_byte + static_cast<uint32_t>(replacement.size());
    while (cur < end_lim) {
      const size_t nl = snap.source.find('\n', cur);
      const uint32_t le =
          (nl == std::string::npos || nl >= end_lim)
              ? end_lim
              : static_cast<uint32_t>(nl);
      ins_starts.push_back(cur);
      ins_ends.push_back(le);
      cur = le + 1;
    }
    if (byte_delta != 0) {
      for (size_t k = static_cast<size_t>(d_end); k < snap.line_starts.size();
           ++k) {
        snap.line_starts[k] = ShiftByte(snap.line_starts[k], byte_delta);
        snap.line_ends[k] = ShiftByte(snap.line_ends[k], byte_delta);
      }
    }
    snap.line_starts.insert(
        snap.line_starts.begin() + static_cast<std::ptrdiff_t>(d_end),
        ins_starts.begin(), ins_starts.end());
    snap.line_ends.insert(
        snap.line_ends.begin() + static_cast<std::ptrdiff_t>(d_end),
        ins_ends.begin(), ins_ends.end());
    new_hl_first = d_end;
    new_hl_last = d_end + static_cast<int>(ins_starts.size()) - 1;
    old_hl_start_byte = start_byte;
    old_hl_end_byte = start_byte;
  } else {
    const uint32_t new_span_end = ShiftByte(old_span_end, byte_delta);
    if (line_delta == 0 && first_line == last_old_line) {
      snap.line_ends[static_cast<size_t>(first_line)] = new_span_end;
      if (byte_delta != 0) {
        for (size_t k = static_cast<size_t>(first_line + 1);
             k < snap.line_starts.size(); ++k) {
          snap.line_starts[k] = ShiftByte(snap.line_starts[k], byte_delta);
          snap.line_ends[k] = ShiftByte(snap.line_ends[k], byte_delta);
        }
      }
      new_hl_first = first_line;
      new_hl_last = first_line;
    } else {
      std::vector<uint32_t> rep_starts;
      std::vector<uint32_t> rep_ends;
      const size_t expected_lines =
          static_cast<size_t>(last_old_line - first_line + 1 + line_delta);
      rep_starts.reserve(expected_lines);
      rep_ends.reserve(expected_lines);
      uint32_t cur = old_span_start;
      while (true) {
        const size_t nl = snap.source.find('\n', cur);
        if (nl == std::string::npos || nl >= new_span_end) {
          rep_starts.push_back(cur);
          rep_ends.push_back(new_span_end);
          break;
        }
        rep_starts.push_back(cur);
        rep_ends.push_back(static_cast<uint32_t>(nl));
        cur = static_cast<uint32_t>(nl) + 1;
      }
      if (byte_delta != 0) {
        for (size_t k = static_cast<size_t>(last_old_line + 1);
             k < snap.line_starts.size(); ++k) {
          snap.line_starts[k] = ShiftByte(snap.line_starts[k], byte_delta);
          snap.line_ends[k] = ShiftByte(snap.line_ends[k], byte_delta);
        }
      }
      const auto s_begin =
          snap.line_starts.begin() + static_cast<std::ptrdiff_t>(first_line);
      const auto s_end = snap.line_starts.begin() +
                         static_cast<std::ptrdiff_t>(last_old_line + 1);
      const auto e_begin =
          snap.line_ends.begin() + static_cast<std::ptrdiff_t>(first_line);
      const auto e_end = snap.line_ends.begin() +
                         static_cast<std::ptrdiff_t>(last_old_line + 1);
      if (rep_starts.size() == static_cast<size_t>(s_end - s_begin)) {
        std::copy(rep_starts.begin(), rep_starts.end(), s_begin);
        std::copy(rep_ends.begin(), rep_ends.end(), e_begin);
      } else {
        snap.line_starts.erase(s_begin, s_end);
        snap.line_starts.insert(
            snap.line_starts.begin() + static_cast<std::ptrdiff_t>(first_line),
            rep_starts.begin(), rep_starts.end());
        snap.line_ends.erase(e_begin, e_end);
        snap.line_ends.insert(
            snap.line_ends.begin() + static_cast<std::ptrdiff_t>(first_line),
            rep_ends.begin(), rep_ends.end());
      }
      new_hl_first = first_line;
      new_hl_last = first_line + static_cast<int>(rep_starts.size()) - 1;
    }
  }

  // Splice ThinkingBody highlights for the touched lines and shift downstream.
  const auto hl_first = std::lower_bound(
      snap.highlights.begin(), snap.highlights.end(), old_hl_start_byte,
      [](const HighlightSpan& h, uint32_t b) { return h.start_byte < b; });
  auto hl_after = hl_first;
  while (hl_after != snap.highlights.end() &&
         hl_after->start_byte < old_hl_end_byte) {
    ++hl_after;
  }
  if (byte_delta != 0) {
    for (auto it = hl_after; it != snap.highlights.end(); ++it) {
      it->start_byte = ShiftByte(it->start_byte, byte_delta);
      it->end_byte = ShiftByte(it->end_byte, byte_delta);
    }
  }
  std::vector<HighlightSpan> new_hl;
  if (new_hl_last >= new_hl_first) {
    new_hl.reserve(static_cast<size_t>(new_hl_last - new_hl_first + 1));
    for (int l = new_hl_first; l <= new_hl_last; ++l) {
      const uint32_t a = snap.line_starts[static_cast<size_t>(l)];
      const uint32_t b = snap.line_ends[static_cast<size_t>(l)];
      if (b > a) {
        new_hl.push_back({a, b, HighlightKind::ThinkingBody});
      }
    }
  }
  const size_t old_hl_count = static_cast<size_t>(hl_after - hl_first);
  if (new_hl.size() == old_hl_count) {
    std::copy(new_hl.begin(), new_hl.end(), hl_first);
  } else {
    const size_t hl_pos =
        static_cast<size_t>(hl_first - snap.highlights.begin());
    snap.highlights.erase(hl_first, hl_after);
    snap.highlights.insert(
        snap.highlights.begin() + static_cast<std::ptrdiff_t>(hl_pos),
        new_hl.begin(), new_hl.end());
  }

  // Shift downstream structural line indices and byte offsets.
  if (line_delta != 0) {
    for (int& l : snap.headline_lines) {
      if (l > shift_line_threshold) l += line_delta;
    }
    for (int& l : snap.new_thread_lines) {
      if (l > shift_line_threshold) l += line_delta;
    }
    for (int& l : snap.hr_lines) {
      if (l > shift_line_threshold) l += line_delta;
    }
    for (auto& f : snap.folds) {
      if (f.start_line > shift_line_threshold) {
        f.start_line += line_delta;
        f.end_line += line_delta;
      } else if (f.end_line > shift_line_threshold) {
        f.end_line += line_delta;
      }
    }
    for (auto& b : snap.blocks) {
      if (b.start_line > shift_line_threshold) {
        b.start_line += line_delta;
        b.end_line += line_delta;
        b.content_start_line += line_delta;
        b.content_end_line += line_delta;
      }
    }
    for (auto& mf : impl.multiline_formula_lines) {
      if (mf.first > shift_line_threshold) {
        mf.first += line_delta;
        mf.second += line_delta;
      }
    }
  }
  if (line_delta != 0 || byte_delta != 0) {
    for (auto& lk : snap.links) {
      if (lk.line > shift_line_threshold) {
        lk.line += line_delta;
        lk.start_byte = ShiftByte(lk.start_byte, byte_delta);
        lk.end_byte = ShiftByte(lk.end_byte, byte_delta);
      }
    }
    for (auto& fm : snap.formulas) {
      if (fm.line > shift_line_threshold) {
        fm.line += line_delta;
        fm.end_line += line_delta;
        fm.start_byte = ShiftByte(fm.start_byte, byte_delta);
        fm.end_byte = ShiftByte(fm.end_byte, byte_delta);
      }
    }
    for (auto& cb : snap.checkboxes) {
      if (cb.line > shift_line_threshold) {
        cb.line += line_delta;
        cb.state_byte = ShiftByte(cb.state_byte, byte_delta);
      }
    }
  }

  return true;
}

bool OrgSyntax::Impl::TryRebuildSnapshotIncremental(
    Impl& impl,
    OrgSnapshot& snap,
    const TSTree* old_tree,
    const TSTree* next_tree,
    int old_line_count,
    int old_edit_start_line,
    uint32_t edit_start,
    uint32_t edit_new_end,
    int64_t byte_delta,
    bool touched_global_directive) {
  if (!old_tree || !next_tree || touched_global_directive ||
      old_line_count < 4 || snap.LineCount() < 4) {
    return false;
  }

  const int new_line_count = snap.LineCount();
  const int line_delta = new_line_count - old_line_count;
  const uint32_t new_size = static_cast<uint32_t>(snap.source.size());

  const int new_edit_start_line = detail::LineForByte(snap, edit_start);
  const int new_edit_end_line = detail::LineForByte(
      snap, edit_new_end > 0 ? std::min(edit_new_end, new_size) : 0);
  for (int l = new_edit_start_line; l <= new_edit_end_line; ++l) {
    if (detail::IsGlobalOrAttrDirectiveLine(snap.LineText(l))) {
      return false;
    }
  }

  uint32_t dirty_new_start = edit_start;
  uint32_t dirty_new_end = edit_new_end;
  uint32_t changed_count = 0;
  TSRange* changed =
      ts_tree_get_changed_ranges(old_tree, next_tree, &changed_count);
  for (uint32_t i = 0; i < changed_count; ++i) {
    dirty_new_start = std::min(dirty_new_start, changed[i].start_byte);
    dirty_new_end = std::max(dirty_new_end, changed[i].end_byte);
  }
  std::free(changed);

  int F = std::min(old_edit_start_line,
                   std::max(0, detail::LineForByte(snap, dirty_new_start) - 1));
  int L_new = std::min(
      new_line_count - 1,
      std::max(new_edit_end_line,
               detail::LineForByte(
                   snap,
                   dirty_new_end > 0 ? std::min(dirty_new_end, new_size) : 0) +
                   1));

  // Fixed-point expansion so no atomic AST node or old multi-line span crosses
  // the dirty boundary [F, L_new] / [F, L_old].
  const TSNode root = ts_tree_root_node(next_tree);
  bool converged = false;
  for (int iter = 0; iter < 8; ++iter) {
    const int prev_F = F;
    const int prev_L = L_new;

    int L_old = L_new - line_delta;
    if (F < 0 || L_old < F || L_old >= old_line_count ||
        L_new >= new_line_count) {
      return false;
    }
    if ((L_new - F + 1) > new_line_count / 2) {
      return false;
    }

    auto expand_old_span = [&](int s_line, int e_line) {
      if (e_line < F || s_line > L_old) {
        return;
      }
      if (s_line < F) {
        F = std::max(0, s_line);
      }
      if (e_line > L_old) {
        L_old = std::min(old_line_count - 1, e_line);
        L_new = std::min(new_line_count - 1, L_old + line_delta);
      }
    };
    for (const auto& b : snap.blocks) {
      expand_old_span(b.start_line, b.end_line);
    }
    for (const auto& f : snap.folds) {
      if (f.kind != FoldKind::Section && f.kind != FoldKind::ListItem) {
        const int s = (f.kind == FoldKind::PropertyDrawer)
                          ? std::max(0, f.start_line - 2)
                          : f.start_line;
        expand_old_span(s, f.end_line);
      }
    }
    for (const auto& fm : snap.formulas) {
      expand_old_span(fm.line, fm.end_line);
    }
    for (const auto& [mf_s, mf_e] : impl.multiline_formula_lines) {
      expand_old_span(mf_s, mf_e);
    }

    const uint32_t d_start = snap.line_starts[static_cast<size_t>(F)];
    const uint32_t d_end =
        (L_new + 1 < new_line_count)
            ? snap.line_starts[static_cast<size_t>(L_new + 1)]
            : new_size;
    detail::ExpandDirtyLinesForTree(snap, root, d_start, d_end, F, L_new);

    if (F == prev_F && L_new == prev_L) {
      converged = true;
      break;
    }
  }
  if (!converged) {
    return false;
  }

  const int L_old = L_new - line_delta;
  if (F < 0 || L_old < F || L_old >= old_line_count ||
      L_new >= new_line_count || (L_new - F + 1) > new_line_count / 2) {
    return false;
  }

  const uint32_t dirty_byte_start = snap.line_starts[static_cast<size_t>(F)];
  const uint32_t dirty_byte_end =
      (L_new + 1 < new_line_count)
          ? snap.line_starts[static_cast<size_t>(L_new + 1)]
          : new_size;
  const uint32_t old_dirty_byte_start = dirty_byte_start;
  const int64_t old_dirty_byte_end_i64 =
      static_cast<int64_t>(dirty_byte_end) - byte_delta;
  if (old_dirty_byte_end_i64 < static_cast<int64_t>(old_dirty_byte_start)) {
    return false;
  }
  const uint32_t old_dirty_byte_end =
      static_cast<uint32_t>(old_dirty_byte_end_i64);

  // Filter and shift line-indexed and span-indexed vectors.
  FilterShiftLineIndices(snap.headline_lines, F, L_old, line_delta);
  FilterShiftLineIndices(snap.new_thread_lines, F, L_old, line_delta);
  FilterShiftLineIndices(snap.hr_lines, F, L_old, line_delta);

  CompactAndShiftSpans(
      snap.blocks, [F](const CodeBlockSpan& b) { return b.end_line < F; },
      [L_old](const CodeBlockSpan& b) { return b.start_line > L_old; },
      [line_delta](CodeBlockSpan& b) {
        b.start_line += line_delta;
        b.end_line += line_delta;
        b.content_start_line += line_delta;
        b.content_end_line += line_delta;
      });

  CompactAndShiftSpans(
      snap.folds, [F](const FoldRegion& f) { return f.end_line < F; },
      [L_old](const FoldRegion& f) { return f.start_line > L_old; },
      [line_delta](FoldRegion& f) {
        f.start_line += line_delta;
        f.end_line += line_delta;
      });

  CompactAndShiftSpans(
      snap.links, [F](const LinkSpan& lk) { return lk.line < F; },
      [L_old](const LinkSpan& lk) { return lk.line > L_old; },
      [line_delta, byte_delta](LinkSpan& lk) {
        lk.line += line_delta;
        lk.start_byte = ShiftByte(lk.start_byte, byte_delta);
        lk.end_byte = ShiftByte(lk.end_byte, byte_delta);
      });

  CompactAndShiftSpans(
      snap.formulas, [F](const FormulaSpan& fm) { return fm.end_line < F; },
      [L_old](const FormulaSpan& fm) { return fm.line > L_old; },
      [line_delta, byte_delta](FormulaSpan& fm) {
        fm.line += line_delta;
        fm.end_line += line_delta;
        fm.start_byte = ShiftByte(fm.start_byte, byte_delta);
        fm.end_byte = ShiftByte(fm.end_byte, byte_delta);
      });

  CompactAndShiftSpans(
      impl.multiline_formula_lines,
      [F](const std::pair<int, int>& mf) { return mf.second < F; },
      [L_old](const std::pair<int, int>& mf) { return mf.first > L_old; },
      [line_delta](std::pair<int, int>& mf) {
        mf.first += line_delta;
        mf.second += line_delta;
      });

  CompactAndShiftSpans(
      snap.checkboxes, [F](const CheckboxSpan& cb) { return cb.line < F; },
      [L_old](const CheckboxSpan& cb) { return cb.line > L_old; },
      [line_delta, byte_delta](CheckboxSpan& cb) {
        cb.line += line_delta;
        cb.state_byte = ShiftByte(cb.state_byte, byte_delta);
      });

  // Filter and shift highlights while recording the exact prefix/suffix split.
  size_t hl_split = 0;
  {
    size_t w = 0;
    for (const auto& h : snap.highlights) {
      if (h.end_byte <= old_dirty_byte_start) {
        snap.highlights[w++] = h;
        hl_split = w;
      } else if (h.start_byte >= old_dirty_byte_end) {
        HighlightSpan shifted = h;
        shifted.start_byte = ShiftByte(h.start_byte, byte_delta);
        shifted.end_byte = ShiftByte(h.end_byte, byte_delta);
        snap.highlights[w++] = shifted;
      }
    }
    snap.highlights.resize(w);
  }

  // Walk only the dirty slice of next_tree.
  std::vector<FoldRegion> new_folds;
  std::vector<HighlightSpan> new_highlights;
  detail::WalkOutput out{
      snap.headline_lines,
      snap.new_thread_lines,
      snap.hr_lines,
      new_folds,
      snap.links,
      snap.formulas,
      snap.checkboxes,
      snap.blocks,
      new_highlights,
      impl.multiline_formula_lines,
  };
  const detail::WalkFilter filter{true, dirty_byte_start, dirty_byte_end, F};
  detail::WalkNode(snap, out, root, impl.cached_todo_kws, impl.fields, filter);

  // Upsert newly emitted folds by (kind, start_line) so enclosing Section or
  // ListItem folds that grew out of trailing blank lines replace their stale
  // entry cleanly.
  for (auto& nf : new_folds) {
    bool replaced = false;
    for (auto& ef : snap.folds) {
      if (ef.kind == nf.kind && ef.start_line == nf.start_line) {
        ef = std::move(nf);
        replaced = true;
        break;
      }
    }
    if (!replaced) {
      snap.folds.push_back(std::move(nf));
    }
  }

  // Sort small structural vectors and splice sorted dirty highlights in O(N).
  detail::SortSnapshotVectors(snap, /*sort_blocks=*/true,
                              /*sort_highlights=*/false);
  std::stable_sort(new_highlights.begin(), new_highlights.end(),
                   detail::IsHighlightBefore);
  snap.highlights.insert(
      snap.highlights.begin() + static_cast<std::ptrdiff_t>(hl_split),
      new_highlights.begin(), new_highlights.end());
  snap.sexp_cache.clear();
  return true;
}

}  // namespace ftxui_org
