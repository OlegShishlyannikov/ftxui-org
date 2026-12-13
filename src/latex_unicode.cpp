#include "ftxui-org/latex_unicode.hpp"

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ftxui-kitty/screen/string.hpp"

namespace ftxui_org {

namespace {

constexpr int kMaxParseDepth = 32;

int DisplayWidth(std::string_view s) {
  if (s.empty()) {
    return 0;
  }
  return std::max(0, ftxui::string_width(std::string(s)));
}

std::string RepeatGlyph(std::string_view glyph, int count) {
  if (count <= 0) {
    return {};
  }
  std::string out;
  out.reserve(glyph.size() * static_cast<size_t>(count));
  for (int i = 0; i < count; ++i) {
    out.append(glyph);
  }
  return out;
}

std::string PadCenter(std::string_view s, int cur_w, int target_w) {
  if (cur_w >= target_w) {
    return std::string(s);
  }
  const int left = (target_w - cur_w) / 2;
  const int right = target_w - cur_w - left;
  return std::string(static_cast<size_t>(left), ' ') + std::string(s) +
         std::string(static_cast<size_t>(right), ' ');
}

std::string PadRight(std::string_view s, int cur_w, int target_w) {
  if (cur_w >= target_w) {
    return std::string(s);
  }
  return std::string(s) + std::string(static_cast<size_t>(target_w - cur_w), ' ');
}

size_t Utf8CharLen(std::string_view s, size_t i) {
  const unsigned char b0 = static_cast<unsigned char>(s[i]);
  size_t len = 1;
  if ((b0 & 0xE0) == 0xC0) len = 2;
  else if ((b0 & 0xF0) == 0xE0) len = 3;
  else if ((b0 & 0xF8) == 0xF0) len = 4;
  return std::min(len, s.size() - i);
}

std::optional<std::string_view> MapScriptChar(std::string_view cp, bool super) {
  static const std::unordered_map<std::string_view, std::string_view> kSup = {
      {"0", "⁰"}, {"1", "¹"}, {"2", "²"}, {"3", "³"}, {"4", "⁴"}, {"5", "⁵"},
      {"6", "⁶"}, {"7", "⁷"}, {"8", "⁸"}, {"9", "⁹"}, {"+", "⁺"}, {"-", "⁻"},
      {"−", "⁻"}, {"=", "⁼"}, {"(", "⁽"}, {")", "⁾"}, {"'", "′"}, {"′", "′"},
      {" ", " "}, {"a", "ᵃ"}, {"b", "ᵇ"}, {"c", "ᶜ"}, {"d", "ᵈ"}, {"e", "ᵉ"},
      {"f", "ᶠ"}, {"g", "ᵍ"}, {"h", "ʰ"}, {"i", "ⁱ"}, {"j", "ʲ"}, {"k", "ᵏ"},
      {"l", "ˡ"}, {"m", "ᵐ"}, {"n", "ⁿ"}, {"o", "ᵒ"}, {"p", "ᵖ"}, {"r", "ʳ"},
      {"s", "ˢ"}, {"t", "ᵗ"}, {"u", "ᵘ"}, {"v", "ᵛ"}, {"w", "ʷ"}, {"x", "ˣ"},
      {"y", "ʸ"}, {"z", "ᶻ"}, {"A", "ᴬ"}, {"B", "ᴮ"}, {"D", "ᴰ"}, {"E", "ᴱ"},
      {"G", "ᴳ"}, {"H", "ᴴ"}, {"I", "ᴵ"}, {"J", "ᴶ"}, {"K", "ᴷ"}, {"L", "ᴸ"},
      {"M", "ᴹ"}, {"N", "ᴺ"}, {"O", "ᴼ"}, {"P", "ᴾ"}, {"R", "ᴿ"}, {"T", "ᵀ"},
      {"U", "ᵁ"}, {"V", "ⱽ"}, {"W", "ᵂ"}, {"α", "ᵅ"}, {"β", "ᵝ"}, {"γ", "ᵞ"},
      {"δ", "ᵟ"}, {"θ", "ᶿ"}, {"ι", "ᶥ"}, {"φ", "ᵠ"}, {"ϕ", "ᵠ"}, {"χ", "ᵡ"},
      {"⁰", "⁰"}, {"¹", "¹"}, {"²", "²"}, {"³", "³"}, {"⁴", "⁴"}, {"⁵", "⁵"},
      {"⁶", "⁶"}, {"⁷", "⁷"}, {"⁸", "⁸"}, {"⁹", "⁹"}, {"⁺", "⁺"}, {"⁻", "⁻"},
      {"ⁿ", "ⁿ"}, {"ᵢ", "ⁱ"},
  };
  static const std::unordered_map<std::string_view, std::string_view> kSub = {
      {"0", "₀"}, {"1", "₁"}, {"2", "₂"}, {"3", "₃"}, {"4", "₄"}, {"5", "₅"},
      {"6", "₆"}, {"7", "₇"}, {"8", "₈"}, {"9", "₉"}, {"+", "₊"}, {"-", "₋"},
      {"−", "₋"}, {"=", "₌"}, {"(", "₍"}, {")", "₎"}, {" ", " "}, {"a", "ₐ"},
      {"e", "ₑ"}, {"h", "ₕ"}, {"i", "ᵢ"}, {"j", "ⱼ"}, {"k", "ₖ"}, {"l", "ₗ"},
      {"m", "ₘ"}, {"n", "ₙ"}, {"o", "ₒ"}, {"p", "ₚ"}, {"r", "ᵣ"}, {"s", "ₛ"},
      {"t", "ₜ"}, {"u", "ᵤ"}, {"v", "ᵥ"}, {"x", "ₓ"}, {"β", "ᵦ"}, {"γ", "ᵧ"},
      {"ρ", "ᵨ"}, {"φ", "ᵩ"}, {"ϕ", "ᵩ"}, {"χ", "ᵪ"},
  };
  const auto& table = super ? kSup : kSub;
  const auto it = table.find(cp);
  if (it == table.end()) {
    return std::nullopt;
  }
  return it->second;
}

std::optional<std::string> TryConvertScript(std::string_view s, bool super) {
  if (s.empty()) {
    return std::string{};
  }
  std::string out;
  out.reserve(s.size() * 2);
  size_t i = 0;
  while (i < s.size()) {
    const size_t len = Utf8CharLen(s, i);
    const auto mapped = MapScriptChar(s.substr(i, len), super);
    if (!mapped.has_value()) {
      return std::nullopt;
    }
    out.append(*mapped);
    i += len;
  }
  return out;
}

std::string MapBlackboardBold(std::string_view s) {
  static const std::unordered_map<char, std::string_view> kBb = {
      {'C', "ℂ"}, {'H', "ℍ"}, {'N', "ℕ"}, {'P', "ℙ"}, {'Q', "ℚ"},
      {'R', "ℝ"}, {'Z', "ℤ"}, {'E', "𝔼"}, {'F', "𝔽"}, {'1', "𝟙"},
  };
  std::string out;
  for (char c : s) {
    if (const auto it = kBb.find(c); it != kBb.end()) {
      out.append(it->second);
    } else {
      out.push_back(c);
    }
  }
  return out;
}

std::string ApplyCombiningAccent(std::string_view base,
                                 std::string_view comb) {
  if (base.empty()) {
    return {};
  }
  const size_t len = Utf8CharLen(base, 0);
  std::string out(base.substr(0, len));
  out.append(comb);
  out.append(base.substr(len));
  return out;
}

struct SymbolInfo {
  std::string_view glyph;
  bool spaced = false;
  bool big_op = false;
  bool expect_operand = false;
};

std::optional<SymbolInfo> LookupCommand(std::string_view cmd) {
  static const std::unordered_map<std::string_view, SymbolInfo> kSyms = {
      // Lowercase Greek.
      {"alpha", {"α"}}, {"beta", {"β"}}, {"gamma", {"γ"}}, {"delta", {"δ"}},
      {"epsilon", {"ϵ"}}, {"varepsilon", {"ε"}}, {"zeta", {"ζ"}}, {"eta", {"η"}},
      {"theta", {"θ"}}, {"vartheta", {"ϑ"}}, {"iota", {"ι"}}, {"kappa", {"κ"}},
      {"lambda", {"λ"}}, {"mu", {"μ"}}, {"nu", {"ν"}}, {"xi", {"ξ"}},
      {"omicron", {"ο"}}, {"pi", {"π"}}, {"varpi", {"ϖ"}}, {"rho", {"ρ"}},
      {"varrho", {"ϱ"}}, {"sigma", {"σ"}}, {"varsigma", {"ς"}}, {"tau", {"τ"}},
      {"upsilon", {"υ"}}, {"phi", {"ϕ"}}, {"varphi", {"φ"}}, {"chi", {"χ"}},
      {"psi", {"ψ"}}, {"omega", {"ω"}},
      // Uppercase Greek.
      {"Gamma", {"Γ"}}, {"Delta", {"Δ"}}, {"Theta", {"Θ"}}, {"Lambda", {"Λ"}},
      {"Xi", {"Ξ"}}, {"Pi", {"Π"}}, {"Sigma", {"Σ"}}, {"Upsilon", {"Υ"}},
      {"Phi", {"Φ"}}, {"Psi", {"Ψ"}}, {"Omega", {"Ω"}},
      // Constants and misc symbols.
      {"infty", {"∞"}}, {"partial", {"∂"}}, {"nabla", {"∇"}}, {"hbar", {"ℏ"}},
      {"ell", {"ℓ"}}, {"wp", {"℘"}}, {"Re", {"ℜ"}}, {"Im", {"ℑ"}},
      {"aleph", {"ℵ"}}, {"emptyset", {"∅"}}, {"varnothing", {"∅"}},
      {"forall", {"∀", false, false, true}}, {"exists", {"∃", false, false, true}},
      {"nexists", {"∄", false, false, true}}, {"neg", {"¬", false, false, true}},
      {"lnot", {"¬", false, false, true}}, {"angle", {"∠"}}, {"degree", {"°"}},
      {"circ", {"∘", true, false, true}}, {"bullet", {"•", true, false, true}},
      {"dots", {"…"}}, {"ldots", {"…"}}, {"cdots", {"⋯"}}, {"vdots", {"⋮"}},
      {"ddots", {"⋱"}}, {"prime", {"′"}}, {"top", {"⊤"}}, {"bot", {"⊥"}},
      {"perp", {"⊥", true, false, true}}, {"parallel", {"∥", true, false, true}},
      {"dagger", {"†"}}, {"ddagger", {"‡"}}, {"star", {"⋆", true, false, true}},
      {"ast", {"∗", true, false, true}}, {"checkmark", {"✓"}}, {"square", {"□"}},
      {"blacksquare", {"■"}}, {"triangle", {"△"}},
      // Big operators.
      {"int", {"∫", false, true, true}}, {"iint", {"∬", false, true, true}},
      {"iiint", {"∭", false, true, true}}, {"oint", {"∮", false, true, true}},
      {"sum", {"∑", false, true, true}}, {"prod", {"∏", false, true, true}},
      {"coprod", {"∐", false, true, true}}, {"bigcup", {"⋃", false, true, true}},
      {"bigcap", {"⋂", false, true, true}}, {"bigoplus", {"⨁", false, true, true}},
      {"bigotimes", {"⨂", false, true, true}}, {"bigvee", {"⋁", false, true, true}},
      {"bigwedge", {"⋀", false, true, true}}, {"lim", {"lim", false, true, true}},
      {"limsup", {"lim sup", false, true, true}},
      {"liminf", {"lim inf", false, true, true}},
      {"sup", {"sup", false, true, true}}, {"inf", {"inf", false, true, true}},
      {"max", {"max", false, true, true}}, {"min", {"min", false, true, true}},
      {"argmax", {"arg max", false, true, true}},
      {"argmin", {"arg min", false, true, true}},
      // Binary operators & arithmetic.
      {"pm", {"±", true, false, true}}, {"mp", {"∓", true, false, true}},
      {"times", {"×", true, false, true}}, {"div", {"÷", true, false, true}},
      {"cdot", {"·", true, false, true}}, {"oplus", {"⊕", true, false, true}},
      {"ominus", {"⊖", true, false, true}}, {"otimes", {"⊗", true, false, true}},
      {"odot", {"⊙", true, false, true}}, {"setminus", {"∖", true, false, true}},
      {"cup", {"∪", true, false, true}}, {"cap", {"∩", true, false, true}},
      {"lor", {"∨", true, false, true}}, {"vee", {"∨", true, false, true}},
      {"land", {"∧", true, false, true}}, {"wedge", {"∧", true, false, true}},
      {"bmod", {"mod", true, false, true}}, {"mod", {"mod", true, false, true}},
      // Relations.
      {"le", {"≤", true, false, true}}, {"leq", {"≤", true, false, true}},
      {"leqslant", {"≤", true, false, true}}, {"ge", {"≥", true, false, true}},
      {"geq", {"≥", true, false, true}}, {"geqslant", {"≥", true, false, true}},
      {"ne", {"≠", true, false, true}}, {"neq", {"≠", true, false, true}},
      {"ll", {"≪", true, false, true}}, {"gg", {"≫", true, false, true}},
      {"approx", {"≈", true, false, true}}, {"equiv", {"≡", true, false, true}},
      {"not", {"¬", false, false, true}}, {"sim", {"∼", true, false, true}},
      {"simeq", {"≃", true, false, true}}, {"cong", {"≅", true, false, true}},
      {"propto", {"∝", true, false, true}}, {"doteq", {"≐", true, false, true}},
      {"triangleq", {"≜", true, false, true}}, {"coloneqq", {"≔", true, false, true}},
      {"eqqcolon", {"≕", true, false, true}}, {"in", {"∈", true, false, true}},
      {"notin", {"∉", true, false, true}}, {"ni", {"∋", true, false, true}},
      {"subset", {"⊂", true, false, true}}, {"supset", {"⊃", true, false, true}},
      {"subseteq", {"⊆", true, false, true}}, {"supseteq", {"⊇", true, false, true}},
      {"nsubseteq", {"⊈", true, false, true}}, {"mid", {"∣", true, false, true}},
      {"nmid", {"∤", true, false, true}}, {"vdash", {"⊢", true, false, true}},
      {"models", {"⊨", true, false, true}}, {"therefore", {"∴", true, false, true}},
      {"because", {"∵", true, false, true}},
      // Arrows.
      {"to", {"→", true, false, true}}, {"rightarrow", {"→", true, false, true}},
      {"longrightarrow", {"⟶", true, false, true}},
      {"leftarrow", {"←", true, false, true}},
      {"gets", {"←", true, false, true}},
      {"longleftarrow", {"⟵", true, false, true}},
      {"leftrightarrow", {"↔", true, false, true}},
      {"longleftrightarrow", {"⟷", true, false, true}},
      {"Rightarrow", {"⇒", true, false, true}},
      {"implies", {"⇒", true, false, true}},
      {"Longrightarrow", {"⟹", true, false, true}},
      {"Leftarrow", {"⇐", true, false, true}},
      {"Longleftarrow", {"⟸", true, false, true}},
      {"Leftrightarrow", {"⇔", true, false, true}},
      {"iff", {"⇔", true, false, true}},
      {"Longleftrightarrow", {"⟺", true, false, true}},
      {"mapsto", {"↦", true, false, true}},
      {"longmapsto", {"⟼", true, false, true}},
      {"uparrow", {"↑"}}, {"downarrow", {"↓"}}, {"updownarrow", {"↕"}},
      {"Uparrow", {"⇑"}}, {"Downarrow", {"⇓"}},
      {"nearrow", {"↗"}}, {"searrow", {"↘"}},
      // Delimiters.
      {"langle", {"⟨", false, false, true}}, {"rangle", {"⟩"}},
      {"lfloor", {"⌊", false, false, true}}, {"rfloor", {"⌋"}},
      {"lceil", {"⌈", false, false, true}}, {"rceil", {"⌉"}},
      {"lvert", {"|", false, false, true}}, {"rvert", {"|"}},
      {"lVert", {"‖", false, false, true}}, {"rVert", {"‖"}},
      {"Vert", {"‖"}}, {"vert", {"|"}}, {"backslash", {"\\"}},
      // Standard named functions.
      {"sin", {"sin"}}, {"cos", {"cos"}}, {"tan", {"tan"}}, {"cot", {"cot"}},
      {"sec", {"sec"}}, {"csc", {"csc"}}, {"arcsin", {"arcsin"}},
      {"arccos", {"arccos"}}, {"arctan", {"arctan"}}, {"sinh", {"sinh"}},
      {"cosh", {"cosh"}}, {"tanh", {"tanh"}}, {"log", {"log"}}, {"ln", {"ln"}},
      {"exp", {"exp"}}, {"det", {"det"}}, {"dim", {"dim"}}, {"ker", {"ker"}},
      {"hom", {"hom"}}, {"deg", {"deg"}}, {"gcd", {"gcd"}}, {"lcm", {"lcm"}},
      {"Pr", {"Pr"}}, {"arg", {"arg"}}, {"rank", {"rank"}}, {"tr", {"tr"}},
      // Escaped single-char commands.
      {"{", {"{", false, false, true}}, {"}", {"}"}}, {"%", {"%"}},
      {"$", {"$"}}, {"_", {"_"}}, {"&", {"&"}}, {"#", {"#"}},
      {" ", {" ", false, false, true}}, {",", {" ", false, false, true}},
      {":", {" ", false, false, true}}, {";", {" ", false, false, true}},
      {"!", {""}}, {"quad", {"  ", false, false, true}},
      {"qquad", {"    ", false, false, true}},
      {"limits", {""}}, {"nolimits", {""}}, {"displaystyle", {""}},
      {"textstyle", {""}}, {"scriptstyle", {""}}, {"nonumber", {""}},
      {"notag", {""}}, {"big", {""}}, {"Big", {""}}, {"bigg", {""}},
      {"Bigg", {""}}, {"bigl", {""}}, {"bigr", {""}}, {"Bigl", {""}},
      {"Bigr", {""}}, {"biggl", {""}}, {"biggr", {""}}, {"Biggl", {""}},
      {"Biggr", {""}}, {"middle", {""}},
  };
  const auto it = kSyms.find(cmd);
  if (it == kSyms.end()) {
    return std::nullopt;
  }
  return it->second;
}

struct MathBox {
  std::vector<std::string> lines;
  int width = 0;
  int baseline = 0;
  bool big_op = false;
  bool expect_operand = false;
  bool is_space = false;

  static MathBox Empty() { return {{""}, 0, 0, false, false, false}; }

  static MathBox Text(std::string s,
                      bool is_big = false,
                      bool expect_op = false,
                      bool space = false) {
    const int w = DisplayWidth(s);
    return {{std::move(s)}, w, 0, is_big, expect_op, space};
  }

  bool IsSingleLine() const { return lines.size() <= 1; }
  bool IsEmpty() const { return width == 0 && lines.size() <= 1; }
};

MathBox HConcat(const std::vector<MathBox>& parts) {
  int max_above = 0;
  int max_below = 0;
  int total_w = 0;
  bool any = false;
  for (const auto& p : parts) {
    if (p.IsEmpty()) {
      continue;
    }
    any = true;
    const int above = p.baseline;
    const int below = static_cast<int>(p.lines.size()) - 1 - p.baseline;
    max_above = std::max(max_above, above);
    max_below = std::max(max_below, below);
    total_w += p.width;
  }
  if (!any) {
    return MathBox::Empty();
  }
  const int height = max_above + 1 + max_below;
  MathBox out;
  out.lines.resize(static_cast<size_t>(height));
  out.width = total_w;
  out.baseline = max_above;
  for (const auto& p : parts) {
    if (p.IsEmpty()) {
      continue;
    }
    const int top_pad = max_above - p.baseline;
    const std::string blank(static_cast<size_t>(p.width), ' ');
    for (int r = 0; r < height; ++r) {
      const int pr = r - top_pad;
      if (pr >= 0 && pr < static_cast<int>(p.lines.size())) {
        out.lines[static_cast<size_t>(r)].append(p.lines[static_cast<size_t>(pr)]);
      } else {
        out.lines[static_cast<size_t>(r)].append(blank);
      }
    }
  }
  return out;
}

MathBox VStackCentered(const std::optional<MathBox>& top,
                       const MathBox& mid,
                       const std::optional<MathBox>& bot) {
  int w = mid.width;
  if (top) w = std::max(w, top->width);
  if (bot) w = std::max(w, bot->width);
  MathBox out;
  out.width = w;
  auto push_box = [&](const MathBox& b) {
    for (const auto& ln : b.lines) {
      out.lines.push_back(PadCenter(ln, b.width, w));
    }
  };
  if (top) {
    push_box(*top);
  }
  out.baseline = static_cast<int>(out.lines.size()) + mid.baseline;
  push_box(mid);
  if (bot) {
    push_box(*bot);
  }
  return out;
}

MathBox WrapDelimiters(const MathBox& body,
                       std::string_view open_ch,
                       std::string_view close_ch) {
  const int h = std::max(1, static_cast<int>(body.lines.size()));
  if (h == 1) {
    return HConcat({MathBox::Text(std::string(open_ch)), body,
                    MathBox::Text(std::string(close_ch))});
  }
  auto make_col = [&](std::string_view delim) -> MathBox {
    if (delim.empty()) {
      return MathBox::Empty();
    }
    std::string_view top = delim;
    std::string_view mid = delim;
    std::string_view cen = delim;
    std::string_view bot = delim;
    if (delim == "(") {
      top = "⎛"; mid = "⎜"; cen = "⎜"; bot = "⎝";
    } else if (delim == ")") {
      top = "⎞"; mid = "⎟"; cen = "⎟"; bot = "⎠";
    } else if (delim == "[") {
      top = "⎡"; mid = "⎢"; cen = "⎢"; bot = "⎣";
    } else if (delim == "]") {
      top = "⎤"; mid = "⎥"; cen = "⎥"; bot = "⎦";
    } else if (delim == "{") {
      top = "⎧"; mid = "⎪"; cen = (h >= 3 ? "⎨" : "⎧"); bot = "⎩";
    } else if (delim == "}") {
      top = "⎫"; mid = "⎪"; cen = (h >= 3 ? "⎬" : "⎫"); bot = "⎭";
    }
    MathBox col;
    col.width = DisplayWidth(top);
    col.baseline = body.baseline;
    const int center_row = h / 2;
    for (int r = 0; r < h; ++r) {
      std::string_view g = mid;
      if (r == 0) g = top;
      else if (r == h - 1) g = bot;
      else if (r == center_row) g = cen;
      col.lines.push_back(std::string(g));
    }
    return col;
  };
  return HConcat({make_col(open_ch), body, make_col(close_ch)});
}

bool NeedsInlineParens(std::string_view s) {
  int depth = 0;
  for (size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (c == '(' || c == '[' || c == '{') {
      ++depth;
    } else if (c == ')' || c == ']' || c == '}') {
      depth = std::max(0, depth - 1);
    } else if (depth == 0 && (c == ' ' || c == '+' || c == '/' ||
                              (c == '-' && i > 0))) {
      return true;
    }
  }
  return false;
}

std::string MaybeParen(std::string s) {
  if (NeedsInlineParens(s)) {
    return "(" + s + ")";
  }
  return s;
}

class LatexParser {
 public:
  LatexParser(std::string_view src, bool display)
      : src_(src), display_(display) {}

  MathBox Parse() { return ParseSequence(0, "", true); }

 private:
  void SkipSpaces() {
    while (pos_ < src_.size() &&
           (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r' ||
            src_[pos_] == '\n')) {
      ++pos_;
    }
  }

  bool StartsWith(std::string_view tok) const {
    return src_.substr(pos_).starts_with(tok);
  }

  std::string_view ReadCommandName() {
    // Assumes src_[pos_] == '\\'.
    ++pos_;
    if (pos_ >= src_.size()) {
      return {};
    }
    const size_t start = pos_;
    if (std::isalpha(static_cast<unsigned char>(src_[pos_]))) {
      while (pos_ < src_.size() &&
             std::isalpha(static_cast<unsigned char>(src_[pos_]))) {
        ++pos_;
      }
      return src_.substr(start, pos_ - start);
    }
    ++pos_;
    return src_.substr(start, 1);
  }

  std::string_view ReadRawBraced() {
    SkipSpaces();
    if (pos_ >= src_.size() || src_[pos_] != '{') {
      return {};
    }
    ++pos_;
    const size_t start = pos_;
    int depth = 1;
    while (pos_ < src_.size() && depth > 0) {
      if (src_[pos_] == '\\' && pos_ + 1 < src_.size()) {
        pos_ += 2;
        continue;
      }
      if (src_[pos_] == '{') {
        ++depth;
      } else if (src_[pos_] == '}') {
        --depth;
        if (depth == 0) {
          const std::string_view inner = src_.substr(start, pos_ - start);
          ++pos_;
          return inner;
        }
      }
      ++pos_;
    }
    return src_.substr(start);
  }

  std::optional<std::string_view> TryReadRawBracket() {
    SkipSpaces();
    if (pos_ >= src_.size() || src_[pos_] != '[') {
      return std::nullopt;
    }
    ++pos_;
    const size_t start = pos_;
    int depth = 1;
    while (pos_ < src_.size() && depth > 0) {
      if (src_[pos_] == '\\' && pos_ + 1 < src_.size()) {
        pos_ += 2;
        continue;
      }
      if (src_[pos_] == '[') {
        ++depth;
      } else if (src_[pos_] == ']') {
        --depth;
        if (depth == 0) {
          const std::string_view inner = src_.substr(start, pos_ - start);
          ++pos_;
          return inner;
        }
      }
      ++pos_;
    }
    return src_.substr(start);
  }

  MathBox ParseArg(int depth, bool arg_display, bool arg_compact = false) {
    SkipSpaces();
    if (pos_ >= src_.size() || depth >= kMaxParseDepth) {
      return MathBox::Empty();
    }
    const bool saved_disp = display_;
    const bool saved_compact = compact_;
    display_ = arg_display;
    compact_ = arg_compact;
    MathBox res = MathBox::Empty();
    if (src_[pos_] == '{') {
      ++pos_;
      res = ParseSequence(depth + 1, "}", true);
    } else {
      res = ParseAtom(depth + 1, true);
    }
    display_ = saved_disp;
    compact_ = saved_compact;
    return res;
  }

  static void AppendSpaceIfNeeded(std::vector<MathBox>& parts) {
    if (!parts.empty() && !parts.back().is_space) {
      parts.push_back(MathBox::Text(" ", false, true, true));
    }
  }

  static void TrimTrailingSpaces(std::vector<MathBox>& parts) {
    while (!parts.empty() && parts.back().is_space) {
      parts.pop_back();
    }
  }

  MathBox ParseEnvironment(std::string_view env, int depth) {
    const std::string end_marker = "\\end{" + std::string(env) + "}";
    const size_t body_start = pos_;
    int nesting = 1;
    size_t body_end = src_.size();
    while (pos_ < src_.size() && nesting > 0) {
      if (StartsWith("\\begin{")) {
        pos_ += 7;
        const size_t close = src_.find('}', pos_);
        if (close != std::string_view::npos) {
          if (src_.substr(pos_, close - pos_) == env) {
            ++nesting;
          }
          pos_ = close + 1;
          continue;
        }
      }
      if (StartsWith(end_marker)) {
        --nesting;
        if (nesting == 0) {
          body_end = pos_;
          pos_ += end_marker.size();
          break;
        }
        pos_ += end_marker.size();
        continue;
      }
      ++pos_;
    }

    const std::string_view body = src_.substr(body_start, body_end - body_start);
    std::vector<std::vector<std::string_view>> raw_rows;
    raw_rows.emplace_back();
    size_t cell_start = 0;
    int brace_depth = 0;
    int env_depth = 0;
    for (size_t i = 0; i < body.size(); ++i) {
      if (body.substr(i).starts_with("\\begin{")) {
        ++env_depth;
        i += 6;
        continue;
      }
      if (body.substr(i).starts_with("\\end{")) {
        env_depth = std::max(0, env_depth - 1);
        i += 4;
        continue;
      }
      if (body[i] == '\\' && i + 1 < body.size()) {
        if (brace_depth == 0 && env_depth == 0 && body[i + 1] == '\\') {
          raw_rows.back().push_back(body.substr(cell_start, i - cell_start));
          raw_rows.emplace_back();
          i += 1;
          // Skip optional row spacing bracket such as \\[4pt].
          size_t k = i + 1;
          while (k < body.size() && (body[k] == ' ' || body[k] == '\t')) ++k;
          if (k < body.size() && body[k] == '[') {
            const size_t rb = body.find(']', k + 1);
            if (rb != std::string_view::npos) {
              i = rb;
            }
          }
          cell_start = i + 1;
          continue;
        }
        ++i;
        continue;
      }
      if (body[i] == '{') ++brace_depth;
      else if (body[i] == '}') brace_depth = std::max(0, brace_depth - 1);
      else if (body[i] == '&' && brace_depth == 0 && env_depth == 0) {
        raw_rows.back().push_back(body.substr(cell_start, i - cell_start));
        cell_start = i + 1;
      }
    }
    const std::string_view last_cell = body.substr(cell_start);
    if (!last_cell.empty() || raw_rows.back().size() > 0) {
      raw_rows.back().push_back(last_cell);
    }
    while (raw_rows.size() > 1 && raw_rows.back().size() == 1) {
      std::string_view t = raw_rows.back()[0];
      while (!t.empty() && std::isspace(static_cast<unsigned char>(t.front()))) {
        t.remove_prefix(1);
      }
      if (t.empty()) {
        raw_rows.pop_back();
      } else {
        break;
      }
    }

    std::vector<std::vector<MathBox>> grid;
    size_t max_cols = 0;
    for (const auto& r : raw_rows) {
      grid.emplace_back();
      for (std::string_view c : r) {
        LatexParser sub(c, display_);
        grid.back().push_back(sub.ParseSequence(depth + 1, "", true));
      }
      max_cols = std::max(max_cols, grid.back().size());
    }

    std::string_view open_d;
    std::string_view close_d;
    bool align_left = false;
    if (env == "pmatrix") { open_d = "("; close_d = ")"; }
    else if (env == "bmatrix") { open_d = "["; close_d = "]"; }
    else if (env == "Bmatrix") { open_d = "{"; close_d = "}"; }
    else if (env == "vmatrix") { open_d = "│"; close_d = "│"; }
    else if (env == "Vmatrix") { open_d = "‖"; close_d = "‖"; }
    else if (env == "cases") { open_d = "{"; close_d = ""; align_left = true; }
    else if (env.starts_with("align") || env.starts_with("gather")) {
      align_left = true;
    }

    if (!display_) {
      std::string flat(open_d);
      for (size_t r = 0; r < grid.size(); ++r) {
        if (r > 0) flat += "; ";
        for (size_t c = 0; c < grid[r].size(); ++c) {
          if (c > 0) flat += (align_left ? " " : ", ");
          if (!grid[r][c].lines.empty()) {
            flat += grid[r][c].lines[0];
          }
        }
      }
      flat += close_d;
      return MathBox::Text(std::move(flat));
    }

    std::vector<int> col_w(max_cols, 0);
    for (const auto& row : grid) {
      for (size_t c = 0; c < row.size(); ++c) {
        col_w[c] = std::max(col_w[c], row[c].width);
      }
    }
    const int col_gap = (env.starts_with("align")) ? 1 : 2;
    MathBox stacked;
    int total_w = 0;
    for (size_t c = 0; c < max_cols; ++c) {
      if (c > 0) total_w += col_gap;
      total_w += col_w[c];
    }
    stacked.width = total_w;
    for (const auto& row : grid) {
      std::vector<MathBox> padded;
      for (size_t c = 0; c < max_cols; ++c) {
        if (c > 0) {
          padded.push_back(MathBox::Text(std::string(static_cast<size_t>(col_gap), ' ')));
        }
        MathBox cell = (c < row.size()) ? row[c] : MathBox::Empty();
        MathBox fit;
        fit.width = col_w[c];
        fit.baseline = cell.baseline;
        for (const auto& ln : cell.lines) {
          fit.lines.push_back(align_left ? PadRight(ln, cell.width, col_w[c])
                                         : PadCenter(ln, cell.width, col_w[c]));
        }
        padded.push_back(std::move(fit));
      }
      MathBox joined = HConcat(padded);
      for (auto& ln : joined.lines) {
        stacked.lines.push_back(PadRight(ln, joined.width, total_w));
      }
    }
    if (stacked.lines.empty()) {
      return MathBox::Empty();
    }
    stacked.baseline = static_cast<int>(stacked.lines.size()) / 2;
    if (open_d.empty() && close_d.empty()) {
      return stacked;
    }
    return WrapDelimiters(stacked, open_d, close_d);
  }

  MathBox ParseAtom(int depth, bool expect_operand) {
    if (pos_ >= src_.size() || depth >= kMaxParseDepth) {
      return MathBox::Empty();
    }
    const char c = src_[pos_];
    if (c == '{') {
      ++pos_;
      return ParseSequence(depth + 1, "}", expect_operand);
    }
    if (c == '\\') {
      const std::string_view cmd = ReadCommandName();
      if (cmd.empty()) {
        return MathBox::Empty();
      }
      if (cmd == "frac" || cmd == "dfrac" || cmd == "tfrac" || cmd == "cfrac") {
        const bool sub_disp = display_ && (cmd != "tfrac");
        const MathBox num = ParseArg(depth + 1, sub_disp);
        const MathBox den = ParseArg(depth + 1, sub_disp);
        if (!sub_disp) {
          const std::string ns = num.lines.empty() ? "" : num.lines[0];
          const std::string ds = den.lines.empty() ? "" : den.lines[0];
          return MathBox::Text(MaybeParen(ns) + "/" + MaybeParen(ds));
        }
        const int bar_w = std::max(1, std::max(num.width, den.width));
        return VStackCentered(num, MathBox::Text(RepeatGlyph("─", bar_w)), den);
      }
      if (cmd == "binom" || cmd == "dbinom" || cmd == "tbinom") {
        const bool sub_disp = display_ && (cmd != "tbinom");
        const MathBox n = ParseArg(depth + 1, sub_disp);
        const MathBox k = ParseArg(depth + 1, sub_disp);
        if (!sub_disp) {
          const std::string ns = n.lines.empty() ? "" : n.lines[0];
          const std::string ks = k.lines.empty() ? "" : k.lines[0];
          return MathBox::Text("C(" + ns + ", " + ks + ")");
        }
        const int w = std::max(n.width, k.width);
        MathBox stacked;
        stacked.width = w;
        for (const auto& ln : n.lines) {
          stacked.lines.push_back(PadCenter(ln, n.width, w));
        }
        stacked.baseline = static_cast<int>(n.lines.size()) - 1;
        for (const auto& ln : k.lines) {
          stacked.lines.push_back(PadCenter(ln, k.width, w));
        }
        return WrapDelimiters(stacked, "(", ")");
      }
      if (cmd == "sqrt") {
        const auto deg_raw = TryReadRawBracket();
        const MathBox body = ParseArg(depth + 1, display_);
        std::string radical = "√";
        if (deg_raw.has_value()) {
          const std::string deg = RenderLatexInline(*deg_raw);
          if (deg == "3") {
            radical = "∛";
          } else if (deg == "4") {
            radical = "∜";
          } else if (const auto sup = TryConvertScript(deg, true)) {
            radical = *sup + "√";
          } else {
            radical = deg + "√";
          }
        }
        if (body.IsSingleLine()) {
          const std::string inner = body.lines.empty() ? "" : body.lines[0];
          if (DisplayWidth(inner) <= 1) {
            return MathBox::Text(radical + inner);
          }
          return MathBox::Text(radical + "(" + inner + ")");
        }
        const int rw = DisplayWidth(radical);
        const std::string rpad(static_cast<size_t>(rw), ' ');
        MathBox out;
        out.width = rw + 1 + body.width;
        out.baseline = body.baseline + 1;
        out.lines.push_back(rpad + "┌" + RepeatGlyph("─", body.width));
        for (size_t r = 0; r < body.lines.size(); ++r) {
          const bool last = (r + 1 == body.lines.size());
          out.lines.push_back((last ? radical : rpad) + "│" + body.lines[r]);
        }
        return out;
      }
      if (cmd == "text" || cmd == "textrm" || cmd == "mathrm" ||
          cmd == "mathbf" || cmd == "mathit" || cmd == "mathsf" ||
          cmd == "texttt" || cmd == "operatorname" || cmd == "boldsymbol" ||
          cmd == "bm" || cmd == "mathcal" || cmd == "mathfrak" ||
          cmd == "mbox") {
        const std::string_view raw = ReadRawBraced();
        return MathBox::Text(std::string(raw));
      }
      if (cmd == "mathbb") {
        return MathBox::Text(MapBlackboardBold(ReadRawBraced()));
      }
      if (cmd == "hat" || cmd == "widehat") {
        const MathBox b = ParseArg(depth + 1, false);
        return MathBox::Text(ApplyCombiningAccent(b.lines[0], "\xCC\x82"));
      }
      if (cmd == "bar" || cmd == "overline") {
        const MathBox b = ParseArg(depth + 1, false);
        return MathBox::Text(ApplyCombiningAccent(b.lines[0], "\xCC\x84"));
      }
      if (cmd == "vec") {
        const MathBox b = ParseArg(depth + 1, false);
        return MathBox::Text(ApplyCombiningAccent(b.lines[0], "\xE2\x83\x97"));
      }
      if (cmd == "tilde" || cmd == "widetilde") {
        const MathBox b = ParseArg(depth + 1, false);
        return MathBox::Text(ApplyCombiningAccent(b.lines[0], "\xCC\x83"));
      }
      if (cmd == "dot") {
        const MathBox b = ParseArg(depth + 1, false);
        return MathBox::Text(ApplyCombiningAccent(b.lines[0], "\xCC\x87"));
      }
      if (cmd == "ddot") {
        const MathBox b = ParseArg(depth + 1, false);
        return MathBox::Text(ApplyCombiningAccent(b.lines[0], "\xCC\x88"));
      }
      if (cmd == "left" || cmd == "right") {
        SkipSpaces();
        if (pos_ < src_.size() && src_[pos_] == '.') {
          ++pos_;
          return MathBox::Empty();
        }
        return ParseAtom(depth + 1, cmd == "left");
      }
      if (cmd == "begin") {
        const std::string_view env = ReadRawBraced();
        return ParseEnvironment(env, depth + 1);
      }
      if (const auto sym = LookupCommand(cmd)) {
        if (sym->glyph.empty()) {
          return MathBox::Empty();
        }
        const bool is_ws = (sym->glyph.find_first_not_of(' ') ==
                            std::string_view::npos);
        return MathBox::Text(std::string(sym->glyph), sym->big_op,
                             sym->expect_operand, is_ws);
      }
      return MathBox::Text("\\" + std::string(cmd));
    }

    const size_t len = Utf8CharLen(src_, pos_);
    const std::string_view ch = src_.substr(pos_, len);
    pos_ += len;
    if (len == 1) {
      if (c == '(' || c == '[') {
        return MathBox::Text(std::string(ch), false, true, false);
      }
      if (c == ',') {
        return MathBox::Text(", ", false, true, false);
      }
      if (c == ';') {
        return MathBox::Text("; ", false, true, false);
      }
      if (c == '\'') {
        return MathBox::Text("′");
      }
      if (c == '-' && expect_operand) {
        return MathBox::Text("-", false, true, false);
      }
      if (c == '+' && expect_operand) {
        return MathBox::Text("+", false, true, false);
      }
    }
    return MathBox::Text(std::string(ch));
  }

  MathBox AttachScripts(MathBox base,
                        const std::optional<MathBox>& sub,
                        const std::optional<MathBox>& sup) const {
    if (!sub && !sup) {
      return base;
    }
    if (display_ && base.big_op) {
      return VStackCentered(sup, base, sub);
    }
    std::vector<MathBox> pieces;
    pieces.push_back(base);
    auto format_inline_script = [&](const MathBox& script, bool is_super)
        -> std::optional<MathBox> {
      if (!script.IsSingleLine()) {
        return std::nullopt;
      }
      const std::string& raw = script.lines[0];
      if (const auto mapped = TryConvertScript(raw, is_super)) {
        return MathBox::Text(*mapped);
      }
      if (!display_) {
        const std::string prefix = is_super ? "^" : "_";
        if (DisplayWidth(raw) <= 1) {
          return MathBox::Text(prefix + raw);
        }
        return MathBox::Text(prefix + "(" + raw + ")");
      }
      return std::nullopt;
    };

    const auto sub_inline = sub ? format_inline_script(*sub, false) : std::nullopt;
    const auto sup_inline = sup ? format_inline_script(*sup, true) : std::nullopt;
    if ((!sub || sub_inline) && (!sup || sup_inline)) {
      if (sub_inline) pieces.push_back(*sub_inline);
      if (sup_inline) pieces.push_back(*sup_inline);
      MathBox out = HConcat(pieces);
      out.big_op = base.big_op;
      return out;
    }
    // Display 2D fallback when a script contains fractions or glyphs without
    // Unicode super/subscript codepoints.
    const MathBox mid_gap = MathBox::Text(
        std::string(static_cast<size_t>(std::max(sub ? sub->width : 0,
                                                 sup ? sup->width : 0)),
                    ' '));
    MathBox stacked = VStackCentered(sup, mid_gap, sub);
    MathBox left_aligned;
    left_aligned.width = stacked.width;
    left_aligned.baseline = stacked.baseline;
    if (sup) {
      for (const auto& ln : sup->lines) {
        left_aligned.lines.push_back(PadRight(ln, sup->width, stacked.width));
      }
    }
    left_aligned.baseline = static_cast<int>(left_aligned.lines.size());
    left_aligned.lines.emplace_back(static_cast<size_t>(stacked.width), ' ');
    if (sub) {
      for (const auto& ln : sub->lines) {
        left_aligned.lines.push_back(PadRight(ln, sub->width, stacked.width));
      }
    }
    return HConcat({base, left_aligned});
  }

  MathBox ParseSequence(int depth, std::string_view stop, bool init_expect_op) {
    std::vector<MathBox> parts;
    bool expect_operand = init_expect_op;
    while (pos_ < src_.size() && depth < kMaxParseDepth) {
      SkipSpaces();
      if (pos_ >= src_.size()) {
        break;
      }
      const size_t iter_start = pos_;
      if (!stop.empty() && StartsWith(stop)) {
        pos_ += stop.size();
        break;
      }
      const char c = src_[pos_];
      // Spaced ASCII binary operators & relations (tight in scripts, matching TeX \scriptstyle).
      if (c == '=' || c == '<' || c == '>' ||
          ((c == '+' || c == '-') && !expect_operand)) {
        ++pos_;
        if (!compact_) AppendSpaceIfNeeded(parts);
        parts.push_back(MathBox::Text(std::string(1, c), false, true, false));
        if (!compact_) AppendSpaceIfNeeded(parts);
        expect_operand = true;
        continue;
      }
      // Peek command spacing metadata before consuming.
      bool cmd_spaced = false;
      bool cmd_is_ws = false;
      if (c == '\\') {
        const size_t saved = pos_;
        const std::string_view peek = ReadCommandName();
        pos_ = saved;
        if (const auto sym = LookupCommand(peek)) {
          cmd_spaced = sym->spaced;
          cmd_is_ws = !sym->glyph.empty() &&
                      sym->glyph.find_first_not_of(' ') ==
                          std::string_view::npos;
        }
      }
      if (c == '_' || c == '^') {
        MathBox base = MathBox::Empty();
        std::optional<MathBox> sub;
        std::optional<MathBox> sup;
        while (pos_ < src_.size()) {
          SkipSpaces();
          if (pos_ < src_.size() && src_[pos_] == '_') {
            ++pos_;
            sub = ParseArg(depth + 1, false, true);
          } else if (pos_ < src_.size() && src_[pos_] == '^') {
            ++pos_;
            sup = ParseArg(depth + 1, false, true);
          } else {
            break;
          }
        }
        parts.push_back(AttachScripts(std::move(base), sub, sup));
        expect_operand = false;
        continue;
      }

      MathBox atom = ParseAtom(depth, expect_operand);
      if (atom.IsEmpty()) {
        if (pos_ == iter_start) {
          ++pos_;
        }
        continue;
      }
      if (cmd_is_ws) {
        if (atom.width > 1 || parts.empty() || !parts.back().is_space) {
          parts.push_back(std::move(atom));
        }
        continue;
      }

      std::optional<MathBox> sub;
      std::optional<MathBox> sup;
      while (pos_ < src_.size()) {
        const size_t before_ws = pos_;
        SkipSpaces();
        if (pos_ < src_.size() && src_[pos_] == '_') {
          ++pos_;
          sub = ParseArg(depth + 1, false, true);
        } else if (pos_ < src_.size() && src_[pos_] == '^') {
          ++pos_;
          sup = ParseArg(depth + 1, false, true);
        } else {
          pos_ = before_ws;
          break;
        }
      }
      const bool next_expect = atom.expect_operand;
      const bool is_big = atom.big_op;
      atom = AttachScripts(std::move(atom), sub, sup);

      if (cmd_spaced && !compact_) {
        AppendSpaceIfNeeded(parts);
        parts.push_back(std::move(atom));
        AppendSpaceIfNeeded(parts);
      } else {
        parts.push_back(std::move(atom));
        if (is_big) {
          AppendSpaceIfNeeded(parts);
        }
      }
      expect_operand = next_expect;
    }
    TrimTrailingSpaces(parts);
    return HConcat(parts);
  }

  std::string_view src_;
  size_t pos_ = 0;
  bool display_ = false;
  bool compact_ = false;
};

}  // namespace

std::string RenderLatexInline(std::string_view tex) {
  LatexParser parser(tex, /*display=*/false);
  MathBox box = parser.Parse();
  std::string out = box.lines.empty() ? std::string{} : std::move(box.lines[0]);
  while (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }
  return out;
}

std::vector<std::string> RenderLatexBlock(std::string_view tex) {
  LatexParser parser(tex, /*display=*/true);
  MathBox box = parser.Parse();
  for (auto& ln : box.lines) {
    while (!ln.empty() && ln.back() == ' ') {
      ln.pop_back();
    }
  }
  return box.lines;
}

}  // namespace ftxui_org
