# Fails if the library defines an external symbol under a name that is not
# one of its own, as the bundled Zstandard library would if one of its
# symbols were not renamed; see src/rws-zstd.c.
#
#   cmake -DNM=<nm> -DLIBRARY=<librws.a> -P check-symbols.cmake

execute_process(
  COMMAND "${NM}" -g "${LIBRARY}"
  OUTPUT_VARIABLE symbols
  RESULT_VARIABLE status
)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "cannot list the symbols of ${LIBRARY}")
endif()

string(REPLACE "\r" "" symbols "${symbols}")
string(REPLACE "\n" ";" lines "${symbols}")

# some platforms put an underscore in front of every name
set(underscore "")
if("\n${symbols}" MATCHES "\n[0-9A-Fa-f]+ T _rws_zstd_compress\n")
  set(underscore "_")
endif()

# a defined symbol has an address, and a type letter other than 'U'
set(found FALSE)
set(leaked "")
foreach(line IN LISTS lines)
  if(NOT line MATCHES "^[0-9A-Fa-f]+ [A-TV-Z] ${underscore}(.+)$")
    continue()
  endif()

  set(name "${CMAKE_MATCH_1}")
  if(name STREQUAL "rws_zstd_compress")
    set(found TRUE)
  endif()
  # MinGW also defines a pointer to each variable, named after the variable
  if(NOT name MATCHES "^(\\.refptr\\.)?rws_")
    list(APPEND leaked "${name}")
  endif()
endforeach()

if(NOT found)
  message(FATAL_ERROR "expected to find rws_zstd_compress in ${LIBRARY}")
endif()

if(leaked)
  list(REMOVE_DUPLICATES leaked)
  list(SORT leaked)
  list(TRANSFORM leaked REPLACE "^(.+)$" "#define \\1 rws_\\1")
  list(JOIN leaked "\n" leaked)

  # on its own, because the text of an error is wrapped
  message("${leaked}")
  message(
    FATAL_ERROR
    "${LIBRARY} defines external symbols under names that are not its own. "
    "For those of Zstandard, add the lines above to src/rws-zstd-symbols.h."
  )
endif()
