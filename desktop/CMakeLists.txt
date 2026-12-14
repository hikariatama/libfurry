cmake_minimum_required(VERSION 3.21)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" LIBFURRY_VERSION)
string(STRIP "${LIBFURRY_VERSION}" LIBFURRY_VERSION)

if(APPLE)
  set(_langs C CXX OBJCXX)
else()
  set(_langs C CXX)
endif()

project(libfurry_qt VERSION 0.0.0 LANGUAGES ${_langs})

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(APPLE)
  set(CMAKE_OBJCXX_STANDARD 20)
  set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
endif()
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

if(CMAKE_GENERATOR STREQUAL "Ninja")
  set_property(GLOBAL PROPERTY JOB_POOLS link=1)
  set(CMAKE_JOB_POOL_LINK link)
endif()

add_subdirectory(core)
add_subdirectory(app)
