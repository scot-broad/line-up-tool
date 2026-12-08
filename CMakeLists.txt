cmake_minimum_required(VERSION 3.22)
project(avsync VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(BUILD_TESTS "Build unit tests (needs Catch2 v3)" ON)

# Path to the DeckLink SDK's "Linux" folder (the one containing include/).
# The SDK is not committed; without it the DeckLink backend is skipped.
set(DECKLINK_SDK_DIR "$ENV{DECKLINK_SDK_DIR}" CACHE PATH "DeckLink SDK Linux folder")

find_package(nlohmann_json 3 REQUIRED)

add_library(avsync_warnings INTERFACE)
target_compile_options(avsync_warnings INTERFACE -Wall -Wextra -Wpedantic)

# Signal generation and (later) analysis. No vendor SDK dependencies, so it builds
# and is unit-tested anywhere.
add_library(avsync_engine STATIC
  engine/FieldAnalyser.cpp
  engine/FlashDetector.cpp
  engine/FrameCode.cpp
  engine/Measurement.cpp
  engine/ReadingFilter.cpp
  engine/SyncMatcher.cpp
  engine/TextOverlay.cpp
  engine/ToneDetector.cpp
  engine/patterns/FlashBeep.cpp)
target_include_directories(avsync_engine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(avsync_engine PRIVATE avsync_warnings)

if(DECKLINK_SDK_DIR AND EXISTS "${DECKLINK_SDK_DIR}/include/DeckLinkAPI.h")
  message(STATUS "DeckLink SDK: ${DECKLINK_SDK_DIR}")
  find_package(Threads REQUIRED)

  # SDK dispatch shim (loads libDeckLinkAPI.so at run time); built without our warnings.
  add_library(decklink_dispatch STATIC "${DECKLINK_SDK_DIR}/include/DeckLinkAPIDispatch.cpp")
  target_include_directories(decklink_dispatch SYSTEM PUBLIC "${DECKLINK_SDK_DIR}/include")
  target_link_libraries(decklink_dispatch PUBLIC ${CMAKE_DL_LIBS} Threads::Threads)
  set_target_properties(decklink_dispatch PROPERTIES POSITION_INDEPENDENT_CODE ON)

  add_library(avsync_decklink STATIC
    hal/decklink/DeckLinkCapture.cpp
    hal/decklink/DeckLinkProbe.cpp
    hal/decklink/DeckLinkPlayback.cpp
    hal/decklink/DuplexTest.cpp)
  target_include_directories(avsync_decklink PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(avsync_decklink PUBLIC decklink_dispatch avsync_engine PRIVATE avsync_warnings)
  set(AVSYNC_HAVE_DECKLINK ON)
else()
  message(WARNING "DECKLINK_SDK_DIR not set or invalid: building without the DeckLink backend")
endif()

add_executable(avsync_cli app/avsync_cli.cpp)
target_include_directories(avsync_cli PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(avsync_cli PRIVATE avsync_engine nlohmann_json::nlohmann_json avsync_warnings)
if(AVSYNC_HAVE_DECKLINK)
  target_compile_definitions(avsync_cli PRIVATE AVSYNC_HAVE_DECKLINK)
  target_link_libraries(avsync_cli PRIVATE avsync_decklink)
endif()

if(BUILD_TESTS)
  find_package(Catch2 3 QUIET)
  if(Catch2_FOUND)
    enable_testing()
    add_executable(avsync_tests
      tests/test_flashbeep.cpp
      tests/test_measurement.cpp
      hal/sim/SimCapture.cpp)
    target_link_libraries(avsync_tests PRIVATE avsync_engine Catch2::Catch2WithMain avsync_warnings)
    include(Catch)
    catch_discover_tests(avsync_tests)
  else()
    message(WARNING "Catch2 v3 not found: unit tests not built")
  endif()
endif()
