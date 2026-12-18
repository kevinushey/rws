# Runs the program that embeds R under the R at R_HOME, which need not be
# the R that the program was built with: the library adapts to the R it
# finds, and this is how that is tested.
#
#   cmake -DPROGRAM=<rws-embed> -DR_HOME=<R home> -P run-embed.cmake
#
# with -DLIBRARY=<librws> as well when that is a shared library.

if(NOT EXISTS "${R_HOME}")
  message(FATAL_ERROR "there is no R at ${R_HOME}")
endif()

set(ENV{R_HOME} "${R_HOME}")
# The embedding test checks the default payload reuse policy of each entry point.
unset(ENV{RWS_DEDUP_PAYLOADS})

if(WIN32)
  # Keep the selected R ahead of any R that the build linked against.
  foreach(dll IN LISTS LIBRARY)
    get_filename_component(library_dir "${dll}" DIRECTORY)
    file(TO_NATIVE_PATH "${library_dir}" library_dir)
    set(ENV{PATH} "${library_dir};$ENV{PATH}")
  endforeach()
  file(TO_NATIVE_PATH "${R_HOME}/bin/x64" r_bin)
  set(ENV{PATH} "${r_bin};$ENV{PATH}")
  set(command "${PROGRAM}")
elseif(APPLE)
  # The program names R's library by the full path of the one it was built
  # with, and so does this library when it is a shared one, so copies of
  # them are given the path of this R's. DYLD_LIBRARY_PATH would do without
  # copies, but puts everything else in R's directory ahead of the
  # system's too, and R 3.6 has a libc++ there.
  execute_process(COMMAND otool -L "${PROGRAM}" OUTPUT_VARIABLE libraries)
  if(NOT libraries MATCHES "\n[ \t]*([^\n]*/libR\\.dylib) \\(")
    message(FATAL_ERROR "cannot tell which libR.dylib ${PROGRAM} was built with")
  endif()
  set(built_with "${CMAKE_MATCH_1}")

  string(MD5 tag "${R_HOME}")
  set(copies "${PROGRAM}-${tag}")
  file(MAKE_DIRECTORY "${copies}")
  foreach(image IN LISTS PROGRAM LIBRARY)
    get_filename_component(name "${image}" NAME)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E copy "${image}" "${copies}/${name}")
    execute_process(
      COMMAND install_name_tool -change "${built_with}" "${R_HOME}/lib/libR.dylib" "${copies}/${name}"
      RESULT_VARIABLE status
      ERROR_QUIET
    )
    if(NOT status EQUAL 0)
      message(FATAL_ERROR "cannot point a copy of ${image} at the R at ${R_HOME}")
    endif()
  endforeach()

  # where the copy of this library is found ahead of the one the program names
  set(ENV{DYLD_LIBRARY_PATH} "${copies}")
  get_filename_component(name "${PROGRAM}" NAME)
  set(command "${copies}/${name}")
else()
  # R's packages find its libraries through the environment that its
  # front-end sets up, and that 'R CMD' runs any command in.
  set(command "${R_HOME}/bin/R" CMD "${PROGRAM}")
endif()

# The library cannot signal an R error before R starts. Check that it
# stops the process with a diagnostic, both during and before rws_init().
foreach(arg --early-init --early-read)
  execute_process(
    COMMAND ${command} ${arg}
    RESULT_VARIABLE early_status
    ERROR_VARIABLE early_error
  )
  if(NOT early_status STREQUAL "1" OR NOT early_error MATCHES "rws: R has not been initialized")
    set(early_failure "unexpected result for ${arg}: ${early_status} ${early_error}")
    break()
  endif()
endforeach()

execute_process(COMMAND ${command} RESULT_VARIABLE status)

# Again, as if R did not have one of its internals: see run_without() in embed.c.
foreach(internal SETLEVELS HASHTAB R_tryWrap LEVELS Rf_allocSExp R_findVarLocInFrame SET_ATTRIB SET_OBJECT)
  execute_process(COMMAND ${command} --without ${internal} RESULT_VARIABLE without_status)
  if(NOT without_status EQUAL 0)
    set(without_failure "rws-embed --without ${internal} failed under the R at ${R_HOME}: ${without_status}")
    break()
  endif()
endforeach()

if(DEFINED copies)
  file(REMOVE_RECURSE "${copies}")
endif()

if(NOT status EQUAL 0)
  message(FATAL_ERROR "rws-embed failed under the R at ${R_HOME}: ${status}")
endif()

if(early_failure)
  message(FATAL_ERROR "${early_failure}")
endif()

if(without_failure)
  message(FATAL_ERROR "${without_failure}")
endif()
