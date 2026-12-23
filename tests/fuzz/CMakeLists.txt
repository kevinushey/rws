# The fuzzer itself is built by .clusterfuzzlite/build.sh. This tests its
# mutator, which uses the library's own Zstandard: a shared library does
# not export that.
if(NOT BUILD_SHARED_LIBS)
  add_executable(rws-fuzz-mutator mutator-test.c mutator.c)
  target_include_directories(rws-fuzz-mutator PRIVATE "${PROJECT_SOURCE_DIR}/src")
  target_link_libraries(rws-fuzz-mutator PRIVATE rws::rws)
  add_test(NAME rws-fuzz-mutator COMMAND rws-fuzz-mutator)
  rws_test_finds_r_dll(rws-fuzz-mutator)
endif()
