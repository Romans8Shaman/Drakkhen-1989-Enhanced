# Stage 31 mechanics smart script: differential probe + CTest.
# Stage 39: the differential binary path now uses
# DRAKKHEN_UNPACKED_DIR; the old tmp-scratch relative path did
# not exist in the repo layout, so the differential silently
# skipped in every repo CTest run.
# dk_mech_probe links the real engine subsystem libraries (same set
# as the subsystem tests) so dk_mechanics.py can assert its
# mathematical predictions against the actual port functions.
add_executable(dk_mech_probe dk_mech_probe.c)
target_link_libraries(dk_mech_probe PRIVATE
  drakkhen_engine_helpers
  drakkhen_engine_combat
  drakkhen_engine_screens
  drakkhen_engine_renderer
  drakkhen_engine_scripts
  drakkhen_engine_spells
  drakkhen_engine_world
  drakkhen_engine_main_stubs
  drakkhen_core)
target_include_directories(dk_mech_probe PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../src/engine"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../src/engine/combat"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../src/engine/helpers"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../src/engine/screens"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../src/engine/renderer"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../src/engine/scripts"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../src/engine/spells"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../src/engine/world")

if(DRAKKHEN_BUILD_TESTS)
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME mechanics_script
      COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/test_mechanics.py"
        "$<TARGET_FILE:dk_mech_probe>"
        "${DRAKKHEN_UNPACKED_DIR}/DRAKM.01.bin")
  else()
    # Stage 62: failing placeholder, never a silent skip
    # (see src/creator/CMakeLists.txt cli_parsers).
    message(WARNING
      "Python3 not found: mechanics_script test cannot run")
    add_test(NAME mechanics_script
      COMMAND ${CMAKE_COMMAND} -E false)
  endif()
endif()
