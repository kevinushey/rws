add_executable(rws-embed embed.c)
target_link_libraries(rws-embed PRIVATE rws::rws)

# R's packages find its libraries through the environment that its front-end
# sets up, and that 'R CMD' runs any command in. R_HOME alone is enough
# where the libraries are found by their full paths, and not on Linux.
if(UNIX)
  add_test(NAME rws-embed COMMAND "${R_HOME}/bin/R" CMD "$<TARGET_FILE:rws-embed>")
else()
  add_test(NAME rws-embed COMMAND rws-embed)
  set_tests_properties(rws-embed PROPERTIES ENVIRONMENT "R_HOME=${R_HOME}")
endif()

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
