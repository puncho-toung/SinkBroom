# Phase 2C, stage 2C-3 (WP3.4): the editor's terrain cores (plan section 4: M3.1 edit form, M3.2a Z kernels, M3.2b interval
# strokes, M3.3 edge sweep and preview mesh, M3.4 AutoFit, M3.5' live unique-plane count), ported from
# plans/map-graph/phase2c/stages/2C-3/{core,replan/astra-1} to the vendored rev R exact headers (lib/ExactLib). C++17, no TB
# dependency. TC2: every TU that includes the core builds without FP contraction (GCC/clang -ffp-contract=off; MSVC 2022's
# /fp:precise does not contract).
add_library(TbTerrainLib STATIC)

target_sources(TbTerrainLib
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/core/StrokeInterval.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/core/StrokeZ.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/core/TerrainBudget.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/core/TerrainEdit.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/core/TerrainField.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/core/TerrainFit.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/core/TerrainPath.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/core/TerrainSweep.cpp
)

target_include_directories(TbTerrainLib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)
target_link_libraries(TbTerrainLib PUBLIC ExactLib)
target_compile_features(TbTerrainLib PUBLIC cxx_std_17)

if(MSVC)
  target_compile_options(TbTerrainLib PUBLIC /fp:precise)
else()
  target_compile_options(TbTerrainLib PUBLIC -ffp-contract=off)
endif()

# G3-1: the drafted checks as ctests (names terrain_*, so `ctest -R terrain` runs them). They read their fixtures from the
# claudespace plans tree that holds this checkout; without it they are not registered. Their sources (check/) are test
# code, not production: a check whose source is not in the tree is not registered either (review Q-F1).
get_filename_component(TB_CLAUDESPACE_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
if(EXISTS "${TB_CLAUDESPACE_ROOT}/plans/map-graph/phase2c/stages/2C-2/check")
  set(TB_TERRAIN_CHECKS m31_edit m32a_z m32b_interval check_fit_budget)
  # M3.3's check computes its oracle in __int128 (a GCC/clang extension): not built by MSVC
  if(NOT MSVC)
    list(APPEND TB_TERRAIN_CHECKS m33_sweep)
  endif()
  foreach(check ${TB_TERRAIN_CHECKS})
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/check/${check}.cpp")
      add_executable(TbTerrain_${check} ${CMAKE_CURRENT_SOURCE_DIR}/check/${check}.cpp)
      target_link_libraries(TbTerrain_${check} PRIVATE TbTerrainLib)
      add_test(NAME terrain_${check} COMMAND TbTerrain_${check} "${TB_CLAUDESPACE_ROOT}")
    endif()
  endforeach()
endif()
