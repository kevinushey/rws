# The fuzzer itself is built by .clusterfuzzlite/build.sh. This tests its
# mutator, which uses the library's own Zstandard: a shared library does
# not export that.
if(NOT BUILD_SHARED_LIBS)
  add_executable(rws-fuzz-mutator mutator-test.c mutator.c)
  target_include_directories(rws-fuzz-mutator PRIVATE "${PROJECT_SOURCE_DIR}/src")
  target_link_libraries(rws-fuzz-mutator PRIVATE rws::rws)
  if(MSVC)
    # fopen() and sscanf() are what is meant, whatever MSVC says of them
    target_compile_definitions(rws-fuzz-mutator PRIVATE _CRT_SECURE_NO_WARNINGS)
  endif()
  add_test(NAME rws-fuzz-mutator COMMAND rws-fuzz-mutator)
  rws_test_finds_r_dll(rws-fuzz-mutator)

  # The files that the fuzzer starts from, as build.sh lists them: none
  # longer than the fuzzer's longest input, and no block in a format
  # fixture that the mutator cannot rewrite. A file added since this was
  # configured is found when it is configured again.
  file(GLOB _rws_fuzz_fixtures CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/tests/fixtures/v1/*.rws")
  file(
    GLOB _rws_fuzz_seeds
    CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/tests/fixtures/fuzz/*.rws"
    "${PROJECT_SOURCE_DIR}/tests/fixtures/fuzz/accepted/*.rws"
    "${PROJECT_SOURCE_DIR}/.clusterfuzzlite/r-patches/*.rws"
  )
  add_test(
    NAME rws-fuzz-seeds
    COMMAND
      rws-fuzz-mutator
      "${CMAKE_CURRENT_SOURCE_DIR}/unserialize.options"
      --fixtures
      ${_rws_fuzz_fixtures}
      --seeds
      ${_rws_fuzz_seeds}
  )
  rws_test_finds_r_dll(rws-fuzz-seeds)
endif()
