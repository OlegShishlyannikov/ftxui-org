#include "org_view_internal.hpp"

#include <algorithm>
#include <utility>

namespace ftxui_org {

namespace {

uint32_t ByteOffsetForVisualCol(std::string_view src,
                                const VisualRow& row,
                                int col) {
  const int local_col = std::max(0, col - row.indent_cols);
  const auto glyphs = view_detail::ScanLineGlyphs(
      src.substr(row.byte_start, row.byte_end - row.byte_start),
      row.byte_start);
  int x = 0;
  for (size_t i = 0; i < glyphs.size();) {
    size_t j = i + 1;
    while (j < glyphs.size() && glyphs[j].width == 0) {
      ++j;
    }
    const int gw = glyphs[i].width;
    if (gw > 0) {
      if (local_col < x + gw) {
        return glyphs[i].byte_start;
      }
      x += gw;
    } else if (local_col == x && i == 0) {
      return glyphs[i].byte_start;
    }
    i = j;
  }
  return row.byte_end;
}

uint32_t FindPrevWordOffset(std::string_view src,
                            uint32_t pos,
                            uint32_t edit_start) {
  uint32_t p = pos;
  while (p > edit_start &&
         !view_detail::IsWordByte(static_cast<unsigned char>(
             src[view_detail::PrevUtf8Offset(src, p, edit_start)]))) {
    p = view_detail::PrevUtf8Offset(src, p, edit_start);
  }
  while (p > edit_start &&
         view_detail::IsWordByte(static_cast<unsigned char>(
             src[view_detail::PrevUtf8Offset(src, p, edit_start)]))) {
    p = view_detail::PrevUtf8Offset(src, p, edit_start);
  }
  return p;
}

uint32_t FindNextWordOffset(std::string_view src,
                            uint32_t pos,
                            uint32_t edit_end) {
  uint32_t p = pos;
  while (p < edit_end &&
         !view_detail::IsWordByte(static_cast<unsigned char>(src[p]))) {
    p = view_detail::NextUtf8Offset(src, p, edit_end);
  }
  while (p < edit_end &&
         view_detail::IsWordByte(static_cast<unsigned char>(src[p]))) {
    p = view_detail::NextUtf8Offset(src, p, edit_end);
  }
  return p;
}

uint32_t FindAdjacentBlankLineByte(const OrgSnapshot& snap,
                                   uint32_t edit_start,
                                   uint32_t edit_end,
                                   int start_line,
                                   int end_line,
                                   int cur_line,
                                   bool down) {
  const std::string& src = snap.source;
  const int step = down ? 1 : -1;
  auto is_blank_line = [&](int ln) {
    const uint32_t ls =
        std::max(edit_start, snap.line_starts[static_cast<size_t>(ln)]);
    const uint32_t le =
        std::min(edit_end, snap.line_ends[static_cast<size_t>(ln)]);
    for (uint32_t b = ls; b < le; ++b) {
      if (src[b] != ' ' && src[b] != '\t' && src[b] != '\r') {
        return false;
      }
    }
    return true;
  };
  for (int ln = cur_line + step; ln >= start_line && ln <= end_line;
       ln += step) {
    if (is_blank_line(ln)) {
      return std::max(edit_start, snap.line_starts[static_cast<size_t>(ln)]);
    }
  }
  return down ? edit_end : edit_start;
}

}  // namespace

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
          (i + 1 >= n) ||
          rows_[static_cast<size_t>(i + 1)].source_line != caret_line ||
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
  const auto glyphs = view_detail::ScanLineGlyphs(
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
  edit_caret_ = view_detail::ClampUtf8Boundary(snap.source, caret_byte,
                                               edit_start_, edit_end_);
  edit_anchor_.reset();
  ClearViewSelection();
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

OrgViewModel::ViewCellSpan OrgViewModel::ResolveViewCellAt(int visual_row,
                                                           int col,
                                                           int width) {
  EnsureLayout(width);
  if (rows_.empty()) {
    return {};
  }
  const int n = static_cast<int>(rows_.size());
  int vr = std::clamp(visual_row, 0, n - 1);
  if (rows_[static_cast<size_t>(vr)].media_row >= 0) {
    int back = vr;
    while (back > 0 && rows_[static_cast<size_t>(back)].media_row >= 0) {
      --back;
    }
    if (rows_[static_cast<size_t>(back)].media_row < 0) {
      vr = back;
    } else {
      int fwd = vr;
      while (fwd + 1 < n && rows_[static_cast<size_t>(fwd)].media_row >= 0) {
        ++fwd;
      }
      if (rows_[static_cast<size_t>(fwd)].media_row >= 0) {
        return {};
      }
      vr = fwd;
    }
  }
  const VisualRow& row = rows_[static_cast<size_t>(vr)];
  const auto& snap = syntax_.Snapshot();
  const int row_limit = std::max(1, layout_width_ - row.indent_cols);
  const int quote_pad = (row.is_quote && row_limit > 4) ? 2 : 0;
  const int prefix_cols = row.indent_cols + quote_pad + row.left_pad_cols;

  if (col < prefix_cols) {
    return {row.byte_start, row.byte_start, row.source_line, true};
  }
  if (row.math_line_idx >= 0 || row.is_hr) {
    return {row.byte_start, row.byte_end, row.source_line, true};
  }
  const int content_col = col - prefix_cols;
  const auto inline_sched = view_detail::ResolveInlineScheduled(
      snap, row.source_line, options_.inline_scheduled,
      [this](int hl, int pl) { return IsInlineScheduledActive(hl, pl); });
  const auto replacements = view_detail::BuildLineReplacements(
      snap, row.source_line, ShouldConcealLine(row.source_line),
      ShouldRenderMathOnLine(row.source_line),
      ShouldDecorateHeadlineOnLine(row.source_line),
      ShouldCollapseHeadlineStarsOnLine(row.source_line),
      inline_sched ? &*inline_sched : nullptr);

  if (row.table_row_idx >= 0 &&
      row.table_row_idx < static_cast<int>(table_rows_.size())) {
    const TableRowLayout& tr =
        table_rows_[static_cast<size_t>(row.table_row_idx)];
    if (tr.is_separator || tr.cells.empty()) {
      return {row.byte_start, row.byte_end, row.source_line, true};
    }
    if (content_col < tr.cells.front().content_col) {
      const uint32_t b = tr.cells.front().byte_start;
      return {b, b, row.source_line, true};
    }
    for (const auto& cell : tr.cells) {
      if (content_col < cell.content_col) {
        return {cell.byte_start, cell.byte_start, row.source_line, true};
      }
      if (content_col < cell.content_col + cell.content_width) {
        const int rel_col = content_col - cell.content_col;
        const auto glyphs = view_detail::ScanLineGlyphs(
            std::string_view(snap.source)
                .substr(cell.byte_start, cell.byte_end - cell.byte_start),
            cell.byte_start, replacements);
        int x = 0;
        for (size_t gi = 0; gi < glyphs.size();) {
          size_t gj = gi + 1;
          while (gj < glyphs.size() && glyphs[gj].width == 0) {
            ++gj;
          }
          const int gw = glyphs[gi].width;
          if (gw > 0) {
            if (rel_col < x + gw) {
              return {glyphs[gi].byte_start, glyphs[gj - 1].byte_end,
                      row.source_line, true};
            }
            x += gw;
          }
          gi = gj;
        }
        return {cell.byte_end, cell.byte_end, row.source_line, true};
      }
      // Trailing spaces inside this cell before the next column's "│".
      if (content_col < cell.content_col + cell.col_width + 2) {
        return {cell.byte_end, cell.byte_end, row.source_line, true};
      }
    }
    const uint32_t last_end = tr.cells.back().byte_end;
    return {last_end, last_end, row.source_line, true};
  }

  const auto glyphs = view_detail::ScanLineGlyphs(
      std::string_view(snap.source)
          .substr(row.byte_start, row.byte_end - row.byte_start),
      row.byte_start, replacements);
  int x = 0;
  for (size_t gi = 0; gi < glyphs.size();) {
    size_t gj = gi + 1;
    while (gj < glyphs.size() && glyphs[gj].width == 0) {
      ++gj;
    }
    const int gw = glyphs[gi].width;
    if (gw > 0) {
      if (content_col < x + gw) {
        return {glyphs[gi].byte_start, glyphs[gj - 1].byte_end, row.source_line,
                true};
      }
      x += gw;
    }
    gi = gj;
  }
  return {row.byte_end, row.byte_end, row.source_line, true};
}

bool OrgViewModel::BeginViewSelectionAt(int visual_row, int col, int width) {
  if (editing_) {
    return false;
  }
  const ViewCellSpan cell = ResolveViewCellAt(visual_row, col, width);
  if (!cell.valid) {
    ClearViewSelection();
    return false;
  }
  view_selecting_ = true;
  view_sel_anchor_ = cell;
  view_sel_head_.reset();
  return true;
}

bool OrgViewModel::ExtendViewSelectionTo(int visual_row, int col, int width) {
  if (editing_ || !view_selecting_ || !view_sel_anchor_.has_value()) {
    return false;
  }
  const ViewCellSpan cell = ResolveViewCellAt(visual_row, col, width);
  if (!cell.valid) {
    return false;
  }
  view_sel_head_ = cell;
  return true;
}

bool OrgViewModel::HasViewSelection() const {
  if (editing_ || !view_selecting_ || !view_sel_anchor_.has_value() ||
      !view_sel_head_.has_value()) {
    return false;
  }
  const auto [lo, hi] = ViewSelectionRange();
  return lo < hi;
}

std::pair<uint32_t, uint32_t> OrgViewModel::ViewSelectionRange() const {
  if (!view_sel_anchor_.has_value() || !view_sel_head_.has_value()) {
    return {0, 0};
  }
  const uint32_t sz = static_cast<uint32_t>(syntax_.Snapshot().source.size());
  const uint32_t lo =
      std::min({view_sel_anchor_->start, view_sel_head_->start, sz});
  const uint32_t hi =
      std::min(std::max(view_sel_anchor_->end, view_sel_head_->end), sz);
  return lo <= hi ? std::make_pair(lo, hi) : std::make_pair(hi, hi);
}

std::string OrgViewModel::ExtractViewSelectedText() const {
  if (!HasViewSelection()) {
    return {};
  }
  const auto [lo, hi] = ViewSelectionRange();
  const auto& snap = syntax_.Snapshot();
  const int line_count = snap.LineCount();
  if (line_count <= 0 || lo >= hi) {
    return {};
  }
  const int start_line = LineForByte(lo);
  const int end_line = LineForByte(hi - 1);
  const std::vector<int> hidden = BuildHiddenMask();

  std::string out;
  out.reserve(hi - lo);
  bool first_emitted = true;

  auto append_visible_line_slice = [&](int ln, uint32_t s, uint32_t e) {
    if (e <= s) {
      return;
    }
    const auto inline_sched = view_detail::ResolveInlineScheduled(
        snap, ln, options_.inline_scheduled,
        [this](int hl, int pl) { return IsInlineScheduledActive(hl, pl); });
    const auto replacements = view_detail::BuildLineReplacements(
        snap, ln, ShouldConcealLine(ln), ShouldRenderMathOnLine(ln),
        ShouldDecorateHeadlineOnLine(ln),
        ShouldCollapseHeadlineStarsOnLine(ln),
        inline_sched ? &*inline_sched : nullptr);
    uint32_t cur = s;
    for (const auto& rep : replacements) {
      if (rep.start_byte >= e) {
        break;
      }
      if (rep.end_byte <= cur) {
        continue;
      }
      if (rep.start_byte > cur) {
        out.append(snap.source, cur, rep.start_byte - cur);
      }
      if (!rep.text.empty() && rep.start_byte >= cur) {
        out.append(rep.text);
      }
      cur = std::min(e, rep.end_byte);
    }
    if (cur < e) {
      out.append(snap.source, cur, e - cur);
    }
  };

  for (int ln = start_line; ln <= end_line && ln < line_count; ++ln) {
    if (hidden[static_cast<size_t>(ln)] != 0) {
      continue;
    }
    const uint32_t ls = snap.line_starts[static_cast<size_t>(ln)];
    const uint32_t le = snap.line_ends[static_cast<size_t>(ln)];
    // If the user started dragging strictly past EOL of a non-blank first line
    // and dragged down onto subsequent lines, don't prepend a stray '\n'.
    if (ln == start_line && start_line < end_line && lo >= le && ls < le) {
      continue;
    }
    const uint32_t s = std::max(lo, ls);
    const uint32_t e = std::min(hi, le);
    if (!first_emitted) {
      out.push_back('\n');
    }
    first_emitted = false;
    append_visible_line_slice(ln, s, e);
  }
  if (!first_emitted && end_line < line_count &&
      hidden[static_cast<size_t>(end_line)] == 0 &&
      hi > snap.line_ends[static_cast<size_t>(end_line)]) {
    out.push_back('\n');
  }
  return out;
}

void OrgViewModel::ClearViewSelection() {
  view_selecting_ = false;
  view_sel_anchor_.reset();
  view_sel_head_.reset();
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
  if (!edit_break_coalesce_ && !undo_stack_.empty() &&
      !anchor_before.has_value()) {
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
  ClearViewSelection();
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
  ClearViewSelection();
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
  const std::string normalized = view_detail::NormalizeNewlines(text);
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
  const bool leading_nl =
      (!trailing_nl && ls > edit_start_ && src[ls - 1] == '\n');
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
      target =
          ByteOffsetForVisualCol(src, rows_[static_cast<size_t>(landed_vrow)], col);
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
    target = ByteOffsetForVisualCol(src, row, col);
  }
  if (extend_selection) {
    if (!edit_anchor_.has_value()) {
      edit_anchor_ = edit_caret_;
    }
  } else {
    edit_anchor_.reset();
  }
  edit_caret_ =
      view_detail::ClampUtf8Boundary(src, target, edit_start_, edit_end_);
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
    edit_caret_ = view_detail::ClampUtf8Boundary(syntax_.Snapshot().source,
                                                 target, edit_start_, edit_end_);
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
      const std::string insert =
          completion_items_[static_cast<size_t>(idx)].insert_text;
      const uint32_t lo =
          std::clamp(completion_query_.replace_start, edit_start_, edit_end_);
      const uint32_t hi =
          std::clamp(completion_query_.replace_end, lo, edit_end_);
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
      const uint32_t prev =
          view_detail::PrevUtf8Offset(src, edit_caret_, edit_start_);
      ApplyEditReplace(prev, edit_caret_, "", width, viewport_rows,
                       EditOpKind::DeleteBack);
    }
    UpdateCompletion();
    return true;
  }
  if (event == Event::Delete) {
    if (!DeleteSelection(width, viewport_rows) && edit_caret_ < edit_end_) {
      const uint32_t next =
          view_detail::NextUtf8Offset(src, edit_caret_, edit_end_);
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
      move_caret_to(view_detail::PrevUtf8Offset(src, edit_caret_, edit_start_),
                    shift_left);
    }
    return true;
  }
  if (event == Event::ArrowRight || shift_right) {
    if (!shift_right && HasSelection()) {
      move_caret_to(SelectionRange().second, false);
    } else {
      move_caret_to(view_detail::NextUtf8Offset(src, edit_caret_, edit_end_),
                    shift_right);
    }
    return true;
  }
  if (event == Event::ArrowLeftCtrl || ctrl_shift_left) {
    move_caret_to(FindPrevWordOffset(src, edit_caret_, edit_start_),
                  ctrl_shift_left);
    return true;
  }
  if (event == Event::ArrowRightCtrl || ctrl_shift_right) {
    move_caret_to(FindNextWordOffset(src, edit_caret_, edit_end_),
                  ctrl_shift_right);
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
    const uint32_t target = FindAdjacentBlankLineByte(
        syntax_.Snapshot(), edit_start_, edit_end_, LineForByte(edit_start_),
        LineForByte(edit_end_), LineForByte(edit_caret_), down);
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

}  // namespace ftxui_org
