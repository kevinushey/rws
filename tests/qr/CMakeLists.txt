# The arithmetic that a reader computes with, through functions of the
# library's own: a shared library does not export them.
#
#   fma-test.c   the fused steps of a replayed QR matrix
#   steps-test.c its other steps, four at a time with AVX and without
#   exp-test.c   the exponential of the vectors of a glm() fit
#   log-test.c   the logarithms that derived columns are predicted with
if(NOT BUILD_SHARED_LIBS)
  foreach(test fma steps exp log)
    add_executable(rws-qr-${test} ${test}-test.c)
    target_include_directories(rws-qr-${test} PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(rws-qr-${test} PRIVATE rws::rws)

    # the library's header refuses fast-math, as the library does
    if(MSVC)
      target_compile_options(rws-qr-${test} PRIVATE /fp:precise)
    elseif(CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
      target_compile_options(rws-qr-${test} PRIVATE -fno-fast-math)
    endif()

    add_test(NAME rws-qr-${test} COMMAND rws-qr-${test})
    set_tests_properties(rws-qr-${test} PROPERTIES SKIP_RETURN_CODE 77)
    rws_test_finds_r_dll(rws-qr-${test})
  endforeach()
endif()
