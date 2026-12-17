#pragma once

#include "ftxui-org/org_view.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ftxui_org::view_detail {

constexpr int kTabWidth = 4;
constexpr int kDefaultMaxMediaRows = 16;
constexpr int kMaxAttrMediaRows = 40;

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

enum class BlockLineRole {
  None,
  CodeOrOther,
  Quote,
  Center,
};

struct CookieMatch {
  uint32_t start_byte = 0;
  uint32_t end_byte = 0;
  bool is_percent = false;
};

// Media & ASCII helpers (org_view_text.cpp).
int MediaMaxRowsFor(const LinkSpan& link);
bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b);
bool StartsWithIgnoreCaseAscii(std::string_view s, std::string_view prefix);
std::string_view TrimAsciiWs(std::string_view sv);

// Inline SCHEDULED planning helpers (org_view_text.cpp).
std::optional<InlineScheduledInfo> FindScheduledForHeadline(
    const OrgSnapshot& snap,
    int headline_line);
std::optional<InlineScheduledInfo> FindScheduledForPlanningLine(
    const OrgSnapshot& snap,
    int line);

template <typename ActivePred>
inline std::optional<InlineScheduledInfo> ResolveInlineScheduled(
    const OrgSnapshot& snap,
    int source_line,
    bool enabled,
    ActivePred&& is_active) {
  std::optional<InlineScheduledInfo> sched;
  if (!enabled) {
    return sched;
  }
  sched = FindScheduledForHeadline(snap, source_line);
  if (!sched) {
    sched = FindScheduledForPlanningLine(snap, source_line);
  }
  if (sched && !is_active(sched->headline_line, sched->planning_line)) {
    sched.reset();
  }
  return sched;
}

// Line concealment, formulas, tables, glyphs, cookies, and UTF-8 helpers.
std::vector<TextReplacement> BuildLineReplacements(
    const OrgSnapshot& snap,
    int line,
    bool conceal_links,
    bool pretty_math,
    bool decorate_headlines = false,
    bool collapse_stars = false,
    const InlineScheduledInfo* inline_sched = nullptr);
const FormulaSpan* FindStandaloneDisplayFormulaAt(const OrgSnapshot& snap,
                                                  int line);
bool IsOrgTableLine(std::string_view line);
bool IsOrgTableSeparatorLine(std::string_view line);
int LeadingIndentCols(std::string_view line);
std::vector<ByteRange> SplitOrgTableCells(std::string_view line,
                                          uint32_t line_base);
std::string RepeatUtf8(std::string_view glyph, int count);
std::string StylizeTableChars(std::string_view raw, bool is_separator);
std::vector<GlyphSlice> ScanLineGlyphs(
    std::string_view line,
    uint32_t line_base,
    const std::vector<TextReplacement>& replacements = {});
BlockLineRole ClassifyBlockContentLine(const OrgSnapshot& snap, int line);
bool IsHrLine(const OrgSnapshot& snap, int line);
std::vector<CookieMatch> FindCookiesOnLine(const OrgSnapshot& snap, int line);
std::string ExpandSliceTabs(std::string_view raw, int start_col);
std::string NormalizeNewlines(std::string_view text);
uint32_t PrevUtf8Offset(std::string_view s, uint32_t pos, uint32_t min_pos);
uint32_t NextUtf8Offset(std::string_view s, uint32_t pos, uint32_t max_pos);
uint32_t ClampUtf8Boundary(std::string_view s,
                           uint32_t pos,
                           uint32_t min_pos,
                           uint32_t max_pos);
bool IsWordByte(unsigned char c);
void ShiftLineSetForRange(std::unordered_set<int>& lines,
                          int edit_line,
                          int old_end_line,
                          bool is_replace,
                          bool at_line_start,
                          bool replacement_empty,
                          int line_delta);
VisualRow MakeTextRow(int source_line,
                      uint32_t byte_start,
                      uint32_t byte_end,
                      bool continuation,
                      bool is_fold_header,
                      bool is_folded,
                      int guide_levels = 0,
                      int indent_cols = 0,
                      uint64_t guide_present_mask = ~uint64_t{0},
                      uint64_t guide_readonly_mask = 0);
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
                         std::vector<VisualRow>& out);

}  // namespace ftxui_org::view_detail
