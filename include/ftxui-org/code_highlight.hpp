#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "ftxui-org/syntax.hpp"

namespace ftxui_org {

struct CodeLanguageStatus {
  std::string canonical;
  bool loaded = false;
  bool has_query = false;
  bool query_from_disk = false;
};

std::string CanonicalLanguageName(std::string_view lang);
CodeLanguageStatus ProbeCodeLanguage(std::string_view lang);

void HighlightCodeRange(std::string_view lang,
                        const OrgSnapshot& snap,
                        int content_start_line,
                        int content_end_line,
                        std::vector<HighlightSpan>& out);

}  // namespace ftxui_org
