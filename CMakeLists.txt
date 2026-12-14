cmake_minimum_required(VERSION 3.15)

project(rws VERSION 0.1.0 LANGUAGES C)

# A parent project that locates R its own way can define the R::R target
# before adding this directory, and rws will use that instead.
if(NOT TARGET R::R)
  list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
  find_package(R 3.6 REQUIRED)
endif()

# src/ is also the source directory of the R package, whose glue (init.c)
# is not part of the library.
add_library(
  rws
  src/rws-api.c
  src/rws-columns.c
  src/rws-compat.c
  src/rws-derived.c
  src/rws-filter.c
  src/rws-io.c
  src/rws-predict.c
  src/rws-read.c
  src/rws-table.c
  src/rws-write.c
  src/rws-zstd.c
)
add_library(rws::rws ALIAS rws)

target_include_directories(rws PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/inst/include")

option(RWS_ENABLE_ZSTD "Support reading and writing compressed data" ON)
option(RWS_USE_SYSTEM_ZSTD "Link against an external Zstandard library" OFF)
if(NOT RWS_ENABLE_ZSTD)
  if(RWS_USE_SYSTEM_ZSTD)
    message(FATAL_ERROR "RWS_USE_SYSTEM_ZSTD requires RWS_ENABLE_ZSTD")
  endif()
  target_compile_definitions(rws PRIVATE RWS_NO_ZSTD)
elseif(RWS_USE_SYSTEM_ZSTD)
  target_compile_definitions(rws PRIVATE RWS_USE_SYSTEM_ZSTD)

  # A parent project can supply the target, just as it can supply R::R.
  if(NOT TARGET zstd::libzstd AND NOT TARGET zstd::libzstd_shared AND NOT TARGET zstd::libzstd_static)
    find_package(zstd CONFIG QUIET)
  endif()

  # Older installations provide only the shared and static targets.
  if(TARGET zstd::libzstd)
    target_link_libraries(rws PRIVATE zstd::libzstd)
  elseif(TARGET zstd::libzstd_shared)
    target_link_libraries(rws PRIVATE zstd::libzstd_shared)
  elseif(TARGET zstd::libzstd_static)
    target_link_libraries(rws PRIVATE zstd::libzstd_static)
  else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(RWS_ZSTD REQUIRED IMPORTED_TARGET libzstd)
    target_link_libraries(rws PRIVATE PkgConfig::RWS_ZSTD)
  endif()
endif()

# Link Zstandard before R. Some versions of R export ZSTD_* themselves,
# and a static rws must still work under versions that don't.
# R is for what links to the library, whose header includes R's. The library
# is built without R's headers and refers to none of its symbols: R's entry
# points are looked up with dlsym(), hence CMAKE_DL_LIBS. See src/rws-r.h.
target_link_libraries(rws INTERFACE R::R)
target_link_libraries(rws PUBLIC ${CMAKE_DL_LIBS})

set_target_properties(
  rws
  PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
)

if(MSVC)
  # fopen() and strerror() are what is meant, whatever MSVC says of them
  target_compile_definitions(rws PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(_rws_is_top_level ON)
else()
  set(_rws_is_top_level OFF)
endif()

option(RWS_BUILD_TESTS "Build the test that embeds R" ${_rws_is_top_level})

if(RWS_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests/embed)
endif()
