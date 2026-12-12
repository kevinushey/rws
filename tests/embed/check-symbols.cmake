# Fails if the library defines an external symbol under a name that is not
# one of its own, as the bundled Zstandard library would if one of its
# symbols were not renamed; see src/rws-zstd.c.
#
# Fails as well if the library refers to a symbol of R's. A program that
# loads R while it runs has to be able to link the library without R: see
# src/rws-r.h.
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
set(from_r "")
foreach(line IN LISTS lines)
  # R's entry points are named R_..., Rf_... and Riconv..., and in capitals
  # (TYPEOF, SET_TAG). What a compiler refers to by itself in capitals
  # starts with an underscore of its own (_GLOBAL_OFFSET_TABLE_).
  if(line MATCHES "^ +U ${underscore}(R_.*|Rf_.*|Riconv.*|[A-Z][A-Z0-9_]*)$")
    list(APPEND from_r "${CMAKE_MATCH_1}")
  endif()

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

if(from_r)
  list(REMOVE_DUPLICATES from_r)
  list(SORT from_r)
  list(JOIN from_r ", " from_r)
  message(
    FATAL_ERROR
    "${LIBRARY} refers to symbols of R's: ${from_r}. "
    "Each is to be looked up when the library is initialized instead: see src/rws-r.h."
  )
endif()
