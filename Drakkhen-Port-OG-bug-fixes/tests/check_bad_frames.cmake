# Run the game with an invalid --frames value and require
# both the usage error text and a non-zero (usage) exit code.
# PASS_REGULAR_EXPRESSION alone ignored the exit code, so a
# build that printed the error and then exited 0 still passed.
# Expected -D variables: DRAKKHEN_EXE, GAME_DIR.
execute_process(
  COMMAND "${DRAKKHEN_EXE}" --game-dir "${GAME_DIR}"
          --headless --frames abc
  RESULT_VARIABLE _rc
  OUTPUT_VARIABLE _out
  ERROR_VARIABLE _err
  TIMEOUT 25)
if(NOT _rc EQUAL 2)
  message(FATAL_ERROR
    "bad --frames: exit code ${_rc}, expected 2; "
    "stdout: ${_out} stderr: ${_err}")
endif()
if(NOT "${_out}${_err}" MATCHES "--frames must be an integer")
  message(FATAL_ERROR
    "bad --frames: usage error text missing; "
    "stdout: ${_out} stderr: ${_err}")
endif()
