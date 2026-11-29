add_library(ExactLib INTERFACE)

# Phase 2C (TC8): the exact core, vendored byte-identical from the engine (neo/idlib/exact/); header-only, C++17,
# no STL. SYSTEM keeps the strict warning set of the including targets off the vendored text.
target_include_directories(ExactLib SYSTEM INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
