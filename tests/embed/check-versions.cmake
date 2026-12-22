# Fails unless DESCRIPTION, Cargo.toml and inst/include/rws.h give the
# version that CMakeLists.txt does. A writer puts the version of rws.h in
# the header of every file, and the compatibility promise names a release
# by the version of DESCRIPTION, so the four have to be one.
#
#   cmake -DSOURCE=<repository> -DVERSION=<version in CMakeLists.txt> -P check-versions.cmake

function(read_field file pattern result)
  file(STRINGS "${SOURCE}/${file}" lines REGEX "${pattern}")
  list(LENGTH lines count)
  if(NOT count EQUAL 1)
    message(FATAL_ERROR "expected one line of ${file} to match '${pattern}', not ${count}")
  endif()

  string(REGEX REPLACE "${pattern}" "\\1" value "${lines}")
  set(${result} "${value}" PARENT_SCOPE)
endfunction()

read_field("DESCRIPTION" "^Version: ([0-9.]+)$" description)
read_field("Cargo.toml" "^version = \"([0-9.]+)\"$" cargo)

read_field("inst/include/rws.h" "^#define RWS_VERSION_MAJOR ([0-9]+)$" major)
read_field("inst/include/rws.h" "^#define RWS_VERSION_MINOR ([0-9]+)$" minor)
read_field("inst/include/rws.h" "^#define RWS_VERSION_PATCH ([0-9]+)$" patch)
set(header "${major}.${minor}.${patch}")

set(differing "")
foreach(name IN ITEMS description cargo header)
  if(NOT "${${name}}" STREQUAL "${VERSION}")
    list(APPEND differing "${name}")
  endif()
endforeach()

if(differing)
  message(
    FATAL_ERROR
    "CMakeLists.txt gives version ${VERSION}, but DESCRIPTION gives ${description}, "
    "Cargo.toml ${cargo} and inst/include/rws.h ${header}."
  )
endif()
