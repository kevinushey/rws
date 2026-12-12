# Runs the program that embeds R under the R at R_HOME, which need not be
# the R that the program was built with: the library adapts to the R it
# finds, and this is how that is tested.
#
#   cmake -DPROGRAM=<rws-embed> -DR_HOME=<R home> -P run-embed.cmake

if(NOT EXISTS "${R_HOME}")
  message(FATAL_ERROR "there is no R at ${R_HOME}")
endif()

set(ENV{R_HOME} "${R_HOME}")

if(WIN32)
  # R.dll is found on the PATH
  file(TO_NATIVE_PATH "${R_HOME}/bin/x64" r_bin)
  set(ENV{PATH} "${r_bin};$ENV{PATH}")
  set(command "${PROGRAM}")
elseif(APPLE)
  # The program names R's library by the full path of the one it was built
  # with, so a copy of it is given the path of this R's. DYLD_LIBRARY_PATH
  # would do without a copy, but puts everything else in R's directory
  # ahead of the system's too, and R 3.6 has a libc++ there.
  execute_process(COMMAND otool -L "${PROGRAM}" OUTPUT_VARIABLE libraries)
  if(NOT libraries MATCHES "\n[ \t]*([^\n]*/libR\\.dylib) \\(")
    message(FATAL_ERROR "cannot tell which libR.dylib ${PROGRAM} was built with")
  endif()
  set(built_with "${CMAKE_MATCH_1}")

  string(MD5 tag "${R_HOME}")
  set(copy "${PROGRAM}-${tag}")
  execute_process(COMMAND "${CMAKE_COMMAND}" -E copy "${PROGRAM}" "${copy}")
  execute_process(
    COMMAND install_name_tool -change "${built_with}" "${R_HOME}/lib/libR.dylib" "${copy}"
    RESULT_VARIABLE status
    ERROR_QUIET
  )
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "cannot point a copy of ${PROGRAM} at the R at ${R_HOME}")
  endif()

  set(command "${copy}")
else()
  # R's packages find its libraries through the environment that its
  # front-end sets up, and that 'R CMD' runs any command in. The program
  # is built without a path of its own to them.
  set(command "${R_HOME}/bin/R" CMD "${PROGRAM}")
endif()

execute_process(COMMAND ${command} RESULT_VARIABLE status)
if(DEFINED copy)
  file(REMOVE "${copy}")
endif()

if(NOT status EQUAL 0)
  message(FATAL_ERROR "rws-embed failed under the R at ${R_HOME}: ${status}")
endif()
