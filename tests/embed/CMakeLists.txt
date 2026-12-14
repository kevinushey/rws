add_executable(rws-embed embed.c)
target_link_libraries(rws-embed PRIVATE rws::rws)
if(NOT RWS_ENABLE_ZSTD)
  target_compile_definitions(rws-embed PRIVATE RWS_NO_ZSTD)
endif()

# Let the test environment select R. With external Zstandard, keep CMake's
# search paths for its shared library. On Linux use RUNPATH so the paths
# set by R CMD still take precedence over the R used at build time.
if(NOT RWS_USE_SYSTEM_ZSTD)
  set_target_properties(rws-embed PROPERTIES SKIP_BUILD_RPATH ON)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_options(rws-embed PRIVATE "-Wl,--enable-new-dtags")
endif()

# GNU ld also needs to find the libraries that R's own library needs.
if(UNIX AND NOT APPLE)
  target_link_options(rws-embed PRIVATE "-Wl,-rpath-link,${R_HOME}/lib")
endif()

get_target_property(_rws_type rws TYPE)
set(_rws_test_library "")
if(_rws_type STREQUAL "SHARED_LIBRARY")
  set(_rws_test_library "-DLIBRARY=$<TARGET_FILE:rws>")
  if(UNIX AND NOT RWS_USE_SYSTEM_ZSTD)
    target_link_options(rws-embed PRIVATE "-Wl,-rpath,$<TARGET_FILE_DIR:rws>")
  endif()
endif()

# Windows has no build RPATH. Follow the link dependencies through
# interface targets too, where CMake can list the DLLs for us.
set(_rws_test_dlls "")
set(_rws_zstd_bin "")
if(WIN32 AND RWS_USE_SYSTEM_ZSTD)
  if(TARGET PkgConfig::RWS_ZSTD)
    # pkg-config names the import library but has no DLL target.
    pkg_get_variable(_rws_zstd_bin libzstd bindir)
    if(NOT _rws_zstd_bin AND RWS_ZSTD_PREFIX)
      set(_rws_zstd_bin "${RWS_ZSTD_PREFIX}/bin")
    endif()
  elseif(CMAKE_VERSION VERSION_GREATER_EQUAL 3.21)
    # Zstandard is a private dependency of whichever image links it.
    if(_rws_type STREQUAL "SHARED_LIBRARY")
      set(_rws_test_dlls "$<TARGET_RUNTIME_DLLS:rws>")
    else()
      set(_rws_test_dlls "$<TARGET_RUNTIME_DLLS:rws-embed>")
    endif()
  else()
    foreach(_target IN ITEMS zstd::libzstd zstd::libzstd_shared)
      if(TARGET ${_target})
        get_target_property(_type ${_target} TYPE)
        if(_type STREQUAL "SHARED_LIBRARY")
          set(_rws_test_dlls "$<TARGET_FILE:${_target}>")
          break()
        endif()
      endif()
    endforeach()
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
      "-DRUNTIME_DLLS=${_rws_test_dlls}"
      "-DZSTD_BIN=${_rws_zstd_bin}"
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
