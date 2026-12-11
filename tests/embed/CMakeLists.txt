add_executable(rws-embed embed.c)
target_link_libraries(rws-embed PRIVATE rws::rws)

add_test(NAME rws-embed COMMAND rws-embed)
set_tests_properties(rws-embed PROPERTIES ENVIRONMENT "R_HOME=${R_HOME}")

# The bundled Zstandard must stay private to the library; see src/rws-zstd.c.
if(CMAKE_NM AND NOT BUILD_SHARED_LIBS)
  add_test(
    NAME rws-symbols
    COMMAND
      "${CMAKE_COMMAND}"
      "-DNM=${CMAKE_NM}"
      "-DLIBRARY=$<TARGET_FILE:rws>"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/check-symbols.cmake"
  )
endif()
