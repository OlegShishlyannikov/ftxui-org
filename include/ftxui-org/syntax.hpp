#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ftxui_org {

enum class FoldKind {
  Section,
  PropertyDrawer,
  Drawer,
  Block,
  ListItem,
};

struct FoldRegion {
  FoldKind kind = FoldKind::Block;
  int start_line = 0;  // 0-based inclusive.
  int end_line = 0;    // 0-based inclusive, strictly greater than start_line.
  int level = 0;       // Star count for Section, 0 otherwise.
  std::string name;    // Uppercased drawer/block name when applicable.
};

enum class LinkKind {
  Id,
  File,
  Url,
  Heading,
  FootnoteRef,
  FootnoteDef,
  Other,
};

struct FormulaSpan {
  int line = 0;
  int end_line = 0;
  uint32_t start_byte = 0;
  uint32_t end_byte = 0;
  bool display = false;
  std::string tex;
};

struct LinkSpan {
  int line = 0;
  uint32_t start_byte = 0;
  uint32_t end_byte = 0;
  LinkKind kind = LinkKind::Other;
  std::string target;  // Raw target from [[target]] or [[target][label]].
  std::string label;
  int attr_width_px = 0;  // Optional #+ATTR_ORG: :width <N>[px].
};

struct CheckboxSpan {
  int line = 0;
  uint32_t state_byte = 0;  // Byte offset of status char inside [ ].
  char state = ' ';         // ' ', '-', 'X', or 'x'.
};

struct CodeBlockSpan {
  int start_line = 0;
  int end_line = 0;
  int content_start_line = 0;
  int content_end_line = -1;  // Inclusive; < content_start_line when empty.
  std::string block_type;     // Lowercased, e.g. "src", "example", "diff".
  std::string language;       // Lowercased first parameter token for src blocks.
  std::string header_args;    // Remaining trimmed header args after language.
};

enum class HighlightKind {
  Headline1,
  Headline2,
  Headline3,
  Headline4,
  Tag,
  Directive,
  DrawerDelim,
  PropertyKey,
  PropertyValue,
  ThinkingBody,
  BlockDelim,
  CodeBody,
  CodeKeyword,
  CodeType,
  CodeFunction,
  CodeString,
  CodeNumber,
  CodeConstant,
  CodeComment,
  CodeProperty,
  CodeOperator,
  CodeTag,
  CodeAttr,
  DiffAdd,
  DiffDel,
  DiffHunk,
  DiffHeader,
  Link,
  Checkbox,
  Bold,
  Italic,
  Underline,
  CodeInline,
  Strike,
  Bullet,
  Table,
  Comment,
  QuoteBody,
  CenterBody,
  DescTerm,
  RoleUser,
  RoleAssistant,
  RoleSystem,
  RoleMerge,
  RoleStep,
  RoleTool,
  RoleSummary,
  TodoKeyword,
  DoneKeyword,
  StatusThinking,
  StatusStreaming,
  StatusRunning,
  StatusWaiting,
  StatusError,
  PriorityA,
  PriorityB,
  PriorityC,
  TimestampActive,
  TimestampInactive,
  PlanningKeyword,
  Cookie,
  Formula,
};

struct HighlightSpan {
  uint32_t start_byte = 0;
  uint32_t end_byte = 0;
  HighlightKind kind = HighlightKind::CodeBody;
};

struct OrgSnapshot {
  std::string source;
  std::vector<uint32_t> line_starts;  // Byte start of each 0-based line.
  std::vector<uint32_t> line_ends;    // Byte end (excluding \r and \n).
  std::vector<int> headline_lines;    // Sorted 0-based line indices of headings.
  std::vector<int> new_thread_lines;  // Sorted 0-based headline lines with :THREAD: new.
  std::vector<int> hr_lines;          // Sorted 0-based line indices of horizontal rules.
  std::vector<FoldRegion> folds;
  std::vector<LinkSpan> links;
  std::vector<FormulaSpan> formulas;
  std::vector<CheckboxSpan> checkboxes;
  std::vector<CodeBlockSpan> blocks;
  std::vector<HighlightSpan> highlights;

  int LineCount() const { return static_cast<int>(line_starts.size()); }
  std::string_view LineText(int line) const;
  std::string BlockContent(const CodeBlockSpan& block) const;
  std::string DebugSexp() const;
  std::string sexp_cache;
};

class OrgSyntax {
 public:
  OrgSyntax();
  ~OrgSyntax();

  OrgSyntax(const OrgSyntax&) = delete;
  OrgSyntax& operator=(const OrgSyntax&) = delete;
  OrgSyntax(OrgSyntax&&) noexcept;
  OrgSyntax& operator=(OrgSyntax&&) noexcept;

  const OrgSnapshot& Parse(std::string source);
  const OrgSnapshot& ReplaceRange(uint32_t start_byte,
                                  uint32_t old_end_byte,
                                  std::string_view replacement);
  const OrgSnapshot& Snapshot() const { return snapshot_; }

 private:
  void RebuildSnapshot();

  struct Impl;
  std::unique_ptr<Impl> impl_;
  OrgSnapshot snapshot_;
};

}  // namespace ftxui_org
