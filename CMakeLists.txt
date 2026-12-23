cmake_minimum_required(VERSION 3.15)

project(rws VERSION 0.3.0 LANGUAGES C)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(_rws_is_top_level ON)
else()
  set(_rws_is_top_level OFF)
endif()

# A parent project chooses its own warnings, and may ask for more than -Wall:
# -Wsign-compare is only in -Wextra for C. The two left out are for the
# parameters that callbacks do not use, and for initializers that leave the
# rest of a struct zero. CI makes warnings errors, with
# CMAKE_COMPILE_WARNING_AS_ERROR.
if(_rws_is_top_level AND CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$" AND NOT MSVC)
  add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)

  # Neither -Wall nor -Wextra has these, which look for mistakes and not style.
  add_compile_options(-Wshadow)
  if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    add_compile_options(-Wlogical-op -Wduplicated-cond)

    # gcc's optimizer guesses at these, each version differently, and is wrong
    # about found[] in src/rws-contexts.c.
    add_compile_options(-Wno-error=maybe-uninitialized)
  else()
    add_compile_options(-Wshorten-64-to-32)
  endif()
endif()

# A parent project that locates R its own way can define the R::R target
# before adding this directory, and rws will use that instead.
if(NOT TARGET R::R)
  list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
  find_package(R 3.6 REQUIRED)
endif()

# src/ is also the source directory of the R package, whose glue (init.c)
# is not part of the library.
# Cargo reads the same list in rust/build.rs.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "cmake/sources.txt")
file(STRINGS "cmake/sources.txt" rws_sources)
add_library(rws ${rws_sources})
add_library(rws::rws ALIAS rws)

target_include_directories(rws PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/inst/include")

# R is for what links to the library, whose header includes R's. The library
# is built without R's headers and refers to none of its symbols: R's entry
# points are looked up with dlsym(), hence CMAKE_DL_LIBS. See src/rws-r.h.
target_link_libraries(rws INTERFACE R::R)
target_link_libraries(rws PUBLIC ${CMAKE_DL_LIBS})

# fma() and its relatives are in a library of their own on most of Unix,
# and what links to a static library has to be told so.
if(UNIX)
  target_link_libraries(rws PUBLIC m)
endif()

# The name that a program records for a shared library, and looks for when
# it starts, ends in the part of the version that an incompatible change
# to inst/include/rws.h has to raise: the minor version before 1.0, and
# the major version from then on. A DLL has the same name in every version.
if(PROJECT_VERSION_MAJOR EQUAL 0)
  set(_rws_soversion "0.${PROJECT_VERSION_MINOR}")
else()
  set(_rws_soversion "${PROJECT_VERSION_MAJOR}")
endif()

# A shared library exports what rws.h marks with RWS_EXPORT, and keeps the
# rest to itself. A static library keeps all of it out of the exports of
# what it is linked into. The 'rws-exports' test checks the former.
set_target_properties(
  rws
  PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    C_VISIBILITY_PRESET hidden
    POSITION_INDEPENDENT_CODE ON
    VERSION "${PROJECT_VERSION}"
    SOVERSION "${_rws_soversion}"
)

# An embedding application can use fast-math in its own sources.
if(MSVC)
  target_compile_options(rws PRIVATE /fp:precise)
  # fopen() and strerror() are what is meant, whatever MSVC says of them
  target_compile_definitions(rws PRIVATE _CRT_SECURE_NO_WARNINGS)
elseif(CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
  target_compile_options(rws PRIVATE -fno-fast-math)
endif()

option(RWS_BUILD_TESTS "Build the test that embeds R" ${_rws_is_top_level})

if(RWS_BUILD_TESTS)
  enable_testing()

  # Lets a test program that never starts R find R.dll. The GNU linker
  # takes printf() from there for whatever it links against R, as it does
  # for R's packages, and Windows then starts no such program without it.
  # The path is the one of this configure step with R's directory ahead:
  # adding to the one that ctest runs with takes CMake 3.22.
  function(rws_test_finds_r_dll name)
    if(WIN32 AND NOT MSVC)
      file(TO_NATIVE_PATH "${R_HOME}/bin/x64" r_bin)
      string(REPLACE ";" "\\;" path "${r_bin};$ENV{PATH}")
      set_tests_properties("${name}" PROPERTIES ENVIRONMENT "PATH=${path}")
    endif()
  endfunction()

  add_subdirectory(tests/embed)
  add_subdirectory(tests/fuzz)
  add_subdirectory(tests/qr)
endif()
