# SPDX-License-Identifier: AGPL-3.0-or-later
# test_VulkanFontEngine: tests, tools, benchmarks and test data of vulkan_font_engine.
# The engine lives in a SIBLING repository (src_VulkanFontEngine); the documentation (manual, Lean proofs) in
# another sibling (doc_VulkanFontEngine); vk_compute (optional GPU path) in a third sibling (src_VkCompute).
# Nothing is nested; override the paths with the cache variables below. FreeType (the test oracle) is the submodule
# test_VulkanFontEngine/third_party/freetype (git submodule update --init here): one copy only; the engine does not bundle it.
#
#   cmake -S test_VulkanFontEngine -B build -DVFE_TEST_FONTS_DIR=/path/to/fonts [-DVFE_TEST_VARFONTS_DIR=/dir1:/dir2]
#   cmake --build build && ctest --test-dir build --output-on-failure
#
# Tests are Debug-only (they link FreeType as the oracle), so the default build type is Debug. Tests whose
# fonts are missing report SKIPPED (exit 77), never "passed".
cmake_minimum_required(VERSION 3.20)
project(vulkan_font_engine_tests LANGUAGES C CXX)

set(VFE_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../src_VulkanFontEngine" CACHE PATH
    "Path of the engine repository (src_VulkanFontEngine)")
set(VFE_DOC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../doc_VulkanFontEngine" CACHE PATH
    "Path of the documentation repository (doc_VulkanFontEngine): test catalogue and Lean proofs")
set(VFE_VKC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../src_VkCompute" CACHE PATH
    "Path of the vk_compute engine repository (src_VkCompute), used by the GPU path of font_exact")

get_filename_component(VFE_SRC_DIR "${VFE_SRC_DIR}" ABSOLUTE BASE_DIR "${CMAKE_BINARY_DIR}")
get_filename_component(VFE_DOC_DIR "${VFE_DOC_DIR}" ABSOLUTE BASE_DIR "${CMAKE_BINARY_DIR}")
if(NOT EXISTS "${VFE_SRC_DIR}/CMakeLists.txt" OR NOT EXISTS "${VFE_SRC_DIR}/font.hh")
  message(FATAL_ERROR
    "test_VulkanFontEngine: the engine (src_VulkanFontEngine) was not found at '${VFE_SRC_DIR}'.\n"
    "Place src_VulkanFontEngine next to test_VulkanFontEngine, or pass -DVFE_SRC_DIR=/path/to/src_VulkanFontEngine.")
endif()
if(NOT EXISTS "${VFE_DOC_DIR}/manual/chapters")
  message(WARNING "test_VulkanFontEngine: doc_VulkanFontEngine not found at '${VFE_DOC_DIR}'. "
                  "The meta tests vfe_catalog_check and vfe_lean_proofs* will FAIL with a message. "
                  "Pass -DVFE_DOC_DIR=/path/to/doc_VulkanFontEngine.")
endif()
set(VFE_CORE_DIR "${VFE_SRC_DIR}")  # the engine sources are the root of src_VulkanFontEngine
# FreeType (the test oracle) is the submodule of THIS repository (third_party/freetype): never part of the engine.
set(VFE_THIRD_PARTY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
if(NOT EXISTS "${VFE_THIRD_PARTY_DIR}/freetype/CMakeLists.txt")
  message(FATAL_ERROR "test_VulkanFontEngine: FreeType not found at '${VFE_THIRD_PARTY_DIR}/freetype'. "
                      "Run `git submodule update --init` in test_VulkanFontEngine.")
endif()
# ft_oracle.hh (FreeType as oracle) is shared with the min_text_size host tool (tools/min_text_size, this repository).
include_directories("${CMAKE_CURRENT_SOURCE_DIR}/tools/min_text_size")

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type (tests need Debug)" FORCE)
endif()

include(CTest)  # BUILD_TESTING + enable_testing()

# The engine (library + shaders) as a subproject: here (not standalone) we ask for the shaders and for vk_compute.
set(VFE_BUILD_SHADERS ON CACHE BOOL "" FORCE)
set(VFE_WITH_VKC ON CACHE BOOL "" FORCE)
# The engine (library + shaders) as a subproject. It builds in this build tree (shaders in ${CMAKE_BINARY_DIR}/shaders).
add_subdirectory("${VFE_SRC_DIR}" "${CMAKE_BINARY_DIR}/vfe_src")

# ── Pure-logic tests (were core/CMakeLists.txt) (Debug-only, no framework) ─────────────────────────────
# Plain assert()-based exes matching core/tests/*.cc convention. gpos_kern_test
# links gpos_kern.cc ALONE — not font_core — so the parser stays checkable
# without FreeType or Vulkan. Don't "simplify" it into linking the
# library; that coupling is exactly what the split avoids.
if(NOT ANDROID AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    # The oracle: vendored FreeType, built only here.
    set(FT_DISABLE_ZLIB      ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_BZIP2     ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_PNG       ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_HARFBUZZ  ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_BROTLI    ON CACHE BOOL "" FORCE)
    add_subdirectory(${VFE_THIRD_PARTY_DIR}/freetype ${CMAKE_BINARY_DIR}/freetype)
    add_executable(gpos_kern_test tests/gpos_kern_test.cc ${VFE_CORE_DIR}/gpos_kern.cc)
    target_include_directories(gpos_kern_test PRIVATE ${VFE_CORE_DIR})
    if(MSVC)
        target_compile_options(gpos_kern_test PRIVATE /W3 /utf-8)
    else()
        target_compile_options(gpos_kern_test PRIVATE -Wall)
    endif()

    # sfnt_test compares the first-party sfnt reader with FreeType on every
    # bundled font and then abuses it with truncated and corrupted bytes. It
    # links sfnt.cc + FreeType (the oracle) and nothing else; run it under
    # -fsanitize=address,undefined to make "never reads out of bounds" a
    # checked statement. Argument: a directory of fonts to walk.
    add_executable(sfnt_test tests/sfnt_test.cc ${VFE_CORE_DIR}/sfnt.cc)

    # fuzz_test: T8 — own fuzzer (seeded mutations, adversarial fonts, memory and
    # time limits asserted). Links the three parsers and NOTHING else.
    add_executable(fuzz_test tests/fuzz_test.cc ${VFE_CORE_DIR}/sfnt.cc ${VFE_CORE_DIR}/glyph_outline.cc ${VFE_CORE_DIR}/variation.cc ${VFE_CORE_DIR}/cff_outline.cc ${VFE_CORE_DIR}/shaper.cc)
    target_include_directories(fuzz_test PRIVATE ${VFE_CORE_DIR})
    target_compile_options(fuzz_test PRIVATE $<$<NOT:$<BOOL:${MSVC}>>:-Wall>)

    # outline_synth_test: T7 — fonts BUILT IN MEMORY to reach the operators and
    # composite flags no bundled font uses (scaled/rotated components,
    # USE_MY_METRICS, seac, flex1, arithmetic), compared with FreeType.
    add_executable(outline_synth_test tests/outline_synth_test.cc ${VFE_CORE_DIR}/sfnt.cc
                   ${VFE_CORE_DIR}/glyph_outline.cc ${VFE_CORE_DIR}/variation.cc ${VFE_CORE_DIR}/cff_outline.cc)
    target_include_directories(outline_synth_test PRIVATE ${VFE_CORE_DIR})
    target_link_libraries(outline_synth_test PRIVATE freetype)
    target_compile_options(outline_synth_test PRIVATE $<$<NOT:$<BOOL:${MSVC}>>:-Wall>)

    # outline_compare_test: T7 — the first-party glyph outlines against FreeType,
    # point for point, on every glyph of every bundled font.
    add_executable(outline_compare_test tests/outline_compare_test.cc ${VFE_CORE_DIR}/sfnt.cc
                   ${VFE_CORE_DIR}/glyph_outline.cc ${VFE_CORE_DIR}/variation.cc ${VFE_CORE_DIR}/cff_outline.cc)
    target_include_directories(outline_compare_test PRIVATE ${VFE_CORE_DIR})
    target_link_libraries(outline_compare_test PRIVATE freetype)
    target_compile_options(outline_compare_test PRIVATE $<$<NOT:$<BOOL:${MSVC}>>:-Wall>)
    target_include_directories(sfnt_test PRIVATE ${VFE_CORE_DIR})
    target_link_libraries(sfnt_test PRIVATE freetype)
    if(MSVC)
        target_compile_options(sfnt_test PRIVATE /W3 /utf-8)
    else()
        target_compile_options(sfnt_test PRIVATE -Wall)
    endif()

    # glyph_raster_test links glyph_raster.cc + FreeType and NOTHING else — no
    # Vulkan, no RasterFont. Rasterizing an outline is the one part
    # of the raster text path that can be checked against arithmetic rather
    # than against a screenshot, and keeping it linkable alone is what makes
    # that possible. Same rule as gpos_kern_test above.
    add_executable(glyph_raster_test tests/glyph_raster_test.cc ${VFE_CORE_DIR}/glyph_raster.cc ${VFE_CORE_DIR}/sfnt.cc ${VFE_CORE_DIR}/glyph_outline.cc ${VFE_CORE_DIR}/variation.cc ${VFE_CORE_DIR}/cff_outline.cc)
    target_include_directories(glyph_raster_test PRIVATE ${VFE_CORE_DIR})
    target_link_libraries(glyph_raster_test PRIVATE freetype)
    if(MSVC)
        target_compile_options(glyph_raster_test PRIVATE /W3 /utf-8)
    else()
        target_compile_options(glyph_raster_test PRIVATE -Wall)
    endif()

    # area_raster_test is the quality gate for the GPU rasterizer: it measures
    # area_raster.hh's coverage against FreeType's, glyph by glyph. Same
    # linkage rule as glyph_raster_test — glyph_raster.cc + FreeType, nothing
    # else — because the whole point is to compare two rasterizers with no
    # engine, no Vulkan and no atlas in between.
    add_executable(area_raster_test tests/area_raster_test.cc ${VFE_CORE_DIR}/glyph_raster.cc ${VFE_CORE_DIR}/sfnt.cc ${VFE_CORE_DIR}/glyph_outline.cc ${VFE_CORE_DIR}/variation.cc ${VFE_CORE_DIR}/cff_outline.cc)
    target_include_directories(area_raster_test PRIVATE ${VFE_CORE_DIR})
    target_link_libraries(area_raster_test PRIVATE freetype)
    if(MSVC)
        target_compile_options(area_raster_test PRIVATE /W3 /utf-8)
    else()
        target_compile_options(area_raster_test PRIVATE -Wall)
    endif()

    # wide_math_test: the portable 128-bit mul/div (armeabi-v7a has no __int128) against the native one.
    add_executable(wide_math_test tests/wide_math_test.cc)
    target_include_directories(wide_math_test PRIVATE ${VFE_CORE_DIR})
    if(MSVC)
        target_compile_options(wide_math_test PRIVATE /W3 /utf-8)
    else()
        target_compile_options(wide_math_test PRIVATE -Wall)
    endif()
    # area_union_test: the overlap union against closed-form rectangle areas (header only, no fonts).
    add_executable(area_union_test tests/area_union_test.cc)
    target_include_directories(area_union_test PRIVATE ${VFE_CORE_DIR})
    if(MSVC)
        target_compile_options(area_union_test PRIVATE /W3 /utf-8)
    else()
        target_compile_options(area_union_test PRIVATE -Wall)
    endif()

    # raster_font_test measures the CACHE, not a rasterizer: how far a drawn
    # glyph lands from where the pen said, which is the text path's positional
    # fidelity in one number. It therefore needs the real RasterFont, so unlike
    # the two above it links raster_font.cc + gpos_kern.cc as well.
    add_executable(raster_font_test tests/raster_font_test.cc
                   ${VFE_CORE_DIR}/raster_font.cc ${VFE_CORE_DIR}/glyph_raster.cc ${VFE_CORE_DIR}/gpos_kern.cc ${VFE_CORE_DIR}/sfnt.cc ${VFE_CORE_DIR}/glyph_outline.cc ${VFE_CORE_DIR}/variation.cc ${VFE_CORE_DIR}/cff_outline.cc)
    target_include_directories(raster_font_test PRIVATE ${VFE_CORE_DIR})
    target_link_libraries(raster_font_test PRIVATE freetype)
    if(MSVC)
        target_compile_options(raster_font_test PRIVATE /W3 /utf-8)
    else()
        target_compile_options(raster_font_test PRIVATE -Wall)
    endif()

    # cell_key_test and shelf_packer_test link NOTHING AT ALL — both headers
    # are self-contained by design, and that is what lets the two pieces the
    # raster cache is built on be checked as arithmetic instead of as a
    # screenshot. Both replaced hand-written bit and shelf bookkeeping that was
    # silently wrong; see the headers' own comments. Keep them dependency-free.
    foreach(pure_test cell_key_test shelf_packer_test exact_math_test)
        add_executable(${pure_test} tests/${pure_test}.cc)
        target_include_directories(${pure_test} PRIVATE ${VFE_CORE_DIR})
        if(MSVC)
            target_compile_options(${pure_test} PRIVATE /W3 /utf-8)
        else()
            target_compile_options(${pure_test} PRIVATE -Wall)
        endif()
    endforeach()

    # not a test: time of exact::rasterize split into phases
    add_executable(exact_bench EXCLUDE_FROM_ALL tests/exact_bench.cc)
    target_include_directories(exact_bench PRIVATE ${VFE_CORE_DIR})
    target_compile_options(exact_bench PRIVATE -O2)

    # face_compare_test: RasterFace (first party) against FreeType, the oracle.
    add_executable(face_compare_test tests/face_compare_test.cc ${VFE_CORE_DIR}/glyph_raster.cc ${VFE_CORE_DIR}/sfnt.cc ${VFE_CORE_DIR}/glyph_outline.cc ${VFE_CORE_DIR}/variation.cc ${VFE_CORE_DIR}/cff_outline.cc)
    target_include_directories(face_compare_test PRIVATE ${VFE_CORE_DIR})
    target_link_libraries(face_compare_test PRIVATE freetype)
    if(MSVC)
        target_compile_options(face_compare_test PRIVATE /W3 /utf-8)
    else()
        target_compile_options(face_compare_test PRIVATE -Wall)
    endif()

    # shaper_test: the first-party GSUB/GPOS shaper against HarfBuzz, which is
    # only the oracle (system library, found with pkg-config). Absent HarfBuzz
    # the test is simply not built: the product never links it.
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(VFE_HARFBUZZ QUIET IMPORTED_TARGET harfbuzz)
    endif()
    if(VFE_HARFBUZZ_FOUND)
        add_executable(shaper_test tests/shaper_test.cc ${VFE_CORE_DIR}/shaper.cc ${VFE_CORE_DIR}/sfnt.cc)
        target_include_directories(shaper_test PRIVATE ${VFE_CORE_DIR})
        target_link_libraries(shaper_test PRIVATE PkgConfig::VFE_HARFBUZZ)
        target_compile_options(shaper_test PRIVATE $<$<NOT:$<BOOL:${MSVC}>>:-Wall>)
        list(APPEND VFE_EXTRA_TESTS shaper_test)
    else()
        message(STATUS "vfe: HarfBuzz not found, shaper_test not built (the shaper itself is unaffected)")
    endif()

    # var_compare_test (T15): variable instances against FreeType's variation
    # engine, point for point. Needs variable fonts (VFE_TEST_VARFONTS_DIR,
    # ':'-separated, searched recursively); skipped when there are none.
    add_executable(var_compare_test tests/var_compare_test.cc ${VFE_CORE_DIR}/glyph_raster.cc ${VFE_CORE_DIR}/sfnt.cc ${VFE_CORE_DIR}/glyph_outline.cc ${VFE_CORE_DIR}/variation.cc ${VFE_CORE_DIR}/cff_outline.cc)
    target_include_directories(var_compare_test PRIVATE ${VFE_CORE_DIR})
    target_link_libraries(var_compare_test PRIVATE freetype)
    target_compile_options(var_compare_test PRIVATE $<$<NOT:$<BOOL:${MSVC}>>:-Wall>)
    set(VFE_TEST_VARFONTS_DIR "" CACHE PATH "Directories (':'-separated) with variable fonts for var_compare_test")

    # outline_cache_test: the glyph-outline cache Exact text is built on.
    # outline_cache.cc + gpos_kern.cc (self-contained) + FreeType, nothing else.
    add_executable(outline_cache_test tests/outline_cache_test.cc ${VFE_CORE_DIR}/outline_cache.cc ${VFE_CORE_DIR}/gpos_kern.cc ${VFE_CORE_DIR}/sfnt.cc ${VFE_CORE_DIR}/glyph_outline.cc ${VFE_CORE_DIR}/variation.cc ${VFE_CORE_DIR}/cff_outline.cc)
    target_include_directories(outline_cache_test PRIVATE ${VFE_CORE_DIR})
    target_link_libraries(outline_cache_test PRIVATE freetype)
    if(MSVC)
        target_compile_options(outline_cache_test PRIVATE /W3 /utf-8)
    else()
        target_compile_options(outline_cache_test PRIVATE -Wall)
    endif()

    # CTest registration (only when the parent project enabled CTest). Tests
    # that need font assets take the fonts directory from VFE_TEST_FONTS_DIR and
    # exit 77 (reported as SKIPPED) when it is empty or wrong.
    set(VFE_TEST_FONTS_DIR "" CACHE PATH
        "Directory holding newcomputermodern/*.otf for the engine's font tests")
    if(BUILD_TESTING)
        foreach(t gpos_kern_test glyph_raster_test area_raster_test area_union_test wide_math_test raster_font_test
                  cell_key_test shelf_packer_test exact_math_test outline_cache_test sfnt_test outline_compare_test outline_synth_test fuzz_test face_compare_test var_compare_test ${VFE_EXTRA_TESTS})
            set(_arg ${VFE_TEST_FONTS_DIR})
            # gpos_kern_test alone wants the newcomputermodern directory itself.
            if(t STREQUAL "gpos_kern_test" AND VFE_TEST_FONTS_DIR)
                set(_arg ${VFE_TEST_FONTS_DIR}/newcomputermodern)
            endif()
            if(t STREQUAL "var_compare_test")
                set(_arg ${VFE_TEST_VARFONTS_DIR})
                if(NOT _arg)
                    set(_arg "")
                endif()
            endif()
            add_test(NAME vfe_${t} COMMAND $<TARGET_FILE:${t}> ${_arg})
            set_tests_properties(vfe_${t} PROPERTIES LABELS unit SKIP_RETURN_CODE 77)
        endforeach()
    endif()
endif()

# ── What was the root CMakeLists.txt: shader validation, discovery rules, Lean, catalogue, tools ──
if(TARGET vfe_shaders)
    find_program(_vfe_spirv_val NAMES spirv-val HINTS "$ENV{VULKAN_SDK}/bin" "$ENV{VULKAN_SDK}/Bin")
    if(BUILD_TESTING AND _vfe_spirv_val)
        add_test(NAME vfe_shaders_spirv_valid
                 COMMAND ${CMAKE_COMMAND} -DSPV_VAL=${_vfe_spirv_val}
                         -DSPV_DIR=${CMAKE_BINARY_DIR}/shaders
                         -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ValidateSpv.cmake)
        set_tests_properties(vfe_shaders_spirv_valid PROPERTIES LABELS unit)
    endif()
endif()

# The "vk_compute exists ONCE" rules of cmake/VfeVkCompute.cmake (engine), tried with dummy copies.
if(BUILD_TESTING)
    add_test(NAME vfe_vkc_discovery_test
             COMMAND ${CMAKE_COMMAND} -DENGINE=${VFE_SRC_DIR} -DWORK=${CMAKE_BINARY_DIR}/vkc_discovery_work
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/test_vkc_discovery.cmake)
    set_tests_properties(vfe_vkc_discovery_test PROPERTIES LABELS unit)

    # Formal proofs (Lean 4, models of engine formulas; they live in doc_VulkanFontEngine). Skipped (77) without `lake`.
    add_test(NAME vfe_lean_proofs COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tools/lean_check.sh ${VFE_DOC_DIR}/proofs)
    set_tests_properties(vfe_lean_proofs PROPERTIES LABELS proofs SKIP_RETURN_CODE 77)
    # Real-number proofs (Lean 4 + Mathlib in doc_VulkanFontEngine/proofs_real/). Skipped (77) without `lake`; needs a built Mathlib.
    add_test(NAME vfe_lean_proofs_real COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tools/lean_check.sh ${VFE_DOC_DIR}/proofs_real)
    set_tests_properties(vfe_lean_proofs_real PROPERTIES LABELS proofs SKIP_RETURN_CODE 77 TIMEOUT 3000)

    # Every ctest test must have an entry in the manual's test catalogue (doc_VulkanFontEngine/manual, chapter 5).
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME vfe_catalog_check COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_test_catalog.py
                 ${VFE_DOC_DIR}/manual/chapters/05-test-catalogue.tex)
        set_tests_properties(vfe_catalog_check PROPERTIES LABELS unit)
    endif()
endif()

# Silent absences are a trap: say which tests are NOT registered, and why.
if(BUILD_TESTING AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    if(NOT VFE_TEST_FONTS_DIR)
        message(WARNING "test_VulkanFontEngine: VFE_TEST_FONTS_DIR is not set (a directory holding newcomputermodern/NewCM10-Regular.otf). "
                        "vfe_exact_proto_test, vfe_exact_vkc_test and vfe_fidelity_gate_cff are NOT registered and the font tests report SKIPPED.")
    endif()
    set(_vfe_inter_found OFF)
    foreach(_d IN LISTS VFE_TEST_VARFONTS_DIR)
        string(REPLACE ":" ";" _dirs "${_d}")
        foreach(_dir IN LISTS _dirs)
            if(EXISTS "${_dir}/InterVariable.ttf")
                set(_vfe_inter_found ON)
            endif()
        endforeach()
    endforeach()
    if(NOT _vfe_inter_found)
        message(WARNING "test_VulkanFontEngine: VFE_TEST_VARFONTS_DIR is "
                        "'${VFE_TEST_VARFONTS_DIR}': no InterVariable.ttf found in it, so vfe_baker_check, vfe_r16_check and "
                        "vfe_fidelity_gate_truetype are NOT registered (they would silently disappear) and vfe_var_compare_test is SKIPPED. "
                        "Pass -DVFE_TEST_VARFONTS_DIR=/dir[:/dir2] with a directory containing InterVariable.ttf.")
    endif()
endif()

# Prototype tools (Vulkan, no product code).
option(VFE_BUILD_TOOLS "Build the engine's prototype/inspection tools" ON)
if(VFE_BUILD_TOOLS)
    add_subdirectory(tools/exact_proto)
    add_subdirectory(tools/bake_bench)
    add_subdirectory(tools/fidelity)
    add_subdirectory(tools/baker_check)
    add_subdirectory(tools/r16_check)
endif()
