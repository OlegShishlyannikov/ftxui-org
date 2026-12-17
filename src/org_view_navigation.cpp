#include "org_view_internal.hpp"

#include <algorithm>
#include <utility>

namespace ftxui_org {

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
  const int n = static_cast<int>(rows_.size());
  if (n == 0) {
    return;
  }
  const int vp = std::max(1, viewport_rows);
  const int max_scroll = std::max(0, n - vp);
  scroll_y_ = std::clamp(scroll_y_ + delta_rows, 0, max_scroll);
  const int dir = (delta_rows >= 0) ? 1 : -1;
  int next = std::clamp(cursor_visual_ + delta_rows, 0, n - 1);
  while (next >= 0 && next < n &&
         rows_[static_cast<size_t>(next)].media_row >= 0) {
    next += dir;
  }
  if (next < 0 || next >= n) {
    next = std::clamp(cursor_visual_ + delta_rows, 0, n - 1);
    while (next >= 0 && next < n &&
           rows_[static_cast<size_t>(next)].media_row >= 0) {
      next -= dir;
    }
  }
  if (next >= 0 && next < n) {
    cursor_visual_ = next;
    cursor_line_ = rows_[static_cast<size_t>(cursor_visual_)].source_line;
  }
  pin_cursor_ = false;
}

void OrgViewModel::JumpTop() {
  cursor_line_ = 0;
  cursor_visual_ = 0;
  selected_link_line_ = -1;
  selected_link_idx_ = 0;
  ClearHoveredLink();
  ClearViewSelection();
  DismissCompletion();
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
  const int cur = (selected_link_line_ == cursor_line_)
                      ? std::clamp(selected_link_idx_, 0, count - 1)
                      : 0;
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
    ClearViewSelection();
    layout_dirty_ = true;
    pin_cursor_ = true;
    return true;
  }
  if (!folded_lines_.erase(source_line)) {
    folded_lines_.insert(source_line);
  }
  ClearViewSelection();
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
  const bool had_body = (body_folded_lines_.erase(source_line) > 0);
  const bool changed = folded ? folded_lines_.insert(source_line).second
                              : (folded_lines_.erase(source_line) > 0);
  if (had_body || changed) {
    ClearViewSelection();
    layout_dirty_ = true;
  }
}

void OrgViewModel::SetPropertiesFolded(bool folded) {
  bool changed = false;
  for (const auto& f : syntax_.Snapshot().folds) {
    if (f.kind == FoldKind::PropertyDrawer ||
        (f.kind == FoldKind::Drawer &&
         !view_detail::EqualsIgnoreCaseAscii(f.name, "THINKING"))) {
      changed |= folded ? folded_lines_.insert(f.start_line).second
                        : (folded_lines_.erase(f.start_line) > 0);
    }
  }
  if (changed) {
    ClearViewSelection();
    layout_dirty_ = true;
  }
}

void OrgViewModel::SetDrawerFolded(std::string_view drawer_name, bool folded) {
  bool changed = false;
  for (const auto& f : syntax_.Snapshot().folds) {
    if (f.kind == FoldKind::Drawer &&
        view_detail::EqualsIgnoreCaseAscii(f.name, drawer_name)) {
      changed |= folded ? folded_lines_.insert(f.start_line).second
                        : (folded_lines_.erase(f.start_line) > 0);
    }
  }
  if (changed) {
    ClearViewSelection();
    layout_dirty_ = true;
  }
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
  ClearViewSelection();
  layout_dirty_ = true;
}

void OrgViewModel::GlobalFoldCycle() {
  ClearViewSelection();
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
  ClearViewSelection();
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
      if (byte >= r.byte_start &&
          (byte < r.byte_end || r.byte_start == r.byte_end)) {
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
  const auto inline_sched = view_detail::ResolveInlineScheduled(
      snap, row.source_line, options_.inline_scheduled,
      [this](int hl, int pl) { return IsInlineScheduledActive(hl, pl); });
  const auto replacements = view_detail::BuildLineReplacements(
      snap, row.source_line, ShouldConcealLine(row.source_line),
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
        const auto glyphs = view_detail::ScanLineGlyphs(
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
    const auto glyphs = view_detail::ScanLineGlyphs(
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

std::optional<CheckboxSpan> OrgViewModel::CheckboxAtLine(
    int source_line) const {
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
    for (const auto& cm : view_detail::FindCookiesOnLine(snap, line)) {
      std::string next_text =
          cm.is_percent
              ? ("[" + std::to_string((done * 100) / total) + "%]")
              : ("[" + std::to_string(done) + "/" + std::to_string(total) + "]");
      const std::string_view cur =
          std::string_view(snap.source)
              .substr(cm.start_byte, cm.end_byte - cm.start_byte);
      if (cur != next_text) {
        edits.push_back(
            {cm.start_byte, cm.end_byte, std::move(next_text), -1});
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

}  // namespace ftxui_org
