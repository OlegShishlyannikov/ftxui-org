#include "org_view_internal.hpp"

#include <algorithm>
#include <bit>
#include <utility>

#include "ftxui-kitty/component/captured_mouse.hpp"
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

constexpr int8_t kSelectionKind = 125;
constexpr int8_t kCaretKind = 126;
constexpr int8_t kActiveLinkKind = 127;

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
    case HighlightKind::StatusError:
      return std::move(el) | bold | color(Color::RGB(248, 113, 113));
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
    case HighlightKind::StatusError:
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
                        uint64_t present_mask,
                        uint64_t readonly_mask,
                        int level_offset) {
  if (guide_levels <= 0 || indent_step <= 0) {
    return;
  }
  const std::string unit =
      "┃" + std::string(static_cast<size_t>(indent_step - 1), ' ');
  const int base_bit = std::max(0, level_offset);
  uint64_t mask = (base_bit >= 64)
                      ? uint64_t{0}
                      : (present_mask & (~uint64_t{0} << base_bit));
  int emitted = 0;
  while (mask != 0 && emitted < guide_levels) {
    const int bit = std::countr_zero(mask);
    mask &= (mask - 1);
    const int abs_level = bit + 1;
    const bool ro = (readonly_mask & (uint64_t{1} << bit)) != 0;
    const ftxui::Color col =
        ro ? ftxui::Color::RGB(140, 146, 158) : GuideColorForLevel(abs_level);
    parts.push_back(ftxui::text(unit) | ftxui::bold | ftxui::color(col));
    ++emitted;
  }
}

ftxui::Element RenderIndentPrefix(int guide_levels,
                                  int indent_step,
                                  uint64_t present_mask,
                                  uint64_t readonly_mask,
                                  int level_offset) {
  ftxui::Elements parts;
  parts.reserve(static_cast<size_t>(std::max(0, guide_levels)));
  AppendIndentGuides(parts, guide_levels, indent_step, present_mask,
                     readonly_mask, level_offset);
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
    bool is_error_line,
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
        view_detail::NextUtf8Offset(snap.source, *caret_byte, slice_end) -
        slice_start;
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
    std::string expanded = view_detail::ExpandSliceTabs(raw, col);
    if (pretty_table_chars &&
        (is_table_separator || k == static_cast<int8_t>(HighlightKind::Table))) {
      expanded = view_detail::StylizeTableChars(expanded, is_table_separator);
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
    } else if (is_error_line) {
      const Color err_col = Color::RGB(248, 113, 113);
      if (k >= 0) {
        const auto hk = static_cast<HighlightKind>(k);
        if (hk == HighlightKind::Headline1 || hk == HighlightKind::Headline2 ||
            hk == HighlightKind::Headline3 || hk == HighlightKind::Headline4 ||
            hk == HighlightKind::StatusError || hk == HighlightKind::Bold) {
          seg = std::move(seg) | bold | color(err_col);
        } else if (hk == HighlightKind::RoleUser ||
                   hk == HighlightKind::RoleAssistant ||
                   hk == HighlightKind::RoleSystem ||
                   hk == HighlightKind::RoleMerge ||
                   hk == HighlightKind::RoleStep ||
                   hk == HighlightKind::RoleTool ||
                   hk == HighlightKind::RoleSummary ||
                   hk == HighlightKind::Tag) {
          seg = ApplyHighlight(std::move(seg), hk);
        } else {
          seg = std::move(seg) | color(err_col);
        }
      } else {
        seg = std::move(seg) | color(err_col);
      }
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
    const std::vector<view_detail::TextReplacement>& replacements,
    const LinkSpan* active_link,
    const LinkSpan* hovered_link,
    std::optional<uint32_t> caret_byte,
    std::optional<std::pair<uint32_t, uint32_t>> selection,
    bool pretty_table_chars,
    bool is_table_separator,
    bool is_error_line,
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
                               pretty_table_chars, is_table_separator,
                               is_error_line, parts, col);
    }
    if (!rep.text.empty() && rep.start_byte >= cur) {
      const bool rep_selected = selection.has_value() &&
                                rep.end_byte > selection->first &&
                                rep.start_byte < selection->second;
      const ftxui::Color sel_bg = ftxui::Color::RGB(52, 86, 128);
      if (!rep.pieces.empty()) {
        for (const auto& piece : rep.pieces) {
          if (piece.text.empty()) {
            continue;
          }
          col += ftxui::string_width(piece.text);
          if (rep_selected) {
            parts.push_back(ftxui::text(piece.text) | ftxui::bgcolor(sel_bg) |
                            ftxui::color(ftxui::Color::White));
          } else if (piece.inherit_line_style) {
            ftxui::Element p = ftxui::text(piece.text);
            if (is_error_line) {
              p = std::move(p) | ftxui::color(ftxui::Color::RGB(248, 113, 113));
            }
            parts.push_back(std::move(p));
          } else {
            parts.push_back(
                ApplyHighlight(ftxui::text(piece.text), piece.kind));
          }
        }
      } else {
        col += ftxui::string_width(rep.text);
        if (rep_selected) {
          parts.push_back(ftxui::text(rep.text) | ftxui::bgcolor(sel_bg) |
                          ftxui::color(ftxui::Color::White));
        } else {
          parts.push_back(ApplyHighlight(ftxui::text(rep.text), rep.kind));
        }
      }
    }
    cur = std::min(slice_end, rep.end_byte);
  }
  if (cur < slice_end) {
    AppendRawStyledByteSlice(snap, cur, slice_end, first_hl_idx, active_link,
                             hovered_link, caret_byte, selection,
                             pretty_table_chars, is_table_separator,
                             is_error_line, parts, col);
  }
}

ftxui::Element RenderStyledRow(
    const OrgSnapshot& snap,
    const VisualRow& row,
    size_t first_hl_idx,
    int row_limit,
    const std::vector<view_detail::TextReplacement>& replacements,
    std::string_view media_suffix,
    int indent_step,
    int level_offset,
    const LinkSpan* active_link = nullptr,
    const LinkSpan* hovered_link = nullptr,
    std::optional<uint32_t> caret_byte = std::nullopt,
    std::optional<std::pair<uint32_t, uint32_t>> selection = std::nullopt,
    bool is_last_text_row_of_line = true,
    bool is_error_line = false) {
  using namespace ftxui;
  const Color sel_bg = Color::RGB(52, 86, 128);
  const bool nl_selected =
      is_last_text_row_of_line && selection.has_value() &&
      selection->second > row.byte_end &&
      (row.byte_end <= row.byte_start ? selection->first <= row.byte_end
                                      : selection->first < row.byte_end);
  Elements parts;
  AppendIndentGuides(parts, row.guide_levels, indent_step,
                     row.guide_present_mask, row.guide_readonly_mask,
                     level_offset);
  if (row.is_hr) {
    const bool hr_selected = selection.has_value() &&
                             selection->second > row.byte_start &&
                             selection->first < row.byte_end;
    Element hr_el =
        text(view_detail::RepeatUtf8("─", std::max(1, row_limit)));
    parts.push_back(hr_selected
                        ? (std::move(hr_el) | bgcolor(sel_bg) |
                           color(Color::White))
                        : (std::move(hr_el) | dim));
    parts.push_back(filler());
    return hbox(std::move(parts));
  }
  if (row.is_quote && row_limit > 4) {
    parts.push_back(text("▎ ") | dim | color(Color::Cyan));
  }
  if (row.left_pad_cols > 0) {
    parts.push_back(
        text(std::string(static_cast<size_t>(row.left_pad_cols), ' ')));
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
                        row.is_table_separator, is_error_line, parts, col);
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

template <typename TableRowT>
ftxui::Element RenderTableRowElement(
    const OrgSnapshot& snap,
    const VisualRow& row,
    const TableRowT& tr,
    size_t hl_cursor,
    const std::vector<view_detail::TextReplacement>& replacements,
    std::string_view media_suffix,
    int indent_step,
    int level_offset,
    const LinkSpan* row_active_link,
    const LinkSpan* row_hovered_link,
    std::optional<std::pair<uint32_t, uint32_t>> selection = std::nullopt) {
  using namespace ftxui;
  const Color sel_bg = Color::RGB(52, 86, 128);
  Elements parts;
  AppendIndentGuides(parts, row.guide_levels, indent_step,
                     row.guide_present_mask, row.guide_readonly_mask,
                     level_offset);
  if (row.left_pad_cols > 0) {
    parts.push_back(
        text(std::string(static_cast<size_t>(row.left_pad_cols), ' ')));
  }
  if (tr.is_separator) {
    const std::string_view left = tr.is_first ? "┌" : (tr.is_last ? "└" : "├");
    const std::string_view mid = tr.is_first ? "┬" : (tr.is_last ? "┴" : "┼");
    const std::string_view right =
        tr.is_first ? "┐" : (tr.is_last ? "┘" : "┤");
    std::string border(left);
    for (size_t c = 0; c < tr.col_widths.size(); ++c) {
      if (c > 0) {
        border.append(mid);
      }
      border.append(view_detail::RepeatUtf8("─", tr.col_widths[c] + 2));
    }
    border.append(right);
    const bool sep_selected = selection.has_value() &&
                              selection->second > row.byte_start &&
                              selection->first < row.byte_end;
    parts.push_back(sep_selected ? (text(std::move(border)) | bgcolor(sel_bg) |
                                    color(Color::White))
                                 : (text(std::move(border)) | dim));
  } else {
    size_t cell_hl = hl_cursor;
    for (size_t ci = 0; ci < tr.cells.size(); ++ci) {
      const auto& cell = tr.cells[ci];
      const bool bridge_before =
          ci > 0 && selection.has_value() &&
          selection->first < cell.byte_start &&
          selection->second > tr.cells[ci - 1].byte_end;
      if (bridge_before) {
        parts.push_back(text("│") | bgcolor(sel_bg) | color(Color::White));
        parts.push_back(text(" ") | bgcolor(sel_bg));
      } else {
        parts.push_back(text("│") | dim);
        parts.push_back(text(" "));
      }
      while (cell_hl < snap.highlights.size() &&
             snap.highlights[cell_hl].end_byte <= cell.byte_start) {
        ++cell_hl;
      }
      int col = 0;
      AppendStyledByteSlice(snap, cell.byte_start, cell.byte_end, cell_hl,
                            replacements, row_active_link, row_hovered_link,
                            std::nullopt, selection, false, false, false,
                            parts, col);
      const int pad = std::max(0, cell.col_width - col);
      const bool bridge_after =
          selection.has_value() && selection->second > cell.byte_end &&
          (cell.byte_start == cell.byte_end
               ? selection->first <= cell.byte_end
               : selection->first < cell.byte_end);
      Element pad_el = text(std::string(static_cast<size_t>(pad + 1), ' '));
      parts.push_back(bridge_after ? (std::move(pad_el) | bgcolor(sel_bg))
                                   : std::move(pad_el));
    }
    parts.push_back(text("│") | dim);
  }
  if (!media_suffix.empty()) {
    parts.push_back(text(std::string(media_suffix)) | dim);
  }
  parts.push_back(filler());
  return hbox(std::move(parts)) | xflex;
}

ftxui::Element RenderCompletionOverlay(
    ftxui::Element base_el,
    const std::vector<CompletionItem>& items,
    int selected_index,
    int cursor_visual,
    int scroll_y,
    int width,
    int vp) {
  using namespace ftxui;
  const int pop_h = static_cast<int>(items.size());
  const int caret_y = std::clamp(cursor_visual - scroll_y, 0, vp - 1);
  const int below_space = vp - 1 - caret_y;
  const int top_y =
      (below_space >= pop_h) ? (caret_y + 1) : std::max(0, caret_y - pop_h);
  const int pop_w = std::clamp(width - 4, 24, 68);
  Elements pop_rows;
  for (size_t idx = 0; idx < items.size(); ++idx) {
    const auto& item = items[idx];
    const bool sel = (static_cast<int>(idx) == selected_index);
    Element row =
        hbox({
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

}  // namespace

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
      !focused ? std::nullopt
               : (HasSelection()
                      ? std::optional<std::pair<uint32_t, uint32_t>>(
                            SelectionRange())
                      : (HasViewSelection()
                             ? std::optional<std::pair<uint32_t, uint32_t>>(
                                   ViewSelectionRange())
                             : std::nullopt));
  const int indent_step =
      options_.org_indent ? std::max(0, options_.indent_step) : 0;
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
      const int row_limit = std::max(1, layout_width_ - row.indent_cols);
      Element block_el;
      if (inline_media_enabled_ && media_hooks_.resolve) {
        if (const auto mlink = MediaLinkAtLine(row.source_line)) {
          const ResolvedMedia res = media_hooks_.resolve(
              *mlink, row_limit, view_detail::MediaMaxRowsFor(*mlink));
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
                    row.guide_levels, indent_step, row.guide_present_mask,
                    row.guide_readonly_mask, indent_base_level_ - 1));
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
                                       row.guide_present_mask,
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
              view_detail::MediaMaxRowsFor(*mlink));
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
    if (focused && !view_selecting_ && row.source_line == hovered_link_line_ &&
        hovered_link_end_ > hovered_link_start_ &&
        !(editing_ && hovered_link_end_ > edit_start_ &&
          hovered_link_start_ < edit_end_)) {
      hovered_span.line = hovered_link_line_;
      hovered_span.start_byte = hovered_link_start_;
      hovered_span.end_byte = hovered_link_end_;
      row_hovered_link = &hovered_span;
    }
    const int row_limit = std::max(1, layout_width_ - row.indent_cols);
    const auto inline_sched = view_detail::ResolveInlineScheduled(
        snap, row.source_line, options_.inline_scheduled,
        [this](int hl, int pl) { return IsInlineScheduledActive(hl, pl); });
    const auto replacements = view_detail::BuildLineReplacements(
        snap, row.source_line, ShouldConcealLine(row.source_line),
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
                         row.guide_present_mask, row.guide_readonly_mask,
                         indent_base_level_ - 1);
      if (row.left_pad_cols > 0) {
        parts.push_back(
            text(std::string(static_cast<size_t>(row.left_pad_cols), ' ')));
      }
      const bool math_selected = active_selection.has_value() &&
                                 active_selection->second > row.byte_start &&
                                 active_selection->first < row.byte_end;
      Element math_el =
          text(math_lines_[static_cast<size_t>(row.math_line_idx)]);
      parts.push_back(
          math_selected
              ? (std::move(math_el) | bgcolor(Color::RGB(52, 86, 128)) |
                 color(Color::White))
              : ApplyHighlight(std::move(math_el), HighlightKind::Formula));
      parts.push_back(filler());
      line = hbox(std::move(parts)) | xflex;
    } else if (row.table_row_idx >= 0 &&
               row.table_row_idx < static_cast<int>(table_rows_.size())) {
      line = RenderTableRowElement(
          snap, row, table_rows_[static_cast<size_t>(row.table_row_idx)],
          hl_cursor, replacements, media_suffix, indent_step,
          indent_base_level_ - 1, row_active_link, row_hovered_link,
          active_selection);
    } else {
      line = RenderStyledRow(snap, row, hl_cursor, row_limit, replacements,
                             media_suffix, indent_step, indent_base_level_ - 1,
                             row_active_link, row_hovered_link, row_caret,
                             active_selection, is_last_text_row,
                             error_lines_.contains(row.source_line)) |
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
    return RenderCompletionOverlay(std::move(base_el), completion_items_,
                                   completion_index_, cursor_visual_, scroll_y_,
                                   width, vp);
  }
  return base_el;
}

class OrgViewComponentImpl final : public ftxui::ComponentBase {
 public:
  explicit OrgViewComponentImpl(OrgViewComponentConfig config)
      : config_(std::move(config)) {
    box_.x_min = 0;
    box_.x_max = -1;
    box_.y_min = 0;
    box_.y_max = -1;
  }

  ftxui::Element OnRender() override {
    if (!config_.model) {
      return ftxui::text("");
    }
    const int w = Width();
    const int h = Height();
    const bool foc = config_.focused ? config_.focused() : false;
    return config_.model->Render(w, h, foc) | ftxui::reflect(box_);
  }

  bool OnEvent(ftxui::Event event) override {
    using namespace ftxui;
    if (!config_.model) return false;
    const int w = Width();
    const int h = Height();

    // Sync capture if the model's view selection was cancelled externally
    // (e.g. modal opened, source replaced, inline edit started).
    if (view_drag_capture_ &&
        (!config_.model->IsViewSelecting() || config_.model->IsEditing())) {
      view_drag_capture_.reset();
      view_drag_moved_ = false;
    }

    if (event.is_mouse()) {
      const auto& m = event.mouse();
      if (view_drag_capture_ && config_.model->IsViewSelecting()) {
        return HandleViewDragMouse(m, w, h);
      }
      if (!box_.Contain(m.x, m.y)) {
        return config_.model->ClearHoveredLink();
      }
      if (m.motion == Mouse::Moved && m.button == Mouse::None) {
        const bool foc = !config_.focused || config_.focused();
        if (!foc) {
          return config_.model->ClearHoveredLink();
        }
        const int vrow = config_.model->ScrollY() + (m.y - box_.y_min);
        const int col = m.x - box_.x_min;
        return config_.model->SetHoveredLinkAtVisualPos(vrow, col, w);
      }
      if (m.button == Mouse::WheelUp) {
        config_.model->ScrollBy(-3, w, h);
        return true;
      }
      if (m.button == Mouse::WheelDown) {
        config_.model->ScrollBy(3, w, h);
        return true;
      }
      if (m.button == Mouse::Left && m.motion == Mouse::Pressed) {
        const int vrow = config_.model->ScrollY() + (m.y - box_.y_min);
        const int col = m.x - box_.x_min;
        if (config_.model->IsEditing()) {
          return config_.model->MoveCaretToVisualPos(vrow, col, w);
        }
        const bool foc = !config_.focused || config_.focused();
        press_x_ = m.x;
        press_y_ = m.y;
        last_drag_x_ = m.x;
        last_drag_y_ = m.y;
        view_drag_moved_ = false;
        if (foc && config_.model->BeginViewSelectionAt(vrow, col, w)) {
          if (auto cap = CaptureMouse(event)) {
            view_drag_capture_ = std::move(cap);
            return true;
          }
          // Capture denied (another component already owns mouse capture):
          // clear view_selecting_ immediately so background drains never stick.
          config_.model->ClearViewSelection();
        }
        HandleLeftClick(m.x, m.y, w);
        return true;
      }
      return false;
    }

    if (view_drag_capture_ && event == Event::Escape) {
      view_drag_capture_.reset();
      view_drag_moved_ = false;
      config_.model->ClearViewSelection();
      return true;
    }

    if (config_.focused && !config_.focused()) return false;

    if (event == Event::ArrowUp) {
      config_.model->MoveCursor(-1, w, h);
      return true;
    }
    if (event == Event::ArrowDown) {
      config_.model->MoveCursor(1, w, h);
      return true;
    }
    if (event == Event::ArrowUpCtrl) {
      config_.model->MoveToAdjacentBlankLine(-1, w, h);
      return true;
    }
    if (event == Event::ArrowDownCtrl) {
      config_.model->MoveToAdjacentBlankLine(1, w, h);
      return true;
    }
    if (event == Event::ArrowLeft) {
      return config_.model->CycleLinkAtCursor(-1, w, h);
    }
    if (event == Event::ArrowRight) {
      return config_.model->CycleLinkAtCursor(1, w, h);
    }
    if (event == Event::Tab) {
      return config_.model->ToggleFoldAtCursor();
    }
    if (event == Event::TabReverse) {
      config_.model->GlobalFoldCycle();
      return true;
    }
    if (event == Event::Return) {
      if (config_.model->ActivateAtCursor(config_.callbacks)) {
        return true;
      }
      return config_.model->ToggleFoldAtCursor();
    }
    if (event == Event::AltC || event == Event::Character('y')) {
      return config_.model->CopyBlockAtCursor(config_.callbacks);
    }
    if (event == Event::Character('m')) {
      return config_.model->ToggleMuteMediaAtCursor();
    }
    if (event == Event::Character('[')) {
      return config_.model->SeekMediaAtCursor(-5.0);
    }
    if (event == Event::Character(']')) {
      return config_.model->SeekMediaAtCursor(5.0);
    }
    return false;
  }

 private:
  int Width() const {
    return config_.width ? config_.width()
                         : std::max(1, box_.x_max - box_.x_min + 1);
  }
  int Height() const {
    return config_.height ? config_.height()
                          : std::max(1, box_.y_max - box_.y_min + 1);
  }

  void ExtendDragToPoint(int mx, int my, int w, int h) {
    const int local_y = std::clamp(my - box_.y_min, 0, std::max(0, h - 1));
    const int vrow = config_.model->ScrollY() + local_y;
    const int col = mx - box_.x_min;
    config_.model->ExtendViewSelectionTo(vrow, col, w);
  }

  bool HandleViewDragMouse(const ftxui::Mouse& m, int w, int h) {
    using namespace ftxui;
    if (m.button == Mouse::WheelUp || m.button == Mouse::WheelDown) {
      config_.model->ScrollBy(m.button == Mouse::WheelUp ? -3 : 3, w, h);
      view_drag_moved_ = true;
      config_.model->ClearHoveredLink();
      ExtendDragToPoint(last_drag_x_, last_drag_y_, w, h);
      return true;
    }
    const bool released =
        (m.motion == Mouse::Released &&
         (m.button == Mouse::Left || m.button == Mouse::None));
    const bool lost_release =
        (m.motion == Mouse::Moved && m.button == Mouse::None);
    if (released || lost_release) {
      if (released && (m.x != press_x_ || m.y != press_y_)) {
        view_drag_moved_ = true;
        ExtendDragToPoint(m.x, m.y, w, h);
      }
      view_drag_capture_.reset();
      const bool did_drag = view_drag_moved_;
      view_drag_moved_ = false;
      if (did_drag && config_.model->HasViewSelection()) {
        const std::string copied = config_.model->ExtractViewSelectedText();
        config_.model->ClearViewSelection();
        if (!copied.empty() && config_.callbacks.on_copy_selection) {
          config_.callbacks.on_copy_selection(copied);
        }
        return true;
      }
      config_.model->ClearViewSelection();
      if (!did_drag && released) {
        HandleLeftClick(press_x_, press_y_, w);
      }
      return true;
    }
    if (m.motion == Mouse::Moved) {
      last_drag_x_ = m.x;
      last_drag_y_ = m.y;
      if (m.x != press_x_ || m.y != press_y_) {
        view_drag_moved_ = true;
      }
      if (view_drag_moved_) {
        config_.model->ClearHoveredLink();
        if (m.y < box_.y_min) {
          config_.model->ScrollBy(-std::min(3, box_.y_min - m.y), w, h);
        } else if (m.y > box_.y_max) {
          config_.model->ScrollBy(std::min(3, m.y - box_.y_max), w, h);
        }
        ExtendDragToPoint(m.x, m.y, w, h);
      }
      return true;
    }
    return true;
  }

  void HandleLeftClick(int mx, int my, int w) {
    const int vrow = config_.model->ScrollY() + (my - box_.y_min);
    const int col = mx - box_.x_min;
    const auto& rows = config_.model->Rows(w);
    const bool clicked_media =
        (vrow >= 0 && vrow < static_cast<int>(rows.size()) &&
         rows[static_cast<size_t>(vrow)].media_row >= 0);
    const bool same_row = (vrow == config_.model->CursorVisualRow());
    // Hit-test links before moving the cursor so descriptive link expansion
    // on the clicked line does not shift coordinates under the pointer.
    const auto clicked_link =
        clicked_media ? std::nullopt
                      : config_.model->LinkAtVisualPos(vrow, col, w);
    config_.model->SelectVisualRow(vrow, w);
    if (clicked_media) {
      if (config_.model->IsAnimatedMediaAtLine(
              config_.model->CursorSourceLine(), w)) {
        config_.model->TogglePlayMediaAtCursor();
      }
    } else if (clicked_link) {
      config_.model->SelectLinkAt(clicked_link->line,
                                  clicked_link->start_byte);
      if (config_.callbacks.on_follow_link) {
        config_.callbacks.on_follow_link(*clicked_link);
      }
    } else if (same_row) {
      if (!config_.model->ToggleFoldAtCursor()) {
        config_.model->ActivateAtCursor(config_.callbacks);
      }
    }
  }

  OrgViewComponentConfig config_;
  ftxui::Box box_;
  ftxui::CapturedMouse view_drag_capture_;
  bool view_drag_moved_ = false;
  int press_x_ = 0;
  int press_y_ = 0;
  int last_drag_x_ = 0;
  int last_drag_y_ = 0;
};

ftxui::Component MakeOrgView(OrgViewComponentConfig config) {
  return ftxui::Make<OrgViewComponentImpl>(std::move(config));
}

}  // namespace ftxui_org
