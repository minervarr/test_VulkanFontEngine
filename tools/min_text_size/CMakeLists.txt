# min_text_size: the smallest device-pixel size a font stays legible at,
# derived from its own outline geometry (see min_text_size.cc).
#
# Copyright (C) 2026 nava. Licensed under the GNU AGPLv3 or later; see LICENSE.
#
# HOST build (desktop). It needs only FreeType and the engine's own
# glyph_raster.cc; msdfgen is no longer involved (removed 2026-12-23).
#
#   cmake -S . -B build
#   cmake --build build
#   build/min_text_size <font.otf>
cmake_minimum_required(VERSION 3.15)
project(min_text_size CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

# This tool lives in test_VulkanFontEngine (apps build it at configure time with
# ExternalProject_Add(SOURCE_DIR <test_VulkanFontEngine>/tools/min_text_size)). The engine is the sibling
# src_VulkanFontEngine (override with -DVFE_SRC_DIR=...; the sources are at its root) and FreeType is the
# third_party/freetype submodule of test_VulkanFontEngine (host tool only, never linked into font_core/font_gpu).
get_filename_component(TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(VFE_SRC_DIR "${TEST_DIR}/../src_VulkanFontEngine" CACHE PATH "Path of the engine repository (src_VulkanFontEngine)")
get_filename_component(ENGINE_DIR "${VFE_SRC_DIR}" ABSOLUTE BASE_DIR "${CMAKE_BINARY_DIR}")

set(FT_DISABLE_ZLIB     ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2    ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG      ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI   ON CACHE BOOL "" FORCE)
add_subdirectory("${TEST_DIR}/third_party/freetype" "${CMAKE_BINARY_DIR}/freetype")

add_executable(min_text_size min_text_size.cc ${ENGINE_DIR}/glyph_raster.cc
    ${ENGINE_DIR}/sfnt.cc ${ENGINE_DIR}/glyph_outline.cc ${ENGINE_DIR}/variation.cc ${ENGINE_DIR}/cff_outline.cc)
target_include_directories(min_text_size PRIVATE ${ENGINE_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(min_text_size PRIVATE freetype)

if(MSVC)
    target_compile_options(min_text_size PRIVATE /utf-8)
else()
    target_compile_options(min_text_size PRIVATE -Wall -O2)
endif()
