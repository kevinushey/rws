# FindR
# -----
#
# Locate an R installation.
#
# The installation is taken from, in order: the R_HOME CMake variable, the
# R_HOME environment variable, and the R found on the PATH. An R_HOME CMake
# variable is the only place looked in, and one with no R in it leaves R
# not found.
#
# A build directory keeps what it found. A new R_HOME there selects the R
# in that home, and a new R_EXECUTABLE that R, even with a new R_HOME: to
# select that R_HOME later, give it again with -UR_EXECUTABLE.
# R_INCLUDE_DIR and R_LIBRARY are then found again for the R selected,
# unless they are given new values as well.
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

# R_HOME, R_EXECUTABLE, R_INCLUDE_DIR and R_LIBRARY as the last configure
# left them are _R_LAST_HOME and so on, against which a change since is
# told. An entry that was changed is kept, and one that was not is found
# again when one that it is found from was changed.
#
# R_HOME is always set from the R that R_EXECUTABLE runs. A new R_HOME
# given with a new R_EXECUTABLE is set aside instead, and _R_SET_ASIDE_HOME
# keeps it, so that the same two given again are no change. An R_HOME given
# as it already was is not new, and is not set aside: the cache would then
# be just as it is when R_HOME is given alone to switch back from an
# R_EXECUTABLE given before, which has to switch back.
if("${R_EXECUTABLE}" STREQUAL "${_R_LAST_EXECUTABLE}")
  if(NOT "${R_HOME}" STREQUAL "${_R_LAST_HOME}"
     AND NOT "${R_HOME}" STREQUAL "${_R_SET_ASIDE_HOME}")
    unset(R_EXECUTABLE CACHE)
    unset(_R_SET_ASIDE_HOME CACHE)
  endif()
elseif(NOT "${R_HOME}" STREQUAL "${_R_LAST_HOME}")
  set(_R_SET_ASIDE_HOME "${R_HOME}" CACHE INTERNAL "R_HOME as given with an R_EXECUTABLE that was used instead")
else()
  unset(_R_SET_ASIDE_HOME CACHE)
endif()

if("${R_HOME}" STREQUAL "")
  set(_r_search HINTS ENV R_HOME)
else()
  set(_r_search HINTS "${R_HOME}" NO_DEFAULT_PATH)
endif()

# On macOS, find_program() otherwise prefers the R.app GUI to the front-end.
set(_r_find_appbundle "${CMAKE_FIND_APPBUNDLE}")
set(CMAKE_FIND_APPBUNDLE NEVER)
find_program(
  R_EXECUTABLE
  NAMES R
  ${_r_search}
  PATH_SUFFIXES bin
  DOC "The R front-end"
)
set(CMAKE_FIND_APPBUNDLE "${_r_find_appbundle}")
unset(_r_find_appbundle)
unset(_r_search)

# A new R_EXECUTABLE that cannot be run as R leaves the headers unfound,
# and so R.
if(NOT "${R_EXECUTABLE}" STREQUAL "${_R_LAST_EXECUTABLE}")
  if("${R_INCLUDE_DIR}" STREQUAL "${_R_LAST_INCLUDE_DIR}")
    unset(R_INCLUDE_DIR CACHE)
  endif()
  if("${R_LIBRARY}" STREQUAL "${_R_LAST_LIBRARY}")
    unset(R_LIBRARY CACHE)
  endif()
endif()

if(R_EXECUTABLE)
  # R's front-end on Unix says on its output that it ignores an R_HOME in
  # the environment that is not its own, which would be read as its home.
  if(DEFINED ENV{R_HOME})
    set(_r_env_home "$ENV{R_HOME}")
    unset(ENV{R_HOME})
  endif()
  execute_process(
    COMMAND "${R_EXECUTABLE}" --vanilla -s -e "cat(R.home(), R.home('include'), as.character(getRversion()), sep = '\\n')"
    OUTPUT_VARIABLE _r_output
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
    RESULT_VARIABLE _r_result
    TIMEOUT 60
  )
  if(DEFINED _r_env_home)
    set(ENV{R_HOME} "${_r_env_home}")
    unset(_r_env_home)
  endif()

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
    # itself, which CMake does not look for as a library. Microsoft's
    # needs an import library, which is made here from the names that the
    # DLL exports. The DLL is looked for in the one directory that the
    # tests put on the path for what was linked against it.
    if(WIN32 AND NOT MSVC AND NOT R_LIBRARY)
      find_file(
        R_LIBRARY
        NAMES R.dll
        HINTS "${R_HOME}/bin/x64"
        NO_DEFAULT_PATH
        DOC "The R shared library"
      )
    endif()

    if(MSVC AND NOT R_LIBRARY)
      find_file(
        _r_dll
        NAMES R.dll
        HINTS "${R_HOME}/bin/x64" "${R_HOME}/bin"
        NO_DEFAULT_PATH
      )

      # dumpbin is Microsoft's linker's /dump, which lld-link, the linker of
      # clang-cl, does not have.
      get_filename_component(_r_linker_dir "${CMAKE_LINKER}" DIRECTORY)
      find_program(_r_dumpbin NAMES dumpbin HINTS "${_r_linker_dir}")

      if(_r_dll AND _r_dumpbin)
        execute_process(
          COMMAND "${_r_dumpbin}" /nologo /exports "${_r_dll}"
          OUTPUT_VARIABLE _r_exports
          RESULT_VARIABLE _r_result
        )

        # an export is a line of an ordinal, a hint, an address and a name
        string(REGEX MATCHALL "\n +[0-9]+ +[0-9A-F]+ +[0-9A-F]+ +[^ \r\n=]+" _r_exports "${_r_exports}")
        # lib names the DLL after the import library, and llvm-lib not at all
        set(_r_def "LIBRARY R.dll\nEXPORTS\n")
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
      unset(_r_dumpbin CACHE)
      unset(_r_linker_dir)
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

foreach(_r_name IN ITEMS HOME EXECUTABLE INCLUDE_DIR LIBRARY)
  set(_R_LAST_${_r_name} "${R_${_r_name}}" CACHE INTERNAL "R_${_r_name} as the last configure left it")
endforeach()
unset(_r_name)

# CMake 3.15 takes no reason.
set(_r_reason "")
if(NOT R_EXECUTABLE AND NOT "${R_HOME}" STREQUAL "" AND NOT CMAKE_VERSION VERSION_LESS 3.16)
  set(_r_reason REASON_FAILURE_MESSAGE "There is no R in R_HOME, ${R_HOME}.")
endif()

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(
  R
  REQUIRED_VARS R_EXECUTABLE R_HOME R_INCLUDE_DIR
  VERSION_VAR R_VERSION
  ${_r_reason}
)
unset(_r_reason)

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
