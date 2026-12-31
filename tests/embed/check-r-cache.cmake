include("${CMAKE_CURRENT_LIST_DIR}/r-cache.cmake")

file(MAKE_DIRECTORY "${BUILD}/with spaces/child" "${BUILD}/other")
file(WRITE "${BUILD}/with spaces/R" "")
file(WRITE "${BUILD}/with spaces/R.lib" "")

set(expected
  "R_HOME:PATH=${BUILD}/with spaces"
  "R_EXECUTABLE:FILEPATH=${BUILD}/with spaces/R"
  "R_INCLUDE_DIR:PATH=${BUILD}/with spaces/child"
  "R_LIBRARY:FILEPATH=${BUILD}/with spaces/R.lib"
  "R.def:1234"
)
set(aliases
  "R_HOME:PATH=${BUILD}/with spaces/child/.."
  "R_EXECUTABLE:FILEPATH=${BUILD}/with spaces/./R"
  "R_INCLUDE_DIR:PATH=${BUILD}/with spaces/./child"
  "R_LIBRARY:FILEPATH=${BUILD}/with spaces/./R.lib"
  "R.def:1234"
)
rws_normalize_r_paths(expected "${expected}")
rws_normalize_r_paths(found "${aliases}")
if(NOT found STREQUAL expected)
  message(FATAL_ERROR "equivalent paths differ:\n${found}\n${expected}")
endif()

# Normalization must leave an explicit, nonexistent library override alone
# and must still distinguish different installations and import libraries.
set(missing "R_LIBRARY:FILEPATH=${BUILD}/with spaces/./missing-library")
rws_normalize_r_paths(found "${missing}")
if(NOT found STREQUAL missing)
  message(FATAL_ERROR "a nonexistent library override changed")
endif()
foreach(entry "R_HOME:PATH=${BUILD}/other" "R.def:5678")
  set(changed "${aliases}")
  if(entry MATCHES "^R_HOME:")
    list(REMOVE_AT changed 0)
    list(INSERT changed 0 "${entry}")
  else()
    list(REMOVE_AT changed 4)
    list(APPEND changed "${entry}")
  endif()
  rws_normalize_r_paths(found "${changed}")
  if(found STREQUAL expected)
    message(FATAL_ERROR "different R discovery results compare equal")
  endif()
endforeach()

if(WIN32)
  execute_process(
    COMMAND "${R_EXECUTABLE}" --vanilla -s -e "cat(shortPathName(commandArgs(TRUE)[1L]))" --args "${BUILD}/with spaces"
    RESULT_VARIABLE status
    OUTPUT_VARIABLE short
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_VARIABLE error
  )
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "cannot get a Windows short path: ${error}")
  endif()
  rws_normalize_r_paths(long "R_HOME:PATH=${BUILD}/with spaces")
  rws_normalize_r_paths(short "R_HOME:PATH=${short}")
  if(NOT short STREQUAL long)
    message(FATAL_ERROR "Windows long and short paths differ:\n${short}\n${long}")
  endif()
endif()
