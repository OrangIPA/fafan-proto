cmake_minimum_required(VERSION 3.21)

project(fafan
    VERSION 0.0.1
    DESCRIPTION "fafan - a PureRef-like reference board for images and videos"
    LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

# Generate compile_commands.json so clangd and other language servers get the
# SDL3/FFmpeg include paths instead of reporting unknown types and functions.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

option(FAFAN_ASAN "Build with AddressSanitizer + UBSan" OFF)
option(FAFAN_CONSOLE "On Windows, build a console app (shows logs and test output)" OFF)
option(FAFAN_BUNDLE_WINDOWS_DLLS "Copy runtime DLLs from FFMPEG_ROOT/bin next to the exe" OFF)

# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------

find_package(SDL3 3.2 CONFIG QUIET)
if(SDL3_FOUND)
    set(FAFAN_SDL_TARGET SDL3::SDL3)
    message(STATUS "fafan: using SDL3 CMake package (${SDL3_VERSION})")
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3>=3.2)
    set(FAFAN_SDL_TARGET PkgConfig::SDL3)
    message(STATUS "fafan: using pkg-config SDL3 (${SDL3_VERSION})")
endif()

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(FFMPEG QUIET IMPORTED_TARGET
        libavformat libavcodec libavutil libswscale libswresample)
endif()

if(FFMPEG_FOUND)
    set(FAFAN_FFMPEG_TARGET PkgConfig::FFMPEG)
    message(STATUS "fafan: using pkg-config FFmpeg")
else()
    # Fallback for Windows / vcpkg / hand-rolled FFmpeg SDKs.
    # Point FFMPEG_ROOT at a prefix containing include/ and lib/ (or bin/ for DLLs).
    set(_ffmpeg_hints "")
    if(FFMPEG_ROOT)
        list(APPEND _ffmpeg_hints "${FFMPEG_ROOT}")
    endif()
    if(DEFINED ENV{FFMPEG_ROOT})
        list(APPEND _ffmpeg_hints "$ENV{FFMPEG_ROOT}")
    endif()
    if(VCPKG_TARGET_TRIPLET AND DEFINED ENV{VCPKG_ROOT})
        list(APPEND _ffmpeg_hints "$ENV{VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}")
    endif()

    find_path(FFMPEG_INCLUDE_DIR
        NAMES libavformat/avformat.h
        HINTS ${_ffmpeg_hints}
        PATH_SUFFIXES include include/ffmpeg)
    find_path(FFMPEG_EXTRA_INCLUDE_DIR
        NAMES libavutil/avutil.h
        HINTS ${_ffmpeg_hints}
        PATH_SUFFIXES include include/ffmpeg)
    if(NOT FFMPEG_EXTRA_INCLUDE_DIR)
        set(FFMPEG_EXTRA_INCLUDE_DIR "${FFMPEG_INCLUDE_DIR}")
    endif()

    set(_ffmpeg_libs "")
    foreach(_lib avformat avcodec avutil swscale swresample)
        find_library(FFMPEG_${_lib}_LIBRARY
            NAMES ${_lib}
            HINTS ${_ffmpeg_hints}
            PATH_SUFFIXES lib lib64)
        if(NOT FFMPEG_${_lib}_LIBRARY)
            message(FATAL_ERROR "fafan: could not find FFmpeg library '${_lib}'. "
                                "Install FFmpeg development files or set -DFFMPEG_ROOT=...")
        endif()
        list(APPEND _ffmpeg_libs "${FFMPEG_${_lib}_LIBRARY}")
    endforeach()

    add_library(fafan_ffmpeg INTERFACE)
    target_include_directories(fafan_ffmpeg INTERFACE
        "${FFMPEG_INCLUDE_DIR}" "${FFMPEG_EXTRA_INCLUDE_DIR}")
    target_link_libraries(fafan_ffmpeg INTERFACE ${_ffmpeg_libs})
    set(FAFAN_FFMPEG_TARGET fafan_ffmpeg)
    message(STATUS "fafan: using FFmpeg from ${FFMPEG_INCLUDE_DIR}")
endif()

# ---------------------------------------------------------------------------
# Target
# ---------------------------------------------------------------------------

add_executable(fafan
    src/main.c
    src/app.c
    src/app_items.c
    src/app_actions.c
    src/app_boards.c
    src/app_board_ui.c
    src/app_input.c
    src/app_overlay.c
    src/app_selftest.c
    src/app_update.c
    src/render.c
    src/media.c
    src/media_decode.c
    src/media_audio.c
    src/media_image.c
    src/font.c
    src/util.c)

target_include_directories(fafan PRIVATE src third_party)
target_link_libraries(fafan PRIVATE ${FAFAN_SDL_TARGET} ${FAFAN_FFMPEG_TARGET})

# Single source of truth for the app version: the project() VERSION above.
target_compile_definitions(fafan PRIVATE FAFAN_VERSION="${PROJECT_VERSION}")

if(FAFAN_CONSOLE)
    target_compile_definitions(fafan PRIVATE FAFAN_CONSOLE=1)
endif()

if(WIN32)
    if(NOT FAFAN_CONSOLE)
        set_target_properties(fafan PROPERTIES WIN32_EXECUTABLE TRUE)
    endif()
    target_compile_definitions(fafan PRIVATE _CRT_SECURE_NO_WARNINGS)
    # Opt-in: copy the whole runtime bin folder next to the exe. Only do this
    # with a dedicated prefix (e.g. vcpkg's installed/x64-windows), never with a
    # system-wide compiler environment such as /ucrt64.
    if(FAFAN_BUNDLE_WINDOWS_DLLS AND FFMPEG_ROOT AND EXISTS "${FFMPEG_ROOT}/bin")
        add_custom_command(TARGET fafan POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${FFMPEG_ROOT}/bin" "$<TARGET_FILE_DIR:fafan>"
            COMMENT "Copying runtime DLLs from ${FFMPEG_ROOT}/bin")
    endif()
endif()

if(NOT WIN32)
    find_library(FAFAN_M_LIBRARY m)
    if(FAFAN_M_LIBRARY)
        target_link_libraries(fafan PRIVATE ${FAFAN_M_LIBRARY})
    endif()
endif()

if(MSVC)
    target_compile_options(fafan PRIVATE /W4)
else()
    target_compile_options(fafan PRIVATE -Wall -Wextra -Wshadow -Wno-unused-parameter)
endif()

if(FAFAN_ASAN AND NOT MSVC)
    target_compile_options(fafan PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(fafan PRIVATE -fsanitize=address,undefined)
endif()

# Simple install rule.
if(WIN32)
    install(TARGETS fafan RUNTIME DESTINATION .)
else()
    install(TARGETS fafan RUNTIME DESTINATION bin)
endif()
