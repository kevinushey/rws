# Fails unless a shared library exports the functions that rws.h declares
# with RWS_EXPORT, and nothing else. Whatever else it exported could be
# linked against, and a process that already has a symbol of that name
# would have the library use that one in place of its own.
#
#   cmake -DNM=<nm> -DLIBRARY=<librws.so> -DHEADER=<rws.h> -P check-exports.cmake
#
# For a shared object that is to export other names, such as that of the R
# package, list them in place of the header:
#
#   cmake -DNM=<nm> -DLIBRARY=<rws.so> -DEXPECTED=R_init_rws -P check-exports.cmake

set(hint "")
if(DEFINED HEADER)
  set(hint " Only a function that ${HEADER} declares with RWS_EXPORT is exported.")
  file(STRINGS "${HEADER}" declarations REGEX "^RWS_EXPORT ")
  set(EXPECTED "")
  foreach(declaration IN LISTS declarations)
    if(NOT declaration MATCHES "^RWS_EXPORT [^(]*[ *]([A-Za-z0-9_]+)\\(")
      message(FATAL_ERROR "cannot tell which function ${HEADER} declares with '${declaration}'")
    endif()
    list(APPEND EXPECTED "${CMAKE_MATCH_1}")
  endforeach()
endif()

if(NOT EXPECTED)
  message(FATAL_ERROR "found no function that ${LIBRARY} is to export")
endif()

# Mach-O has one table of symbols, and ELF a table of its own for those
# that other libraries see, which is still there in a stripped library.
if(APPLE)
  set(external -g)
  set(underscore "_")
else()
  set(external -D)
  set(underscore "")
endif()

execute_process(
  COMMAND "${NM}" ${external} --defined-only "${LIBRARY}"
  OUTPUT_VARIABLE symbols
  RESULT_VARIABLE status
)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "cannot list the symbols of ${LIBRARY}")
endif()

string(REPLACE "\r" "" symbols "${symbols}")
string(REPLACE "\n" ";" lines "${symbols}")

set(exported "")
foreach(line IN LISTS lines)
  if(line MATCHES "^[0-9A-Fa-f]+ [A-Za-z] ${underscore}(.+)$")
    list(APPEND exported "${CMAKE_MATCH_1}")
  endif()
endforeach()

set(unexpected ${exported})
list(REMOVE_ITEM unexpected ${EXPECTED})

set(missing ${EXPECTED})
if(exported)
  list(REMOVE_ITEM missing ${exported})
endif()

if(unexpected)
  list(LENGTH unexpected count)
  list(SORT unexpected)
  list(JOIN unexpected "\n" unexpected)

  # on its own, because the text of an error is wrapped
  message("${unexpected}")
  message(
    FATAL_ERROR
    "${LIBRARY} exports the ${count} symbols above, which it is to keep to itself.${hint}"
  )
endif()

if(missing)
  list(JOIN missing ", " missing)
  message(FATAL_ERROR "${LIBRARY} does not export ${missing}")
endif()
