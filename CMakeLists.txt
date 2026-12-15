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

option(RWS_USE_SYSTEM_ZSTD "Link against an external Zstandard library" OFF)
if(RWS_USE_SYSTEM_ZSTD)
  # A parent project can supply the target, just as it can supply R::R.
  if(NOT TARGET zstd::libzstd AND NOT TARGET zstd::libzstd_shared AND NOT TARGET zstd::libzstd_static)
    find_package(zstd CONFIG QUIET)
  endif()

  # Older installations provide only the shared and static targets.
  if(TARGET zstd::libzstd)
    set(_rws_zstd zstd::libzstd)
  elseif(TARGET zstd::libzstd_shared)
    set(_rws_zstd zstd::libzstd_shared)
  elseif(TARGET zstd::libzstd_static)
    set(_rws_zstd zstd::libzstd_static)
  else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(RWS_ZSTD REQUIRED IMPORTED_TARGET libzstd)
    set(_rws_zstd PkgConfig::RWS_ZSTD)
  endif()

  # A parent target need not advertise a version. Probe its header
  # without running a program or linking the library.
  function(rws_check_zstd target)
    include(CheckCSourceCompiles)
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    set(CMAKE_NO_SYSTEM_FROM_IMPORTED ON)
    list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES CMAKE_NO_SYSTEM_FROM_IMPORTED)
    # try_compile can only consume imported targets. Collect the parent
    # project's local wrappers into one imported interface so CMake
    # evaluates build expressions and inherited header search paths.
    add_library(rws_zstd_probe INTERFACE IMPORTED)
    set(pending ${target})
    set(checked "")
    while(pending)
      list(POP_FRONT pending provider)
      if(provider IN_LIST checked)
        continue()
      endif()
      list(APPEND checked "${provider}")
      if(TARGET "${provider}")
        get_target_property(imported ${provider} IMPORTED)
        if(NOT imported)
          foreach(prop IN ITEMS INTERFACE_INCLUDE_DIRECTORIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES
                                INTERFACE_COMPILE_OPTIONS INTERFACE_COMPILE_DEFINITIONS INTERFACE_COMPILE_FEATURES)
            get_target_property(value ${provider} ${prop})
            if(value)
              set_property(TARGET rws_zstd_probe APPEND PROPERTY ${prop} "${value}")
            endif()
          endforeach()
          get_target_property(deps ${provider} INTERFACE_LINK_LIBRARIES)
          if(deps)
            list(APPEND pending ${deps})
          endif()
          continue()
        endif()
      endif()
      target_link_libraries(rws_zstd_probe INTERFACE "${provider}")
    endwhile()
    set(CMAKE_REQUIRED_LIBRARIES rws_zstd_probe)
    unset(RWS_OLD_ZSTD CACHE)
    check_c_source_compiles("
      #include <zstd.h>
      #if ZSTD_VERSION_NUMBER >= 10400
      #error current Zstandard
      #endif
      int main(void) { return 0; }
    " RWS_OLD_ZSTD)
  endfunction()
  rws_check_zstd(${_rws_zstd})
  if(RWS_OLD_ZSTD OR (_rws_zstd STREQUAL "PkgConfig::RWS_ZSTD" AND RWS_ZSTD_VERSION VERSION_LESS 1.4.0))
    message(STATUS "libzstd is older than 1.4.0, using bundled Zstandard")
    set(RWS_USE_SYSTEM_ZSTD OFF)
  else()
    # Search the provider's headers before other system installations.
    set_property(TARGET rws PROPERTY NO_SYSTEM_FROM_IMPORTED ON)
    target_compile_definitions(rws PRIVATE RWS_USE_SYSTEM_ZSTD)
    target_link_libraries(rws PRIVATE ${_rws_zstd})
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
