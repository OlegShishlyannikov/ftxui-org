#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace ftxui_org {

// Convert a LaTeX math expression (without outer $ / $$ delimiters) into a
// single-line Unicode representation suitable for inline terminal text.
std::string RenderLatexInline(std::string_view tex);

// Convert a display LaTeX math expression into a 2D monospaced Unicode layout
// (stacked fractions, operator limits, roots, matrices, aligned rows).
std::vector<std::string> RenderLatexBlock(std::string_view tex);

}  // namespace ftxui_org
