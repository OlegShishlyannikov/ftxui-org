#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "ftxui-kitty/component/component_base.hpp"
#include "ftxui-kitty/component/event.hpp"
#include "ftxui-kitty/dom/elements.hpp"
#include "ftxui-kitty/dom/graphics.hpp"
#include "ftxui-org/syntax.hpp"

namespace ftxui_org {

struct VisualRow {
  int source_line = 0;
  uint32_t byte_start = 0;  // Offset inside snapshot.source.
  uint32_t byte_end = 0;    // Exclusive offset inside snapshot.source.
  bool continuation = false;
  bool is_fold_header = false;
  bool is_folded = false;
  int guide_levels = 0;          // Number of vertical indent columns prefixed to row.
  uint64_t guide_present_mask = ~uint64_t{0};  // Bit (abs_level-1) set when an open heading exists.
  uint64_t guide_readonly_mask = 0;  // Bit (abs_level-1) set when that section is readonly.
  int indent_cols = 0;           // Visual column width occupied by the indent prefix.
  int media_row = -1;       // 0 .. media_total - 1; -1 for regular text lines.
  int media_total = 0;
  int media_cols = 0;
  std::string media_key;
  int table_row_idx = -1;   // Index into OrgViewModel::table_rows_; -1 otherwise.
  int math_line_idx = -1;   // Index into OrgViewModel::math_lines_; -1 otherwise.
  int left_pad_cols = 0;    // Leading visual spaces (centered blocks / tables / math).
  bool is_hr = false;
  bool is_quote = false;
  bool pretty_table_chars = false;
  bool is_table_separator = false;
};

struct ResolvedMedia {
  std::shared_ptr<ftxui::KittyImage> image;
  int cols = 0;
  int rows = 0;
  bool is_animated = false;
  bool has_audio = false;
  bool muted = true;
  bool paused = false;
  bool missing = false;
  std::string status_suffix;
};

struct MediaHooks {
  std::function<bool(const LinkSpan&)> is_media_link;
  std::function<ResolvedMedia(const LinkSpan&, int max_cols, int max_rows)>
      resolve;
  std::function<void(const std::unordered_set<std::string>& visible_keys)>
      on_visible_changed;
  std::function<void(const LinkSpan&)> on_toggle_play;
  std::function<void(const LinkSpan&)> on_toggle_mute;
  std::function<void(const LinkSpan&, double delta_seconds)> on_seek;
};

struct CompletionItem {
  std::string label;
  std::string detail;
  std::string insert_text;
};

struct CompletionQuery {
  char trigger = 0;  // '@' or '/'
  std::string prefix;
  uint32_t replace_start = 0;
  uint32_t replace_end = 0;
};

struct OrgViewCallbacks {
  std::function<void(const LinkSpan&)> on_follow_link;
  std::function<void(const CheckboxSpan&, char next_state)> on_toggle_checkbox;
  std::function<void(uint32_t start_byte,
                     uint32_t old_end_byte,
                     std::string_view replacement)>
      on_replace_text;
  std::function<void(const CodeBlockSpan&, const std::string& content)>
      on_copy_block;
  std::function<void(const std::string& content)> on_copy_selection;
};

struct OrgViewOptions {
  bool collapse_properties_by_default = true;
  bool collapse_thinking_by_default = true;
  bool collapse_extra_drawers_by_default = true;
  bool org_indent = true;
  int indent_step = 2;
  bool descriptive_links = true;
  bool pretty_tables = true;
  bool pretty_math = true;
  bool pretty_headline_badges = true;
  bool collapse_headline_stars = true;
  bool inline_scheduled = true;
};

class OrgViewModel {
 public:
  explicit OrgViewModel(OrgViewOptions options = {});

  void SetSource(std::string source, bool apply_default_folds = true);
  void ReplaceRange(uint32_t start_byte,
                    uint32_t old_end_byte,
                    std::string_view replacement);

  const OrgSnapshot& Snapshot() const { return syntax_.Snapshot(); }
  const std::vector<VisualRow>& Rows(int width);
  int TotalVisualRows(int width);

  int CursorVisualRow() const { return cursor_visual_; }
  int CursorSourceLine() const { return cursor_line_; }
  int ScrollY() const { return scroll_y_; }
  bool IsLineFolded(int source_line) const {
    return folded_lines_.contains(source_line);
  }

  void SetScrollY(int y, int width, int viewport_rows);
  void ScrollBy(int delta, int width, int viewport_rows);
  void MoveCursor(int delta_visual, int width, int viewport_rows);
  bool MoveToAdjacentHeading(int direction, int width, int viewport_rows);
  bool MoveToAdjacentBlankLine(int direction, int width, int viewport_rows);
  void PageMove(int delta_rows, int width, int viewport_rows);
  void JumpTop();
  void JumpBottom(int width, int viewport_rows);
  void SelectVisualRow(int visual_row, int width);

  void SetMediaHooks(MediaHooks hooks);
  void SetCompletionProvider(
      std::function<std::vector<CompletionItem>(const CompletionQuery&)>
          provider);
  bool HasCompletionPopup() const {
    return editing_ && completion_open_ && !completion_items_.empty();
  }
  void DismissCompletion();
  void SetReadonlyHeadlineLines(std::unordered_set<int> lines);
  void SetBodyFoldedLines(std::unordered_set<int> lines);
  void ClearBodyFoldedLines();
  bool IsLineBodyFolded(int source_line) const;
  void SetHighlightedLines(std::unordered_set<int> lines);
  void ClearHighlightedLines();
  void SetErrorLines(std::unordered_set<int> lines);
  void ClearErrorLines();
  void SetIndentBaseLevel(int base_level);
  void SetInlineMediaEnabled(bool enabled);
  bool InlineMediaEnabled() const { return inline_media_enabled_; }
  bool ToggleMediaFoldAtLine(int source_line);
  bool IsMediaFoldedAtLine(int source_line) const {
    return folded_media_lines_.contains(source_line);
  }
  void InvalidateLayout() { layout_dirty_ = true; }
  std::optional<LinkSpan> MediaLinkAtLine(int source_line) const;
  bool IsAnimatedMediaAtLine(int source_line, int width) const;
  bool TogglePlayMediaAtCursor();
  bool ToggleMuteMediaAtCursor();
  bool SeekMediaAtCursor(double delta_seconds);

  bool ToggleFoldAtLine(int source_line);
  bool ToggleFoldAtCursor();
  void SetLineFolded(int source_line, bool folded);
  void SetDrawerFolded(std::string_view drawer_name, bool folded);
  void SetPropertiesFolded(bool folded);
  void SetChildSectionsFolded(bool folded);
  void GlobalFoldCycle();

  int LineForByte(uint32_t byte) const;
  bool RevealAndJumpToByte(uint32_t byte, int width, int viewport_rows);
  struct VisibleLineHit {
    int visual_row = 0;
    bool via_ancestor = false;
  };
  std::optional<VisibleLineHit> FindVisibleRowForLine(int source_line,
                                                      int width);

  std::vector<LinkSpan> LinksAtLine(int source_line) const;
  std::optional<LinkSpan> LinkAtLine(int source_line) const;
  std::optional<LinkSpan> SelectedLinkAtCursor() const;
  bool CycleLinkAtCursor(int direction, int width, int viewport_rows);
  void SelectLinkAt(int source_line, uint32_t start_byte);
  bool SetHoveredLinkAtVisualPos(int visual_row, int col, int width);
  bool ClearHoveredLink();
  std::optional<LinkSpan> LinkAtVisualPos(int visual_row, int col, int width);
  std::optional<CheckboxSpan> CheckboxAtLine(int source_line) const;
  std::optional<CodeBlockSpan> CodeBlockAtLine(int source_line) const;

  bool ToggleCheckboxAtCursor(const OrgViewCallbacks& callbacks);
  bool ActivateAtCursor(const OrgViewCallbacks& callbacks);
  bool CopyBlockAtCursor(const OrgViewCallbacks& callbacks) const;

  bool BeginInlineEdit(uint32_t range_start,
                       uint32_t range_end,
                       uint32_t caret_byte,
                       int width,
                       int viewport_rows);
  void EndInlineEdit();
  bool IsEditing() const { return editing_; }
  void SetCaretVisible(bool visible) { caret_visible_ = visible; }
  bool CaretVisible() const { return caret_visible_; }
  std::string_view EditedText() const;
  uint32_t CaretByte() const { return edit_caret_; }
  int CaretVisualColumn() const;
  bool HasSelection() const;
  std::pair<uint32_t, uint32_t> SelectionRange() const;
  std::string_view SelectedText() const;
  void ClearSelection();
  void SelectAllInEdit(int width, int viewport_rows);
  void SelectLineAtCaret(int width, int viewport_rows);
  void InsertTextAtCaret(std::string_view text, int width, int viewport_rows);
  std::string CopySelectionOrLine() const;
  std::string CutSelectionOrLine(int width, int viewport_rows);
  bool DeleteSelection(int width, int viewport_rows);
  bool Undo(int width, int viewport_rows);
  bool Redo(int width, int viewport_rows);
  bool MoveCaretToVisualPos(int visual_row,
                            int col,
                            int width,
                            bool extend_selection = false,
                            bool clamp_to_edit = false);
  bool HandleEditEvent(const ftxui::Event& event, int width, int viewport_rows);

  bool BeginViewSelectionAt(int visual_row, int col, int width);
  bool ExtendViewSelectionTo(int visual_row, int col, int width);
  bool IsViewSelecting() const { return view_selecting_; }
  bool HasViewSelection() const;
  std::pair<uint32_t, uint32_t> ViewSelectionRange() const;
  std::string ExtractViewSelectedText() const;
  void ClearViewSelection();

  ftxui::Element Render(int width, int viewport_rows, bool focused);

 private:
  void ApplyDefaultFolds();
  void EnsureLayout(int width);
  void SyncCursorFromLine();
  enum class EditOpKind {
    Other,
    InsertWord,
    InsertSpace,
    DeleteBack,
  };
  struct EditRecord {
    uint32_t rel_start = 0;
    std::string removed;
    std::string inserted;
    uint32_t caret_before = 0;
    std::optional<uint32_t> anchor_before;
    uint32_t caret_after = 0;
    EditOpKind kind = EditOpKind::Other;
  };

  void SyncCursorToCaret(int width, int viewport_rows);
  void ApplyEditReplace(uint32_t s,
                        uint32_t e,
                        std::string_view replacement,
                        int width,
                        int viewport_rows,
                        EditOpKind op_kind = EditOpKind::Other);
  void ClearEditHistory();
  std::pair<int, int> EditVisualRowBounds() const;
  void EnsureCursorVisible(int viewport_rows);
  void SyncSelectedLinkToVisualRow();
  bool IsLineHidden(int source_line) const;
  std::optional<std::pair<int, int>> SectionBodyHideRange(int start_line) const;
  std::vector<int> BuildHiddenMask() const;
  struct TableCellLayout {
    uint32_t byte_start = 0;
    uint32_t byte_end = 0;
    int content_col = 0;
    int content_width = 0;
    int col_width = 0;
  };
  struct TableRowLayout {
    bool is_separator = false;
    bool is_first = false;
    bool is_last = false;
    std::vector<int> col_widths;
    std::vector<TableCellLayout> cells;
  };

  struct ViewCellSpan {
    uint32_t start = 0;
    uint32_t end = 0;
    int source_line = 0;
    bool valid = false;
  };
  ViewCellSpan ResolveViewCellAt(int visual_row, int col, int width);

  bool LineOverlapsEdit(int source_line) const;
  bool ShouldConcealLine(int source_line) const;
  bool ShouldRenderMathOnLine(int source_line) const;
  bool ShouldDecorateHeadlineOnLine(int source_line) const;
  bool ShouldCollapseHeadlineStarsOnLine(int source_line) const;
  bool IsInlineScheduledActive(int headline_line, int planning_line) const;
  void UpdateCompletion();
  const FoldRegion* FindFoldStartingAt(int source_line) const;

  OrgViewOptions options_;
  OrgSyntax syntax_;
  MediaHooks media_hooks_;
  bool inline_media_enabled_ = true;
  std::unordered_set<int> folded_lines_;
  std::unordered_set<int> body_folded_lines_;
  std::unordered_set<int> highlighted_lines_;
  std::unordered_set<int> error_lines_;
  std::unordered_set<int> folded_media_lines_;
  std::unordered_set<int> readonly_headline_lines_;
  std::unordered_set<std::string> last_visible_media_;
  int global_fold_stage_ = 0;

  bool layout_dirty_ = true;
  int layout_width_ = 0;
  bool last_layout_editing_ = false;
  int indent_base_level_ = 1;
  std::vector<VisualRow> rows_;
  std::vector<TableRowLayout> table_rows_;
  std::vector<std::string> math_lines_;

  int cursor_line_ = 0;
  int cursor_visual_ = 0;
  int selected_link_line_ = -1;
  int selected_link_idx_ = 0;
  int hovered_link_line_ = -1;
  uint32_t hovered_link_start_ = 0;
  uint32_t hovered_link_end_ = 0;
  bool view_selecting_ = false;
  std::optional<ViewCellSpan> view_sel_anchor_;
  std::optional<ViewCellSpan> view_sel_head_;
  int scroll_y_ = 0;
  bool pin_cursor_ = true;

  bool editing_ = false;
  bool caret_visible_ = true;
  uint32_t edit_start_ = 0;
  uint32_t edit_end_ = 0;
  uint32_t edit_caret_ = 0;
  std::optional<uint32_t> edit_anchor_;
  int edit_preferred_col_ = -1;
  bool edit_break_coalesce_ = true;
  std::deque<EditRecord> undo_stack_;
  std::deque<EditRecord> redo_stack_;
  std::function<std::vector<CompletionItem>(const CompletionQuery&)>
      completion_provider_;
  bool completion_open_ = false;
  CompletionQuery completion_query_;
  std::vector<CompletionItem> completion_items_;
  int completion_index_ = 0;
};

struct OrgViewComponentConfig {
  OrgViewModel* model = nullptr;
  OrgViewCallbacks callbacks;
  std::function<int()> width;
  std::function<int()> height;
  std::function<bool()> focused;
};

ftxui::Component MakeOrgView(OrgViewComponentConfig config);

}  // namespace ftxui_org
