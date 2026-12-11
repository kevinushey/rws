# Fails if the library defines an external symbol that belongs to LZ4.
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

# a defined symbol has a type letter other than 'U'; some platforms put an
# underscore in front of the name
string(REGEX MATCHALL "[A-TV-Z] _?LZ4[A-Za-z0-9_]*" leaked "${symbols}")
if(leaked)
  list(REMOVE_DUPLICATES leaked)
  string(REPLACE ";" "\n  " leaked "${leaked}")
  message(FATAL_ERROR "LZ4 symbols are visible outside the library:\n  ${leaked}")
endif()

string(FIND "${symbols}" "rws_lz4_compress" found)
if(found EQUAL -1)
  message(FATAL_ERROR "expected to find rws_lz4_compress in ${LIBRARY}")
endif()
