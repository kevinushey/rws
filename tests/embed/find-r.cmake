# Fails if a build directory configured for one R and then for another
# keeps anything that it found for the first: whether R_HOME or
# R_EXECUTABLE selects the other, what it then finds has to be what a new
# build directory finds for that R. Fails as well if it takes for R a
# program that cannot be run as R.
#
#   cmake -DSOURCE=<project> -DBUILD=<scratch directory>
#         -DGENERATOR=<generator> -DMAKE_PROGRAM=<make program>
#         -DC_COMPILER=<compiler> -DFIRST=<R home> -DSECOND=<R home>
#         -P find-r.cmake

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

  # The import library that is made for Microsoft's linker is always at
  # the same path, and what it was made from is the definitions file.
  if(EXISTS "${BUILD}/R-import/R.def")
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
    message(FATAL_ERROR "after ${after}, the build directory has kept what it found before")
  endif()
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

if(NOT first MATCHES "(^|\n)R_EXECUTABLE:FILEPATH=([^\n]*)")
  message(FATAL_ERROR "no R_EXECUTABLE in\n${first}")
endif()
set(executable "${CMAKE_MATCH_2}")
configure_r(found "-DR_EXECUTABLE=${executable}")
expect_r("${first}" "${found}" "R_EXECUTABLE was changed to ${executable}")

# CMake, given R's arguments, fails.
execute_process(
  COMMAND ${configure} "-DR_EXECUTABLE=${CMAKE_COMMAND}"
  RESULT_VARIABLE status
  OUTPUT_QUIET
  ERROR_QUIET
)
if(status EQUAL 0)
  message(FATAL_ERROR "${CMAKE_COMMAND} was taken for R")
endif()
