#include "org_view_internal.hpp"
#include "ftxui-org/latex_unicode.hpp"

#include <algorithm>
#include <bit>
#include <iterator>
#include <utility>

#include "ftxui-kitty/screen/string.hpp"

namespace ftxui_org {

namespace {

inline uint32_t ShiftByteOffset(uint32_t offset, int64_t delta) noexcept {
  return static_cast<uint32_t>(static_cast<int64_t>(offset) + delta);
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
  error_lines_.clear();
  folded_media_lines_.clear();
  readonly_headline_lines_.clear();
  indent_base_level_ = 1;
  global_fold_stage_ = 0;
  cursor_line_ = 0;
  cursor_visual_ = 0;
  selected_link_line_ = -1;
  selected_link_idx_ = 0;
  ClearHoveredLink();
  ClearViewSelection();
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
  if (readonly_headline_lines_ == lines) {
    return;
  }
  readonly_headline_lines_ = std::move(lines);
  layout_dirty_ = true;
}

void OrgViewModel::SetBodyFoldedLines(std::unordered_set<int> lines) {
  body_folded_lines_ = std::move(lines);
  ClearViewSelection();
  layout_dirty_ = true;
}

void OrgViewModel::ClearBodyFoldedLines() {
  if (!body_folded_lines_.empty()) {
    body_folded_lines_.clear();
    ClearViewSelection();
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

void OrgViewModel::SetErrorLines(std::unordered_set<int> lines) {
  error_lines_ = std::move(lines);
}

void OrgViewModel::ClearErrorLines() {
  error_lines_.clear();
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
      *link, std::max(1, width - indent_cols),
      view_detail::MediaMaxRowsFor(*link));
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
  ClearViewSelection();
  const auto& before = syntax_.Snapshot();
  const uint32_t sz = static_cast<uint32_t>(before.source.size());
  const uint32_t s = std::min(start_byte, sz);
  const uint32_t e = std::clamp(old_end_byte, s, sz);
  const int edit_line = LineForByte(s);
  const int before_line_count = before.LineCount();
  const bool valid_edit_line =
      edit_line >= 0 && edit_line < before_line_count;
  const uint32_t before_line_start =
      valid_edit_line ? before.line_starts[static_cast<size_t>(edit_line)] : 0;
  const uint32_t before_line_end =
      valid_edit_line ? before.line_ends[static_cast<size_t>(edit_line)] : 0;
  const bool at_line_start = valid_edit_line && before_line_start == s;
  const int old_nl = static_cast<int>(
      std::count(before.source.begin() + static_cast<std::ptrdiff_t>(s),
                 before.source.begin() + static_cast<std::ptrdiff_t>(e), '\n'));
  const int new_nl =
      static_cast<int>(std::count(replacement.begin(), replacement.end(), '\n'));
  const bool is_replace = (s < e);
  const int old_end_line = is_replace ? LineForByte(e - 1) : edit_line;
  const bool replacement_empty = replacement.empty();
  const int line_delta = new_nl - old_nl;
  const int64_t byte_delta =
      static_cast<int64_t>(replacement.size()) - static_cast<int64_t>(e - s);

  // Fast Path A eligibility: edit stays strictly inside an already-folded
  // region (e.g. folded :THINKING: drawer or folded section), so zero visible
  // rows are affected and EnsureLayout can be skipped completely.
  int hidden_fold_start = -1;
  int hidden_fold_end = -1;
  FoldKind hidden_fold_kind = FoldKind::Section;
  if (!layout_dirty_ && !editing_ && editing_ == last_layout_editing_ &&
      layout_width_ > 0 && !rows_.empty() && valid_edit_line) {
    for (const auto& f : before.folds) {
      if (!folded_lines_.contains(f.start_line) ||
          f.end_line >= before_line_count) {
        continue;
      }
      if (e > before.line_ends[static_cast<size_t>(f.end_line)]) {
        continue;
      }
      const bool insert_before_closing_delim =
          !is_replace && at_line_start && edit_line == f.end_line &&
          !replacement.empty() && replacement.back() == '\n';
      const bool inside =
          (f.kind == FoldKind::Section)
              ? (f.start_line < edit_line && old_end_line <= f.end_line)
              : (f.start_line < edit_line &&
                 (old_end_line < f.end_line || insert_before_closing_delim));
      bool touches_inline_sched = false;
      if (inside && f.kind == FoldKind::Section && options_.inline_scheduled) {
        if (edit_line == f.start_line + 1) {
          touches_inline_sched = true;
        } else if (const auto sched = view_detail::ResolveInlineScheduled(
                       before, f.start_line, true,
                       [this](int hl, int pl) {
                         return IsInlineScheduledActive(hl, pl);
                       });
                   sched && edit_line <= sched->planning_line) {
          touches_inline_sched = true;
        }
      }
      if (inside && !touches_inline_sched) {
        hidden_fold_start = f.start_line;
        hidden_fold_end = f.end_line;
        hidden_fold_kind = f.kind;
        break;
      }
    }
  }

  auto is_attr_or_planning = [](std::string_view line) {
    const std::string_view t = view_detail::TrimAsciiWs(line);
    return view_detail::StartsWithIgnoreCaseAscii(t, "#+ATTR_ORG:") ||
           view_detail::StartsWithIgnoreCaseAscii(t, "SCHEDULED:") ||
           view_detail::StartsWithIgnoreCaseAscii(t, "DEADLINE:") ||
           view_detail::StartsWithIgnoreCaseAscii(t, "CLOSED:");
  };
  const bool layout_patch_eligible =
      hidden_fold_start < 0 && !layout_dirty_ &&
      editing_ == last_layout_editing_ && layout_width_ > 0 && !rows_.empty() &&
      valid_edit_line && old_nl == 0 && new_nl == 0 &&
      (!editing_ || (s >= edit_start_ && e <= edit_end_)) &&
      s >= before_line_start && e <= before_line_end &&
      before_line_end > before_line_start &&
      !is_attr_or_planning(before.LineText(edit_line)) &&
      !std::binary_search(before.headline_lines.begin(),
                          before.headline_lines.end(), edit_line) &&
      FindFoldStartingAt(edit_line) == nullptr &&
      (!inline_media_enabled_ || !media_hooks_.resolve ||
       !MediaLinkAtLine(edit_line).has_value());
  const size_t before_folds_size = before.folds.size();
  const size_t before_blocks_size = before.blocks.size();
  const size_t before_headlines_size = before.headline_lines.size();

  view_detail::ShiftLineSetForRange(folded_lines_, edit_line, old_end_line,
                                    is_replace, at_line_start,
                                    replacement_empty, line_delta);
  view_detail::ShiftLineSetForRange(body_folded_lines_, edit_line, old_end_line,
                                    is_replace, at_line_start,
                                    replacement_empty, line_delta);
  view_detail::ShiftLineSetForRange(highlighted_lines_, edit_line, old_end_line,
                                    is_replace, at_line_start,
                                    replacement_empty, line_delta);
  view_detail::ShiftLineSetForRange(error_lines_, edit_line, old_end_line,
                                    is_replace, at_line_start,
                                    replacement_empty, line_delta);
  view_detail::ShiftLineSetForRange(folded_media_lines_, edit_line,
                                    old_end_line, is_replace, at_line_start,
                                    replacement_empty, line_delta);
  view_detail::ShiftLineSetForRange(readonly_headline_lines_, edit_line,
                                    old_end_line, is_replace, at_line_start,
                                    replacement_empty, line_delta);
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
  const auto& after = syntax_.Snapshot();
  const int max_line = std::max(0, after.LineCount() - 1);
  if (cursor_line_ > shift_after && line_delta != 0) {
    cursor_line_ += line_delta;
  }
  cursor_line_ = std::clamp(cursor_line_, 0, max_line);

  // Fast Path A: edit stayed strictly inside an already-folded region -> shift
  // downstream visible rows in-place with zero re-wrapping.
  if (hidden_fold_start >= 0 && folded_lines_.contains(hidden_fold_start) &&
      after.LineCount() == before_line_count + line_delta &&
      after.folds.size() == before_folds_size &&
      after.blocks.size() == before_blocks_size &&
      after.headline_lines.size() == before_headlines_size) {
    if (const FoldRegion* af = FindFoldStartingAt(hidden_fold_start);
        af && af->kind == hidden_fold_kind &&
        af->end_line == hidden_fold_end + line_delta) {
      const int new_end_line = edit_line + new_nl;
      const bool inserted_before_delim =
          !is_replace && at_line_start && !replacement.empty() &&
          replacement.back() == '\n' && new_end_line == af->end_line;
      const bool still_inside =
          (af->kind == FoldKind::Section)
              ? (af->start_line < edit_line && new_end_line <= af->end_line)
              : (af->start_line < edit_line &&
                 (new_end_line < af->end_line || inserted_before_delim));
      if (still_inside) {
        if (line_delta != 0 || byte_delta != 0) {
          const auto first_after = std::upper_bound(
              rows_.begin(), rows_.end(), old_end_line,
              [](int l, const VisualRow& r) { return l < r.source_line; });
          for (auto it = first_after; it != rows_.end(); ++it) {
            if (line_delta != 0) {
              it->source_line += line_delta;
            }
            if (byte_delta != 0) {
              it->byte_start = ShiftByteOffset(it->byte_start, byte_delta);
              it->byte_end = ShiftByteOffset(it->byte_end, byte_delta);
              if (it->table_row_idx >= 0 &&
                  static_cast<size_t>(it->table_row_idx) < table_rows_.size()) {
                for (auto& cell :
                     table_rows_[static_cast<size_t>(it->table_row_idx)]
                         .cells) {
                  cell.byte_start = ShiftByteOffset(cell.byte_start, byte_delta);
                  cell.byte_end = ShiftByteOffset(cell.byte_end, byte_delta);
                }
              }
            }
          }
        }
        return;
      }
    }
  }

  // Fast Path B: single-line plain-text layout patch for inline typing and
  // live streaming — avoids re-wrapping all visual rows across the document.
  if (layout_patch_eligible && after.LineCount() == before_line_count &&
      after.folds.size() == before_folds_size &&
      after.blocks.size() == before_blocks_size &&
      after.headline_lines.size() == before_headlines_size &&
      !is_attr_or_planning(after.LineText(edit_line)) &&
      !std::binary_search(after.headline_lines.begin(),
                          after.headline_lines.end(), edit_line) &&
      FindFoldStartingAt(edit_line) == nullptr &&
      (!inline_media_enabled_ || !media_hooks_.resolve ||
       !MediaLinkAtLine(edit_line).has_value())) {
    const uint32_t after_base =
        after.line_starts[static_cast<size_t>(edit_line)];
    const uint32_t after_end = after.line_ends[static_cast<size_t>(edit_line)];
    const bool non_edit_plain_ok =
        editing_ ||
        (!IsLineHidden(edit_line) &&
         !view_detail::IsHrLine(after, edit_line) &&
         (!options_.pretty_tables ||
          !view_detail::IsOrgTableLine(after.LineText(edit_line))) &&
         view_detail::ClassifyBlockContentLine(after, edit_line) ==
             view_detail::BlockLineRole::None &&
         (!ShouldRenderMathOnLine(edit_line) ||
          !view_detail::FindStandaloneDisplayFormulaAt(after, edit_line)));
    if (after_end > after_base && non_edit_plain_ok) {
      const auto first_it = std::lower_bound(
          rows_.begin(), rows_.end(), edit_line,
          [](const VisualRow& r, int l) { return r.source_line < l; });
      auto after_it = first_it;
      bool rows_ok =
          (first_it != rows_.end() && first_it->source_line == edit_line);
      while (rows_ok && after_it != rows_.end() &&
             after_it->source_line == edit_line) {
        if (after_it->table_row_idx >= 0 || after_it->math_line_idx >= 0 ||
            after_it->media_row >= 0 || after_it->is_hr ||
            after_it->is_folded || after_it->is_fold_header ||
            after_it->is_quote || after_it->pretty_table_chars ||
            after_it->left_pad_cols != 0) {
          rows_ok = false;
          break;
        }
        ++after_it;
      }
      if (rows_ok) {
        const int guides = first_it->guide_levels;
        const int indent_cols = first_it->indent_cols;
        const uint64_t present_mask = first_it->guide_present_mask;
        const uint64_t ro_mask = first_it->guide_readonly_mask;
        const int wrap_limit = std::max(1, layout_width_ - indent_cols);

        const std::vector<view_detail::TextReplacement> reps =
            editing_
                ? std::vector<view_detail::TextReplacement>{}
                : view_detail::BuildLineReplacements(
                      after, edit_line, ShouldConcealLine(edit_line),
                      ShouldRenderMathOnLine(edit_line), false, false, nullptr);
        const auto glyphs =
            view_detail::ScanLineGlyphs(after.LineText(edit_line), after_base,
                                        reps);
        std::vector<VisualRow> patched;
        view_detail::WrapLineGlyphsToRows(edit_line, after_end, glyphs,
                                          wrap_limit, /*is_header=*/false,
                                          /*is_folded=*/false, guides,
                                          indent_cols, present_mask, ro_mask,
                                          patched);

        if (byte_delta != 0) {
          for (auto it = after_it; it != rows_.end(); ++it) {
            it->byte_start = ShiftByteOffset(it->byte_start, byte_delta);
            it->byte_end = ShiftByteOffset(it->byte_end, byte_delta);
            if (it->table_row_idx >= 0 &&
                static_cast<size_t>(it->table_row_idx) < table_rows_.size()) {
              for (auto& cell :
                   table_rows_[static_cast<size_t>(it->table_row_idx)].cells) {
                cell.byte_start = ShiftByteOffset(cell.byte_start, byte_delta);
                cell.byte_end = ShiftByteOffset(cell.byte_end, byte_delta);
              }
            }
          }
        }
        const size_t old_cnt = static_cast<size_t>(after_it - first_it);
        if (patched.size() == old_cnt) {
          std::move(patched.begin(), patched.end(), first_it);
        } else {
          const size_t pos = static_cast<size_t>(first_it - rows_.begin());
          rows_.erase(first_it, after_it);
          rows_.insert(rows_.begin() + static_cast<std::ptrdiff_t>(pos),
                       std::make_move_iterator(patched.begin()),
                       std::make_move_iterator(patched.end()));
          if (!editing_) {
            SyncCursorFromLine();
          }
        }
        return;
      }
    }
  }
  layout_dirty_ = true;
}

void OrgViewModel::ApplyDefaultFolds() {
  for (const auto& f : syntax_.Snapshot().folds) {
    if (f.kind == FoldKind::PropertyDrawer &&
        options_.collapse_properties_by_default) {
      folded_lines_.insert(f.start_line);
    } else if (f.kind == FoldKind::Drawer) {
      const bool is_thinking =
          view_detail::EqualsIgnoreCaseAscii(f.name, "THINKING");
      if ((is_thinking && options_.collapse_thinking_by_default) ||
          (!is_thinking && options_.collapse_extra_drawers_by_default)) {
        folded_lines_.insert(f.start_line);
      }
    }
  }
}

const FoldRegion* OrgViewModel::FindFoldStartingAt(int source_line) const {
  const auto& folds = syntax_.Snapshot().folds;
  const auto it = std::lower_bound(
      folds.begin(), folds.end(), source_line,
      [](const FoldRegion& f, int line) { return f.start_line < line; });
  if (it != folds.end() && it->start_line == source_line) {
    return &(*it);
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
      if (const auto sched = view_detail::FindScheduledForHeadline(snap, hl);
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
    if (const auto sched = view_detail::FindScheduledForPlanningLine(
            syntax_.Snapshot(), source_line);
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
  uint64_t active_present_mask = 0;
  uint64_t active_ro_mask = 0;

  auto emit_media_rows = [&](int line, uint32_t end, bool is_folded, int guides,
                             int indent_cols, uint64_t present_mask,
                             uint64_t ro_mask, int row_limit) {
    if (!inline_media_enabled_ || !media_hooks_.resolve || is_folded ||
        folded_media_lines_.contains(line)) {
      return;
    }
    if (const auto mlink = MediaLinkAtLine(line)) {
      const ResolvedMedia res = media_hooks_.resolve(
          *mlink, row_limit, view_detail::MediaMaxRowsFor(*mlink));
      if (res.image && res.rows > 0 && res.cols > 0) {
        for (int mr = 0; mr < res.rows; ++mr) {
          VisualRow mrow;
          mrow.source_line = line;
          mrow.byte_start = end;
          mrow.byte_end = end;
          mrow.continuation = true;
          mrow.guide_levels = guides;
          mrow.guide_present_mask = present_mask;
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

    uint64_t row_present_mask = active_present_mask;
    if (hl_level > 0) {
      const int bit = hl_level - 1;
      const uint64_t below_mask =
          (bit <= 0) ? uint64_t{0}
                     : (bit >= 64 ? ~uint64_t{0} : ((uint64_t{1} << bit) - 1));
      row_present_mask = active_present_mask & below_mask;
      active_present_mask = row_present_mask;
      if (bit < 64) {
        active_present_mask |= (uint64_t{1} << bit);
      }
      active_ro_mask &= below_mask;
      if (bit < 64 && readonly_headline_lines_.contains(line)) {
        active_ro_mask |= (uint64_t{1} << bit);
      }
    } else if (end <= base && !in_edit_range && row_present_mask != 0 &&
               step > 0) {
      int next_vis = line + 1;
      while (next_vis < line_count &&
             (hidden[static_cast<size_t>(next_vis)] ||
              snap.line_ends[static_cast<size_t>(next_vis)] <=
                  snap.line_starts[static_cast<size_t>(next_vis)])) {
        ++next_vis;
      }
      if (next_vis >= line_count) {
        row_present_mask = 0;
      } else if (heading_level[static_cast<size_t>(next_vis)] > 0) {
        const int next_bit = heading_level[static_cast<size_t>(next_vis)] - 1;
        const uint64_t next_below =
            (next_bit <= 0)
                ? uint64_t{0}
                : (next_bit >= 64 ? ~uint64_t{0}
                                  : ((uint64_t{1} << next_bit) - 1));
        row_present_mask &= next_below;
      }
    }
    const int base_bit = std::max(0, indent_base_level_ - 1);
    const uint64_t above_base =
        (base_bit >= 64) ? uint64_t{0} : (~uint64_t{0} << base_bit);
    const int visible_ancestors =
        std::popcount(row_present_mask & above_base);
    const int guides =
        step > 0 ? std::clamp(visible_ancestors, 0, max_levels) : 0;
    const int indent_cols = guides * step;
    const int row_limit = std::max(1, limit - indent_cols);
    const view_detail::BlockLineRole blk_role =
        in_edit_range ? view_detail::BlockLineRole::None
                      : view_detail::ClassifyBlockContentLine(snap, line);

    if (end <= base) {
      VisualRow empty = view_detail::MakeTextRow(
          line, base, base, false, is_header, is_folded, guides, indent_cols,
          row_present_mask, active_ro_mask);
      empty.is_quote = (blk_role == view_detail::BlockLineRole::Quote);
      rows_.push_back(std::move(empty));
      continue;
    }

    if (!in_edit_range && view_detail::IsHrLine(snap, line)) {
      VisualRow hr_row = view_detail::MakeTextRow(
          line, base, end, false, is_header, is_folded, guides, indent_cols,
          row_present_mask, active_ro_mask);
      hr_row.is_hr = true;
      rows_.push_back(std::move(hr_row));
      continue;
    }

    if (ShouldRenderMathOnLine(line) && !is_folded &&
        blk_role == view_detail::BlockLineRole::None) {
      if (const FormulaSpan* df =
              view_detail::FindStandaloneDisplayFormulaAt(snap, line)) {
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
              VisualRow mrow = view_detail::MakeTextRow(
                  df->line, base, span_end, mi > 0, false, false, guides,
                  indent_cols, row_present_mask, active_ro_mask);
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
                            blk_role == view_detail::BlockLineRole::None &&
                            view_detail::IsOrgTableLine(line_sv);
    if (table_line) {
      struct ParsedRow {
        int line = 0;
        bool is_sep = false;
        std::vector<view_detail::ByteRange> cells;
        std::vector<int> widths;
      };
      std::vector<ParsedRow> run;
      int min_lead = view_detail::LeadingIndentCols(line_sv);
      size_t num_cols = 0;
      int scan = line;
      while (scan < line_count && !hidden[static_cast<size_t>(scan)] &&
             heading_level[static_cast<size_t>(scan)] == 0 &&
             !LineOverlapsEdit(scan) &&
             view_detail::ClassifyBlockContentLine(snap, scan) ==
                 view_detail::BlockLineRole::None &&
             view_detail::IsOrgTableLine(snap.LineText(scan))) {
        const std::string_view sv = snap.LineText(scan);
        min_lead = std::min(min_lead, view_detail::LeadingIndentCols(sv));
        ParsedRow pr;
        pr.line = scan;
        pr.is_sep = view_detail::IsOrgTableSeparatorLine(sv);
        if (!pr.is_sep) {
          const uint32_t lbase = snap.line_starts[static_cast<size_t>(scan)];
          pr.cells = view_detail::SplitOrgTableCells(sv, lbase);
          const auto replacements = view_detail::BuildLineReplacements(
              snap, scan, ShouldConcealLine(scan),
              ShouldRenderMathOnLine(scan));
          pr.widths.reserve(pr.cells.size());
          for (const auto& [cs, ce] : pr.cells) {
            const auto cglyphs = view_detail::ScanLineGlyphs(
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
          VisualRow vrow = view_detail::MakeTextRow(
              pr.line, lb, le, false, false, false, guides, indent_cols,
              row_present_mask, active_ro_mask);
          vrow.table_row_idx = tr_idx;
          vrow.left_pad_cols = table_pad;
          vrow.is_table_separator = pr.is_sep;
          rows_.push_back(std::move(vrow));
          emit_media_rows(pr.line, le, false, guides, indent_cols,
                          row_present_mask, active_ro_mask, row_limit);
        }
        line = scan - 1;
        continue;
      }
    }

    const bool is_quote = (blk_role == view_detail::BlockLineRole::Quote);
    const int quote_pad = (is_quote && row_limit > 4) ? 2 : 0;
    const int wrap_limit = std::max(1, row_limit - quote_pad);
    const bool is_sep_fallback =
        table_line && view_detail::IsOrgTableSeparatorLine(line_sv);
    const auto inline_sched = view_detail::ResolveInlineScheduled(
        snap, line, options_.inline_scheduled,
        [this](int hl, int pl) { return IsInlineScheduledActive(hl, pl); });
    const auto replacements = view_detail::BuildLineReplacements(
        snap, line, ShouldConcealLine(line), ShouldRenderMathOnLine(line),
        ShouldDecorateHeadlineOnLine(line),
        ShouldCollapseHeadlineStarsOnLine(line),
        inline_sched ? &*inline_sched : nullptr);
    const auto glyphs = view_detail::ScanLineGlyphs(line_sv, base, replacements);
    const size_t first_row_idx = rows_.size();
    const int last_row_w = view_detail::WrapLineGlyphsToRows(
        line, end, glyphs, wrap_limit, is_header, is_folded, guides,
        indent_cols, row_present_mask, active_ro_mask, rows_);

    for (size_t ri = first_row_idx; ri < rows_.size(); ++ri) {
      rows_[ri].is_quote = is_quote;
      rows_[ri].pretty_table_chars = table_line;
      rows_[ri].is_table_separator = is_sep_fallback;
    }
    if (blk_role == view_detail::BlockLineRole::Center &&
        rows_.size() == first_row_idx + 1 && last_row_w < wrap_limit) {
      rows_[first_row_idx].left_pad_cols = (wrap_limit - last_row_w) / 2;
    }

    emit_media_rows(line, end, is_folded, guides, indent_cols,
                    row_present_mask, active_ro_mask, row_limit);
  }

  if (rows_.empty()) {
    rows_.push_back(view_detail::MakeTextRow(0, 0, 0, false, false, false));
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

}  // namespace ftxui_org
