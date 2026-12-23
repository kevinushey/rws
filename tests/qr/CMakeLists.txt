# The fused steps of a replayed QR matrix, through functions of the
# library's own: a shared library does not export them.
if(NOT BUILD_SHARED_LIBS)
  add_executable(rws-qr-fma fma-test.c)
  target_include_directories(rws-qr-fma PRIVATE "${PROJECT_SOURCE_DIR}/src")
  target_link_libraries(rws-qr-fma PRIVATE rws::rws)

  # the library's header refuses fast-math, as the library does
  if(MSVC)
    target_compile_options(rws-qr-fma PRIVATE /fp:precise)
  elseif(CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
    target_compile_options(rws-qr-fma PRIVATE -fno-fast-math)
  endif()

  add_test(NAME rws-qr-fma COMMAND rws-qr-fma)
  set_tests_properties(rws-qr-fma PROPERTIES SKIP_RETURN_CODE 77)
  rws_test_finds_r_dll(rws-qr-fma)
endif()
