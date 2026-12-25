# Test of cmake/VfeVkCompute.cmake: the "vk_compute exists ONCE" rules, with
# dummy vk_compute folders (no real library needed, so it runs anywhere).
#   cmake -DENGINE=<src-vulkan-font-engine root> -DWORK=<scratch dir> -P cmake/test_vkc_discovery.cmake
# Every case configures a small project and checks the exit code AND the message.
if(NOT ENGINE OR NOT WORK)
  message(FATAL_ERROR "usage: cmake -DENGINE=<engine root> -DWORK=<scratch dir> -P test_vkc_discovery.cmake")
endif()
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
set(failures 0)

# The engine, reduced to what configuring needs, so a case can plant a copy inside it.
function(make_engine dir)
  file(MAKE_DIRECTORY "${dir}")
  foreach(item CMakeLists.txt cmake core shaders_src)
    if(IS_DIRECTORY "${ENGINE}/${item}")
      file(COPY "${ENGINE}/${item}" DESTINATION "${dir}")
    else()
      file(COPY "${ENGINE}/${item}" DESTINATION "${dir}")
    endif()
  endforeach()
endfunction()

function(dummy_vkc dir)  # a stand-in with the target name the real one defines
  file(MAKE_DIRECTORY "${dir}")
  file(WRITE "${dir}/CMakeLists.txt" "cmake_minimum_required(VERSION 3.20)\nproject(vk_compute CXX)\nadd_library(vkc INTERFACE)\n")
endfunction()

function(configure name src expect_ok must_match)
  execute_process(COMMAND ${CMAKE_COMMAND} -S "${src}" -B "${WORK}/b_${name}" -DCMAKE_BUILD_TYPE=Release ${ARGN}
                  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
  set(all "${out}\n${err}")
  set(ok TRUE)
  if(expect_ok AND NOT rc EQUAL 0)
    set(ok FALSE)
  elseif(NOT expect_ok AND rc EQUAL 0)
    set(ok FALSE)
  endif()
  if(must_match AND NOT all MATCHES "${must_match}")
    set(ok FALSE)
  endif()
  if(ok)
    message(STATUS "PASS ${name}")
  else()
    message(STATUS "FAIL ${name}: exit=${rc}, expected ${expect_ok}, must match '${must_match}'\n${all}")
    math(EXPR f "${failures} + 1")
    set(failures ${f} PARENT_SCOPE)
  endif()
endfunction()

# A. nothing found: configures, says it uses the CPU.
make_engine("${WORK}/engA")
configure(none_falls_back_to_cpu "${WORK}/engA" TRUE "runs on the CPU" -DVFE_VKC_DIR=${WORK}/nowhere -DVFE_BUILD_SHADERS=OFF)

# B. nothing found and the GPU is required: fails, says what to do.
configure(none_but_required "${WORK}/engA" FALSE "VFE_REQUIRE_GPU=ON" -DVFE_VKC_DIR=${WORK}/nowhere -DVFE_REQUIRE_GPU=ON -DVFE_BUILD_SHADERS=OFF)

# C. a copy inside the engine: fails, names it.
make_engine("${WORK}/engC")
dummy_vkc("${WORK}/engC/third_party/vk_compute")
configure(copy_inside_engine "${WORK}/engC" FALSE "INSIDE the engine.*third_party/vk_compute" -DVFE_BUILD_SHADERS=OFF)

# C2. the same with the new name of vk_compute (src-vulkan-compute-engine) planted inside the engine: fails too.
make_engine("${WORK}/engC2")
dummy_vkc("${WORK}/engC2/src-vulkan-compute-engine")
configure(src_vkcompute_inside_engine "${WORK}/engC2" FALSE "INSIDE the engine.*src-vulkan-compute-engine" -DVFE_BUILD_SHADERS=OFF)

# D. the program added one copy, the engine is pointed at another: fails, names both.
dummy_vkc("${WORK}/copyA/vk_compute")
dummy_vkc("${WORK}/copyB/vk_compute")
file(WRITE "${WORK}/prog/CMakeLists.txt" "cmake_minimum_required(VERSION 3.20)\nproject(host CXX)\nadd_subdirectory(${WORK}/copyA/vk_compute vkc_added)\nset(VFE_WITH_VKC ON CACHE BOOL \"\")\nadd_subdirectory(${WORK}/engA/core vfe_core)\n")
configure(two_copies "${WORK}/prog" FALSE "TWO different copies.*copyA.*copyB|TWO different copies.*copyB.*copyA" -DVFE_VKC_DIR=${WORK}/copyB/vk_compute)

# E. the program's copy and the engine's folder are the same one: works.
configure(same_copy_is_fine "${WORK}/prog" TRUE "added by the program" -DVFE_VKC_DIR=${WORK}/copyA/vk_compute)

if(failures GREATER 0)
  message(FATAL_ERROR "${failures} case(s) failed")
endif()
message(STATUS "all vk_compute discovery cases passed")
