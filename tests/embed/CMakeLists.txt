add_executable(rws-embed embed.c)
target_link_libraries(rws-embed PRIVATE rws::rws)

add_test(NAME rws-embed COMMAND rws-embed)
set_tests_properties(rws-embed PROPERTIES ENVIRONMENT "R_HOME=${R_HOME}")
