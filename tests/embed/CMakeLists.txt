add_executable(rws-embed embed.c)
target_link_libraries(rws-embed PRIVATE rws::rws)

# Where R's library is comes from the environment that the test is run in,
# so that it is the library of the R that the test is run under. With no
# path to it in the program, GNU ld has to be told where the libraries are
# that R's own library needs, which it looks through for undefined symbols.
set_target_properties(rws-embed PROPERTIES SKIP_BUILD_RPATH ON)
if(UNIX AND NOT APPLE)
  target_link_options(rws-embed PRIVATE "-Wl,-rpath-link,${R_HOME}/lib")
endif()

# which leaves out the path to this library too, when it is a shared one
get_target_property(_rws_type rws TYPE)
set(_rws_test_library "")
if(_rws_type STREQUAL "SHARED_LIBRARY")
  set(_rws_test_library "-DLIBRARY=$<TARGET_FILE:rws>")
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

# The bundled Zstandard must stay private to the library; see src/rws-zstd.c.
if(CMAKE_NM AND NOT BUILD_SHARED_LIBS)
  add_test(
    NAME rws-symbols
    COMMAND
      "${CMAKE_COMMAND}"
      "-DNM=${CMAKE_NM}"
      "-DLIBRARY=$<TARGET_FILE:rws>"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/check-symbols.cmake"
  )
endif()
