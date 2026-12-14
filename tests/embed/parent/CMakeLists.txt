cmake_minimum_required(VERSION 3.15)
project(rws-parent LANGUAGES C)
enable_testing()

# Supply Zstandard ourselves. The embedding test links only to rws::rws.
add_library(zstd::libzstd SHARED IMPORTED)
set_target_properties(
  zstd::libzstd
  PROPERTIES
    IMPORTED_LOCATION "${ZSTD_PREFIX}/lib/${CMAKE_SHARED_LIBRARY_PREFIX}zstd${CMAKE_SHARED_LIBRARY_SUFFIX}"
    INTERFACE_INCLUDE_DIRECTORIES "${ZSTD_PREFIX}/include"
)
set(CMAKE_DISABLE_FIND_PACKAGE_zstd TRUE)
set(CMAKE_DISABLE_FIND_PACKAGE_PkgConfig TRUE)
set(RWS_USE_SYSTEM_ZSTD ON)
set(RWS_BUILD_TESTS ON)
add_subdirectory(../../.. rws)
