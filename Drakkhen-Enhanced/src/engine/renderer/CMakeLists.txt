# Drakkhen engine renderer -- CMake targets.
#
# Wired into the root CMakeLists.txt via add_subdirectory(src/engine/renderer)
# (after drakkhen_core and enable_testing()).
#
# Targets:
#   drakkhen_engine_renderer  static library (the renderer: the
#                             primitives in renderer.c plus the 40
#                             CSV game functions in renderer_game.c)
#   test_engine_renderer      CTest target (behavioural checks that
#                             render into the framebuffer and compare
#                             pixels/regions against the original's
#                             algorithms; the font test reads the
#                             real game files from the game dir)
#
# The library links drakkhen_core for the platform layer, the BPE
# decoder and the asset loaders. rng.c lives in drakkhen_core
# since the 2026-11-28 integration. The renderer needs it:
# dk_eng_rand_n (FUN_2429_000f)
# calls dk_lcg_rand, and the tests drive the fixed RNG sequences
# through dk_lcg_state.
#
# The test target links every engine library so cross-subsystem
# externs resolve to the real implementations (see the
# Integration comment there); any test-local recording stubs
# shadow main_stubs entries by design.

add_library(drakkhen_engine_renderer STATIC
  renderer.c
  renderer_game.c
  renderer_loader.c
  renderer_chunk_loader.c
  renderer_file_loader.c
)
target_include_directories(drakkhen_engine_renderer
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
)
target_link_libraries(drakkhen_engine_renderer PUBLIC drakkhen_core)

if(DRAKKHEN_BUILD_TESTS)
  add_executable(test_engine_renderer ../../../tests/test_engine_renderer.c)
  # Integration (2026-11-28): link every engine library so the
# cross-subsystem externs resolve to the real implementations
# (the test files used to define recording stubs for them).
target_link_libraries(test_engine_renderer PRIVATE
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--start-group>
  drakkhen_engine_helpers drakkhen_engine_combat drakkhen_engine_screens drakkhen_engine_renderer drakkhen_engine_scripts drakkhen_engine_spells drakkhen_engine_world drakkhen_creator drakkhen_engine_main_stubs
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--end-group>)
  target_include_directories(test_engine_renderer
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
  )
  add_test(NAME engine_renderer
    COMMAND test_engine_renderer "${DRAKKHEN_GAME_DIR}"
  )
  # A hang must fail the test, not stall CTest (or a CI
  # job) indefinitely; 300 s is far above the slowest
  # observed run (~12 s, Release) even under sanitizers.
  set_tests_properties(engine_renderer PROPERTIES TIMEOUT 300)
endif()
