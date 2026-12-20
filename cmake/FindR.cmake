# FindR
# -----
#
# Locate an R installation.
#
# The installation is taken from, in order: the R_HOME CMake variable, the
# R_HOME environment variable, and the R found on the PATH.
#
# A build directory keeps the installation that it found until R_HOME or
# R_EXECUTABLE is changed there. A new R_HOME selects the R in that home,
# and a new R_EXECUTABLE selects that R, even with a new R_HOME. The
# headers and the library are then found again for the R selected.
#
# Result variables:
#
#   R_FOUND        - true if R was found
#   R_EXECUTABLE   - the R front-end
#   R_HOME         - the R home directory
#   R_INCLUDE_DIR  - the directory containing R.h
#   R_LIBRARY      - the R shared library, if R was built with one
#   R_VERSION      - the version of R
#
# Imported targets:
#
#   R::R           - headers, plus the shared library when there is one
#
# R_LIBRARY is not required: a static library that only calls into R can be
# built without it, and is linked against R by whatever loads it.

# _R_LAST_HOME and _R_LAST_EXECUTABLE are R_HOME and R_EXECUTABLE as the
# last configure left them, against which a change since is told. A new
# R_HOME has R looked for there, unless R_EXECUTABLE is new as well.
if(DEFINED _R_LAST_EXECUTABLE
   AND NOT "${R_HOME}" STREQUAL "${_R_LAST_HOME}"
   AND "${R_EXECUTABLE}" STREQUAL "${_R_LAST_EXECUTABLE}")
  unset(R_EXECUTABLE CACHE)
endif()

# On macOS, find_program() otherwise prefers the R.app GUI to the front-end.
set(_r_find_appbundle "${CMAKE_FIND_APPBUNDLE}")
set(CMAKE_FIND_APPBUNDLE NEVER)
find_program(
  R_EXECUTABLE
  NAMES R
  HINTS "${R_HOME}" ENV R_HOME
  PATH_SUFFIXES bin
  DOC "The R front-end"
)
set(CMAKE_FIND_APPBUNDLE "${_r_find_appbundle}")
unset(_r_find_appbundle)

# What was found for one R is not kept for another, and a program that
# cannot be run as R is then not found.
if(DEFINED _R_LAST_EXECUTABLE AND NOT "${R_EXECUTABLE}" STREQUAL "${_R_LAST_EXECUTABLE}")
  unset(R_INCLUDE_DIR CACHE)
  unset(R_LIBRARY CACHE)
endif()

if(R_EXECUTABLE)
  execute_process(
    COMMAND "${R_EXECUTABLE}" --vanilla -s -e "cat(R.home(), R.home('include'), as.character(getRversion()), sep = '\\n')"
    OUTPUT_VARIABLE _r_output
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
    RESULT_VARIABLE _r_result
    TIMEOUT 60
  )

  if(_r_result EQUAL 0)
    string(REPLACE "\n" ";" _r_output "${_r_output}")
    list(GET _r_output 0 _r_home)
    list(GET _r_output 1 _r_include)
    list(GET _r_output 2 R_VERSION)

    file(TO_CMAKE_PATH "${_r_home}" _r_home)
    file(TO_CMAKE_PATH "${_r_include}" _r_include)
    set(R_HOME "${_r_home}" CACHE PATH "The R home directory" FORCE)
    set(R_INCLUDE_DIR "${_r_include}" CACHE PATH "The directory containing R.h")

    find_library(
      R_LIBRARY
      NAMES R
      HINTS "${R_HOME}/lib" "${R_HOME}/bin/x64" "${R_HOME}/bin"
      NO_DEFAULT_PATH
      DOC "The R shared library"
    )

    # R for Windows comes as R.dll, with no library to link against it
    # with. The GNU linker that R is built with links against the DLL
    # itself, which is what is found above. Microsoft's needs an import
    # library, which is made here from the names that the DLL exports.
    if(MSVC AND NOT R_LIBRARY)
      find_file(
        _r_dll
        NAMES R.dll
        HINTS "${R_HOME}/bin/x64" "${R_HOME}/bin"
        NO_DEFAULT_PATH
      )

      if(_r_dll)
        execute_process(
          COMMAND "${CMAKE_LINKER}" /dump /nologo /exports "${_r_dll}"
          OUTPUT_VARIABLE _r_exports
          RESULT_VARIABLE _r_result
        )

        # an export is a line of an ordinal, a hint, an address and a name
        string(REGEX MATCHALL "\n +[0-9]+ +[0-9A-F]+ +[0-9A-F]+ +[^ \r\n=]+" _r_exports "${_r_exports}")
        set(_r_def "EXPORTS\n")
        foreach(_r_export IN LISTS _r_exports)
          string(REGEX REPLACE ".* " "" _r_export "${_r_export}")
          string(APPEND _r_def "  ${_r_export}\n")
        endforeach()

        set(_r_import "${CMAKE_CURRENT_BINARY_DIR}/R-import")
        file(WRITE "${_r_import}/R.def" "${_r_def}")

        if(_r_result EQUAL 0 AND _r_exports)
          execute_process(
            COMMAND "${CMAKE_AR}" /nologo "/def:${_r_import}/R.def" "/out:${_r_import}/R.lib" "/machine:${CMAKE_C_COMPILER_ARCHITECTURE_ID}"
            OUTPUT_QUIET
            RESULT_VARIABLE _r_result
          )
        endif()

        if(_r_result EQUAL 0 AND EXISTS "${_r_import}/R.lib")
          set(R_LIBRARY "${_r_import}/R.lib" CACHE FILEPATH "The R shared library" FORCE)
        endif()
      endif()

      unset(_r_dll CACHE)
      unset(_r_exports)
      unset(_r_def)
      unset(_r_import)
    endif()
  endif()

  unset(_r_output)
  unset(_r_result)
  unset(_r_home)
  unset(_r_include)
endif()

set(_R_LAST_HOME "${R_HOME}" CACHE INTERNAL "R_HOME as the last configure left it")
set(_R_LAST_EXECUTABLE "${R_EXECUTABLE}" CACHE INTERNAL "R_EXECUTABLE as the last configure left it")

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(
  R
  REQUIRED_VARS R_EXECUTABLE R_HOME R_INCLUDE_DIR
  VERSION_VAR R_VERSION
)

if(R_FOUND AND NOT TARGET R::R)
  if(R_LIBRARY MATCHES "\\.so$")
    # R's shared library has no soname, and a linker given the path of
    # such a library records the path as the name to load it by. What is
    # linked against it would then load that one installation's library
    # whatever R it was started under. Saying so has CMake link by name.
    add_library(R::R SHARED IMPORTED)
    set_target_properties(
      R::R
      PROPERTIES
        IMPORTED_LOCATION "${R_LIBRARY}"
        IMPORTED_NO_SONAME TRUE
    )
  elseif(R_LIBRARY)
    add_library(R::R UNKNOWN IMPORTED)
    set_target_properties(R::R PROPERTIES IMPORTED_LOCATION "${R_LIBRARY}")
  else()
    add_library(R::R INTERFACE IMPORTED)
  endif()

  set_target_properties(R::R PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${R_INCLUDE_DIR}")
endif()

mark_as_advanced(R_EXECUTABLE R_INCLUDE_DIR R_LIBRARY)
