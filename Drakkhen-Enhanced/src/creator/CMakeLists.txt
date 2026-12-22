# Drakkhen character creator -- CMake targets.
#
# Wired in at the end of the root CMakeLists.txt:
#   add_subdirectory(src/creator)
#
# Targets:
#   drakkhen_creator  static library (the creator + the shared RNG)
#   creator           the creator executable (interactive + scripted)
#   test_creator      CTest target (RNG, logic, byte-identical save,
#                     scene decoder, sprite blitter)
#
# The creator links drakkhen_core for the platform layer, the BPE
# decoder, the asset loaders and the file helpers.  rng.c lives in
# drakkhen_core since the 2026-11-28 integration.

add_library(drakkhen_creator STATIC
  creator_logic.c
  creator_data.c
  creator_draw.c
  creator_ui.c
  creator_main.c
  scene.c
)
target_include_directories(drakkhen_creator
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_link_libraries(drakkhen_creator PUBLIC drakkhen_core)

add_executable(creator main.c)
target_link_libraries(creator PRIVATE drakkhen_creator)

if(DRAKKHEN_BUILD_TESTS)
  add_executable(test_creator ../../tests/test_creator.c)
  target_link_libraries(test_creator PRIVATE drakkhen_creator)
  target_include_directories(test_creator
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
  )
  target_include_directories(test_creator PRIVATE
    "${CMAKE_BINARY_DIR}")
  add_test(NAME creator
    COMMAND test_creator
      "${DRAKKHEN_REFERENCE_SAVE}"
      "${DRAKKHEN_GAME_DIR}"
  )
  # Corrupt-input CLI parser regressions (creator
  # script tokens/over-long lines, launcher menu over-long line).
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME cli_parsers
      COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/test_cli_parsers.py"
        "$<TARGET_FILE:creator>"
        "$<TARGET_FILE:drakkhen>")
    # PYTHONOPTIMIZE= (empty): the test is assert-based;
    # an inherited PYTHONOPTIMIZE would strip every check
    # into a false PASS (the script also refuses -O).
    set_tests_properties(cli_parsers PROPERTIES TIMEOUT 180
      ENVIRONMENT "PYTHONOPTIMIZE=")
  else()
    # Never silently drop the test (a no-Python
    # configure with a manually decoded reference save used
    # to report 19/19 instead of 21 with two tests missing).
    # Register a failing placeholder so the count and the
    # failure are both visible.
    message(WARNING
      "Python3 not found: cli_parsers test cannot run")
    add_test(NAME cli_parsers COMMAND ${CMAKE_COMMAND} -E false)
  endif()
  # A hang must fail the test, not stall CTest (or a CI
  # job) indefinitely; 300 s is far above the slowest
  # observed run (~12 s, Release) even under sanitizers.
  set_tests_properties(creator PROPERTIES TIMEOUT 300)
endif()
