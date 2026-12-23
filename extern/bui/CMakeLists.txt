# BUI - Blender-derived UI toolkit
#
# A decoupled UI library extracted from the Blender project.
# The application-specific layers (scene, nodes, depsgraph, operators on
# datablocks...) are NOT part of this library. Only reusable interface
# machinery lives here: core containers/math (C), UI types, drawing
# abstraction, and the widget toolkit.
#
# SPDX-License-Identifier: GPL-2.0-or-later

cmake_minimum_required(VERSION 3.20)

# One version for the C library, the Python package and the PyPI wheel.
set(BUI_VERSION 0.6.0) # Blender Rewrite: the Python binding that holds the number is not part of this copy.
project(bui LANGUAGES C CXX VERSION ${BUI_VERSION})
# macOS: the kit's native window host (kit/intern/kit_window_cocoa.m) is
# Objective-C. Enabled here, in the top directory, so every target linking
# bui_kit knows the language.
if(APPLE)
  enable_language(OBJC)
endif()
# static libraries end up in shared modules (Python, Node) on Linux and macOS
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(BUI_BUILD_TESTS "Build BUI test executables" ON)
option(BUI_BUILD_EXAMPLES "Build BUI example applications" OFF)
option(BUI_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(BUI_BUILD_LUA_BINDINGS "Build the bui-lua host executable (bundles Lua 5.4)" OFF)
# Python is on by default (ctest, the wheels and the guides build it); it is skipped with a message
# without the Python dev files, and -DBUI_BUILD_PYTHON_BINDINGS=OFF turns it off.
option(BUI_BUILD_PYTHON_BINDINGS "Build the buipy CPython bindings (needs Python3 dev files)" ON)
option(BUI_BUILD_QT_BACKEND "Build the Qt/QPainter backend (needs Qt5/Qt6 with Widgets)" OFF)
option(BUI_BUILD_CSHARP_BINDINGS "Build libbui_kit as a shared library for the C# binding" OFF)
# The optional parts (image formats, video, GPU renderers, file browser, Dear
# ImGui on BUI, ...): one option each, from features.json.
include(features.cmake)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Size and speed: every function and datum in its own section, so linkers drop
# what a program never calls (MSVC /OPT:REF, GNU --gc-sections: Rust passes
# both). Release is optimized explicitly: cmake-rs (blenderui-sys) replaces
# CMAKE_C_FLAGS_RELEASE with flags that carry no /O2, and the Visual Studio
# generator then compiled the kit without optimization.
if(MSVC)
  add_compile_options($<$<CONFIG:Release>:/O2> /Gy /Gw)
else()
  add_compile_options(-ffunction-sections -fdata-sections)
endif()

if(MSVC)
  add_compile_options(/W3 /utf-8)
  add_compile_definitions(_USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)  # M_PI*; POSIX names
else()
  add_compile_options(-Wall -Wno-unused-parameter -Wno-missing-field-initializers)
  if(NOT BUI_WARNINGS_AS_ERRORS)
    add_compile_options(-Wno-error)
  endif()
endif()

set(BUI_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR})

if(ANDROID)
  # Small and fast on a phone: -O2 and link-time optimization over the whole kit, no embedded Inter
  # (the system's Roboto is used: platform/android/fonts.c), and the app library's own flags in
  # platform/android.
  option(BUI_ANDROID_LTO "Link-time optimization (off when rustc links the kit: it cannot read the NDK's bitcode)" ON)
  add_compile_options(-O2 -fno-unwind-tables -fno-asynchronous-unwind-tables)
  if(BUI_ANDROID_LTO)
    add_compile_options(-flto)
    add_link_options(-flto)
  endif()
  add_compile_definitions(BUI_NO_INTER)
endif()

# Dependency order matters: each layer may only use layers above it in this list.
add_subdirectory(core)   # pure C foundation
add_subdirectory(types)  # BUI-owned shared data types
add_subdirectory(gpu)    # draw abstraction (null backend + sink dispatch)
add_subdirectory(compat) # seam headers/stubs replacing Blender-app APIs
add_subdirectory(ui)     # the widget toolkit
add_subdirectory(kit)    # Blender UI runtime in C (widgets, input, damage rendering)
add_subdirectory(api)    # stable C ABI for hosts & bindings

if(BUI_BUILD_TESTS)
  enable_testing()
  add_subdirectory(core/tests)
  add_subdirectory(gpu/tests)
  # the native window host (Win32 / X11): exits 77 (skipped) without a display
  add_executable(bui_window_smoke tests/window_smoke.c)
  target_link_libraries(bui_window_smoke PRIVATE bui::kit)
  add_test(NAME bui_window_smoke COMMAND bui_window_smoke)
  set_tests_properties(bui_window_smoke PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
  # GPU start on a worker thread, the idle switch, and a window closed by its frame callback
  add_executable(bui_gpu_start_test tests/gpu_start_test.c)
  target_link_libraries(bui_gpu_start_test PRIVATE bui::kit)
  add_test(NAME bui_gpu_start_test COMMAND bui_gpu_start_test)
  set_tests_properties(bui_gpu_start_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60
                       FAIL_REGULAR_EXPRESSION "failed to create drawable")
  # themes: Blender's Dark / Light presets (BK_set_theme), dark stays pixel-identical
  # input methods: composition events drive the text fields (Blender's IME handling)
  add_executable(bui_ime_test tests/ime_test.c)
  target_link_libraries(bui_ime_test PRIVATE bui::kit)
  add_test(NAME bui_ime_test COMMAND bui_ime_test)
  # ... and the Windows host's port of GHOST_ImeWin32 against a real window
  add_executable(bui_ime_win32_test tests/ime_win32_test.c)
  target_link_libraries(bui_ime_win32_test PRIVATE bui::kit)
  add_test(NAME bui_ime_win32_test COMMAND bui_ime_win32_test)
  set_tests_properties(bui_ime_win32_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
  # what the IME support costs (bench/ime_bench.c); BUI_BENCH_NO_IME builds it for a kit without it
  add_executable(bui_ime_bench bench/ime_bench.c)
  target_link_libraries(bui_ime_bench PRIVATE bui::kit)
  if(BUI_BENCH_NO_IME)
    target_compile_definitions(bui_ime_bench PRIVATE BENCH_NO_IME)
  endif()
  # touch screens: taps, scrolls and flings, a second finger's gesture, raw contacts, cancels
  add_executable(bui_touch_test tests/touch_test.c)
  target_link_libraries(bui_touch_test PRIVATE bui::kit)
  add_test(NAME bui_touch_test COMMAND bui_touch_test)
  add_executable(bui_theme_test tests/theme_test.c)
  target_link_libraries(bui_theme_test PRIVATE bui::kit)
  add_test(NAME bui_theme_test COMMAND bui_theme_test)
  add_executable(bui_damage_test tests/damage_test.c)
  target_link_libraries(bui_damage_test PRIVATE bui::kit)
  add_test(NAME bui_damage_test COMMAND bui_damage_test)
  # BUI_CHECK_DAMAGE redraws each partial frame in full, which would hide every miss from the test
  set_tests_properties(bui_damage_test PROPERTIES ENVIRONMENT "BUI_CHECK_DAMAGE=0")
  add_executable(bui_theme_file_test tests/theme_file_test.c)
  target_link_libraries(bui_theme_file_test PRIVATE bui::kit)
  add_test(NAME bui_theme_file_test COMMAND bui_theme_file_test)
  # the kit's version: header macros and the library agree
  add_executable(bui_version_test tests/version_test.c)
  target_link_libraries(bui_version_test PRIVATE bui::kit bui_api)
  add_test(NAME bui_version_test COMMAND bui_version_test)
  # screens, areas and regions: splits, joins, docking, edge and region drags, layouts
  add_executable(bui_screen_test tests/screen_test.c)
  target_link_libraries(bui_screen_test PRIVATE bui::kit)
  add_test(NAME bui_screen_test COMMAND bui_screen_test)
  add_executable(bui_vector_test tests/vector_test.c)
  target_link_libraries(bui_vector_test PRIVATE bui::kit)
  add_test(NAME bui_vector_test COMMAND bui_vector_test)
  # images: every format, decode at size, the cache and loader, no leaks
  add_executable(bui_image_test tests/image_test.c)
  target_link_libraries(bui_image_test PRIVATE bui::kit)
  target_compile_definitions(bui_image_test PRIVATE
    BUI_TEST_IMAGES="${CMAKE_CURRENT_SOURCE_DIR}/tests/images"
    BUI_TEST_TMP="${CMAKE_CURRENT_BINARY_DIR}/image_test_files")
  add_test(NAME bui_image_test COMMAND bui_image_test)
  set_tests_properties(bui_image_test PROPERTIES TIMEOUT 120)
  # video: play, pause, seek, rate, loop, off screen, malformed files, no leaks
  # (exits 77, skipped, without a backend that decodes the H.264 clip)
  add_executable(bui_video_test tests/video_test.c)
  target_link_libraries(bui_video_test PRIVATE bui::kit)
  target_include_directories(bui_video_test PRIVATE kit/intern/image)
  target_compile_definitions(bui_video_test PRIVATE
    BUI_TEST_VIDEOS="${CMAKE_CURRENT_SOURCE_DIR}/tests/videos"
    BUI_TEST_TMP="${CMAKE_CURRENT_BINARY_DIR}")
  add_test(NAME bui_video_test COMMAND bui_video_test)
  set_tests_properties(bui_video_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
  # animation: every ease, springs, tweens, timelines, overwrite, no allocation per frame
  # (exits 77, skipped, when BUI_ANIM is off)
  add_executable(bui_anim_test tests/anim_test.c)
  target_link_libraries(bui_anim_test PRIVATE bui::kit)
  if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    # GCC 15.2 (MinGW) -O3 miscompiles the test's nested settle loop with the SLP vectorizer
    # (a wild pointer in test_settle_closed_form); the library itself is unaffected.
    target_compile_options(bui_anim_test PRIVATE -fno-tree-slp-vectorize)
  endif()
  add_test(NAME bui_anim_test COMMAND bui_anim_test)
  set_tests_properties(bui_anim_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
  # the desktop shell: a tray icon and its menu, notifications, taskbar progress, a recent file
  # (exits 77, skipped, without BUI_SHELL or a desktop session with a tray)
  add_executable(bui_shell_test tests/shell_test.c)
  target_link_libraries(bui_shell_test PRIVATE bui::kit)
  target_include_directories(bui_shell_test PRIVATE kit/intern/shell)
  target_compile_definitions(bui_shell_test PRIVATE
    BUI_TEST_IMAGES="${CMAKE_CURRENT_SOURCE_DIR}/tests/images"
    BUI_TEST_TMP="${CMAKE_CURRENT_BINARY_DIR}")
  add_test(NAME bui_shell_test COMMAND bui_shell_test)
  set_tests_properties(bui_shell_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
  if(WIN32) # the thumbnail-grid benchmark (bench/images/image_grid.c; not a test)
    add_executable(bui_image_bench bench/images/image_grid.c)
    target_link_libraries(bui_image_bench PRIVATE bui::kit psapi)
    # players at once, CPU and GPU (bench/video/video_bench.c; not a test)
    add_executable(bui_video_bench bench/video/video_bench.c)
    target_link_libraries(bui_video_bench PRIVATE bui::kit psapi)
  endif()
endif()

# before the Python bindings: they add the blenderui.imgui extension when bui_cimgui exists
if(BUI_BUILD_IMGUI)
  add_subdirectory(bindings/imgui)
endif()

if(BUI_BUILD_PYTHON_BINDINGS)
  add_subdirectory(bindings/python)
endif()

if(BUI_BUILD_LUA_BINDINGS)
  # the crates.io copy of the C sources (bindings/rust/scripts/vendor_c.py) has no bindings/lua
  if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/bindings/lua/CMakeLists.txt)
    add_subdirectory(bindings/lua)
  else()
    message(STATUS "BUI: bindings/lua not in this source tree; no Lua host")
  endif()
endif()

if(BUI_BUILD_CSHARP_BINDINGS)
  # the crates.io copy of the C sources has no bindings/csharp
  if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/bindings/csharp/CMakeLists.txt)
    add_subdirectory(bindings/csharp)
  else()
    message(STATUS "BUI: bindings/csharp not in this source tree; no shared kit")
  endif()
endif()

# after the bindings an Android app can link (Lua)
if(ANDROID)
  option(BUI_BUILD_ANDROID_APP "The NativeActivity shell and an app (off when cargo builds only the kit)" ON)
endif()
if(ANDROID AND BUI_BUILD_ANDROID_APP)
  add_subdirectory(platform/android) # the NativeActivity host and an app
endif()

if(BUI_BUILD_QT_BACKEND)
  add_subdirectory(backends/qt)
endif()


if(BUI_BUILD_EXAMPLES)
  add_subdirectory(examples)
endif()
