cmake_minimum_required(VERSION 3.24)

project(wachenroeder_recomp
    VERSION 0.1.0
    DESCRIPTION "Static recompilation and preservation project for Wachenroder (Sega Saturn, GS-9183)"
    LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Global settings
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

option(WACH_ENABLE_SDL3 "Build the SDL3 platform backend when SDL3 is installed" ON)
option(WACH_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(WACH_BUILD_TESTS "Build the C++ component self-tests (CTest)" ON)
option(WACH_PORTABLE "Build the portable BYOA launcher (WachRecomp, loads locally compiled block modules)" OFF)

# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------
function(wach_apply_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus /bigobj)
        if(WACH_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
        if(WACH_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Core library: runtime + video + audio + i18n + platform-neutral code
# ---------------------------------------------------------------------------
set(WACH_CORE_SOURCES
    src/runtime/bus.cpp
    src/runtime/sh2.cpp
    src/runtime/scu.cpp
    src/runtime/smpc.cpp
    src/runtime/cd_block.cpp
    src/runtime/vdp1.cpp
    src/runtime/vdp2.cpp
    src/runtime/scsp.cpp
    src/runtime/m68k.cpp
    src/runtime/cdda.cpp
    src/runtime/backup.cpp
    src/runtime/bios.cpp
    src/runtime/disc_image.cpp
    src/runtime/hle_bios.cpp
    src/runtime/abi.cpp
    src/runtime/recomp.cpp
    src/runtime/system.cpp
    src/runtime/state.cpp
    src/app/saves.cpp
    src/video/software_renderer.cpp
    src/audio/mixer.cpp
    src/i18n/encoding.cpp
    src/i18n/text_layout.cpp
    src/i18n/string_table.cpp
    src/i18n/font.cpp
    src/i18n/game_text.cpp
    src/i18n/pixel_font.cpp
    src/i18n/locale.cpp
    src/platform/fs.cpp
    src/platform/null_platform.cpp
    src/game/wachenroeder.cpp
    src/app/app.cpp
    src/app/toml_lite.cpp
    src/app/module.cpp
    src/app/portable.cpp
    src/app/launcher_core.cpp
    src/app/music.cpp
    src/recomp/sh2_lift.cpp
)

# ---------------------------------------------------------------------------
# Locally generated SH-2 blocks (BYOA: never tracked, never shipped)
# ---------------------------------------------------------------------------
# tools/launcher.py emits recompiled blocks into a local cache directory and
# reconfigures CMake with -DWACH_GENERATED_BLOCKS=<cache>/blocks_gen.cpp. When
# unset, an in-tree generated file is used if present, otherwise the empty
# tracked stub keeps the project buildable without any game assets.
set(WACH_GENERATED_BLOCKS "" CACHE FILEPATH "Locally generated SH-2 blocks source (empty = auto)")
set(WACH_GENERATED_BLOCKS_DIR "" CACHE PATH "Locally generated SH-2 blocks directory (*.cpp chunks; takes precedence when set)")
set(WACH_GENERATED_BLOCK_SOURCES "")
if(WACH_GENERATED_BLOCKS_DIR)
    file(GLOB WACH_GENERATED_BLOCKS_FILES CONFIGURE_DEPENDS "${WACH_GENERATED_BLOCKS_DIR}/blocks_gen_*.cpp")
    if(NOT WACH_GENERATED_BLOCKS_FILES)
        message(FATAL_ERROR "WACH_GENERATED_BLOCKS_DIR contains no blocks_gen_*.cpp files: ${WACH_GENERATED_BLOCKS_DIR}")
    endif()
    set(WACH_GENERATED_BLOCK_SOURCES ${WACH_GENERATED_BLOCKS_FILES})
    message(STATUS "  Generated blocks sources: ${WACH_GENERATED_BLOCKS_DIR} (${WACH_GENERATED_BLOCKS_FILES})")
elseif(WACH_GENERATED_BLOCKS)
    if(NOT EXISTS "${WACH_GENERATED_BLOCKS}")
        message(FATAL_ERROR "WACH_GENERATED_BLOCKS does not exist: ${WACH_GENERATED_BLOCKS}")
    endif()
    set(WACH_GENERATED_BLOCK_SOURCES "${WACH_GENERATED_BLOCKS}")
    message(STATUS "  Generated blocks source: ${WACH_GENERATED_BLOCKS}")
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/recomp/generated/blocks_gen.cpp")
    set(WACH_GENERATED_BLOCK_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/recomp/generated/blocks_gen.cpp")
    message(STATUS "  Generated blocks source: src/recomp/generated/blocks_gen.cpp")
else()
    set(WACH_GENERATED_BLOCK_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/recomp/generated/blocks_stub.cpp")
    message(STATUS "  Generated blocks source: src/recomp/generated/blocks_stub.cpp (none generated)")
endif()

add_library(wach_core STATIC ${WACH_CORE_SOURCES})
target_include_directories(wach_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(wach_core PUBLIC WACH_VERSION="${PROJECT_VERSION}")
if(WIN32)
    # NOMINMAX keeps std::min/std::max working next to any Windows SDK headers;
    # _CRT_SECURE_NO_WARNINGS silences MSVC C4996 on std::getenv in app.cpp.
    target_compile_definitions(wach_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()
if(WACH_PORTABLE)
    # app.cpp (in wach_core) gates the portable --prepare/--play/launcher flow
    # on WACH_PORTABLE, so the definition must reach the core library too.
    target_compile_definitions(wach_core PUBLIC WACH_PORTABLE=1)
    if(WIN32)
        # Export the generated-block ABI from WachRecomp.exe for wachblocks.dll.
        target_compile_definitions(wach_core PUBLIC WACH_MODULE_EXPORTS)
    endif()
endif()
target_link_libraries(wach_core PUBLIC ${CMAKE_DL_LIBS})
wach_apply_warnings(wach_core)

# ---------------------------------------------------------------------------
# Optional SDL3 platform backend
# ---------------------------------------------------------------------------
set(WACH_SDL3_AVAILABLE FALSE)
if(WACH_ENABLE_SDL3)
    find_package(SDL3 CONFIG QUIET)
    if(SDL3_FOUND)
        set(WACH_SDL3_AVAILABLE TRUE)
        add_library(wach_platform_sdl3 STATIC src/platform/sdl3_platform.cpp)
        target_link_libraries(wach_platform_sdl3 PUBLIC wach_core PRIVATE SDL3::SDL3)
        target_compile_definitions(wach_platform_sdl3 PUBLIC WACH_HAVE_SDL3=1)
        wach_apply_warnings(wach_platform_sdl3)
        # Dear ImGui (MIT) renders the graphical launcher; vendored under
        # third_party/imgui with its license. Only built when SDL3 is present.
        set(WACH_IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)
        add_library(wach_imgui STATIC
            ${WACH_IMGUI_DIR}/imgui.cpp
            ${WACH_IMGUI_DIR}/imgui_draw.cpp
            ${WACH_IMGUI_DIR}/imgui_tables.cpp
            ${WACH_IMGUI_DIR}/imgui_widgets.cpp
            ${WACH_IMGUI_DIR}/backends/imgui_impl_sdl3.cpp
            ${WACH_IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp
        )
        target_include_directories(wach_imgui PUBLIC ${WACH_IMGUI_DIR} ${WACH_IMGUI_DIR}/backends)
        target_link_libraries(wach_imgui PUBLIC SDL3::SDL3)
        if(MSVC)
            target_compile_options(wach_imgui PRIVATE /utf-8 /EHsc)
        endif()
        # app.cpp (in wach_core) dispatches the graphical launcher when SDL3 is
        # available, so the view and its Dear ImGui backend join the core lib.
        target_sources(wach_core PRIVATE src/app/launcher_ui.cpp src/app/music_audio.cpp)
        target_link_libraries(wach_core PUBLIC wach_imgui SDL3::SDL3)
        target_compile_definitions(wach_core PUBLIC WACH_HAVE_SDL3=1)
        message(STATUS "SDL3 backend: enabled (${SDL3_DIR})")
    else()
        message(STATUS "SDL3 backend: SDL3 not found - building headless null backend only")
    endif()
endif()

# ---------------------------------------------------------------------------
# Front-end executable
# ---------------------------------------------------------------------------
# Generated block translation units are linked directly into the executable
# (not a static library) so their WACH_REGISTER_BLOCK static registrars are
# always pulled in by the linker.
set(WACH_EXE_SOURCES
    src/main.cpp
    src/platform/platform_factory.cpp
    ${WACH_GENERATED_BLOCK_SOURCES}
)
add_executable(wach
    ${WACH_EXE_SOURCES}
)
target_link_libraries(wach PRIVATE wach_core)
target_include_directories(wach PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(WIN32)
    # CommandLineToArgvW (UTF-8 command-line conversion in src/main.cpp).
    target_link_libraries(wach PRIVATE shell32)
endif()
if(WACH_SDL3_AVAILABLE)
    target_link_libraries(wach PRIVATE wach_platform_sdl3 wach_imgui SDL3::SDL3)
    target_compile_definitions(wach PRIVATE WACH_HAVE_SDL3=1)
endif()
if(WACH_PORTABLE)
    target_compile_definitions(wach PRIVATE WACH_PORTABLE=1)
    # ENABLE_EXPORTS: -rdynamic on Linux and an import library on Windows so
    # the locally compiled block module can resolve the runtime ABI.
    set_target_properties(wach PROPERTIES ENABLE_EXPORTS ON OUTPUT_NAME "WachRecomp")
endif()
wach_apply_warnings(wach)

# ---------------------------------------------------------------------------
# Component self-tests (CTest) - no game assets or BIOS dumps required
# ---------------------------------------------------------------------------
if(WACH_BUILD_TESTS)
    enable_testing()
    add_executable(wach_selftest tests/self_test.cpp)
    target_link_libraries(wach_selftest PRIVATE wach_core)
    # Forward-slash source dir so backslashes never become C++ string escapes.
    cmake_path(CONVERT "${CMAKE_CURRENT_SOURCE_DIR}" TO_CMAKE_PATH_LIST WACH_TEST_SOURCE_DIR)
    target_compile_definitions(wach_selftest PRIVATE WACH_TEST_SOURCE_DIR="${WACH_TEST_SOURCE_DIR}")
    wach_apply_warnings(wach_selftest)
    add_test(NAME wach_selftest COMMAND wach_selftest)
    add_executable(wach_launcher_test tests/launcher_test.cpp)
    add_executable(wach_saves_test tests/saves_test.cpp)
    target_link_libraries(wach_saves_test PRIVATE wach_core)
    wach_apply_warnings(wach_saves_test)
    add_test(NAME wach_saves_test COMMAND wach_saves_test)
    target_link_libraries(wach_launcher_test PRIVATE wach_core)
    target_compile_definitions(wach_launcher_test PRIVATE WACH_TEST_SOURCE_DIR=\"${WACH_TEST_SOURCE_DIR}\")
    wach_apply_warnings(wach_launcher_test)
    add_test(NAME wach_launcher_test COMMAND wach_launcher_test)
    add_executable(wach_upgrade_test tests/upgrade_test.cpp)
    target_link_libraries(wach_upgrade_test PRIVATE wach_core)
    wach_apply_warnings(wach_upgrade_test)
    add_test(NAME wach_upgrade_test COMMAND wach_upgrade_test)
    add_executable(wach_vdp2_test tests/vdp2_test.cpp)
    target_link_libraries(wach_vdp2_test PRIVATE wach_core)
    wach_apply_warnings(wach_vdp2_test)
    add_test(NAME wach_vdp2_test COMMAND wach_vdp2_test)
    if(WACH_SDL3_AVAILABLE)
        add_executable(wach_pad_test tests/pad_sdl.cpp)
        target_link_libraries(wach_pad_test PRIVATE wach_platform_sdl3 SDL3::SDL3)
        add_test(NAME wach_pad_test COMMAND wach_pad_test)
        set_tests_properties(wach_pad_test PROPERTIES ENVIRONMENT "SDL_VIDEO_DRIVER=dummy;SDL_AUDIO_DRIVER=dummy")
    endif()
endif()

# ---------------------------------------------------------------------------
# Summary
# ---------------------------------------------------------------------------
message(STATUS "wachenroeder-recomp ${PROJECT_VERSION}")
message(STATUS "  Platform     : ${CMAKE_SYSTEM_NAME} (${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION})")
message(STATUS "  C++ standard : ${CMAKE_CXX_STANDARD}")
message(STATUS "  Build type   : ${CMAKE_BUILD_TYPE}")
message(STATUS "  SDL3 backend : ${WACH_SDL3_AVAILABLE}")
message(STATUS "  Self-tests   : ${WACH_BUILD_TESTS}")
message(STATUS "  Portable     : ${WACH_PORTABLE}")
