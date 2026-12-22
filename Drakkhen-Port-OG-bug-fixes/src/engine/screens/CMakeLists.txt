# Drakkhen engine screens subsystem -- CMake targets.
#
# Wired into the root CMakeLists.txt via add_subdirectory(src/engine/screens)
# (after drakkhen_core and enable_testing()).
#
# Targets:
#   drakkhen_engine_screens  static library (inventory / character /
#                            dialogue / shop / temple UI, F-key
#                            handlers, message screens -- 109 CSV
#                            functions plus 11dc:1c58 and 2743:062d)
#   test_engine_screens      CTest target (behavioural checks
#                            against the real DGROUP image from
#                            unpacked/DRAKM.01.bin)
#
# The library links drakkhen_core for the platform layer, the BPE
# decoder, the asset loaders and the file helpers.  rng.c lives in
# drakkhen_core since the 2026-11-28 integration.  The screens
# library needs it: dk_lcg_rand is called by the shop haggle, the
# 0198 blit gate and the 261b spell hotkeys, and the test drives
# the fixed RNG sequences through dk_lcg_set_state.
#
# The test target links every engine library so cross-subsystem
# externs resolve to the real implementations (see the
# Integration comment there); any test-local recording stubs
# shadow main_stubs entries by design.

add_library(drakkhen_engine_screens STATIC
  screens.c
)
target_include_directories(drakkhen_engine_screens
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
)
target_link_libraries(drakkhen_engine_screens PUBLIC drakkhen_core)

if(DRAKKHEN_BUILD_TESTS)
  add_executable(test_engine_screens ../../../tests/test_engine_screens.c)
  # Integration (2026-11-28): link every engine library so the
# cross-subsystem externs resolve to the real implementations
# (the test files used to define recording stubs for them).
target_link_libraries(test_engine_screens PRIVATE
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--start-group>
  drakkhen_engine_helpers drakkhen_engine_combat drakkhen_engine_screens drakkhen_engine_renderer drakkhen_engine_scripts drakkhen_engine_spells drakkhen_engine_world drakkhen_creator drakkhen_engine_main_stubs
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--end-group>)
  target_include_directories(test_engine_screens
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
    # INTEGRATION-2: the test observes the real renderer (framebuffer,
    # sprite blobs, font) so it includes renderer.h directly.
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../renderer"
    # INTEGRATION-2: the test observes the real combat mover (066d
    # clears each party record's mover step) via combat.h.
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../combat"
  )
  add_test(NAME engine_screens
    COMMAND test_engine_screens
            "${DRAKKHEN_UNPACKED_DIR}/DRAKM.01.bin"
      "${DRAKKHEN_GAME_DIR}"
  )
  # A hang must fail the test, not stall CTest (or a CI
  # job) indefinitely; 300 s is far above the slowest
  # observed run (~12 s, Release) even under sanitizers.
  set_tests_properties(engine_screens PROPERTIES TIMEOUT 300)
endif()
