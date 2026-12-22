# Drakkhen engine main subsystem -- CMake targets.
#
# Wired into the root CMakeLists.txt via add_subdirectory(src/engine/main)
# (after the seven engine libraries and the creator target).
#
# Targets:
#   drakkhen_engine_main  static library (the 41 main-module
#                         functions, dk_input_pump, the 2998:0216
#                         interpolation, the two stopgaps
#                         2435:0bd2 / 1564:02be, and the launcher
#                         joystick calibration -- see NOTES.md)
#   drakkhen             the engine executable (launcher + engine
#                         entry, engine_main.c)
#   test_engine_main      CTest target (frame-order test, input-pump
#                         test, headless-run test)
#
# Main-stubs entries shadowed by this library: main defines
#   dk_eng_FUN_1055_00fe, 015c, 031a, 040b, 0633, 0875, 0a0b, 0bc5,
#   0d1e, 0f1e, 0f53, 12b9, dk_eng_FUN_13ad_048d, 1448, 16a4,
#   dk_eng_FUN_2435_0bd2, dk_input_pump, dk_eng_FUN_2998_0216,
# and same-named entries remain in src/engine/main_stubs/ BY DESIGN
# (shadowed class): the subsystem tests, which do not link this
# library, need them, and production links this library first so
# the real definitions win.  Do not delete them.  See
# src/engine/main_stubs/README.md for the entry classes.
# (The 1055:0007/0395/04dd/05ad/0979/0a5b/0c4b/0ca7/0eb9/0ee5/0ff8/
# 10da/1190/1202, 13ad:0749/10f5/1137/1180/1205/13d8/14d9/17ea/182f,
# 22db:14e7/14e8, 2e52:000c/003f and 1564:02be functions main defines
# have no stub files -- they were never in main_stubs.)
#
# The library links drakkhen_core for the platform layer and the
# seven engine libraries for the cross-subsystem callees (the same
# cyclic pattern as the integration: each engine library PUBLIC-links
# the other six, so the main library links them all).

add_library(drakkhen_engine_main STATIC
  main.c
  launcher_calibration.c
)
# NOTE: the parent dir is required -- main.h includes engine_state.h,
# which lives in src/engine/ (same shape as the helpers library).
target_include_directories(drakkhen_engine_main
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
)
target_link_libraries(drakkhen_engine_main PUBLIC
  drakkhen_core
  drakkhen_engine_helpers drakkhen_engine_combat drakkhen_engine_screens
  drakkhen_engine_renderer drakkhen_engine_scripts drakkhen_engine_spells
  drakkhen_engine_world
)

# The engine executable.  Links the main library, the seven engine
# libraries, the creator (the launcher's F1 path) and the core, plus
# main_stubs for the unshadowed adapter/no-op entries production
# runs (see src/engine/main_stubs/README.md).  The main library
# comes first in the group so its definitions win over the
# shadowed main_stubs entries of the same name.
add_executable(drakkhen engine_main.c)
target_include_directories(drakkhen PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/.."
)
target_link_libraries(drakkhen PRIVATE
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--start-group>
  drakkhen_engine_main
  drakkhen_engine_helpers drakkhen_engine_combat drakkhen_engine_screens
  drakkhen_engine_renderer drakkhen_engine_scripts drakkhen_engine_spells
  drakkhen_engine_world
  drakkhen_creator drakkhen_core drakkhen_engine_main_stubs
  $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--end-group>
)

if(DRAKKHEN_BUILD_TESTS)
  add_executable(test_engine_main ../../../tests/test_engine_main.c)
  # Link every engine library so the cross-subsystem externs resolve
  # to the real implementations, plus main_stubs for its unshadowed
  # entries.  The main library comes first so its definitions win
  # over the shadowed main_stubs entries of the same name.
  target_link_libraries(test_engine_main PRIVATE
    $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--start-group>
    drakkhen_engine_main
    drakkhen_engine_helpers drakkhen_engine_combat drakkhen_engine_screens
    drakkhen_engine_renderer drakkhen_engine_scripts drakkhen_engine_spells
    drakkhen_engine_world
    drakkhen_creator drakkhen_core drakkhen_engine_main_stubs
    $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--end-group>)
  target_include_directories(test_engine_main
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
  )
  add_test(NAME engine_main
    COMMAND test_engine_main
      "${DRAKKHEN_UNPACKED_DIR}/DRAKM.01.bin"
      "${DRAKKHEN_REFERENCE_SAVE}"
      "${DRAKKHEN_GAME_DIR}"
  )

  # Wave 3: the scripted playthrough test (walk, turn, select,
  # weapon-mode toggle, spell step, cast, temple, building
  # detection, character-screen open, save determinism +
  # round-trip).  Same link pattern as test_engine_main; the
  # test file defines its own 2b27:01ef (0x80) shadowing the
  # main_stubs entry.
  add_executable(test_engine_playthrough ../../../tests/test_engine_playthrough.c)
  target_link_libraries(test_engine_playthrough PRIVATE
    $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--start-group>
    drakkhen_engine_main
    drakkhen_engine_helpers drakkhen_engine_combat drakkhen_engine_screens
    drakkhen_engine_renderer drakkhen_engine_scripts drakkhen_engine_spells
    drakkhen_engine_world
    drakkhen_creator drakkhen_core drakkhen_engine_main_stubs
    $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--end-group>)
  target_include_directories(test_engine_playthrough
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
  )
  add_test(NAME engine_playthrough
    COMMAND test_engine_playthrough
      "${DRAKKHEN_UNPACKED_DIR}/DRAKM.01.bin"
      "${DRAKKHEN_REFERENCE_SAVE}"
      "${DRAKKHEN_GAME_DIR}"
  )
  # A hang must fail the test, not stall CTest (or a CI
  # job) indefinitely; 300 s is far above the slowest
  # observed run (~12 s, Release) even under sanitizers.
  set_tests_properties(engine_main engine_playthrough
    PROPERTIES TIMEOUT 300)

  # Full gameplay matrix: creator -> engine -> continue (six
  # parties), solo/pair rotations, party systems (select/cast/
  # temple/poison/death), night clock, the full credits
  # sequence twice, and (Enhanced) the combined QoL run.  The
  # version tag selects only the documented intended version
  # differences (poison first tick, night count).
  add_executable(test_engine_matrix ../../../tests/test_engine_matrix.c)
  target_link_libraries(test_engine_matrix PRIVATE
    $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--start-group>
    drakkhen_engine_main
    drakkhen_engine_helpers drakkhen_engine_combat drakkhen_engine_screens
    drakkhen_engine_renderer drakkhen_engine_scripts drakkhen_engine_spells
    drakkhen_engine_world
    drakkhen_creator drakkhen_core drakkhen_engine_main_stubs
    $<$<AND:$<OR:$<C_COMPILER_ID:GNU>,$<AND:$<C_COMPILER_ID:Clang>,$<NOT:$<PLATFORM_ID:Windows>>>>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wl,--end-group>)
  target_include_directories(test_engine_matrix
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.."
  )
  add_test(NAME engine_matrix
    COMMAND test_engine_matrix
      "${DRAKKHEN_UNPACKED_DIR}/DRAKM.01.bin"
      "${DRAKKHEN_REFERENCE_SAVE}"
      "${DRAKKHEN_GAME_DIR}"
      enhanced
  )
  set_tests_properties(engine_matrix PROPERTIES TIMEOUT 300)

  # Headless CLI termination.  Both bounded runs must
  # complete their frames and exit 0 (the load-save resume and
  # the full 182f path through the drive-selection dialogue);
  # an invalid --frames value is a usage error, not an unbounded
  # run.  TIMEOUT turns any regression hang into a test failure.
  add_test(NAME headless_cli_load_save
    COMMAND drakkhen
      --game-dir "${DRAKKHEN_GAME_DIR}"
      --headless --frames 16
      --load-save
        "${DRAKKHEN_REFERENCE_SAVE}"
      --save-out "${CMAKE_CURRENT_BINARY_DIR}/headless_cli_out.sav"
  )
  add_test(NAME headless_cli_full_path
    COMMAND drakkhen
      --game-dir "${DRAKKHEN_GAME_DIR}"
      --headless --frames 16
  )
  add_test(NAME headless_cli_bad_frames
    COMMAND ${CMAKE_COMMAND}
      "-DDRAKKHEN_EXE=$<TARGET_FILE:drakkhen>"
      "-DGAME_DIR=${DRAKKHEN_GAME_DIR}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/check_bad_frames.cmake"
  )
  set_tests_properties(headless_cli_load_save
                       headless_cli_full_path
                       headless_cli_bad_frames
    PROPERTIES TIMEOUT 30)
  # Not WILL_FAIL: that passed on ANY failure (a crash before the
  # argument parse, missing game files), so the regression this
  # guards could return unnoticed.  The check script requires
  # both the usage error text and exit code 2;
  # PASS_REGULAR_EXPRESSION alone ignored the exit code.
endif()
