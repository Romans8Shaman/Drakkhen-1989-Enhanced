# Drakkhen engine world system -- CMake targets.
#
# Wired into the root CMakeLists.txt via add_subdirectory(src/engine/world)
# (after drakkhen_core and enable_testing()).
#
# Targets:
#   drakkhen_engine_world  static library (the world system:
#                          zones/map, movement/physics, view
#                          computation, travel, scene decoder)
#   test_engine_world      CTest target (behavioral checks against
#                          the real DGROUP image, the scene decoder,
#                          the spawn/placement/animation code, the
#                          travel steps and the intro screen)
#
# The library links drakkhen_core for the platform layer, the BPE
# decoder, the asset loaders and the file helpers.  rng.c lives in
# drakkhen_core since the 2026-11-28 integration.  The world library
# needs it: dk_lcg_rand is called by
# the spawn/travel/intro code (04ab, 0798, 0c21, 139c, 22db:0003,
# 0283, 0ae4, 0b8c, 157d), and the test drives the fixed RNG
# sequences through dk_lcg_state.
#
# The test target links every engine library so cross-subsystem
# externs resolve to the real implementations (see the
# Integration comment there); any test-local recording stubs
# shadow main_stubs entries by design.

add_library(drakkhen_engine_world STATIC
  world.c
)
target_include_directories(drakkhen_engine_world
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
)
target_link_libraries(drakkhen_engine_world PUBLIC drakkhen_core)

if(DRAKKHEN_BUILD_TESTS)
  add_executable(test_engine_world ../../../tests/test_engine_world.c)
  # Integration (2026-11-28): link every engine library so the
# cross-subsystem externs resolve to the real implementations
# (the test files used to define recording stubs for them).
target_link_libraries(test_engine_world PRIVATE
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--start-group>
  drakkhen_engine_helpers drakkhen_engine_combat drakkhen_engine_screens drakkhen_engine_renderer drakkhen_engine_scripts drakkhen_engine_spells drakkhen_engine_world drakkhen_creator drakkhen_engine_main_stubs
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--end-group>)
  target_include_directories(test_engine_world
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
    # INTEGRATION-2: the test observes the real renderer (framebuffer,
    # sprite blobs, clip) for the drawing checks, so it includes
    # renderer.h directly.
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../renderer"
    # INTEGRATION-2: the 139c intro calls dk_11dc_073f, which needs
    # the attached screens state, so the test includes screens.h.
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../screens"
  )
  add_test(NAME engine_world
    COMMAND test_engine_world "${DRAKKHEN_GAME_DIR}"
            "${DRAKKHEN_UNPACKED_DIR}/DRAKM.01.bin"
  )
  # A hang must fail the test, not stall CTest (or a CI
  # job) indefinitely; 300 s is far above the slowest
  # observed run (~12 s, Release) even under sanitizers.
  set_tests_properties(engine_world PROPERTIES TIMEOUT 300)
endif()
