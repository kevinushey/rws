# Fails if a build directory configured for one R and then for another
# keeps anything that it found for the first: whether R_HOME or
# R_EXECUTABLE selects the other, what it then finds has to be what a new
# build directory finds for that R. Fails as well if it takes for R a
# program that cannot be run as R, or another R for an R_HOME with no R in
# it. Fails too if it drops a value given with a new R_EXECUTABLE, or if
# an R_HOME given with a new R_EXECUTABLE is not set aside each time the
# two are given.
#
#   cmake -DSOURCE=<project> -DBUILD=<scratch directory>
#         -DGENERATOR=<generator> -DMAKE_PROGRAM=<make program>
#         -DC_COMPILER=<compiler> -DFIRST=<R home> -DSECOND=<R home>
#         -P find-r.cmake

include("${CMAKE_CURRENT_LIST_DIR}/r-cache.cmake")

# as in a shell started from the second R, whose R_HOME the first R's
# front-end has to ignore
set(ENV{R_HOME} "${SECOND}")

set(
  configure
  "${CMAKE_COMMAND}" -S "${SOURCE}" -B "${BUILD}" -G "${GENERATOR}"
  "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}"
  "-DCMAKE_C_COMPILER=${C_COMPILER}"
  -DRWS_BUILD_TESTS=OFF
)

# Configures the build directory with the given arguments, and sets result
# to what was found of R.
function(configure_r result)
  execute_process(
    COMMAND ${configure} ${ARGN}
    RESULT_VARIABLE status
    OUTPUT_VARIABLE output
    ERROR_VARIABLE output
  )
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "configuring with ${ARGN} failed:\n${output}")
  endif()

  file(
    STRINGS "${BUILD}/CMakeCache.txt" found
    REGEX "^R_(EXECUTABLE|HOME|INCLUDE_DIR|LIBRARY):"
  )
  # R can report an 8.3 home on Windows while CMake finds its long name.
  # Compare the paths they resolve to, including executables and headers.
  rws_normalize_r_paths(found "${found}")

  # The import library that is made for Microsoft's linker is always at
  # the same path, and what it was made from is the definitions file. One
  # made for another R stays there when this R has an import library of
  # its own.
  get_filename_component(import "${BUILD}/R-import/R.lib" REALPATH)
  list(FIND found "R_LIBRARY:FILEPATH=${import}" made)
  if(NOT made EQUAL -1)
    file(MD5 "${BUILD}/R-import/R.def" definitions)
    list(APPEND found "R.def:${definitions}")
  endif()

  list(JOIN found "\n" found)
  set("${result}" "${found}" PARENT_SCOPE)
endfunction()

function(expect_r expected found after)
  if(NOT found STREQUAL expected)
    # on its own, because the text of an error is wrapped
    message("found:\n${found}\n\nwhere a new build directory finds:\n${expected}")
    message(FATAL_ERROR "after ${after}, the build directory differs from a new one")
  endif()
endfunction()

# Configures the build directory with the given arguments, and fails
# unless that fails for want of what missing names.
function(expect_not_found after missing)
  execute_process(
    COMMAND ${configure} ${ARGN}
    RESULT_VARIABLE status
    OUTPUT_VARIABLE output
    ERROR_VARIABLE output
  )
  if(status EQUAL 0 OR NOT output MATCHES "missing:[ \t\r\n]+${missing}[ )]")
    message("${output}")
    message(FATAL_ERROR "after ${after}, R was found, or not for want of ${missing}")
  endif()
  set(not_found_output "${output}" PARENT_SCOPE)
endfunction()

# Sets result to R_EXECUTABLE in what configure_r() found.
function(r_executable result found)
  if(NOT found MATCHES "(^|\n)R_EXECUTABLE:FILEPATH=([^\n]*)")
    message(FATAL_ERROR "no R_EXECUTABLE in\n${found}")
  endif()
  set("${result}" "${CMAKE_MATCH_2}" PARENT_SCOPE)
endfunction()

# What a new build directory finds for each R, made at the same path as
# the one that is reconfigured below.
file(REMOVE_RECURSE "${BUILD}")
configure_r(second "-DR_HOME=${SECOND}")
file(REMOVE_RECURSE "${BUILD}")
configure_r(first "-DR_HOME=${FIRST}")

if(first STREQUAL second)
  message(FATAL_ERROR "${FIRST} and ${SECOND} are the same installation of R")
endif()

configure_r(found "-DR_HOME=${SECOND}")
expect_r("${second}" "${found}" "R_HOME was changed to ${SECOND}")

r_executable(first_executable "${first}")
r_executable(second_executable "${second}")

# Give the existing directory an alternate spelling, as SOURCE itself
# can have on Windows. The library does not exist and stays as given.
set(include "${SOURCE}/./inst/include")
get_filename_component(expected_include "${include}" REALPATH)
set(library "${BUILD}/given-libR")
string(
  REGEX REPLACE "(^|\n)R_INCLUDE_DIR:PATH=[^\n]*" "\\1R_INCLUDE_DIR:PATH=${expected_include}"
  expected "${first}"
)
string(
  REGEX REPLACE "(^|\n)R_LIBRARY:FILEPATH=[^\n]*" "\\1R_LIBRARY:FILEPATH=${library}"
  expected "${expected}"
)
string(REGEX REPLACE "\nR\\.def:[^\n]*" "" expected "${expected}")
configure_r(
  found
  "-DR_EXECUTABLE=${first_executable}"
  "-DR_INCLUDE_DIR=${include}"
  "-DR_LIBRARY=${library}"
)
string(REGEX REPLACE "\nR\\.def:[^\n]*" "" found "${found}")
expect_r("${expected}" "${found}" "R_EXECUTABLE was changed with R_INCLUDE_DIR and R_LIBRARY given")

# back to the home given before an R_EXECUTABLE was
configure_r(found "-DR_HOME=${SECOND}")
expect_r("${second}" "${found}" "R_HOME was given alone to switch back to ${SECOND}")

configure_r(found "-DR_EXECUTABLE=${first_executable}")
expect_r("${first}" "${found}" "R_EXECUTABLE was changed to ${first_executable}")

# CMake, given R's arguments, fails.
expect_not_found(
  "R_EXECUTABLE was changed to ${CMAKE_COMMAND}" R_INCLUDE_DIR
  "-DR_EXECUTABLE=${CMAKE_COMMAND}"
)

# R_HOME is still the first R's here, so SECOND is new.
foreach(time IN ITEMS once twice)
  configure_r(found "-DR_HOME=${SECOND}" "-DR_EXECUTABLE=${first_executable}")
  expect_r("${first}" "${found}" "R_HOME and R_EXECUTABLE were given ${time} for different R's")
endforeach()

file(MAKE_DIRECTORY "${BUILD}/without-r")
expect_not_found(
  "R_HOME was changed to a directory with no R" R_EXECUTABLE
  "-DR_HOME=${BUILD}/without-r"
)

# CMake 3.15 gives no reason.
if(NOT CMAKE_VERSION VERSION_LESS 3.16)
  string(FIND "${not_found_output}" "There is no R in R_HOME, ${BUILD}/without-r." at)
  if(at EQUAL -1)
    message("${not_found_output}")
    message(FATAL_ERROR "the error does not say that ${BUILD}/without-r has no R")
  endif()
endif()
