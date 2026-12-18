cmake_minimum_required(VERSION 3.20)
project(TunkiPlatform VERSION 1.0 LANGUAGES C)

# The platform abstraction layer.
#
#   TunkiPlatform::Headers   the C contract's headers (an interface library)
#   TunkiPlatform::Loader    the host-side loader for programs not in Swift
#   TunkiPlatform::POSIX     the POSIX platform library, libTunkiPlatform.so
#                            (.dylib on the Mac), which a loader opens by path
#
# The library is plain C and builds for any target CMake has a toolchain for:
# Linux, Android (the NDK's toolchain file), ChromeOS and macOS.
#
# Options:
#   TKP_BUILD_TESTS   build and register the C tests with CTest (default ON at top level)
#   TKP_BUILD_SWIFT   build the Swift layer too, with the Ninja generator (default OFF; SwiftPM is the usual way)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
  set(_tkp_top_level ON)
else()
  set(_tkp_top_level OFF)
endif()
option(TKP_BUILD_TESTS "Build the platform layer's C tests" ${_tkp_top_level})
option(TKP_BUILD_SWIFT "Build the Swift layer" OFF)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

set(_tkp_headers
  include/TKP.h include/TKPAccessibility.h include/TKPAudio.h include/TKPBluetooth.h
  include/TKPDesktop.h include/TKPDisplay.h include/TKPInput.h include/TKPLoader.h
  include/TKPLocation.h include/TKPNetwork.h include/TKPPermissions.h include/TKPSecrets.h
  include/TKPStorage.h include/TKPWiFi.h include/TKPWindowing.h)

add_library(TKPHeaders INTERFACE)
add_library(TunkiPlatform::Headers ALIAS TKPHeaders)
target_include_directories(TKPHeaders INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/TunkiPlatform>)

add_library(TKPLoader STATIC Loader/tkp_loader.c)
add_library(TunkiPlatform::Loader ALIAS TKPLoader)
target_link_libraries(TKPLoader PUBLIC TKPHeaders ${CMAKE_DL_LIBS})
set_target_properties(TKPLoader PROPERTIES POSITION_INDEPENDENT_CODE ON OUTPUT_NAME TKPLoader)

find_package(Threads REQUIRED)
add_library(TKPPOSIX SHARED Posix/tkp_posix.c)
add_library(TunkiPlatform::POSIX ALIAS TKPPOSIX)
target_link_libraries(TKPPOSIX PUBLIC TKPHeaders PRIVATE Threads::Threads)
target_compile_options(TKPPOSIX PRIVATE -Wall -Wextra)
set_target_properties(TKPPOSIX PROPERTIES
  OUTPUT_NAME TunkiPlatform
  C_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON)
if(CMAKE_SYSTEM_NAME MATCHES "Linux|Android")
  # A loader opens the library by its plain name: no version suffix.
  set_target_properties(TKPPOSIX PROPERTIES NO_SONAME OFF)
  target_link_options(TKPPOSIX PRIVATE -Wl,-soname,libTunkiPlatform.so)
elseif(APPLE)
  set_target_properties(TKPPOSIX PROPERTIES INSTALL_NAME_DIR "@rpath" BUILD_WITH_INSTALL_NAME_DIR ON)
endif()

if(TKP_BUILD_SWIFT)
  enable_language(Swift)
  file(GLOB _tkp_swift_sources CONFIGURE_DEPENDS Swift/*.swift)
  add_library(TunkiPlatformSwift STATIC ${_tkp_swift_sources})
  set_target_properties(TunkiPlatformSwift PROPERTIES Swift_MODULE_NAME TunkiPlatform)
  target_compile_options(TunkiPlatformSwift PRIVATE
    "SHELL:-Xcc -fmodule-map-file=${CMAKE_CURRENT_SOURCE_DIR}/include/module.modulemap"
    "SHELL:-I ${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(TunkiPlatformSwift PUBLIC TKPHeaders)
endif()

if(TKP_BUILD_TESTS)
  enable_testing()
  add_executable(tkp_tests Tests/tkp_tests.c)
  target_link_libraries(tkp_tests PRIVATE TKPPOSIX Threads::Threads)
  add_test(NAME tkp_tests COMMAND tkp_tests)

  add_executable(tkp_loader_tests Tests/loader_tests.c)
  target_link_libraries(tkp_loader_tests PRIVATE TKPLoader)
  add_test(NAME tkp_loader_tests COMMAND tkp_loader_tests $<TARGET_FILE:TKPPOSIX>)

  # Compile-time layout checks: passes when the object builds.
  add_library(tkp_abi_layout OBJECT EXCLUDE_FROM_ALL Tests/abi_layout.c)
  target_link_libraries(tkp_abi_layout PRIVATE TKPHeaders)
  add_test(NAME tkp_abi_layout COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}" --target tkp_abi_layout)
endif()

install(FILES ${_tkp_headers} include/module.modulemap DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/TunkiPlatform)
install(TARGETS TKPHeaders TKPLoader TKPPOSIX EXPORT TunkiPlatformTargets
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
  INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/TunkiPlatform)
install(EXPORT TunkiPlatformTargets NAMESPACE TunkiPlatform:: FILE TunkiPlatformTargets.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/TunkiPlatform)
configure_package_config_file(cmake/TunkiPlatformConfig.cmake.in ${CMAKE_CURRENT_BINARY_DIR}/TunkiPlatformConfig.cmake
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/TunkiPlatform)
write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/TunkiPlatformConfigVersion.cmake
  VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/TunkiPlatformConfig.cmake ${CMAKE_CURRENT_BINARY_DIR}/TunkiPlatformConfigVersion.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/TunkiPlatform)
