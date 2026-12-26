# T11 prototype of exact GPU coverage (docs/06). Needs Vulkan and the compiled
# shaders (vfe_shaders); built from the engine's root CMakeLists only.
find_package(Vulkan)
if(NOT Vulkan_FOUND)
    message(STATUS "exact_proto: Vulkan not found, not built")
    return()
endif()
add_executable(exact_proto exact_proto.cc)
target_include_directories(exact_proto PRIVATE ${VFE_CORE_DIR})
target_link_libraries(exact_proto PRIVATE font_core Vulkan::Vulkan)
# The T11 prototype is a parity experiment with the pre-T20 Sharp: 1/128 px, 256 steps (matches exact_flatten.slang's defaults).
target_compile_definitions(exact_proto PRIVATE VFE_EXACT_TOL_DENOM=128 VFE_EXACT_MAX_STEPS=256)
target_compile_definitions(exact_proto PRIVATE VFE_SPV_DIR="${CMAKE_BINARY_DIR}/shaders")
if(TARGET vfe_shaders)
    add_dependencies(exact_proto vfe_shaders vfe_shaders_exact)
endif()
# Regression gate: CPU model == Sharp bytes, GPU within 1/255 of the CPU model,
# error against the double reference below a bound. SKIPPED (77) without a
# Vulkan device, the font, or the compiled shaders.
if(BUILD_TESTING AND VFE_TEST_FONTS_DIR)
    add_test(NAME vfe_exact_proto_test
             COMMAND exact_proto --assert --font ${VFE_TEST_FONTS_DIR}/newcomputermodern/NewCM10-Regular.otf
                     --spv ${CMAKE_BINARY_DIR}/shaders)
    set_tests_properties(vfe_exact_proto_test PROPERTIES SKIP_RETURN_CODE 77 LABELS unit)
endif()

# Parity gate: the integer formulas of exact_parity.slang against the CPU on every GPU with shaderInt64. Needs only the
# compiled probe shader (no font): SKIPPED (77) without a device, without 64-bit integers or without the shader.
if(TARGET vkc)
    add_executable(exact_parity_test exact_parity_test.cc)
    target_include_directories(exact_parity_test PRIVATE ${VFE_CORE_DIR})
    target_link_libraries(exact_parity_test PRIVATE vkc)
    target_compile_definitions(exact_parity_test PRIVATE VFE_SPV_DIR="${CMAKE_BINARY_DIR}/shaders")
    if(TARGET vfe_shaders_exact)
        add_dependencies(exact_parity_test vfe_shaders_exact)
    endif()
    if(BUILD_TESTING)
        add_test(NAME vfe_exact_parity_test COMMAND exact_parity_test --spv ${CMAKE_BINARY_DIR}/shaders)
        set_tests_properties(vfe_exact_parity_test PROPERTIES SKIP_RETURN_CODE 77 LABELS unit)
    endif()
endif()

# T12 gate: the engine's exact rasterizer through the program's single vk_compute
# (only when the build found one). The test plays the host program: it creates
# its own VkDevice and imports it with vkc::import_device.
if(TARGET vkc)
    add_executable(exact_vkc_test exact_vkc_test.cc)
    target_include_directories(exact_vkc_test PRIVATE ${VFE_CORE_DIR})
    target_link_libraries(exact_vkc_test PRIVATE font_exact vkc Vulkan::Vulkan)
    target_compile_definitions(exact_vkc_test PRIVATE VFE_SPV_DIR="${CMAKE_BINARY_DIR}/shaders" VKC_AVAILABLE=1)
    if(TARGET vfe_shaders)
        add_dependencies(exact_vkc_test vfe_shaders vfe_shaders_exact)
    endif()
    if(BUILD_TESTING AND VFE_TEST_FONTS_DIR)
        add_test(NAME vfe_exact_vkc_test
                 COMMAND exact_vkc_test --font ${VFE_TEST_FONTS_DIR}/newcomputermodern/NewCM10-Regular.otf
                         --spv ${CMAKE_BINARY_DIR}/shaders)
        set_tests_properties(vfe_exact_vkc_test PROPERTIES SKIP_RETURN_CODE 77 LABELS unit)
    endif()
endif()
