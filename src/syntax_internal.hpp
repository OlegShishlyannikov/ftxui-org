#pragma once

#include "ftxui-org/syntax.hpp"

#include <tree_sitter/api.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ftxui_org {

namespace detail {

struct TodoKeywordSet {
  std::vector<std::string> todo;
  std::vector<std::string> done;

  bool operator==(const TodoKeywordSet&) const = default;

  bool IsTodo(std::string_view tok) const {
    return std::find(todo.begin(), todo.end(), tok) != todo.end();
  }
  bool IsDone(std::string_view tok) const {
    return std::find(done.begin(), done.end(), tok) != done.end();
  }
};

struct OrgFields {
  TSFieldId headline = 0;
  TSFieldId stars = 0;
  TSFieldId tags = 0;
  TSFieldId item = 0;
  TSFieldId name = 0;
  TSFieldId value = 0;
  TSFieldId parameter = 0;
  TSFieldId bullet = 0;
  TSFieldId checkbox = 0;
  TSFieldId contents = 0;
  TSFieldId label = 0;
  TSFieldId description = 0;

  static OrgFields FromLanguage(const TSLanguage* lang) {
    OrgFields f;
    f.headline = ts_language_field_id_for_name(lang, "headline", 8);
    f.stars = ts_language_field_id_for_name(lang, "stars", 5);
    f.tags = ts_language_field_id_for_name(lang, "tags", 4);
    f.item = ts_language_field_id_for_name(lang, "item", 4);
    f.name = ts_language_field_id_for_name(lang, "name", 4);
    f.value = ts_language_field_id_for_name(lang, "value", 5);
    f.parameter = ts_language_field_id_for_name(lang, "parameter", 9);
    f.bullet = ts_language_field_id_for_name(lang, "bullet", 6);
    f.checkbox = ts_language_field_id_for_name(lang, "checkbox", 8);
    f.contents = ts_language_field_id_for_name(lang, "contents", 8);
    f.label = ts_language_field_id_for_name(lang, "label", 5);
    f.description = ts_language_field_id_for_name(lang, "description", 11);
    return f;
  }
};

struct WalkOutput {
  std::vector<int>& headline_lines;
  std::vector<int>& new_thread_lines;
  std::vector<int>& hr_lines;
  std::vector<FoldRegion>& folds;
  std::vector<LinkSpan>& links;
  std::vector<FormulaSpan>& formulas;
  std::vector<CheckboxSpan>& checkboxes;
  std::vector<CodeBlockSpan>& blocks;
  std::vector<HighlightSpan>& highlights;
  std::vector<std::pair<int, int>>& multiline_formula_lines;
};

struct WalkFilter {
  bool active = false;
  uint32_t byte_start = 0;
  uint32_t byte_end = 0;
  int min_emit_line = 0;
};

// Text, slice, and line-table utilities (syntax_inline.cpp).
std::string ToLowerAscii(std::string_view sv);
std::string ToUpperAscii(std::string_view sv);
std::string_view Slice(const std::string& src, uint32_t start, uint32_t end);
std::string_view NodeSlice(const std::string& src, TSNode node);
std::string_view TrimAscii(std::string_view sv);
std::string_view TrimAsciiAndNewlines(std::string_view sv);
std::string_view LeadingIndent(std::string_view line) noexcept;

void BuildLineTable(OrgSnapshot& snap);
int LineForByte(const OrgSnapshot& snap, uint32_t byte);
TSPoint PointForByte(const OrgSnapshot& snap, uint32_t byte);
TSPoint AdvancePoint(TSPoint start, std::string_view text);
TSInputEdit MakeInputEdit(const OrgSnapshot& snap,
                          uint32_t start_byte,
                          uint32_t old_end_byte,
                          std::string_view replacement);
int InclusiveEndLine(const OrgSnapshot& snap,
                     TSNode node,
                     bool trim_blank_lines);

bool IsGlobalOrAttrDirectiveLine(std::string_view line);
bool IsInlineOnlyHighlightKind(HighlightKind k) noexcept;
bool HasStructuralLineSyntax(std::string_view trimmed) noexcept;
bool IsHighlightBefore(const HighlightSpan& a,
                       const HighlightSpan& b) noexcept;
void SortSnapshotVectors(OrgSnapshot& snap,
                         bool sort_blocks,
                         bool sort_highlights);

TodoKeywordSet CollectTodoKeywords(const OrgSnapshot& snap,
                                   bool* has_attr_org_out = nullptr);
int ExtractAttrOrgWidth(const OrgSnapshot& snap, TSNode directive_node);

bool TryParseFootnoteAt(std::string_view src,
                        uint32_t pos,
                        uint32_t line_lim,
                        uint32_t& out_end,
                        std::string& out_name);
void TryRecordFormulaNode(const OrgSnapshot& snap,
                          uint32_t start,
                          uint32_t end,
                          std::vector<FormulaSpan>& formulas_out,
                          std::vector<HighlightSpan>& highlights_out,
                          std::vector<std::pair<int, int>>& multiline_out);
void ScanDescriptionTerm(const OrgSnapshot& snap,
                         uint32_t term_start,
                         uint32_t line_end,
                         std::vector<HighlightSpan>& highlights_out);
void ScanInlineRange(const OrgSnapshot& snap,
                     uint32_t range_start,
                     uint32_t range_end,
                     bool scan_emphasis,
                     bool scan_meta,
                     std::vector<LinkSpan>& links_out,
                     std::vector<FormulaSpan>& formulas_out,
                     std::vector<HighlightSpan>& highlights_out,
                     std::vector<std::pair<int, int>>* multiline_out = nullptr);

// AST traversal and dirty-range expansion (syntax_walk.cpp).
void ExpandDirtyLinesForTree(const OrgSnapshot& snap,
                             TSNode node,
                             uint32_t dirty_byte_start,
                             uint32_t dirty_byte_end,
                             int& first_line,
                             int& last_line);
void WalkNode(const OrgSnapshot& snap,
              WalkOutput& out,
              TSNode node,
              const TodoKeywordSet& todo_kws,
              const OrgFields& fields,
              const WalkFilter& filter,
              int inherited_attr_width_px = 0);

}  // namespace detail

struct OrgSyntax::Impl {
  TSParser* parser = nullptr;
  TSTree* tree = nullptr;
  detail::OrgFields fields{};
  detail::TodoKeywordSet cached_todo_kws;
  bool has_attr_org = false;
  std::vector<TSInputEdit> pending_edits;
  std::vector<std::pair<int, int>> multiline_formula_lines;

  Impl();
  ~Impl();

  void ReplayPendingEdits();

  static bool TryFastPlainLineReplace(Impl& impl,
                                      OrgSnapshot& snap,
                                      uint32_t start_byte,
                                      uint32_t old_end_byte,
                                      std::string_view replacement);

  static bool TryFastThinkingDrawerReplace(Impl& impl,
                                           OrgSnapshot& snap,
                                           uint32_t start_byte,
                                           uint32_t old_end_byte,
                                           std::string_view replacement);

  static bool TryRebuildSnapshotIncremental(Impl& impl,
                                            OrgSnapshot& snap,
                                            const TSTree* old_tree,
                                            const TSTree* next_tree,
                                            int old_line_count,
                                            int old_edit_start_line,
                                            uint32_t edit_start,
                                            uint32_t edit_new_end,
                                            int64_t byte_delta,
                                            bool touched_global_directive);
};

}  // namespace ftxui_org
