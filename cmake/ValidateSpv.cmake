# Runs spirv-val over every .spv in SPV_DIR; fails the test on the first invalid
# one, and fails if there is nothing to validate (an empty directory is a bug).
file(GLOB _spvs "${SPV_DIR}/*.spv")
if(NOT _spvs)
    message(FATAL_ERROR "no .spv files in ${SPV_DIR}: build the vfe_shaders target first")
endif()
foreach(_f ${_spvs})
    execute_process(COMMAND ${SPV_VAL} ${_f} RESULT_VARIABLE _r OUTPUT_VARIABLE _o ERROR_VARIABLE _o)
    if(NOT _r EQUAL 0)
        message(FATAL_ERROR "spirv-val failed for ${_f}:\n${_o}")
    endif()
    message(STATUS "valid: ${_f}")
endforeach()
