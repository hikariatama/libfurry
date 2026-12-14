cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../../VERSION" LIBFURRY_VERSION)
  string(STRIP "${LIBFURRY_VERSION}" LIBFURRY_VERSION)
  if(APPLE)
    set(_langs CXX OBJCXX)
  else()
    set(_langs CXX)
  endif()
  project(libfurry VERSION 0.0.0 LANGUAGES ${_langs})
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_AUTOMOC ON)
  set(CMAKE_AUTORCC ON)
  add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../core ${CMAKE_BINARY_DIR}/core)
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
  set(LIBFURRY_QA_DEFAULT ON)
else()
  set(LIBFURRY_QA_DEFAULT OFF)
endif()
option(LIBFURRY_QA "Build the loopback QA driver for offscreen tests and benchmarks" ${LIBFURRY_QA_DEFAULT})

find_package(Qt6 REQUIRED COMPONENTS Widgets Network)
if(LIBFURRY_QA)
  find_package(Qt6 REQUIRED COMPONENTS Test)
endif()
find_package(Qt6 QUIET COMPONENTS Multimedia)

set(APP_SOURCES
  src/main.cpp
  src/platform.h src/platform.cpp
  src/theme.h src/theme.cpp
  src/widgets.h src/widgets.cpp
  src/thumbs.h src/thumbs.cpp
  src/gallery.h src/gallery.cpp
  src/video_controls.h src/video_controls.cpp
  src/viewer.h src/viewer.cpp
  src/panels.h src/panels.cpp
  src/updater.h src/updater.cpp
  src/window.h src/window.cpp
  resources/app.qrc
)

if(APPLE)
  list(APPEND APP_SOURCES src/platform_mac.mm resources/AppIcon.icns)
  set_source_files_properties(resources/AppIcon.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
else()
  list(APPEND APP_SOURCES resources/app_icon.qrc)
  if(WIN32)
    list(APPEND APP_SOURCES resources/app.rc)
    enable_language(RC)
  endif()
endif()

if(LIBFURRY_QA)
  list(APPEND APP_SOURCES src/qa.h src/qa.cpp)
endif()

qt_add_executable(libfurry WIN32 MACOSX_BUNDLE ${APP_SOURCES})
set_target_properties(libfurry PROPERTIES
  CXX_VISIBILITY_PRESET hidden
  OBJCXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
)
target_compile_definitions(libfurry PRIVATE LIBFURRY_VERSION="${LIBFURRY_VERSION}")
if(LIBFURRY_QA)
  target_compile_definitions(libfurry PRIVATE LIBFURRY_QA)
  target_link_libraries(libfurry PRIVATE Qt6::Test)
endif()

target_link_libraries(libfurry PRIVATE libfurry_core Qt6::Widgets Qt6::Network)

# Ship the Qt-free update helper beside the main executable in every build and bundle.
if(TARGET libfurry-update-helper)
  add_dependencies(libfurry libfurry-update-helper)
  add_custom_command(TARGET libfurry POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      $<TARGET_FILE:libfurry-update-helper>
      $<TARGET_FILE_DIR:libfurry>/$<TARGET_FILE_NAME:libfurry-update-helper>
  )
endif()

if(Qt6Multimedia_FOUND)
  target_compile_definitions(libfurry PRIVATE LIBFURRY_HAS_MULTIMEDIA)
  target_link_libraries(libfurry PRIVATE Qt6::Multimedia)
endif()

if(NOT MSVC)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(libfurry PRIVATE
      -Wall -Wextra -Wno-unused-parameter
      $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>
      $<$<NOT:$<CONFIG:Debug>>:-Oz>
      $<$<AND:$<NOT:$<CONFIG:Debug>>,$<COMPILE_LANGUAGE:CXX>>:-flto>
      -ffunction-sections -fdata-sections -fmerge-all-constants
    )
    target_link_options(libfurry PRIVATE $<$<NOT:$<CONFIG:Debug>>:-flto>)
  else()
    target_compile_options(libfurry PRIVATE
      -Wall -Wextra -Wno-unused-parameter
      $<$<NOT:$<CONFIG:Debug>>:-Os>
      -ffunction-sections -fdata-sections -fmerge-all-constants
    )
  endif()
  set_source_files_properties(
    src/main.cpp src/platform.cpp src/theme.cpp src/widgets.cpp
    src/thumbs.cpp src/gallery.cpp src/video_controls.cpp src/viewer.cpp src/panels.cpp
    src/updater.cpp src/window.cpp
    PROPERTIES COMPILE_OPTIONS "-fno-exceptions;-fno-asynchronous-unwind-tables"
  )
  if(APPLE)
    target_link_options(libfurry PRIVATE -Wl,-dead_strip)
  elseif(WIN32)
    target_link_options(libfurry PRIVATE -Wl,--gc-sections)
  else()
    target_link_options(libfurry PRIVATE -Wl,--gc-sections -Wl,--as-needed)
  endif()
endif()

if(APPLE)
  target_link_libraries(libfurry PRIVATE "-framework Foundation" "-framework AppKit" "-framework Security")
  set_target_properties(libfurry PROPERTIES
    OBJCXX_STANDARD 20
    OBJCXX_STANDARD_REQUIRED ON
    OUTPUT_NAME "libfurry"
    MACOSX_BUNDLE_GUI_IDENTIFIER "local.e322.mac"
    MACOSX_BUNDLE_BUNDLE_NAME "libfurry"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${LIBFURRY_VERSION}"
    MACOSX_BUNDLE_BUNDLE_VERSION "${LIBFURRY_VERSION}"
    MACOSX_BUNDLE_ICON_FILE "AppIcon.icns"
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/resources/Info.plist.in"
  )
endif()
