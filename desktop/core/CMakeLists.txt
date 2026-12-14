cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../../VERSION" LIBFURRY_VERSION)
  string(STRIP "${LIBFURRY_VERSION}" LIBFURRY_VERSION)
  if(APPLE)
    set(_langs C CXX OBJCXX)
  else()
    set(_langs C CXX)
  endif()
  project(libfurry_core VERSION 0.0.0 LANGUAGES ${_langs})
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_AUTOMOC ON)
endif()
enable_language(C)

option(LIBFURRY_CORE_TESTS "Build libfurry core unit tests" OFF)
option(LIBFURRY_BENCHMARKS "Build libfurry core performance benchmarks" OFF)
set(LIBFURRY_ZLIB_DIR "" CACHE PATH "Optional unpacked zlib source directory (used when system ZLIB is unavailable)")
set(LIBFURRY_UPDATE_PUBKEY "" CACHE STRING "Optional override for the minisign update public key")

find_package(Qt6 REQUIRED COMPONENTS Core Network)

# Vendored Monocypher 4.0.2 (CC0-1.0 / BSD-2-Clause) for minisign Ed25519 + Blake2b-512 verification.
add_library(libfurry_monocypher STATIC
  third_party/monocypher/monocypher.c
  third_party/monocypher/monocypher-ed25519.c
)
target_include_directories(libfurry_monocypher SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/monocypher")
set_target_properties(libfurry_monocypher PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  C_VISIBILITY_PRESET hidden
)

# Streaming gzip decompression for update archives: system ZLIB on macOS/Linux, or pinned zlib source on cross-builds.
set(_zlib_target "")
if(LIBFURRY_ZLIB_DIR)
  set(_zlib_names adler32 compress crc32 deflate gzclose gzlib gzread gzwrite inflate infback inftrees inffast trees uncompr zutil)
  set(_zlib_sources "")
  foreach(_name ${_zlib_names})
    list(APPEND _zlib_sources "${LIBFURRY_ZLIB_DIR}/${_name}.c")
  endforeach()
  add_library(libfurry_zlib STATIC ${_zlib_sources})
  target_include_directories(libfurry_zlib SYSTEM PUBLIC "${LIBFURRY_ZLIB_DIR}")
  if(NOT WIN32)
    target_compile_definitions(libfurry_zlib PRIVATE HAVE_UNISTD_H)
  endif()
  set_target_properties(libfurry_zlib PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
  set(_zlib_target libfurry_zlib)
else()
  find_package(ZLIB REQUIRED)
  set(_zlib_target ZLIB::ZLIB)
endif()

set(CORE_SOURCES
  src/types.h src/types.cpp
  src/network.h src/network.cpp
  src/blacklist.h src/blacklist.cpp
  src/search_logic.h src/search_logic.cpp
  src/cache_storage.h src/cache_storage.cpp
  src/storage.h src/storage.cpp
  src/e621_client.h src/e621_client.cpp
  src/downloads.h src/downloads.cpp
  src/update.h src/update.cpp
  src/video_stream_proxy.h src/video_stream_proxy.cpp
)

if(APPLE)
  list(APPEND CORE_SOURCES src/platform_secret_mac.mm)
endif()

add_library(libfurry_core STATIC ${CORE_SOURCES})
target_include_directories(libfurry_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(libfurry_core PUBLIC cxx_std_20)
target_compile_definitions(libfurry_core PRIVATE LIBFURRY_VERSION="${LIBFURRY_VERSION}")
if(LIBFURRY_UPDATE_PUBKEY)
  target_compile_definitions(libfurry_core PRIVATE LIBFURRY_UPDATE_PUBKEY="${LIBFURRY_UPDATE_PUBKEY}")
endif()
set_target_properties(libfurry_core PROPERTIES
  CXX_VISIBILITY_PRESET hidden
  OBJCXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
)
target_link_libraries(libfurry_core PUBLIC Qt6::Core Qt6::Network PRIVATE libfurry_monocypher ${_zlib_target})

if(APPLE)
  set_target_properties(libfurry_core PROPERTIES
    OBJCXX_STANDARD 20
    OBJCXX_STANDARD_REQUIRED ON
  )
  target_link_libraries(libfurry_core PRIVATE "-framework Foundation" "-framework Security")
endif()

if(NOT MSVC)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(libfurry_core PRIVATE
      -Wall -Wextra -Wno-unused-parameter
      $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>
      $<$<NOT:$<CONFIG:Debug>>:-Oz>
      $<$<AND:$<NOT:$<CONFIG:Debug>>,$<COMPILE_LANGUAGE:CXX>>:-flto>
      -ffunction-sections -fdata-sections -fmerge-all-constants
    )
  else()
    target_compile_options(libfurry_core PRIVATE
      -Wall -Wextra -Wno-unused-parameter
      $<$<NOT:$<CONFIG:Debug>>:-Os>
      -ffunction-sections -fdata-sections -fmerge-all-constants
    )
  endif()
endif()

# Standalone update applier without any Qt dependency (copied out of the install dir before swapping).
add_executable(libfurry-update-helper src/update_helper.cpp)
target_compile_features(libfurry-update-helper PRIVATE cxx_std_20)
target_compile_definitions(libfurry-update-helper PRIVATE LIBFURRY_VERSION="${LIBFURRY_VERSION}")
set_target_properties(libfurry-update-helper PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
if(NOT MSVC)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(libfurry-update-helper PRIVATE -Wall -Wextra -Wno-unused-parameter $<$<NOT:$<CONFIG:Debug>>:-Oz> $<$<NOT:$<CONFIG:Debug>>:-flto> -ffunction-sections -fdata-sections -fmerge-all-constants)
    target_link_options(libfurry-update-helper PRIVATE $<$<NOT:$<CONFIG:Debug>>:-flto>)
  else()
    target_compile_options(libfurry-update-helper PRIVATE -Wall -Wextra -Wno-unused-parameter $<$<NOT:$<CONFIG:Debug>>:-Os> -ffunction-sections -fdata-sections -fmerge-all-constants)
  endif()
  if(APPLE)
    target_link_options(libfurry-update-helper PRIVATE -Wl,-dead_strip)
  elseif(WIN32)
    target_link_options(libfurry-update-helper PRIVATE -municode -Wl,--gc-sections)
  else()
    target_link_options(libfurry-update-helper PRIVATE -Wl,--gc-sections -Wl,--as-needed)
  endif()
endif()

if(LIBFURRY_CORE_TESTS)
  find_package(Qt6 REQUIRED COMPONENTS Test)
  enable_testing()
  add_executable(libfurry_core_tests tests/core_tests.cpp)
  set_target_properties(libfurry_core_tests PROPERTIES AUTOMOC ON)
  target_compile_definitions(libfurry_core_tests PRIVATE LIBFURRY_UPDATE_HELPER_PATH="$<TARGET_FILE:libfurry-update-helper>")
  target_link_libraries(libfurry_core_tests PRIVATE libfurry_core libfurry_monocypher ${_zlib_target} Qt6::Test)
  if(NOT MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_link_options(libfurry_core_tests PRIVATE $<$<NOT:$<CONFIG:Debug>>:-flto>)
  endif()
  add_dependencies(libfurry_core_tests libfurry-update-helper)
  add_test(NAME libfurry_core_tests COMMAND libfurry_core_tests)
endif()

if(LIBFURRY_BENCHMARKS)
  add_executable(libfurry_core_bench tests/bench_core.cpp)
  target_link_libraries(libfurry_core_bench PRIVATE libfurry_core)
  if(NOT MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_link_options(libfurry_core_bench PRIVATE $<$<NOT:$<CONFIG:Debug>>:-flto>)
  endif()
endif()
