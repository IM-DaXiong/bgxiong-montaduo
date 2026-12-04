# Locate the locked Windows x64 third-party prefix recorded in cmake/dependency-lock.json.
# Default prefix lives outside the repo so Git does not track binaries.

if(NOT MONTADUO_THIRD_PARTY)
  set(MONTADUO_THIRD_PARTY "${CMAKE_SOURCE_DIR}/../montaduo-third-party")
  if(DEFINED ENV{MONTADUO_THIRD_PARTY})
    set(MONTADUO_THIRD_PARTY "$ENV{MONTADUO_THIRD_PARTY}")
  endif()
endif()
file(TO_CMAKE_PATH "${MONTADUO_THIRD_PARTY}" MONTADUO_THIRD_PARTY)

set(MONTADUO_QT_PREFIX "${MONTADUO_THIRD_PARTY}/qt/6.8.3/msvc2022_64")
if(DEFINED ENV{Qt6_DIR})
  # honor an explicit kit
else()
  if(EXISTS "${MONTADUO_QT_PREFIX}/lib/cmake/Qt6/Qt6Config.cmake")
    list(PREPEND CMAKE_PREFIX_PATH "${MONTADUO_QT_PREFIX}")
  endif()
endif()

set(MONTADUO_VCPKG_INSTALLED "${MONTADUO_THIRD_PARTY}/vcpkg-installed/x64-windows")
if(NOT EXISTS "${MONTADUO_VCPKG_INSTALLED}" AND DEFINED ENV{VCPKG_ROOT})
  set(MONTADUO_VCPKG_INSTALLED "$ENV{VCPKG_ROOT}/installed/x64-windows")
endif()
if(EXISTS "${MONTADUO_VCPKG_INSTALLED}")
  list(PREPEND CMAKE_PREFIX_PATH "${MONTADUO_VCPKG_INSTALLED}")
  set(ENV{PKG_CONFIG_PATH} "${MONTADUO_VCPKG_INSTALLED}/lib/pkgconfig;$ENV{PKG_CONFIG_PATH}")
endif()

set(MONTADUO_MLT_PREFIX "${MONTADUO_THIRD_PARTY}/prefix/mlt")
if(NOT EXISTS "${MONTADUO_MLT_PREFIX}/include" AND EXISTS "${MONTADUO_THIRD_PARTY}/mlt/include")
  set(MONTADUO_MLT_PREFIX "${MONTADUO_THIRD_PARTY}/mlt")
endif()
if(EXISTS "${MONTADUO_MLT_PREFIX}")
  list(PREPEND CMAKE_PREFIX_PATH "${MONTADUO_MLT_PREFIX}")
  list(APPEND CMAKE_INCLUDE_PATH "${MONTADUO_MLT_PREFIX}/include" "${MONTADUO_MLT_PREFIX}/include/mlt-7")
  list(APPEND CMAKE_LIBRARY_PATH "${MONTADUO_MLT_PREFIX}/lib" "${MONTADUO_MLT_PREFIX}/bin")
endif()

set(MONTADUO_SQLITE_DIR "${MONTADUO_THIRD_PARTY}/src/sqlite")
file(GLOB _sqlite_amalgamation_dirs "${MONTADUO_THIRD_PARTY}/src/sqlite/sqlite-amalgamation-*")
if(_sqlite_amalgamation_dirs)
  list(GET _sqlite_amalgamation_dirs 0 MONTADUO_SQLITE_DIR)
endif()

set(MONTADUO_HAVE_QT OFF)
set(MONTADUO_HAVE_MLT OFF)
