cmake_minimum_required(VERSION 3.15)
project(rws-parent LANGUAGES C)
enable_testing()

# Supply Zstandard ourselves. The embedding test links only to rws::rws.
if(ZSTD_STATIC)
  set(provider zstd::libzstd_static)
  set(library "${CMAKE_STATIC_LIBRARY_PREFIX}zstd${CMAKE_STATIC_LIBRARY_SUFFIX}")
  add_library(${provider} STATIC IMPORTED)
else()
  set(provider zstd::libzstd_shared)
  set(library "${CMAKE_SHARED_LIBRARY_PREFIX}zstd${CMAKE_SHARED_LIBRARY_SUFFIX}")
  add_library(${provider} SHARED IMPORTED)
endif()
set_target_properties(
  ${provider}
  PROPERTIES
    IMPORTED_LOCATION "${ZSTD_PREFIX}/lib/${library}"
    INTERFACE_INCLUDE_DIRECTORIES "${ZSTD_PREFIX}/include"
)
if(ZSTD_LOCAL)
  add_library(local_zstd INTERFACE)
  if(ZSTD_COMPILE_OPTIONS)
    set_property(TARGET ${provider} PROPERTY INTERFACE_INCLUDE_DIRECTORIES "")
    target_compile_options(local_zstd INTERFACE "-I${ZSTD_PREFIX}/include")
  endif()
  target_link_libraries(local_zstd INTERFACE "$<BUILD_INTERFACE:${provider}>")
  add_library(zstd::libzstd ALIAS local_zstd)
elseif(NOT ZSTD_STATIC)
  # The parent can supply the public target through a shared library.
  add_library(zstd::libzstd INTERFACE IMPORTED)
  target_link_libraries(zstd::libzstd INTERFACE ${provider})
endif()
set(CMAKE_DISABLE_FIND_PACKAGE_zstd TRUE)
set(CMAKE_DISABLE_FIND_PACKAGE_PkgConfig TRUE)
set(RWS_USE_SYSTEM_ZSTD ON)
set(RWS_BUILD_TESTS ON)
add_subdirectory(../../.. rws)
