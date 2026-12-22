# Drakkhen engine helpers subsystem -- CMake targets.
#
# Wired into the root CMakeLists.txt via add_subdirectory(src/engine/helpers)
# (after drakkhen_core and enable_testing()).
#
# Targets:
#   drakkhen_engine_helpers  static library (record/item/level-up/
#                            save-load helpers, string/stat/table
#                            utilities)
#   test_engine_helpers      CTest target (stat getters, fee/pay,
#                            heal/mp clamp, slots, give/build magic
#                            item, level-up, regen, clamps, rect
#                            overlap, byte swap, table accessors,
#                            packed transforms, message tables, save
#                            encode/decode round-trip, drk file open)
#
# The library links drakkhen_core for the platform layer (which
# carries rng.c since the 2026-11-28 integration; it used to be
# compiled into this library too).
#
# NOTE: the library declares (but does not define) the functions
# owned by other subsystems -- screens, spells, world, combat,
# scripts, sound, renderer, main -- as extern prototypes in
# helpers.h.  They resolve against the other subsystem libraries,
# which the test target links (see the Integration comment
# there); any test-local recording stubs shadow main_stubs
# entries by design.

add_library(drakkhen_engine_helpers STATIC
  helpers.c
)
# NOTE: the parent dir is required -- helpers.h includes
# engine_state.h, which lives in src/engine/ (same shape as the
# scripts library; without this the library does not compile).
target_include_directories(drakkhen_engine_helpers
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
)
target_link_libraries(drakkhen_engine_helpers PUBLIC drakkhen_core)

if(DRAKKHEN_BUILD_TESTS)
  add_executable(test_engine_helpers ../../../tests/test_engine_helpers.c)
  # Integration (2026-11-28): link every engine library so the
# cross-subsystem externs resolve to the real implementations
# (the test files used to define recording stubs for them).
target_link_libraries(test_engine_helpers PRIVATE
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--start-group>
  drakkhen_engine_helpers drakkhen_engine_combat drakkhen_engine_screens drakkhen_engine_renderer drakkhen_engine_scripts drakkhen_engine_spells drakkhen_engine_world drakkhen_creator drakkhen_engine_main_stubs
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--end-group>)
  target_include_directories(test_engine_helpers
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
    # INTEGRATION-2: the test observes the real renderer (framebuffer,
    # sprite blobs, font) so it includes renderer.h directly.
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../renderer"
    # INTEGRATION-2: the test observes the real combat mover (066d
    # clears each party record's mover step) via combat.h.
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../combat"
  )
  add_test(NAME engine_helpers
    COMMAND test_engine_helpers
      "${DRAKKHEN_UNPACKED_DIR}/DRAKM.01.bin"
      "${DRAKKHEN_GAME_DIR}"
  )
  # A hang must fail the test, not stall CTest (or a CI
  # job) indefinitely; 300 s is far above the slowest
  # observed run (~12 s, Release) even under sanitizers.
  set_tests_properties(engine_helpers PROPERTIES TIMEOUT 300)
endif()
