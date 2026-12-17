#include "syntax_internal.hpp"

#include <algorithm>
#include <utility>

extern "C" const TSLanguage* tree_sitter_org(void);

namespace ftxui_org {

std::string_view OrgSnapshot::LineText(int line) const {
  if (line < 0 || line >= LineCount()) {
    return {};
  }
  const size_t idx = static_cast<size_t>(line);
  return detail::Slice(source, line_starts[idx], line_ends[idx]);
}

std::string OrgSnapshot::BlockContent(const CodeBlockSpan& block) const {
  if (block.content_end_line < block.content_start_line ||
      block.content_start_line >= LineCount()) {
    return {};
  }
  const size_t first =
      static_cast<size_t>(std::max(0, block.content_start_line));
  const size_t last =
      static_cast<size_t>(std::min(LineCount() - 1, block.content_end_line));
  return std::string(detail::Slice(source, line_starts[first], line_ends[last]));
}

std::string OrgSnapshot::DebugSexp() const {
  return sexp_cache;
}

OrgSyntax::Impl::Impl() : parser(ts_parser_new()) {
  const TSLanguage* lang = tree_sitter_org();
  ts_parser_set_language(parser, lang);
  fields = detail::OrgFields::FromLanguage(lang);
}

OrgSyntax::Impl::~Impl() {
  if (tree) ts_tree_delete(tree);
  if (parser) ts_parser_delete(parser);
}

void OrgSyntax::Impl::ReplayPendingEdits() {
  if (tree && !pending_edits.empty()) {
    for (const auto& pe : pending_edits) {
      ts_tree_edit(tree, &pe);
    }
  }
  pending_edits.clear();
}

OrgSyntax::OrgSyntax() : impl_(std::make_unique<Impl>()) {}
OrgSyntax::~OrgSyntax() = default;
OrgSyntax::OrgSyntax(OrgSyntax&&) noexcept = default;
OrgSyntax& OrgSyntax::operator=(OrgSyntax&&) noexcept = default;

const OrgSnapshot& OrgSyntax::Parse(std::string source) {
  snapshot_.source = std::move(source);
  impl_->pending_edits.clear();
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
  if (start_byte == old_end_byte && replacement.empty()) {
    return snapshot_;
  }

  // Tier 1: O(line + log N) single-line plain-text & THINKING-drawer fast paths.
  if (Impl::TryFastPlainLineReplace(*impl_, snapshot_, start_byte, old_end_byte,
                                    replacement) ||
      Impl::TryFastThinkingDrawerReplace(*impl_, snapshot_, start_byte,
                                         old_end_byte, replacement)) {
    return snapshot_;
  }

  // Tier 2: replay deferred fast-path edits onto impl_->tree, run incremental
  // Tree-sitter parse, and incrementally patch only changed ranges.
  const int old_line_count = snapshot_.LineCount();
  const int old_edit_start_line =
      snapshot_.line_starts.empty() ? 0
                                    : detail::LineForByte(snapshot_, start_byte);
  const int old_edit_end_line =
      snapshot_.line_starts.empty()
          ? 0
          : detail::LineForByte(
                snapshot_,
                old_end_byte > 0 ? std::min(old_end_byte, cur_size) : 0);
  bool touched_global_directive = false;
  if (!snapshot_.line_starts.empty()) {
    for (int l = old_edit_start_line; l <= old_edit_end_line; ++l) {
      if (detail::IsGlobalOrAttrDirectiveLine(snapshot_.LineText(l))) {
        touched_global_directive = true;
        break;
      }
    }
  }

  impl_->ReplayPendingEdits();
  if (impl_->tree && !snapshot_.line_starts.empty()) {
    const TSInputEdit edit =
        detail::MakeInputEdit(snapshot_, start_byte, old_end_byte, replacement);
    ts_tree_edit(impl_->tree, &edit);
  }

  const int64_t byte_delta =
      static_cast<int64_t>(replacement.size()) -
      static_cast<int64_t>(old_end_byte - start_byte);
  const uint32_t edit_new_end =
      start_byte + static_cast<uint32_t>(replacement.size());
  snapshot_.source.replace(start_byte, old_end_byte - start_byte, replacement);
  TSTree* old_tree = impl_->tree;
  TSTree* next_tree = ts_parser_parse_string(
      impl_->parser, old_tree, snapshot_.source.data(),
      static_cast<uint32_t>(snapshot_.source.size()));
  impl_->tree = next_tree;

  detail::BuildLineTable(snapshot_);
  const bool patched = Impl::TryRebuildSnapshotIncremental(
      *impl_, snapshot_, old_tree, next_tree, old_line_count,
      old_edit_start_line, start_byte, edit_new_end, byte_delta,
      touched_global_directive);
  if (old_tree) {
    ts_tree_delete(old_tree);
  }
  if (!patched) {
    RebuildSnapshot();
  }
  return snapshot_;
}

void OrgSyntax::RebuildSnapshot() {
  detail::BuildLineTable(snapshot_);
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
  impl_->multiline_formula_lines.clear();

  if (!impl_->tree) {
    return;
  }
  impl_->cached_todo_kws =
      detail::CollectTodoKeywords(snapshot_, &impl_->has_attr_org);
  const TSNode root = ts_tree_root_node(impl_->tree);
  detail::WalkOutput out{
      snapshot_.headline_lines,
      snapshot_.new_thread_lines,
      snapshot_.hr_lines,
      snapshot_.folds,
      snapshot_.links,
      snapshot_.formulas,
      snapshot_.checkboxes,
      snapshot_.blocks,
      snapshot_.highlights,
      impl_->multiline_formula_lines,
  };
  detail::WalkNode(snapshot_, out, root, impl_->cached_todo_kws, impl_->fields,
                   detail::WalkFilter{});
  detail::SortSnapshotVectors(snapshot_, /*sort_blocks=*/false,
                              /*sort_highlights=*/true);
}

}  // namespace ftxui_org
