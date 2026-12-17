cmake_minimum_required(VERSION 3.20)
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()

project(ftxui-org
  VERSION 0.1.0
  LANGUAGES C CXX
)

# Standalone reusable FTXUI extension for Emacs Org-mode backed by
# nvim-orgmode/tree-sitter-org (pinned commit 219c0b27fdb2c0aeb43841f23f03d6f54657f288, MIT).
include(FetchContent)

if(NOT TARGET ftxui-kitty::ftxui-kitty)
  set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
  set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(FTXUI_BUILD_MODULES OFF CACHE BOOL "" FORCE)
  set(FTXUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(FTXUI_BUILD_TESTS_FUZZER OFF CACHE BOOL "" FORCE)
  set(FTXUI_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
  set(FTXUI_QUIET ON CACHE BOOL "" FORCE)
  FetchContent_Declare(
    ftxui_kitty
    GIT_REPOSITORY https://github.com/OlegShishlyannikov/FTXUI-kitty.git
    GIT_TAG eb46e842c1e431e92d562fae826477c7036920b2
  )
  FetchContent_MakeAvailable(ftxui_kitty)
endif()

if(NOT TARGET tree-sitter)
  set(_ftxui_org_had_shared FALSE)
  if(DEFINED BUILD_SHARED_LIBS)
    set(_ftxui_org_had_shared TRUE)
    set(_ftxui_org_saved_shared "${BUILD_SHARED_LIBS}")
  endif()
  set(BUILD_SHARED_LIBS OFF)
  set(TREE_SITTER_FEATURE_WASM OFF CACHE BOOL "" FORCE)
  set(AMALGAMATED ON CACHE BOOL "" FORCE)
  FetchContent_Declare(
    tree_sitter
    URL https://github.com/tree-sitter/tree-sitter/archive/refs/tags/v0.26.9.tar.gz
    URL_HASH SHA256=8e14780500933f43d86662fcaa1b0ce99ebe9c220f4680bc929dce09a0e0cfc6
  )
  FetchContent_MakeAvailable(tree_sitter)
  if(_ftxui_org_had_shared)
    set(BUILD_SHARED_LIBS "${_ftxui_org_saved_shared}")
  else()
    unset(BUILD_SHARED_LIBS)
  endif()
endif()

FetchContent_Declare(
  tree_sitter_org_src
  URL https://github.com/nvim-orgmode/tree-sitter-org/archive/219c0b27fdb2c0aeb43841f23f03d6f54657f288.tar.gz
  URL_HASH SHA256=08258dc57ab44b8685ed9aa4a93b6b2872ff8b4addd7293d6ab46bd12ff5a65c
)
FetchContent_MakeAvailable(tree_sitter_org_src)

add_library(tree_sitter_org STATIC
  "${tree_sitter_org_src_SOURCE_DIR}/src/parser.c"
  "${tree_sitter_org_src_SOURCE_DIR}/src/scanner.c"
)
target_include_directories(tree_sitter_org PRIVATE
  "${tree_sitter_org_src_SOURCE_DIR}/src"
)
set_target_properties(tree_sitter_org PROPERTIES
  C_STANDARD 11
  C_STANDARD_REQUIRED ON
  POSITION_INDEPENDENT_CODE ON
)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(tree_sitter_org PRIVATE -w)
endif()

add_library(ftxui-org STATIC
  src/code_highlight.cpp
  src/latex_unicode.cpp
  src/syntax.cpp
  src/syntax_inline.cpp
  src/syntax_walk.cpp
  src/syntax_incremental.cpp
  src/org_view.cpp
  src/org_view_text.cpp
  src/org_view_navigation.cpp
  src/org_view_edit.cpp
  src/org_view_render.cpp
)
add_library(ftxui-org::ftxui-org ALIAS ftxui-org)

target_include_directories(ftxui-org PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_link_libraries(ftxui-org
  PUBLIC
    ftxui-kitty::ftxui-kitty
  PRIVATE
    tree_sitter_org
    tree-sitter
    ${CMAKE_DL_LIBS}
)
target_compile_features(ftxui-org PUBLIC cxx_std_20)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(ftxui-org PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(FTXUI_ORG_BUILD_MEDIA "Build FFmpeg-backed Kitty media renderer" OFF)
if(FTXUI_ORG_BUILD_MEDIA)
  find_package(PkgConfig REQUIRED)
  find_package(Threads REQUIRED)
  pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
    libavformat
    libavcodec
    libswscale
    libswresample
    libavutil
  )

  if(NOT TARGET SDL3::SDL3)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
    set(SDL_UNIX_CONSOLE_BUILD ON CACHE BOOL "" FORCE)
    set(SDL_AUDIO ON CACHE BOOL "" FORCE)
    set(SDL_VIDEO OFF CACHE BOOL "" FORCE)
    set(SDL_GPU OFF CACHE BOOL "" FORCE)
    set(SDL_RENDER OFF CACHE BOOL "" FORCE)
    set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
    set(SDL_JOYSTICK OFF CACHE BOOL "" FORCE)
    set(SDL_HAPTIC OFF CACHE BOOL "" FORCE)
    set(SDL_HIDAPI OFF CACHE BOOL "" FORCE)
    set(SDL_POWER OFF CACHE BOOL "" FORCE)
    set(SDL_SENSOR OFF CACHE BOOL "" FORCE)
    set(SDL_DIALOG OFF CACHE BOOL "" FORCE)
    set(SDL_TRAY OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
      SDL3
      URL https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz
      URL_HASH SHA256=60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427
    )
    FetchContent_MakeAvailable(SDL3)
  endif()

  add_library(ftxui-org-media STATIC
    src/media.cpp
  )
  add_library(ftxui-org::media ALIAS ftxui-org-media)
  target_include_directories(ftxui-org-media PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
  )
  target_link_libraries(ftxui-org-media
    PUBLIC
      ftxui-org::ftxui-org
    PRIVATE
      PkgConfig::FFMPEG
      SDL3::SDL3
      Threads::Threads
  )
  target_compile_features(ftxui-org-media PUBLIC cxx_std_20)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(ftxui-org-media PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endif()
