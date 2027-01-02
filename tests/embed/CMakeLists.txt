# What the program does without R's headers is compiled without them: in
# a target of its own, which R's include directories do not reach as they
# reach what links to the library. See no-r-headers.c.
add_library(rws-embed-no-r-headers OBJECT no-r-headers.c)
target_include_directories(rws-embed-no-r-headers PRIVATE "${rws_SOURCE_DIR}/inst/include")

add_executable(rws-embed embed.c $<TARGET_OBJECTS:rws-embed-no-r-headers>)
target_link_libraries(rws-embed PRIVATE rws::rws ${CMAKE_DL_LIBS})

# getenv() and fopen() are what is meant here too: see the library's own
# definition. clang-cl warns of them where cl, at CMake's level, does not.
if(MSVC)
  target_compile_definitions(rws-embed PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# Let the test environment select R.
set_target_properties(rws-embed PROPERTIES SKIP_BUILD_RPATH ON)

# GNU ld also needs to find the libraries that R's own library needs.
if(UNIX AND NOT APPLE)
  target_link_libraries(rws-embed PRIVATE m)
  target_link_options(rws-embed PRIVATE "-Wl,-rpath-link,${R_HOME}/lib")
endif()

get_target_property(_rws_type rws TYPE)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND _rws_type STREQUAL "STATIC_LIBRARY")
  # Intercept the library's sync call to test the failed-save guarantee.
  target_compile_definitions(rws-embed PRIVATE RWS_TEST_WRAP_FSYNC=1)
  target_link_options(rws-embed PRIVATE "-Wl,--wrap=fsync")
endif()
set(_rws_test_library "")
if(_rws_type STREQUAL "SHARED_LIBRARY")
  # by the name that the program looks for it under: see run-embed.cmake
  if(WIN32)
    set(_rws_test_library "-DLIBRARY=$<TARGET_FILE:rws>")
  else()
    set(_rws_test_library "-DLIBRARY=$<TARGET_SONAME_FILE:rws>")
  endif()
  if(UNIX)
    target_link_options(rws-embed PRIVATE "-Wl,-rpath,$<TARGET_FILE_DIR:rws>")
  endif()
endif()

# The program is built once, and run under the R it was built with and
# under each of these: the library is not tied to the version of R that it
# was built with, and this is the test of that.
set(
  RWS_TEST_R_HOMES
  ""
  CACHE STRING
  "Home directories of other R installations to run the embedding test under"
)

set(_rws_test_homes "${R_HOME}" ${RWS_TEST_R_HOMES})
list(REMOVE_DUPLICATES _rws_test_homes)

foreach(_rws_test_home IN LISTS _rws_test_homes)
  if(_rws_test_home STREQUAL R_HOME)
    set(_rws_test_name rws-embed)
  else()
    # a space in the name of a test takes a later version of CMake than is asked for
    string(REGEX REPLACE "[^A-Za-z0-9_.+/:-]" "_" _rws_test_name "rws-embed:${_rws_test_home}")
  endif()

  add_test(
    NAME "${_rws_test_name}"
    COMMAND
      "${CMAKE_COMMAND}"
      "-DPROGRAM=$<TARGET_FILE:rws-embed>"
      ${_rws_test_library}
      "-DR_HOME=${_rws_test_home}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/run-embed.cmake"
  )

  # R asks what to do about a crash, and waits for an answer
  set_tests_properties("${_rws_test_name}" PROPERTIES TIMEOUT 300)
endforeach()

add_test(
  NAME rws-r-cache
  COMMAND
    "${CMAKE_COMMAND}"
    "-DBUILD=${CMAKE_CURRENT_BINARY_DIR}/r-cache"
    "-DR_EXECUTABLE=${R_EXECUTABLE}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/check-r-cache.cmake"
)

# A build directory switched from one of these to another has to find
# everything again for the other; see cmake/FindR.cmake.
list(LENGTH _rws_test_homes _rws_test_count)
if(_rws_test_count GREATER 1)
  list(GET _rws_test_homes 1 _rws_other_home)
  add_test(
    NAME rws-find-r
    COMMAND
      "${CMAKE_COMMAND}"
      "-DSOURCE=${rws_SOURCE_DIR}"
      "-DBUILD=${CMAKE_CURRENT_BINARY_DIR}/find-r"
      "-DGENERATOR=${CMAKE_GENERATOR}"
      "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
      "-DC_COMPILER=${CMAKE_C_COMPILER}"
      "-DFIRST=${R_HOME}"
      "-DSECOND=${_rws_other_home}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/find-r.cmake"
  )
  set_tests_properties(rws-find-r PROPERTIES TIMEOUT 300)
endif()

# The bundled Zstandard must stay private to the library; see src/rws-zstd.c.
# Not for MSVC's ABI, whose objects define string literals, constants and
# the C library's inline functions under names of their own. clang-cl has
# an nm to list them; cl has none.
if(CMAKE_NM AND NOT BUILD_SHARED_LIBS AND NOT MSVC)
  add_test(
    NAME rws-symbols
    COMMAND
      "${CMAKE_COMMAND}"
      "-DNM=${CMAKE_NM}"
      "-DLIBRARY=$<TARGET_FILE:rws>"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/check-symbols.cmake"
  )
endif()

# A shared library exports the public API and nothing else; see
# check-exports.cmake. A DLL exports what is marked for it, and has no
# table that nm lists.
if(CMAKE_NM AND _rws_type STREQUAL "SHARED_LIBRARY" AND NOT WIN32)
  add_test(
    NAME rws-exports
    COMMAND
      "${CMAKE_COMMAND}"
      "-DNM=${CMAKE_NM}"
      "-DLIBRARY=$<TARGET_FILE:rws>"
      "-DHEADER=${rws_SOURCE_DIR}/inst/include/rws.h"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/check-exports.cmake"
  )
endif()

# The state kept between blocks is private to the library.
if(NOT BUILD_SHARED_LIBS)
  add_executable(rws-block-trial block-trial.c)
  target_include_directories(rws-block-trial PRIVATE "${PROJECT_SOURCE_DIR}/src")
  target_link_libraries(rws-block-trial PRIVATE rws::rws)
  # rws-internal.h requires the same floating-point options as the library.
  if(MSVC)
    target_compile_options(rws-block-trial PRIVATE /fp:precise)
  elseif(CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
    target_compile_options(rws-block-trial PRIVATE -fno-fast-math)
  endif()
  add_test(NAME rws-block-trial COMMAND rws-block-trial)
  rws_test_finds_r_dll(rws-block-trial)
endif()

# The version is written in four files; see check-versions.cmake.
add_test(
  NAME rws-versions
  COMMAND
    "${CMAKE_COMMAND}"
    "-DSOURCE=${rws_SOURCE_DIR}"
    "-DVERSION=${rws_VERSION}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/check-versions.cmake"
)
