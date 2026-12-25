# T13: per-stage cost of the Sharp CPU bake, plus a hash of every byte it makes.
add_executable(bake_bench bake_bench.cc)
target_include_directories(bake_bench PRIVATE ${VFE_CORE_DIR})
target_link_libraries(bake_bench PRIVATE font_core)
