# Drakkhen sound -- CMake targets ().
#
# Wired into the root CMakeLists.txt via add_subdirectory(src/sound)
# plus target_link_libraries(drakkhen_core PUBLIC drakkhen_sound)
# (after drakkhen_core and enable_testing()).
#
# The link line is REQUIRED, not optional: the platform layer
# (src/platform_sdl2.c and src/platform_stub.c) drives the sound
# engine, so drakkhen_core needs both the sound headers and the
# sound library.  Because drakkhen_sound's include directories are
# PUBLIC, the single link line supplies both.
#
# Targets:
#   drakkhen_sound  static library (IFGM sequencer + PC-speaker
#                   sequencer + sound engine + Nuked-OPL3 core)
#   test_sound      CTest target (BPE decode, OPL2 smoke test, IFGM
#                   contract, sequencer, speaker, game-side sound)
#
# drakkhen_sound depends on NOTHING in drakkhen_core (music.c and
# speaker.c are standalone; the platform files own the BPE decoding
# and hand decoded banks over).  The dependency runs the other way
# (core -> sound), so there is no link cycle.

add_library(drakkhen_sound STATIC
  music.c
  speaker.c
  sound_engine.c
  ../engine/sound_game.c
  ../../third_party/opl/opl3.c
)
target_include_directories(drakkhen_sound
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
         "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/opl"
  # sound_game.c lives in src/engine/ and includes sound_game.h /
  # engine_state.h from there; it also includes drakkhen/platform.h
  # (port/include, exported by drakkhen_core).  It calls no core
  # functions, so no link to drakkhen_core is needed.
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../engine"
          "${CMAKE_CURRENT_SOURCE_DIR}/../../include"
)

if(DRAKKHEN_BUILD_TESTS)
  add_executable(test_sound
    ../../tests/test_sound.c
  )
  target_link_libraries(test_sound PRIVATE drakkhen_sound drakkhen_core)
  target_include_directories(test_sound
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../engine"
  )
  target_include_directories(test_sound PRIVATE
    "${CMAKE_BINARY_DIR}")
  add_test(NAME sound
    COMMAND test_sound "${DRAKKHEN_GAME_DIR}")
  # The SDL2 build's platform checks need an audio device; the
  # dummy driver provides one headlessly (no sound is produced).
  # If the dummy driver is unavailable the test skips just those
  # checks and still runs everything else.  The stub build
  # (-DDRAKKHEN_USE_STUB=ON) runs all checks with no audio device
  # at all and is the primary test configuration for the API layer.
  set_tests_properties(sound PROPERTIES
    ENVIRONMENT "SDL_AUDIODRIVER=dummy")
  # A hang must fail the test, not stall CTest (or a CI
  # job) indefinitely; 300 s is far above the slowest
  # observed run (~12 s, Release) even under sanitizers.
  set_tests_properties(sound PROPERTIES TIMEOUT 300)
endif()
