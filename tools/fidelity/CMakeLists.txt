# T18/T19: the double-precision coverage reference and the engine's error against it.
add_executable(fidelity fidelity.cc)
target_include_directories(fidelity PRIVATE ${VFE_CORE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../exact_proto)
target_link_libraries(fidelity PRIVATE font_core)
if(TARGET freetype)
    # Debug only (the oracle): lets --freetype print FreeType's error against the same reference.
    target_link_libraries(fidelity PRIVATE freetype)
    target_compile_definitions(fidelity PRIVATE VFE_FIDELITY_FREETYPE=1)
endif()
add_test(NAME vfe_fidelity_selftest COMMAND fidelity --selftest)

# The gate that matters (T20): with the SHIPPED tuning, how far is Sharp from the exact
# coverage? Thresholds sit just above what was measured (0.92 CFF, 0.81 NewCM, 0.95
# Inter at the time) so a regression of the geometry or flattening fails here. Exit 77
# (skipped) when the fonts are not available.
if(BUILD_TESTING AND VFE_TEST_FONTS_DIR)
    add_test(NAME vfe_fidelity_gate_cff
             COMMAND fidelity --font ${VFE_TEST_FONTS_DIR}/newcomputermodern/NewCM10-Regular.otf --sizes 12,24,48,120 --cps ascii --assert-max 1.2 --assert-max-overlap 1.2)
    set_tests_properties(vfe_fidelity_gate_cff PROPERTIES SKIP_RETURN_CODE 77)
    foreach(_d IN LISTS VFE_TEST_VARFONTS_DIR)
        string(REPLACE ":" ";" _dirs "${_d}")
        foreach(_dir IN LISTS _dirs)
            if(EXISTS ${_dir}/InterVariable.ttf AND NOT TARGET _vfe_gate_tt_done)
                add_test(NAME vfe_fidelity_gate_truetype
                         COMMAND fidelity --font ${_dir}/InterVariable.ttf --sizes 12,24,48,120 --cps ascii --assert-max 1.3 --assert-max-overlap 1.3)
                set_tests_properties(vfe_fidelity_gate_truetype PROPERTIES SKIP_RETURN_CODE 77)
                add_custom_target(_vfe_gate_tt_done)
            endif()
        endforeach()
    endforeach()
endif()
