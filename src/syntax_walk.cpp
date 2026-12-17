#include "syntax_internal.hpp"
#include "ftxui-org/code_highlight.hpp"

#include <algorithm>
#include <optional>

namespace ftxui_org::detail {

namespace {

bool IsAtomicOrgNodeType(std::string_view type) noexcept {
  return type != "document" && type != "section" && type != "body" &&
         type != "list" && type != "table" && type != "listitem";
}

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
  if (tok == "ERROR") return HighlightKind::StatusError;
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

void HighlightLineRange(const OrgSnapshot& snap,
                        int first_line,
                        int last_line,
                        HighlightKind kind,
                        std::vector<HighlightSpan>& highlights_out) {
  const int clamped_first = std::max(0, first_line);
  const int clamped_last = std::min(snap.LineCount() - 1, last_line);
  for (int l = clamped_first; l <= clamped_last; ++l) {
    const uint32_t a = snap.line_starts[static_cast<size_t>(l)];
    const uint32_t b = snap.line_ends[static_cast<size_t>(l)];
    if (b > a) {
      highlights_out.push_back({a, b, kind});
    }
  }
}

void HighlightDiffLines(const OrgSnapshot& snap,
                        int first_line,
                        int last_line,
                        std::vector<HighlightSpan>& highlights_out) {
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
    highlights_out.push_back({a, b, kind});
  }
}

void WalkSection(const OrgSnapshot& snap,
                 WalkOutput& out,
                 TSNode node,
                 const OrgFields& fields) {
  const TSNode headline = ts_node_child_by_field_id(node, fields.headline);
  if (ts_node_is_null(headline)) {
    return;
  }
  const int start_line = LineForByte(snap, ts_node_start_byte(headline));
  const int end_line = InclusiveEndLine(snap, node, /*trim_blank_lines=*/true);
  int level = 1;
  const TSNode stars = ts_node_child_by_field_id(headline, fields.stars);
  if (!ts_node_is_null(stars)) {
    level = static_cast<int>(TrimAscii(NodeSlice(snap.source, stars)).size());
  }
  if (end_line > start_line) {
    out.folds.push_back({FoldKind::Section, start_line, end_line, level, ""});
  }
}

void WalkHeadline(const OrgSnapshot& snap,
                  WalkOutput& out,
                  TSNode node,
                  const TodoKeywordSet& todo_kws,
                  const OrgFields& fields) {
  TSNode stars{};
  TSNode tags{};
  TSNode item{};
  TSTreeCursor hc = ts_tree_cursor_new(node);
  if (ts_tree_cursor_goto_first_child(&hc)) {
    do {
      const TSFieldId fid = ts_tree_cursor_current_field_id(&hc);
      if (fid != 0) {
        if (fid == fields.stars && ts_node_is_null(stars)) {
          stars = ts_tree_cursor_current_node(&hc);
        } else if (fid == fields.tags && ts_node_is_null(tags)) {
          tags = ts_tree_cursor_current_node(&hc);
        } else if (fid == fields.item && ts_node_is_null(item)) {
          item = ts_tree_cursor_current_node(&hc);
        }
      }
    } while (ts_tree_cursor_goto_next_sibling(&hc));
  }
  ts_tree_cursor_delete(&hc);

  int level = 1;
  if (!ts_node_is_null(stars)) {
    level = static_cast<int>(TrimAscii(NodeSlice(snap.source, stars)).size());
  }
  const int line = LineForByte(snap, ts_node_start_byte(node));
  out.headline_lines.push_back(line);
  const uint32_t line_start = snap.line_starts[static_cast<size_t>(line)];
  const uint32_t line_end = snap.line_ends[static_cast<size_t>(line)];
  const uint32_t title_end =
      ts_node_is_null(tags) ? line_end : ts_node_start_byte(tags);
  if (title_end > line_start) {
    out.highlights.push_back(
        {line_start, title_end, HeadlineKindForLevel(level)});
  }
  if (!ts_node_is_null(tags)) {
    out.highlights.push_back(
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
      out.highlights.push_back({cursor, tok_end, *role_kind});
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
          out.highlights.push_back({cursor, st_end, *st_kind});
          cursor = st_end;
        }
      }
    } else if (const auto st_kind = HeadlineStatusKindFor(tok, todo_kws)) {
      out.highlights.push_back({cursor, tok_end, *st_kind});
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
      out.highlights.push_back({cursor, cursor + 4, HighlightKind::PriorityA});
    } else if (prio == 'B') {
      out.highlights.push_back({cursor, cursor + 4, HighlightKind::PriorityB});
    } else if (prio == 'C') {
      out.highlights.push_back({cursor, cursor + 4, HighlightKind::PriorityC});
    }
  }
  if (!ts_node_is_null(item)) {
    ScanInlineRange(snap, ts_node_start_byte(item), ts_node_end_byte(item),
                    /*scan_emphasis=*/false, /*scan_meta=*/true, out.links,
                    out.formulas, out.highlights,
                    &out.multiline_formula_lines);
  }
}

void WalkPropertyDrawer(const OrgSnapshot& snap,
                        WalkOutput& out,
                        TSNode node,
                        const OrgFields& fields) {
  const int start_line = LineForByte(snap, ts_node_start_byte(node));
  const int end_line = InclusiveEndLine(snap, node, /*trim_blank_lines=*/false);
  if (end_line > start_line) {
    out.folds.push_back(
        {FoldKind::PropertyDrawer, start_line, end_line, 0, "PROPERTIES"});
  }
  HighlightLineRange(snap, start_line, start_line, HighlightKind::DrawerDelim,
                     out.highlights);
  if (end_line > start_line) {
    HighlightLineRange(snap, end_line, end_line, HighlightKind::DrawerDelim,
                       out.highlights);
  }

  TSTreeCursor pc = ts_tree_cursor_new(node);
  if (ts_tree_cursor_goto_first_child(&pc)) {
    do {
      const TSNode child = ts_tree_cursor_current_node(&pc);
      if (!ts_node_is_named(child) ||
          std::string_view(ts_node_type(child)) != "property") {
        continue;
      }
      TSNode name{};
      TSNode val{};
      TSTreeCursor fc = ts_tree_cursor_new(child);
      if (ts_tree_cursor_goto_first_child(&fc)) {
        do {
          const TSFieldId fid = ts_tree_cursor_current_field_id(&fc);
          if (fid != 0) {
            if (fid == fields.name && ts_node_is_null(name)) {
              name = ts_tree_cursor_current_node(&fc);
            } else if (fid == fields.value && ts_node_is_null(val)) {
              val = ts_tree_cursor_current_node(&fc);
            }
          }
        } while (ts_tree_cursor_goto_next_sibling(&fc));
      }
      ts_tree_cursor_delete(&fc);

      const uint32_t key_start = ts_node_start_byte(child);
      const uint32_t key_end =
          ts_node_is_null(name) ? key_start : ts_node_end_byte(name) + 1;
      out.highlights.push_back(
          {key_start,
           std::min<uint32_t>(key_end,
                              static_cast<uint32_t>(snap.source.size())),
           HighlightKind::PropertyKey});
      if (!ts_node_is_null(val)) {
        out.highlights.push_back({ts_node_start_byte(val), ts_node_end_byte(val),
                                  HighlightKind::PropertyValue});
        ScanInlineRange(snap, ts_node_start_byte(val), ts_node_end_byte(val),
                        /*scan_emphasis=*/false, /*scan_meta=*/false,
                        out.links, out.formulas, out.highlights,
                        &out.multiline_formula_lines);
        if (!ts_node_is_null(name) &&
            ToUpperAscii(TrimAscii(NodeSlice(snap.source, name))) == "THREAD" &&
            ToUpperAscii(TrimAscii(NodeSlice(snap.source, val))) == "NEW") {
          TSNode owner = ts_node_parent(node);
          while (!ts_node_is_null(owner)) {
            const std::string_view ot = ts_node_type(owner);
            if (ot == "section") {
              const int sec_line = LineForByte(snap, ts_node_start_byte(owner));
              if (start_line <= sec_line + 2) {
                out.new_thread_lines.push_back(sec_line);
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
    } while (ts_tree_cursor_goto_next_sibling(&pc));
  }
  ts_tree_cursor_delete(&pc);
}

void WalkDrawer(const OrgSnapshot& snap,
                WalkOutput& out,
                TSNode node,
                const OrgFields& fields) {
  const TSNode name_node = ts_node_child_by_field_id(node, fields.name);
  const std::string name =
      ts_node_is_null(name_node)
          ? std::string{}
          : ToUpperAscii(TrimAscii(NodeSlice(snap.source, name_node)));
  const int start_line = ts_node_is_null(name_node)
                             ? LineForByte(snap, ts_node_start_byte(node))
                             : LineForByte(snap, ts_node_start_byte(name_node));
  const int end_line = InclusiveEndLine(snap, node, /*trim_blank_lines=*/false);
  if (end_line > start_line) {
    out.folds.push_back({FoldKind::Drawer, start_line, end_line, 0, name});
  }
  HighlightLineRange(snap, start_line, start_line, HighlightKind::DrawerDelim,
                     out.highlights);
  if (end_line > start_line) {
    HighlightLineRange(snap, end_line, end_line, HighlightKind::DrawerDelim,
                       out.highlights);
  }
  const HighlightKind body_kind = (name == "THINKING")
                                      ? HighlightKind::ThinkingBody
                                      : HighlightKind::DrawerDelim;
  if (end_line > start_line + 1) {
    HighlightLineRange(snap, start_line + 1, end_line - 1, body_kind,
                       out.highlights);
  }
}

void WalkBlock(const OrgSnapshot& snap,
               WalkOutput& out,
               TSNode node,
               const OrgFields& fields) {
  TSNode name_node{};
  TSNode param_node{};
  uint32_t header_line_end = UINT32_MAX;
  TSTreeCursor bc = ts_tree_cursor_new(node);
  if (ts_tree_cursor_goto_first_child(&bc)) {
    do {
      const TSNode child = ts_tree_cursor_current_node(&bc);
      if (ts_node_start_byte(child) > header_line_end) {
        break;
      }
      const TSFieldId fid = ts_tree_cursor_current_field_id(&bc);
      if (fid != 0) {
        if (fid == fields.name && ts_node_is_null(name_node)) {
          name_node = child;
          const int nl = LineForByte(snap, ts_node_start_byte(name_node));
          header_line_end = snap.line_ends[static_cast<size_t>(nl)];
        } else if (fid == fields.parameter && ts_node_is_null(param_node)) {
          param_node = child;
          if (!ts_node_is_null(name_node)) {
            break;
          }
        }
      }
    } while (ts_tree_cursor_goto_next_sibling(&bc));
  }
  ts_tree_cursor_delete(&bc);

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
    out.folds.push_back(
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
  out.blocks.push_back(span);

  HighlightLineRange(snap, start_line, start_line, HighlightKind::BlockDelim,
                     out.highlights);
  if (end_line > start_line) {
    HighlightLineRange(snap, end_line, end_line, HighlightKind::BlockDelim,
                       out.highlights);
  }
  if (span.content_end_line >= span.content_start_line) {
    if (block_type == "diff" || (block_type == "src" && lang == "diff")) {
      HighlightDiffLines(snap, span.content_start_line, span.content_end_line,
                         out.highlights);
    } else if (block_type == "quote" || block_type == "verse" ||
               block_type == "center") {
      const HighlightKind body_kind = (block_type == "center")
                                          ? HighlightKind::CenterBody
                                          : HighlightKind::QuoteBody;
      HighlightLineRange(snap, span.content_start_line, span.content_end_line,
                         body_kind, out.highlights);
      const int first_l = std::max(0, span.content_start_line);
      const int last_l = std::min(snap.LineCount() - 1, span.content_end_line);
      if (last_l >= first_l) {
        ScanInlineRange(snap, snap.line_starts[static_cast<size_t>(first_l)],
                        snap.line_ends[static_cast<size_t>(last_l)],
                        /*scan_emphasis=*/true, /*scan_meta=*/true, out.links,
                        out.formulas, out.highlights,
                        &out.multiline_formula_lines);
      }
    } else {
      HighlightLineRange(snap, span.content_start_line, span.content_end_line,
                         HighlightKind::CodeBody, out.highlights);
      if (block_type == "src" && !lang.empty()) {
        HighlightCodeRange(lang, snap, span.content_start_line,
                           span.content_end_line, out.highlights);
      }
    }
  }
}

void WalkListItem(const OrgSnapshot& snap,
                  WalkOutput& out,
                  TSNode node,
                  const OrgFields& fields,
                  const WalkFilter& filter) {
  const int start_line = LineForByte(snap, ts_node_start_byte(node));
  const int end_line = InclusiveEndLine(snap, node, /*trim_blank_lines=*/true);
  if (end_line > start_line) {
    out.folds.push_back({FoldKind::ListItem, start_line, end_line, 0, ""});
  }
  if (filter.active && start_line < filter.min_emit_line) {
    return;
  }

  TSNode bullet{};
  TSNode checkbox{};
  const uint32_t start_line_end = snap.line_ends[static_cast<size_t>(start_line)];
  TSTreeCursor lc = ts_tree_cursor_new(node);
  if (ts_tree_cursor_goto_first_child(&lc)) {
    do {
      const TSNode child = ts_tree_cursor_current_node(&lc);
      if (ts_node_start_byte(child) > start_line_end) {
        break;
      }
      const TSFieldId fid = ts_tree_cursor_current_field_id(&lc);
      if (fid != 0) {
        if (fid == fields.bullet && ts_node_is_null(bullet)) {
          bullet = child;
        } else if (fid == fields.checkbox && ts_node_is_null(checkbox)) {
          checkbox = child;
          if (!ts_node_is_null(bullet)) {
            break;
          }
        }
      }
    } while (ts_tree_cursor_goto_next_sibling(&lc));
  }
  ts_tree_cursor_delete(&lc);

  bool unordered_bullet = false;
  uint32_t body_start = snap.line_starts[static_cast<size_t>(start_line)];
  if (!ts_node_is_null(bullet)) {
    const uint32_t b_start = ts_node_start_byte(bullet);
    const uint32_t b_end = ts_node_end_byte(bullet);
    out.highlights.push_back({b_start, b_end, HighlightKind::Bullet});
    const std::string_view b_txt = TrimAscii(Slice(snap.source, b_start, b_end));
    unordered_bullet = (b_txt == "-" || b_txt == "+" || b_txt == "*");
    body_start = std::max(body_start, b_end);
  }
  if (!ts_node_is_null(checkbox)) {
    const uint32_t cb_start = ts_node_start_byte(checkbox);
    const uint32_t cb_end = ts_node_end_byte(checkbox);
    body_start = std::max(body_start, cb_end);
    if (cb_end - cb_start == 3 && snap.source[cb_start] == '[' &&
        snap.source[cb_start + 2] == ']') {
      const char st = snap.source[cb_start + 1];
      if (st == ' ' || st == '-' || st == 'X' || st == 'x') {
        out.checkboxes.push_back(
            {LineForByte(snap, cb_start), cb_start + 1, st});
        out.highlights.push_back({cb_start, cb_end, HighlightKind::Checkbox});
      }
    }
  }
  if (unordered_bullet) {
    ScanDescriptionTerm(snap, body_start, start_line_end, out.highlights);
  }
}

void WalkFootnoteDef(const OrgSnapshot& snap,
                     WalkOutput& out,
                     TSNode node,
                     const TodoKeywordSet& todo_kws,
                     const OrgFields& fields,
                     const WalkFilter& filter) {
  TSNode label{};
  TSNode desc{};
  int pending_width = 0;
  int desc_attr_width = 0;
  TSTreeCursor fc = ts_tree_cursor_new(node);
  if (ts_tree_cursor_goto_first_child(&fc)) {
    do {
      const TSNode child = ts_tree_cursor_current_node(&fc);
      const TSFieldId fid = ts_tree_cursor_current_field_id(&fc);
      if (fid != 0) {
        if (fid == fields.label && ts_node_is_null(label)) {
          label = child;
        }
        if (fid == fields.description && ts_node_is_null(desc)) {
          desc = child;
          desc_attr_width = pending_width;
        }
      }
      if (ts_node_is_named(child)) {
        if (std::string_view(ts_node_type(child)) == "directive") {
          const int dstart = LineForByte(snap, ts_node_start_byte(child));
          const int dend =
              InclusiveEndLine(snap, child, /*trim_blank_lines=*/false);
          HighlightLineRange(snap, dstart, dend, HighlightKind::Directive,
                             out.highlights);
          if (const int w = ExtractAttrOrgWidth(snap, child); w > 0) {
            pending_width = w;
          }
        } else {
          pending_width = 0;
        }
      }
    } while (ts_tree_cursor_goto_next_sibling(&fc));
  }
  ts_tree_cursor_delete(&fc);

  uint32_t def_pos = ts_node_start_byte(node);
  if (!ts_node_is_null(label)) {
    const uint32_t label_start = ts_node_start_byte(label);
    if (label_start >= 4 &&
        Slice(snap.source, label_start - 4, label_start) == "[fn:") {
      def_pos = label_start - 4;
    }
  }
  const int def_line = LineForByte(snap, def_pos);
  const uint32_t def_line_end = snap.line_ends[static_cast<size_t>(def_line)];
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
    out.links.push_back(std::move(link));
    out.highlights.push_back({def_pos, def_end, HighlightKind::Link});
  }
  if (!ts_node_is_null(desc)) {
    WalkNode(snap, out, desc, todo_kws, fields, filter, desc_attr_width);
  }
}

void WalkParagraph(const OrgSnapshot& snap,
                   WalkOutput& out,
                   TSNode node,
                   int inherited_attr_width_px) {
  uint32_t start = ts_node_start_byte(node);
  const uint32_t end = ts_node_end_byte(node);
  int attr_width_px = 0;
  TSTreeCursor pc = ts_tree_cursor_new(node);
  if (ts_tree_cursor_goto_first_child(&pc)) {
    do {
      const TSNode child = ts_tree_cursor_current_node(&pc);
      if (!ts_node_is_named(child) ||
          std::string_view(ts_node_type(child)) != "directive") {
        continue;
      }
      const int dstart = LineForByte(snap, ts_node_start_byte(child));
      const int dend = InclusiveEndLine(snap, child, /*trim_blank_lines=*/false);
      HighlightLineRange(snap, dstart, dend, HighlightKind::Directive,
                         out.highlights);
      if (const int w = ExtractAttrOrgWidth(snap, child); w > 0) {
        attr_width_px = w;
      }
      start = std::max(start, ts_node_end_byte(child));
    } while (ts_tree_cursor_goto_next_sibling(&pc));
  }
  ts_tree_cursor_delete(&pc);

  if (attr_width_px == 0) {
    attr_width_px = inherited_attr_width_px;
  }
  const size_t links_before = out.links.size();
  ScanInlineRange(snap, start, end, /*scan_emphasis=*/true, /*scan_meta=*/true,
                  out.links, out.formulas, out.highlights,
                  &out.multiline_formula_lines);
  const int p_first = LineForByte(snap, start);
  const int p_last = InclusiveEndLine(snap, node, /*trim_blank_lines=*/false);
  for (int l = p_first; l <= p_last; ++l) {
    const std::string_view t = TrimAscii(snap.LineText(l));
    if (t.size() >= 5 && t.find_first_not_of('-') == std::string_view::npos) {
      out.hr_lines.push_back(l);
      HighlightLineRange(snap, l, l, HighlightKind::Table, out.highlights);
    }
  }
  if (attr_width_px > 0) {
    for (size_t i = links_before; i < out.links.size(); ++i) {
      if (out.links[i].kind == LinkKind::File) {
        out.links[i].attr_width_px = attr_width_px;
      }
    }
  }
}

}  // namespace

void ExpandDirtyLinesForTree(const OrgSnapshot& snap,
                             TSNode node,
                             uint32_t dirty_byte_start,
                             uint32_t dirty_byte_end,
                             int& first_line,
                             int& last_line) {
  const uint32_t nb = ts_node_start_byte(node);
  const uint32_t ne = ts_node_end_byte(node);
  if (ne <= dirty_byte_start || nb >= dirty_byte_end) {
    return;
  }
  const std::string_view type = ts_node_type(node);
  if (IsAtomicOrgNodeType(type)) {
    int nf = LineForByte(snap, nb);
    const int nl = InclusiveEndLine(snap, node, /*trim_blank_lines=*/false);
    if (type == "property_drawer") {
      nf = std::max(0, nf - 2);
    }
    first_line = std::min(first_line, nf);
    last_line = std::max(last_line, nl);
    return;
  }
  TSTreeCursor cursor = ts_tree_cursor_new(node);
  if (ts_tree_cursor_goto_first_child(&cursor)) {
    do {
      const TSNode child = ts_tree_cursor_current_node(&cursor);
      if (!ts_node_is_named(child)) {
        continue;
      }
      if (ts_node_end_byte(child) <= dirty_byte_start) {
        continue;
      }
      if (ts_node_start_byte(child) >= dirty_byte_end) {
        break;
      }
      ExpandDirtyLinesForTree(snap, child, dirty_byte_start, dirty_byte_end,
                              first_line, last_line);
    } while (ts_tree_cursor_goto_next_sibling(&cursor));
  }
  ts_tree_cursor_delete(&cursor);
}

void WalkNode(const OrgSnapshot& snap,
              WalkOutput& out,
              TSNode node,
              const TodoKeywordSet& todo_kws,
              const OrgFields& fields,
              const WalkFilter& filter,
              int inherited_attr_width_px) {
  if (filter.active && (ts_node_end_byte(node) <= filter.byte_start ||
                        ts_node_start_byte(node) >= filter.byte_end)) {
    return;
  }

  const std::string_view type = ts_node_type(node);

  if (type == "section") {
    WalkSection(snap, out, node, fields);
  } else if (type == "headline") {
    WalkHeadline(snap, out, node, todo_kws, fields);
    return;
  } else if (type == "property_drawer") {
    WalkPropertyDrawer(snap, out, node, fields);
    return;
  } else if (type == "drawer") {
    WalkDrawer(snap, out, node, fields);
    return;
  } else if (type == "block" || type == "dynamic_block") {
    WalkBlock(snap, out, node, fields);
    return;
  } else if (type == "directive") {
    const int start_line = LineForByte(snap, ts_node_start_byte(node));
    const int end_line =
        InclusiveEndLine(snap, node, /*trim_blank_lines=*/false);
    HighlightLineRange(snap, start_line, end_line, HighlightKind::Directive,
                       out.highlights);
    return;
  } else if (type == "comment") {
    const int start_line = LineForByte(snap, ts_node_start_byte(node));
    const int end_line =
        InclusiveEndLine(snap, node, /*trim_blank_lines=*/false);
    HighlightLineRange(snap, start_line, end_line, HighlightKind::Comment,
                       out.highlights);
    return;
  } else if (type == "formula" || type == "latex_env") {
    TryRecordFormulaNode(snap, ts_node_start_byte(node), ts_node_end_byte(node),
                         out.formulas, out.highlights,
                         out.multiline_formula_lines);
    return;
  } else if (type == "plan" || type == "planning") {
    ScanInlineRange(snap, ts_node_start_byte(node), ts_node_end_byte(node),
                    /*scan_emphasis=*/false, /*scan_meta=*/true, out.links,
                    out.formulas, out.highlights,
                    &out.multiline_formula_lines);
    return;
  } else if (type == "listitem") {
    WalkListItem(snap, out, node, fields, filter);
  } else if (type == "hr") {
    const int line = LineForByte(snap, ts_node_start_byte(node));
    out.hr_lines.push_back(line);
    HighlightLineRange(snap, line, line, HighlightKind::Table, out.highlights);
    return;
  } else if (type == "cell") {
    const uint32_t start = ts_node_start_byte(node);
    if (start < snap.source.size() && snap.source[start] == '|') {
      out.highlights.push_back({start, start + 1, HighlightKind::Table});
    }
    const TSNode contents = ts_node_child_by_field_id(node, fields.contents);
    if (!ts_node_is_null(contents)) {
      ScanInlineRange(snap, ts_node_start_byte(contents),
                      ts_node_end_byte(contents), /*scan_emphasis=*/true,
                      /*scan_meta=*/true, out.links, out.formulas,
                      out.highlights, &out.multiline_formula_lines);
    }
    return;
  } else if (type == "row") {
    const int line = LineForByte(snap, ts_node_start_byte(node));
    const uint32_t line_end = snap.line_ends[static_cast<size_t>(line)];
    if (line_end > 0 && snap.source[line_end - 1] == '|') {
      out.highlights.push_back({line_end - 1, line_end, HighlightKind::Table});
    }
  } else if (type == "fndef") {
    WalkFootnoteDef(snap, out, node, todo_kws, fields, filter);
    return;
  } else if (type == "paragraph" || type == "description") {
    WalkParagraph(snap, out, node, inherited_attr_width_px);
    return;
  }

  TSTreeCursor cursor = ts_tree_cursor_new(node);
  if (ts_tree_cursor_goto_first_child(&cursor)) {
    int pending_attr_width_px = 0;
    do {
      const TSNode child = ts_tree_cursor_current_node(&cursor);
      if (!ts_node_is_named(child)) {
        continue;
      }
      if (filter.active) {
        if (ts_node_end_byte(child) <= filter.byte_start) {
          if (std::string_view(ts_node_type(child)) == "directive") {
            if (const int w = ExtractAttrOrgWidth(snap, child); w > 0) {
              pending_attr_width_px = w;
            }
          } else {
            pending_attr_width_px = 0;
          }
          continue;
        }
        if (ts_node_start_byte(child) >= filter.byte_end) {
          break;
        }
      }
      WalkNode(snap, out, child, todo_kws, fields, filter,
               pending_attr_width_px);
      if (std::string_view(ts_node_type(child)) == "directive") {
        if (const int w = ExtractAttrOrgWidth(snap, child); w > 0) {
          pending_attr_width_px = w;
        }
      } else {
        pending_attr_width_px = 0;
      }
    } while (ts_tree_cursor_goto_next_sibling(&cursor));
  }
  ts_tree_cursor_delete(&cursor);
}

}  // namespace ftxui_org::detail
