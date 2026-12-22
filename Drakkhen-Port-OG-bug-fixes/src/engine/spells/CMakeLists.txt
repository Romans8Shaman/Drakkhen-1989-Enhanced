# Drakkhen engine spell system -- CMake targets.
#
# Wired into the root CMakeLists.txt via add_subdirectory(src/engine/spells)
# (after drakkhen_core and enable_testing()).
#
# Targets:
#   drakkhen_engine_spells  static library (the spell system + the
#                           shared RNG)
#   test_engine_spells      CTest target (spell-table layout, cast,
#                           effect slots, applier, spell_tick, IMPROV,
#                           magic items, targeting)
#
# The library links drakkhen_core for the platform layer (which
# carries rng.c since the 2026-11-28 integration; it used to be
# compiled into this library too).
#
# NOTE: the library declares (but does not define) the functions
# owned by other subsystems -- helpers, combat, world, screens,
# sound, renderer -- as extern prototypes in spells.h.  They
# resolve against the other subsystem libraries, which the test
# target links (see the Integration comment there); any
# test-local recording stubs shadow main_stubs entries by design.

add_library(drakkhen_engine_spells STATIC
  spells.c
)
# NOTE: the parent dir is required -- spells.h includes
# engine_state.h, which lives in src/engine/ (same shape as the
# scripts library; without this the library does not compile).
target_include_directories(drakkhen_engine_spells
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
)
target_link_libraries(drakkhen_engine_spells PUBLIC drakkhen_core)

if(DRAKKHEN_BUILD_TESTS)
  add_executable(test_engine_spells ../../../tests/test_engine_spells.c)
  # Integration (2026-11-28): link every engine library so the
# cross-subsystem externs resolve to the real implementations
# (the test files used to define recording stubs for them).
target_link_libraries(test_engine_spells PRIVATE
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--start-group>
  drakkhen_engine_helpers drakkhen_engine_combat drakkhen_engine_screens drakkhen_engine_renderer drakkhen_engine_scripts drakkhen_engine_spells drakkhen_engine_world drakkhen_creator drakkhen_engine_main_stubs
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--end-group>)
  target_include_directories(test_engine_spells
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
    # INTEGRATION-2: the test observes the real renderer (framebuffer,
    # sprite blobs) for the 00c4 effect drawing, so it includes
    # renderer.h directly.
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../renderer"
    # INTEGRATION-2: the test observes the real combat mover (1ed1 /
    # 1537 move placement), so it includes combat.h directly.
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../combat"
    # INTEGRATION-2: the test uses the real world door accessors
    # (00b8/00fc) for the 100a/10df door checks.
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../world"
  )
  add_test(NAME engine_spells
    COMMAND test_engine_spells
      "${DRAKKHEN_UNPACKED_DIR}/DRAKM.01.bin"
  )
  # A hang must fail the test, not stall CTest (or a CI
  # job) indefinitely; 300 s is far above the slowest
  # observed run (~12 s, Release) even under sanitizers.
  set_tests_properties(engine_spells PROPERTIES TIMEOUT 300)
endif()
