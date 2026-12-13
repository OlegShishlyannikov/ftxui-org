# ftxui-org

A standalone C++20 extension for [FTXUI-kitty](https://github.com/OlegShishlyannikov/FTXUI-kitty) that parses, highlights, folds, renders, and inline-edits Emacs Org-mode documents in the terminal — including Tree-sitter code highlighting, 2D Unicode LaTeX math, pretty Org tables, and optional FFmpeg/SDL3 inline Kitty media playback.

## Features

- **Incremental Tree-sitter Org parsing (`OrgSyntax` / `OrgSnapshot`)** — backed by [`tree-sitter`](https://github.com/tree-sitter/tree-sitter) and [`nvim-orgmode/tree-sitter-org`](https://github.com/nvim-orgmode/tree-sitter-org) with `ReplaceRange()` incremental updates.
- **Interactive Org view (`OrgViewModel` / `MakeOrgView`)**:
  - Structural folding for headlines, `:PROPERTIES:` / `:THINKING:` / custom drawers, blocks, and list items, plus global visibility cycling (`Shift+Tab`).
  - `org-indent`-style vertical indentation guides, collapsed headline stars, and read-only section cues.
  - Descriptive links (`[[target][label]]`) with keyboard cycling, hover hit-testing, and link callbacks (`id:`, `file:`, `http(s):`, headings, footnotes).
  - Interactive checkboxes (`[ ]`, `[-]`, `[X]`) and progress cookies (`[2/3]`, `[50%]`).
  - Unicode box-drawing Org tables and horizontal rules.
  - Role/status/priority/tag headline decorations (`USER`, `ASSISTANT`, `SYSTEM`, `MERGE`, `TOOL`, `SUMMARY`, `TODO`/`DONE`, `SCHEDULED`, etc.).
  - Inline editing with selection, coalesced undo/redo, clipboard helpers, and pluggable `@`/`/` completion popups.
- **Tree-sitter code block highlighting (`code_highlight.hpp`)** — dynamically loads installed system Tree-sitter language grammars (`dlopen`) and `highlights.scm` queries for `#+begin_src <lang>` blocks (with heuristic fallback), plus built-in unified `diff` highlighting.
- **Unicode LaTeX math (`latex_unicode.hpp`)** — converts inline `$...$` expressions (`RenderLatexInline`) and display `$$...$$` blocks (`RenderLatexBlock`) into monospaced 2D Unicode (stacked fractions, roots, matrices, operator limits, aligned rows).
- **Optional Kitty Graphics media renderer (`ftxui-org::media`)** — enabled via `-DFTXUI_ORG_BUILD_MEDIA=ON`; decodes images, animated GIFs, and videos (`png`, `jpg`, `webp`, `avif`, `bmp`, `tif`, `gif`, `mp4`, `webm`, `mkv`, `mov`, `m4v`, `avi`) with FFmpeg, renders them inline via `FTXUI-kitty`, supports `#+ATTR_ORG: :width <N>`, viewport-aware LRU caching, play/pause/seek, and SDL3 audio output.

## Dependencies

CMake automatically fetches the portable dependencies via `FetchContent` from GitHub:

| Dependency | How it is provided | Notes |
| --- | --- | --- |
| [FTXUI-kitty](https://github.com/OlegShishlyannikov/FTXUI-kitty) | `FetchContent` (GitHub) | Skipped if parent project already defines `ftxui-kitty::ftxui-kitty` |
| [tree-sitter](https://github.com/tree-sitter/tree-sitter) (`v0.26.9`) | `FetchContent` (GitHub) | Built statically |
| [tree-sitter-org](https://github.com/nvim-orgmode/tree-sitter-org) | `FetchContent` (GitHub) | Pinned commit `219c0b27...` |
| [SDL3](https://github.com/libsdl-org/SDL) (`3.4.22`) | `FetchContent` (GitHub) | Only when `FTXUI_ORG_BUILD_MEDIA=ON` (static, audio-only console build) |
| FFmpeg (`libavformat`, `libavcodec`, `libswscale`, `libswresample`, `libavutil`) | System (`pkg-config`) | Only when `FTXUI_ORG_BUILD_MEDIA=ON` |

## CMake Integration (`FetchContent`)

```cmake
include(FetchContent)

# Optional: enable FFmpeg + SDL3 Kitty media renderer
set(FTXUI_ORG_BUILD_MEDIA ON CACHE BOOL "" FORCE)

FetchContent_Declare(
  ftxui_org
  GIT_REPOSITORY https://github.com/OlegShishlyannikov/ftxui-org.git
  GIT_TAG main
  GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(ftxui_org)

target_link_libraries(your_target PRIVATE
  ftxui-org::ftxui-org
  # ftxui-org::media  # if FTXUI_ORG_BUILD_MEDIA=ON
)
```

## Standalone Build

Requires a C++20 compiler, CMake >= 3.20, and `pkg-config` + FFmpeg development headers if building with media support.

```bash
# Core library only
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j

# With Kitty Graphics FFmpeg/SDL3 media renderer
cmake -B build -DFTXUI_ORG_BUILD_MEDIA=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

## Quick Usage Example

```cpp
#include "ftxui-kitty/component/app.hpp"
#include "ftxui-kitty/screen/terminal.hpp"
#include "ftxui-org/org_view.hpp"
// #include "ftxui-org/media.hpp"  // optional

int main() {
  ftxui_org::OrgViewModel model;
  model.SetSource(R"ORG(
#+TITLE: Example
* Notes
- [X] Parse Org-mode with Tree-sitter
- [ ] Render math: $$E = mc^2$$

#+begin_src cpp
int add(int a, int b) { return a + b; }
#+end_src
)ORG");

  auto app = ftxui::App::FullscreenAlternateScreen();

  ftxui_org::OrgViewComponentConfig cfg;
  cfg.model = &model;
  cfg.width = [] { return ftxui::Terminal::Size().dimx; };
  cfg.height = [] { return ftxui::Terminal::Size().dimy; };
  cfg.focused = [] { return true; };

  auto view = ftxui_org::MakeOrgView(std::move(cfg));
  app.Loop(view);
}
```

To attach inline Kitty media playback (when linking `ftxui-org::media`), create a `ftxui_org::MediaManager(base_dir, [&] { app.PostEvent(ftxui::Event::Custom); })`, bind `model.SetMediaHooks(media.MakeHooks())`, and call `media.PumpPendingFrames()` on the UI thread before rendering.

## Public Headers

| Header | Purpose |
| --- | --- |
| `ftxui-org/syntax.hpp` | `OrgSyntax`, `OrgSnapshot`, fold regions, links, formulas, checkboxes, code blocks, highlight spans |
| `ftxui-org/org_view.hpp` | `OrgViewModel`, `OrgViewOptions`, `OrgViewCallbacks`, `MediaHooks`, `MakeOrgView` component |
| `ftxui-org/code_highlight.hpp` | Dynamic Tree-sitter language probing and `HighlightCodeRange` for source blocks |
| `ftxui-org/latex_unicode.hpp` | `RenderLatexInline` and 2D `RenderLatexBlock` math formatters |
| `ftxui-org/media.hpp` | `MediaManager`, `IsSupportedMediaPath`, `ComputeFitDimensions` (part of `ftxui-org::media`) |

## License

Licensed under the [MIT License](LICENSE).
