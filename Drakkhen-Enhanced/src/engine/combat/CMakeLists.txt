# Drakkhen engine combat system -- CMake targets.
#
# Wired into the root CMakeLists.txt via add_subdirectory(src/engine/combat)
# (after drakkhen_core and enable_testing()).
#
# Targets:
#   drakkhen_engine_combat  static library (movement, hit-testing,
#                           damage, loot/XP, monster AI, ticks)
#   test_engine_combat      CTest target (mover, hit-testing,
#                           damage/loot/XP, monster creation and
#                           ticks, against the real DGROUP image)
#
# The library links drakkhen_core for the platform layer (which
# carries rng.c since the 2026-11-28 integration; it used to be
# compiled into this library too).
#
# NOTE: the library declares (but does not define) the functions
# owned by other subsystems -- helpers, world, screens, sound,
# renderer, scripts -- as extern prototypes in combat.h.  They
# resolve against the other subsystem libraries, which the test
# target links (see the Integration comment there); any
# test-local recording stubs shadow main_stubs entries by design.

add_library(drakkhen_engine_combat STATIC
  combat.c
  combat_monsters.c
)
# NOTE: the parent dir is required -- combat.h includes
# engine_state.h, which lives in src/engine/ (same shape as the
# spells/scripts libraries; without this the library does not
# compile).
target_include_directories(drakkhen_engine_combat
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
)
target_link_libraries(drakkhen_engine_combat PUBLIC drakkhen_core)

if(DRAKKHEN_BUILD_TESTS)
  add_executable(test_engine_combat ../../../tests/test_engine_combat.c)
  # Integration (2026-11-28): link every engine library so the
# cross-subsystem externs resolve to the real implementations
# (the test files used to define recording stubs for them).
target_link_libraries(test_engine_combat PRIVATE
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--start-group>
  drakkhen_engine_helpers drakkhen_engine_combat drakkhen_engine_screens drakkhen_engine_renderer drakkhen_engine_scripts drakkhen_engine_spells drakkhen_engine_world drakkhen_creator drakkhen_engine_main_stubs
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--end-group>)
  target_include_directories(test_engine_combat
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
  )
  add_test(NAME engine_combat
    COMMAND test_engine_combat
      "${DRAKKHEN_UNPACKED_DIR}/DRAKM.01.bin"
  )
  # A hang must fail the test, not stall CTest (or a CI
  # job) indefinitely; 300 s is far above the slowest
  # observed run (~12 s, Release) even under sanitizers.
  set_tests_properties(engine_combat PROPERTIES TIMEOUT 300)
endif()
