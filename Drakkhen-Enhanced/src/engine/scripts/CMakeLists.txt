# Drakkhen engine script system -- CMake targets.
#
# Wired into the root CMakeLists.txt via add_subdirectory(src/engine/scripts)
# (after drakkhen_core and enable_testing()).
#
# Targets:
#   drakkhen_engine_scripts  static library (the script system)
#   test_engine_scripts      CTest target (evaluator, dispatcher,
#                            script-data parsing against the real
#                            game files, the 1631 recovery)
#
# The library links drakkhen_core for the platform layer, the BPE
# decoder, the asset loaders and the file helpers.  rng.c lives in
# drakkhen_core since the 2026-11-28 integration.  The scripts
# library needs it: dk_lcg_rand/dk_lfsr_rand are called by the
# evaluator (0535) and the reward/spawn code, and the test drives
# the fixed RNG sequences through dk_lcg_state/dk_lfsr_state.
#
# The test target links every engine library so cross-subsystem
# externs resolve to the real implementations (see the
# Integration comment there); any test-local recording stubs
# shadow main_stubs entries by design.

add_library(drakkhen_engine_scripts STATIC
  scripts.c
)
target_include_directories(drakkhen_engine_scripts
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
)
target_link_libraries(drakkhen_engine_scripts PUBLIC drakkhen_core)

if(DRAKKHEN_BUILD_TESTS)
  add_executable(test_engine_scripts ../../../tests/test_engine_scripts.c)
  # Integration (2026-11-28): link every engine library so the
# cross-subsystem externs resolve to the real implementations
# (the test files used to define recording stubs for them).
target_link_libraries(test_engine_scripts PRIVATE
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--start-group>
  drakkhen_engine_helpers drakkhen_engine_combat drakkhen_engine_screens drakkhen_engine_renderer drakkhen_engine_scripts drakkhen_engine_spells drakkhen_engine_world drakkhen_creator drakkhen_engine_main_stubs
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--end-group>)
  target_include_directories(test_engine_scripts
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
  )
  add_test(NAME engine_scripts
    COMMAND test_engine_scripts "${DRAKKHEN_GAME_DIR}"
            "${DRAKKHEN_UNPACKED_DIR}/DRAKM.01.bin"
  )
  # A hang must fail the test, not stall CTest (or a CI
  # job) indefinitely; 300 s is far above the slowest
  # observed run (~12 s, Release) even under sanitizers.
  set_tests_properties(engine_scripts PROPERTIES TIMEOUT 300)
endif()
