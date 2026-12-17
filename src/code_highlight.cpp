#include "ftxui-org/code_highlight.hpp"

#include <dlfcn.h>
#include <tree_sitter/api.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <sstream>
#include <unordered_map>

namespace ftxui_org {

namespace {

std::string ToLowerAscii(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (char c : sv) {
    out.push_back(
        static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  return out;
}

bool IsSafeLanguageToken(std::string_view lang) {
  if (lang.empty() || lang.size() > 48) {
    return false;
  }
  for (char c : lang) {
    const unsigned char uc = static_cast<unsigned char>(c);
    if (!std::isalnum(uc) && c != '_' && c != '-') {
      return false;
    }
  }
  return true;
}

std::string ReplaceChar(std::string s, char from, char to) {
  std::replace(s.begin(), s.end(), from, to);
  return s;
}

std::optional<std::string> ReadFileString(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    return std::nullopt;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return std::nullopt;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::optional<std::string> LoadDiskQuery(const std::string& canonical) {
  std::vector<std::filesystem::path> bases;
  if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && xdg[0] != '\0') {
    bases.emplace_back(std::filesystem::path(xdg) / "tree-sitter" / "queries");
  } else if (const char* home = std::getenv("HOME"); home && home[0] != '\0') {
    bases.emplace_back(std::filesystem::path(home) / ".config" / "tree-sitter" /
                       "queries");
  }
  bases.emplace_back("/usr/local/share/tree-sitter/queries");
  bases.emplace_back("/usr/share/tree-sitter/queries");

  const std::string dashed = ReplaceChar(canonical, '_', '-');
  for (const auto& base : bases) {
    if (auto q = ReadFileString(base / canonical / "highlights.scm")) {
      return q;
    }
    if (dashed != canonical) {
      if (auto q = ReadFileString(base / dashed / "highlights.scm")) {
        return q;
      }
    }
  }
  return std::nullopt;
}

// Compact built-in highlights.scm fallbacks for installed system grammars that
// do not ship query files under /usr/share/tree-sitter/queries/.
std::string_view BuiltinQuery(std::string_view lang) {
  if (lang == "c") {
    return R"scm(
(comment) @comment
[(string_literal) (system_lib_string) (char_literal)] @string
(escape_sequence) @string.escape
(number_literal) @number
[(true) (false) (null)] @constant.builtin
[(type_identifier) (primitive_type) (sized_type_specifier)] @type
(field_identifier) @property
(call_expression function: (identifier) @function)
(call_expression function: (field_expression field: (field_identifier) @function))
(function_declarator declarator: (identifier) @function)
[(preproc_include) (preproc_def) (preproc_ifdef) (preproc_else)] @preproc
["#include" "#define" "#ifdef" "#ifndef" "#if" "#else" "#elif" "#endif"] @preproc
(preproc_directive) @preproc
["const" "static" "extern" "inline" "struct" "union" "enum" "typedef"
 "if" "else" "for" "while" "do" "switch" "case" "default" "break" "continue"
 "return" "sizeof" "volatile" "register" "restrict" "goto"] @keyword
)scm";
  }
  if (lang == "cpp") {
    return R"scm(
(comment) @comment
[(string_literal) (raw_string_literal) (system_lib_string) (char_literal)] @string
(escape_sequence) @string.escape
(number_literal) @number
[(true) (false) (null)] @constant.builtin
[(type_identifier) (primitive_type) (sized_type_specifier) (auto)] @type
(namespace_identifier) @namespace
(field_identifier) @property
(call_expression function: (identifier) @function)
(call_expression function: (qualified_identifier name: (identifier) @function))
(call_expression function: (field_expression field: (field_identifier) @function))
(function_declarator declarator: (identifier) @function)
(function_declarator declarator: (qualified_identifier name: (identifier) @function))
(function_declarator declarator: (field_identifier) @function)
(preproc_directive) @preproc
["#include" "#define" "#ifdef" "#ifndef" "#if" "#else" "#elif" "#endif"] @preproc
["alignas" "alignof" "and" "break" "case" "catch" "class" "co_await"
 "co_return" "co_yield" "concept" "const" "consteval" "constexpr" "constinit"
 "continue" "decltype" "default" "delete" "do" "else" "enum" "explicit"
 "extern" "final" "for" "friend" "goto" "if" "inline" "mutable" "namespace"
 "new" "noexcept" "operator" "or" "override" "private" "protected" "public"
 "requires" "return" "sizeof" "static" "static_assert"
 "struct" "switch" "template"
 (this) "throw" "try" "typedef" "typename" "union" "using" "virtual"
 "volatile" "while"] @keyword
)scm";
  }
  if (lang == "rust") {
    return R"scm(
[(line_comment) (block_comment)] @comment
[(string_literal) (raw_string_literal) (char_literal)] @string
(escape_sequence) @string.escape
[(integer_literal) (float_literal)] @number
(boolean_literal) @constant.builtin
[(type_identifier) (primitive_type) (self)] @type
(field_identifier) @property
(macro_invocation macro: (identifier) @macro)
(call_expression function: (identifier) @function)
(call_expression function: (field_expression field: (field_identifier) @function))
(call_expression function: (scoped_identifier name: (identifier) @function))
(function_item name: (identifier) @function)
(attribute_item) @attribute
(inner_attribute_item) @attribute
["as" "async" "await" "break" "const" "continue" (crate) "dyn" "else" "enum"
 "extern" "fn" "for" "if" "impl" "in" "let" "loop" "match" "mod" "move"
 "pub" "ref" "return" "static" "struct" (super) "trait" "type" "unsafe"
 "use" "where" "while" (mutable_specifier)] @keyword
)scm";
  }
  if (lang == "bash") {
    return R"scm(
(comment) @comment
[(string) (raw_string) (ansi_c_string) (heredoc_body)] @string
(number) @number
(variable_name) @property
(command_name) @function
(function_definition name: (word) @function)
["if" "then" "else" "elif" "fi" "for" "in" "do" "done" "while" "until"
 "case" "esac" "function" "select" "local" "export" "readonly" "declare"
 "unset"] @keyword
)scm";
  }
  if (lang == "cmake") {
    return R"scm(
(line_comment) @comment
(bracket_comment) @comment
(quoted_argument) @string
(variable) @property
(normal_command (identifier) @function)
[(if) (elseif) (else) (endif) (foreach) (endforeach) (while) (endwhile)
 (function) (endfunction) (macro) (endmacro)] @keyword
)scm";
  }
  if (lang == "html") {
    return R"scm(
(comment) @comment
(tag_name) @tag
(erroneous_end_tag_name) @tag
(attribute_name) @attribute
[(attribute_value) (quoted_attribute_value)] @string
(doctype) @preproc
)scm";
  }
  if (lang == "javascript") {
    return R"scm(
(comment) @comment
[(string) (template_string) (regex)] @string
(escape_sequence) @string.escape
(number) @number
[(true) (false) (null) (undefined)] @constant.builtin
(property_identifier) @property
(call_expression function: (identifier) @function)
(call_expression function: (member_expression property: (property_identifier) @function))
(function_declaration name: (identifier) @function)
(method_definition name: (property_identifier) @function)
["as" "async" "await" "break" "case" "catch" "class" "const" "continue"
 "debugger" "default" "delete" "do" "else" "export" "extends" "finally"
 "for" "from" "function" "if" "import" "in" "instanceof" "let" "new" "of"
 "return" "static" (super) "switch" (this) "throw" "try" "typeof" "var"
 "void" "while" "with" "yield"] @keyword
)scm";
  }
  if (lang == "typescript") {
    return R"scm(
(comment) @comment
[(string) (template_string) (regex)] @string
(escape_sequence) @string.escape
(number) @number
[(true) (false) (null) (undefined)] @constant.builtin
[(type_identifier) (predefined_type)] @type
(property_identifier) @property
(call_expression function: (identifier) @function)
(call_expression function: (member_expression property: (property_identifier) @function))
(function_declaration name: (identifier) @function)
(method_definition name: (property_identifier) @function)
["abstract" "as" "async" "await" "break" "case" "catch" "class" "const"
 "continue" "debugger" "declare" "default" "delete" "do" "else" "enum"
 "export" "extends" "finally" "for" "from" "function" "if" "implements"
 "import" "in" "instanceof" "interface" "keyof" "let" "namespace" "new"
 "of" "override" "private" "protected" "public" "readonly" "return"
 "satisfies" "static" (super) "switch" (this) "throw" "try" "type" "typeof"
 "var" "void" "while" "yield"] @keyword
)scm";
  }
  if (lang == "tsx") {
    return R"scm(
(comment) @comment
[(string) (template_string) (regex)] @string
(escape_sequence) @string.escape
(number) @number
[(true) (false) (null) (undefined)] @constant.builtin
[(type_identifier) (predefined_type)] @type
(property_identifier) @property
(jsx_opening_element name: (_) @tag)
(jsx_closing_element name: (_) @tag)
(jsx_self_closing_element name: (_) @tag)
(jsx_attribute (property_identifier) @attribute)
(call_expression function: (identifier) @function)
(call_expression function: (member_expression property: (property_identifier) @function))
(function_declaration name: (identifier) @function)
(method_definition name: (property_identifier) @function)
["abstract" "as" "async" "await" "break" "case" "catch" "class" "const"
 "continue" "debugger" "declare" "default" "delete" "do" "else" "enum"
 "export" "extends" "finally" "for" "from" "function" "if" "implements"
 "import" "in" "instanceof" "interface" "keyof" "let" "namespace" "new"
 "of" "override" "private" "protected" "public" "readonly" "return"
 "satisfies" "static" (super) "switch" (this) "throw" "try" "type" "typeof"
 "var" "void" "while" "yield"] @keyword
)scm";
  }
  if (lang == "json") {
    return R"scm(
(pair key: (_) @string.special.key)
(string) @string
(escape_sequence) @string.escape
(number) @number
[(true) (false) (null)] @constant.builtin
)scm";
  }
  if (lang == "toml") {
    return R"scm(
(comment) @comment
[(bare_key) (dotted_key)] @property
[(string) (quoted_key)] @string
[(integer) (float)] @number
(boolean) @constant.builtin
[(offset_date_time) (local_date_time) (local_date) (local_time)] @constant
)scm";
  }
  if (lang == "markdown") {
    return R"scm(
[(atx_heading) (setext_heading)] @markup.heading
[(fenced_code_block_delimiter) (info_string)] @comment
(code_fence_content) @markup.raw
(indented_code_block) @markup.raw
(thematic_break) @comment
[(list_marker_minus) (list_marker_plus) (list_marker_star) (list_marker_dot)] @keyword
)scm";
  }
  if (lang == "r") {
    return R"scm(
(comment) @comment
(string) @string
[(float) (integer)] @number
[(true) (false) (null) (na) (nan) (inf)] @constant.builtin
(call function: (identifier) @function)
["if" "else" "for" "in" "while" "repeat" "function"] @keyword
)scm";
  }
  return {};
}

std::optional<HighlightKind> MapCaptureName(std::string_view name) {
  if (name.starts_with("comment")) return HighlightKind::CodeComment;
  if (name == "string.special.key" || name.starts_with("property") ||
      name.starts_with("field") || name == "variable.member") {
    return HighlightKind::CodeProperty;
  }
  if (name.starts_with("string") || name.starts_with("character")) {
    return HighlightKind::CodeString;
  }
  if (name.starts_with("number") || name.starts_with("float") ||
      name.starts_with("integer")) {
    return HighlightKind::CodeNumber;
  }
  if (name.starts_with("constant") || name.starts_with("boolean")) {
    return HighlightKind::CodeConstant;
  }
  if (name.starts_with("keyword") || name.starts_with("repeat") ||
      name.starts_with("conditional") || name.starts_with("include") ||
      name.starts_with("preproc")) {
    return HighlightKind::CodeKeyword;
  }
  if (name.starts_with("type") || name.starts_with("constructor") ||
      name.starts_with("namespace") || name.starts_with("module")) {
    return HighlightKind::CodeType;
  }
  if (name.starts_with("function") || name.starts_with("method") ||
      name.starts_with("macro")) {
    return HighlightKind::CodeFunction;
  }
  if (name.starts_with("tag")) return HighlightKind::CodeTag;
  if (name.starts_with("attribute")) return HighlightKind::CodeAttr;
  if (name.starts_with("operator")) return HighlightKind::CodeOperator;
  if (name.starts_with("markup.heading") || name.starts_with("text.title")) {
    return HighlightKind::Headline1;
  }
  if (name.starts_with("markup.strong")) return HighlightKind::Bold;
  if (name.starts_with("markup.italic")) return HighlightKind::Italic;
  if (name.starts_with("markup.raw")) return HighlightKind::CodeInline;
  if (name.starts_with("markup.link")) return HighlightKind::Link;
  return std::nullopt;
}

bool EvaluatePredicates(const TSQuery* query,
                        const TSQueryMatch& match,
                        std::string_view source) {
  uint32_t step_count = 0;
  const TSQueryPredicateStep* steps =
      ts_query_predicates_for_pattern(query, match.pattern_index, &step_count);
  if (step_count == 0) {
    return true;
  }

  auto capture_text = [&](uint32_t capture_id) -> std::optional<std::string_view> {
    for (uint16_t i = 0; i < match.capture_count; ++i) {
      if (match.captures[i].index == capture_id) {
        const uint32_t a = ts_node_start_byte(match.captures[i].node);
        const uint32_t b = ts_node_end_byte(match.captures[i].node);
        if (b >= a && b <= source.size()) {
          return source.substr(a, b - a);
        }
      }
    }
    return std::nullopt;
  };

  auto string_val = [&](uint32_t id) -> std::string_view {
    uint32_t len = 0;
    const char* ptr = ts_query_string_value_for_id(query, id, &len);
    return ptr ? std::string_view(ptr, len) : std::string_view{};
  };

  uint32_t i = 0;
  while (i < step_count) {
    uint32_t end = i;
    while (end < step_count && steps[end].type != TSQueryPredicateStepTypeDone) {
      ++end;
    }
    if (end > i && steps[i].type == TSQueryPredicateStepTypeString) {
      const std::string_view op = string_val(steps[i].value_id);
      const bool is_eq = (op == "eq?" || op == "not-eq?");
      const bool is_match = (op == "match?" || op == "not-match?" ||
                             op == "lua-match?" || op == "not-lua-match?");
      const bool is_any = (op == "any-of?" || op == "not-any-of?");
      const bool negate = op.starts_with("not-");

      if (is_eq && end - i == 3 &&
          steps[i + 1].type == TSQueryPredicateStepTypeCapture) {
        const auto lhs = capture_text(steps[i + 1].value_id);
        std::optional<std::string_view> rhs;
        if (steps[i + 2].type == TSQueryPredicateStepTypeString) {
          rhs = string_val(steps[i + 2].value_id);
        } else if (steps[i + 2].type == TSQueryPredicateStepTypeCapture) {
          rhs = capture_text(steps[i + 2].value_id);
        }
        if (lhs.has_value() && rhs.has_value()) {
          const bool ok = (*lhs == *rhs);
          if (negate ? ok : !ok) return false;
        }
      } else if (is_any && end - i >= 3 &&
                 steps[i + 1].type == TSQueryPredicateStepTypeCapture) {
        const auto lhs = capture_text(steps[i + 1].value_id);
        if (lhs.has_value()) {
          bool matched = false;
          for (uint32_t k = i + 2; k < end; ++k) {
            if (steps[k].type == TSQueryPredicateStepTypeString &&
                *lhs == string_val(steps[k].value_id)) {
              matched = true;
              break;
            }
          }
          if (negate ? matched : !matched) return false;
        }
      } else if (is_match && (op == "match?" || op == "not-match?") &&
                 end - i == 3 &&
                 steps[i + 1].type == TSQueryPredicateStepTypeCapture &&
                 steps[i + 2].type == TSQueryPredicateStepTypeString) {
        const auto lhs = capture_text(steps[i + 1].value_id);
        const std::string pat(string_val(steps[i + 2].value_id));
        if (lhs.has_value()) {
          static std::mutex g_re_mu;
          static std::unordered_map<std::string, std::optional<std::regex>>
              g_re_cache;
          const std::regex* cached_re = nullptr;
          {
            const std::lock_guard<std::mutex> lock(g_re_mu);
            auto [it, inserted] = g_re_cache.emplace(pat, std::nullopt);
            if (inserted) {
              try {
                it->second.emplace(pat, std::regex::ECMAScript);
              } catch (const std::regex_error&) {
                // Ignore unsupported regex dialect extensions in external queries.
              }
            }
            if (it->second.has_value()) {
              cached_re = &*it->second;
            }
          }
          if (cached_re != nullptr) {
            const bool matched =
                std::regex_search(lhs->begin(), lhs->end(), *cached_re);
            if (negate ? matched : !matched) return false;
          }
        }
      }
    }
    i = end + 1;
  }
  return true;
}

void HighlightLeavesHeuristic(TSNode root,
                              uint32_t min_byte,
                              uint32_t max_byte,
                              std::vector<HighlightSpan>& out) {
  TSTreeCursor cursor = ts_tree_cursor_new(root);
  auto visit = [&](auto& self) -> void {
    const TSNode node = ts_tree_cursor_current_node(&cursor);
    const uint32_t a = std::max(min_byte, ts_node_start_byte(node));
    const uint32_t b = std::min(max_byte, ts_node_end_byte(node));
    if (b <= a) {
      return;
    }
    const std::string_view type = ts_node_type(node);
    if (type.find("comment") != std::string_view::npos) {
      out.push_back({a, b, HighlightKind::CodeComment});
      return;
    }
    if (type.find("string") != std::string_view::npos ||
        type == "char_literal") {
      out.push_back({a, b, HighlightKind::CodeString});
      return;
    }
    if (!ts_tree_cursor_goto_first_child(&cursor)) {
      if (type.find("number") != std::string_view::npos ||
          type.find("integer") != std::string_view::npos ||
          type.find("float") != std::string_view::npos) {
        out.push_back({a, b, HighlightKind::CodeNumber});
      } else if (type == "true" || type == "false" || type == "null" ||
                 type == "nil" || type == "none" ||
                 type.find("boolean") != std::string_view::npos) {
        out.push_back({a, b, HighlightKind::CodeConstant});
      } else if (type.find("type") != std::string_view::npos &&
                 ts_node_is_named(node)) {
        out.push_back({a, b, HighlightKind::CodeType});
      } else if (type == "property_identifier" || type == "field_identifier") {
        out.push_back({a, b, HighlightKind::CodeProperty});
      }
      return;
    }
    do {
      self(self);
    } while (ts_tree_cursor_goto_next_sibling(&cursor));
    ts_tree_cursor_goto_parent(&cursor);
  };
  visit(visit);
  ts_tree_cursor_delete(&cursor);
}

struct LoadedGrammar {
  void* dl_handle = nullptr;  // Intentionally retained for process lifetime.
  const TSLanguage* language = nullptr;
  TSQuery* query = nullptr;
  bool query_from_disk = false;

  ~LoadedGrammar() {
    if (query) ts_query_delete(query);
  }
};

TSQuery* CompileQuery(const TSLanguage* lang, std::string_view source) {
  if (!lang || source.empty()) {
    return nullptr;
  }
  uint32_t err_offset = 0;
  TSQueryError err_type = TSQueryErrorNone;
  return ts_query_new(lang, source.data(), static_cast<uint32_t>(source.size()),
                      &err_offset, &err_type);
}

const LoadedGrammar& GetOrLoadGrammar(const std::string& canonical) {
  static std::mutex mu;
  static std::unordered_map<std::string, std::unique_ptr<LoadedGrammar>> cache;

  const std::lock_guard<std::mutex> lock(mu);
  if (auto it = cache.find(canonical); it != cache.end()) {
    return *it->second;
  }

  auto entry = std::make_unique<LoadedGrammar>();
  if (IsSafeLanguageToken(canonical)) {
    const std::string sym_lang = ReplaceChar(canonical, '-', '_');
    const std::string dash_lang = ReplaceChar(canonical, '_', '-');
    const std::string symbol = "tree_sitter_" + sym_lang;

    std::vector<std::string> candidates;
    if (const char* env_dir = std::getenv("ORGNESS_TS_GRAMMAR_DIR");
        env_dir && env_dir[0] != '\0') {
      candidates.push_back(std::string(env_dir) + "/" + sym_lang + ".so");
    }
    if (const char* home = std::getenv("HOME"); home && home[0] != '\0') {
      candidates.push_back(std::string(home) + "/.local/lib/tree_sitter/" +
                           sym_lang + ".so");
    }
    candidates.push_back("/usr/local/lib/tree_sitter/" + sym_lang + ".so");
    candidates.push_back("/usr/lib/tree_sitter/" + sym_lang + ".so");
    candidates.push_back("libtree-sitter-" + dash_lang + ".so");
    if (sym_lang != dash_lang) {
      candidates.push_back("libtree-sitter-" + sym_lang + ".so");
    }

    using LangFn = const TSLanguage* (*)();
    for (const auto& path : candidates) {
      void* handle = ::dlopen(path.c_str(), RTLD_LAZY | RTLD_LOCAL);
      if (!handle) {
        continue;
      }
      void* raw_sym = ::dlsym(handle, symbol.c_str());
      if (!raw_sym) {
        ::dlclose(handle);
        continue;
      }
      auto fn = reinterpret_cast<LangFn>(raw_sym);
      const TSLanguage* lang = fn();
      if (!lang) {
        ::dlclose(handle);
        continue;
      }
      TSParser* probe = ts_parser_new();
      const bool compatible = probe && ts_parser_set_language(probe, lang);
      if (probe) ts_parser_delete(probe);
      if (!compatible) {
        ::dlclose(handle);
        continue;
      }
      entry->dl_handle = handle;
      entry->language = lang;
      break;
    }

    if (entry->language) {
      if (auto disk_q = LoadDiskQuery(sym_lang)) {
        entry->query = CompileQuery(entry->language, *disk_q);
        entry->query_from_disk = (entry->query != nullptr);
      }
      if (!entry->query) {
        entry->query = CompileQuery(entry->language, BuiltinQuery(sym_lang));
      }
    }
  }

  const LoadedGrammar& ref = *entry;
  cache.emplace(canonical, std::move(entry));
  return ref;
}

}  // namespace

std::string CanonicalLanguageName(std::string_view lang) {
  const std::string low = ToLowerAscii(lang);
  if (low == "sh" || low == "shell" || low == "zsh" || low == "shell-script") {
    return "bash";
  }
  if (low == "h") return "c";
  if (low == "c++" || low == "cc" || low == "cxx" || low == "hpp" ||
      low == "hh" || low == "hxx") {
    return "cpp";
  }
  if (low == "htm") return "html";
  if (low == "js" || low == "mjs" || low == "cjs" || low == "jsx") {
    return "javascript";
  }
  if (low == "jsonc") return "json";
  if (low == "md" || low == "gfm") return "markdown";
  if (low == "rs") return "rust";
  if (low == "ts" || low == "mts" || low == "cts") return "typescript";
  if (low == "py" || low == "python3") return "python";
  if (low == "yml") return "yaml";
  if (low == "emacs-lisp" || low == "elisp") return "elisp";
  if (low == "golang") return "go";
  return ReplaceChar(low, '-', '_');
}

CodeLanguageStatus ProbeCodeLanguage(std::string_view lang) {
  CodeLanguageStatus st;
  st.canonical = CanonicalLanguageName(lang);
  const LoadedGrammar& g = GetOrLoadGrammar(st.canonical);
  st.loaded = (g.language != nullptr);
  st.has_query = (g.query != nullptr);
  st.query_from_disk = g.query_from_disk;
  return st;
}

namespace {

// Content-addressed bounded LRU cache for sub-language syntax highlighting.
// Keys are (canonical_lang, block_text); values store 0-based relative spans
// that are shifted by start_byte on lookup.
class CodeHighlightCache {
 public:
  static constexpr size_t kMaxEntries = 512;
  static constexpr size_t kMaxTotalBytes = 2u * 1024u * 1024u;
  static constexpr size_t kMaxSingleBlockBytes = 64u * 1024u;

  bool LookupAndAppend(std::string_view lang,
                       std::string_view code,
                       uint32_t base_offset,
                       std::vector<HighlightSpan>& out) {
    const std::lock_guard<std::mutex> lock(mu_);
    const auto it = index_.find(KeyView{lang, code});
    if (it == index_.end()) {
      return false;
    }
    lru_.splice(lru_.begin(), lru_, it->second);
    const auto& spans = it->second->spans;
    out.reserve(out.size() + spans.size());
    for (const auto& s : spans) {
      out.push_back({base_offset + s.start_byte, base_offset + s.end_byte,
                     s.kind});
    }
    return true;
  }

  void Insert(std::string_view lang,
              std::string_view code,
              std::vector<HighlightSpan> rel_spans) {
    if (code.size() > kMaxSingleBlockBytes) {
      return;
    }
    const size_t approx_bytes =
        lang.size() + code.size() + rel_spans.size() * sizeof(HighlightSpan);
    if (approx_bytes > kMaxTotalBytes) {
      return;
    }
    const std::lock_guard<std::mutex> lock(mu_);
    if (const auto it = index_.find(KeyView{lang, code}); it != index_.end()) {
      total_bytes_ -= it->second->approx_bytes;
      it->second->spans = std::move(rel_spans);
      it->second->approx_bytes = approx_bytes;
      total_bytes_ += approx_bytes;
      lru_.splice(lru_.begin(), lru_, it->second);
    } else {
      lru_.emplace_front(Entry{std::string(lang), std::string(code),
                               std::move(rel_spans), approx_bytes});
      const auto node_it = lru_.begin();
      index_.emplace(KeyView{node_it->lang, node_it->code}, node_it);
      total_bytes_ += approx_bytes;
    }
    while (lru_.size() > kMaxEntries || total_bytes_ > kMaxTotalBytes) {
      const auto& victim = lru_.back();
      index_.erase(KeyView{victim.lang, victim.code});
      total_bytes_ -= victim.approx_bytes;
      lru_.pop_back();
    }
  }

 private:
  struct Entry {
    std::string lang;
    std::string code;
    std::vector<HighlightSpan> spans;
    size_t approx_bytes = 0;
  };

  struct KeyView {
    std::string_view lang;
    std::string_view code;

    bool operator==(const KeyView& other) const noexcept = default;
  };

  struct KeyViewHash {
    size_t operator()(const KeyView& k) const noexcept {
      const size_t h1 = std::hash<std::string_view>{}(k.lang);
      const size_t h2 = std::hash<std::string_view>{}(k.code);
      return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
    }
  };

  std::mutex mu_;
  std::list<Entry> lru_;
  std::unordered_map<KeyView, std::list<Entry>::iterator, KeyViewHash> index_;
  size_t total_bytes_ = 0;
};

CodeHighlightCache& GlobalHighlightCache() {
  static CodeHighlightCache cache;
  return cache;
}

}  // namespace

void HighlightCodeRange(std::string_view lang,
                        const OrgSnapshot& snap,
                        int content_start_line,
                        int content_end_line,
                        std::vector<HighlightSpan>& out) {
  if (lang.empty() || content_start_line < 0 ||
      content_end_line < content_start_line ||
      content_start_line >= snap.LineCount()) {
    return;
  }
  const int last_line = std::min(snap.LineCount() - 1, content_end_line);
  const uint32_t start_byte =
      snap.line_starts[static_cast<size_t>(content_start_line)];
  const uint32_t end_byte = snap.line_ends[static_cast<size_t>(last_line)];
  if (end_byte <= start_byte) {
    return;
  }

  const std::string canonical = CanonicalLanguageName(lang);
  const LoadedGrammar& grammar = GetOrLoadGrammar(canonical);
  if (!grammar.language) {
    return;
  }

  const std::string_view code =
      std::string_view(snap.source).substr(start_byte, end_byte - start_byte);
  auto& cache = GlobalHighlightCache();
  if (cache.LookupAndAppend(canonical, code, start_byte, out)) {
    return;
  }

  struct ThreadResources {
    TSParser* parser = ts_parser_new();
    TSQueryCursor* cursor = ts_query_cursor_new();
    ~ThreadResources() {
      if (cursor) ts_query_cursor_delete(cursor);
      if (parser) ts_parser_delete(parser);
    }
  };
  thread_local ThreadResources res;
  TSParser* parser = res.parser;
  if (!parser || !ts_parser_set_language(parser, grammar.language)) {
    return;
  }

  const uint32_t code_len = static_cast<uint32_t>(code.size());
  TSTree* tree = ts_parser_parse_string(parser, nullptr, code.data(), code_len);
  if (!tree) {
    return;
  }

  std::vector<HighlightSpan> rel_spans;
  const TSNode root = ts_tree_root_node(tree);
  if (!grammar.query) {
    HighlightLeavesHeuristic(root, 0, code_len, rel_spans);
  } else if (res.cursor) {
    ts_query_cursor_set_byte_range(res.cursor, 0, code_len);
    ts_query_cursor_exec(res.cursor, grammar.query, root);

    TSQueryMatch match{};
    uint32_t capture_idx = 0;
    while (ts_query_cursor_next_capture(res.cursor, &match, &capture_idx)) {
      if (!EvaluatePredicates(grammar.query, match, code)) {
        continue;
      }
      const TSQueryCapture& cap = match.captures[capture_idx];
      uint32_t name_len = 0;
      const char* name_ptr =
          ts_query_capture_name_for_id(grammar.query, cap.index, &name_len);
      if (!name_ptr) {
        continue;
      }
      const auto kind = MapCaptureName(std::string_view(name_ptr, name_len));
      if (!kind.has_value()) {
        continue;
      }
      const uint32_t a = std::min(code_len, ts_node_start_byte(cap.node));
      const uint32_t b = std::min(code_len, ts_node_end_byte(cap.node));
      if (b > a) {
        rel_spans.push_back({a, b, *kind});
      }
    }
  }
  ts_tree_delete(tree);

  out.reserve(out.size() + rel_spans.size());
  for (const auto& s : rel_spans) {
    out.push_back({start_byte + s.start_byte, start_byte + s.end_byte, s.kind});
  }
  cache.Insert(canonical, code, std::move(rel_spans));
}

}  // namespace ftxui_org
