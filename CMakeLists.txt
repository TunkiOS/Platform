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
#   TKP_BUILD_SDL     build the shared SDL3 provider (default OFF)
#   TKP_BUILD_DARWIN  build the Darwin provider (default OFF)
#   TKP_BUILD_SWIFT   build the Swift layer too (Ninja generator). It needs the Bluetooth package:
#                     an installed one found with find_package(Bluetooth), or a Bluetooth
#                     target already in the build; with TKP_FETCH_BLUETOOTH it is fetched (default OFF)
#   TKP_BUILD_TESTS   build and register the C tests with CTest (default ON at top level)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
  set(_tkp_top_level ON)
else()
  set(_tkp_top_level OFF)
endif()
option(TKP_BUILD_SDL "Build the shared SDL3 platform library" OFF)
option(TKP_BUILD_DARWIN "Build the Darwin platform library" OFF)
option(TKP_DARWIN_WIFI "Enable PureDarwin Wi-Fi" ON)
option(TKP_DARWIN_BLUETOOTH "Enable PureDarwin Bluetooth XPC discovery" ON)
option(TKP_DARWIN_DESKTOP "Enable Darwin appearance and power services" ON)
option(TKP_DARWIN_SECRETS "Enable Darwin keychain services" ON)
option(TKP_BUILD_SWIFT "Build the Swift layer" OFF)
option(TKP_FETCH_BLUETOOTH "Fetch the Bluetooth package when the Swift layer needs it and none is found" OFF)
option(TKP_BUILD_TESTS "Build the platform layer's C tests" ${_tkp_top_level})

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

set(_tkp_headers
  include/TKP.h include/TKPAccessibility.h include/TKPAudio.h include/TKPBluetooth.h
  include/TKPDesktop.h include/TKPDisplay.h include/TKPInput.h include/TKPLoader.h
  include/TKPLocation.h include/TKPLog.h include/TKPMIDI.h include/TKPNetwork.h include/TKPPermissions.h include/TKPSecrets.h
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
add_library(TKPPOSIX SHARED Posix/tkp_posix.c Posix/tkp_midi_alsa.c Posix/tkp_log.c)
add_library(TunkiPlatform::POSIX ALIAS TKPPOSIX)
target_link_libraries(TKPPOSIX PUBLIC TKPHeaders PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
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

set(_tkp_backend_core_sources Backend/Core/core.c Backend/Core/log.c Backend/Core/midi.c)

if(TKP_BUILD_SDL)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3>=3.2)
  add_library(TKPSDL SHARED ${_tkp_backend_core_sources} Backend/SDL/entry.c)
  add_library(TunkiPlatform::SDL ALIAS TKPSDL)
  target_include_directories(TKPSDL PRIVATE Backend/Core/include)
  target_compile_definitions(TKPSDL PRIVATE TKP_SDL)
  target_compile_options(TKPSDL PRIVATE -Wall -Wextra)
  target_link_libraries(TKPSDL PUBLIC TKPHeaders PRIVATE Threads::Threads PkgConfig::SDL3 ${CMAKE_DL_LIBS})
  if(UNIX AND NOT APPLE)
    target_link_libraries(TKPSDL PRIVATE m)
  endif()
  set_target_properties(TKPSDL PROPERTIES OUTPUT_NAME TunkiPlatformSDL C_VISIBILITY_PRESET hidden)
  install(TARGETS TKPSDL EXPORT TunkiPlatformTargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

if(TKP_BUILD_DARWIN)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    message(FATAL_ERROR "TKP_BUILD_DARWIN requires a Darwin toolchain and SDK")
  endif()
  add_library(TKPDarwin SHARED ${_tkp_backend_core_sources} Darwin/darwin.c)
  add_library(TunkiPlatform::Darwin ALIAS TKPDarwin)
  target_include_directories(TKPDarwin PRIVATE Backend/Core/include Darwin/include)
  target_compile_definitions(TKPDarwin PRIVATE TKP_DARWIN_CORE)
  target_compile_options(TKPDarwin PRIVATE -Wall -Wextra)
  target_link_libraries(TKPDarwin PUBLIC TKPHeaders PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
  if(TKP_BUILD_SDL)
    target_compile_definitions(TKPDarwin PRIVATE TKP_SDL)
    target_link_libraries(TKPDarwin PRIVATE PkgConfig::SDL3)
  endif()
  if(TKP_DARWIN_WIFI)
    target_compile_definitions(TKPDarwin PRIVATE TKP_DARWIN_WIFI)
  endif()
  if(TKP_DARWIN_BLUETOOTH)
    target_compile_definitions(TKPDarwin PRIVATE TKP_DARWIN_BLUETOOTH)
    target_compile_options(TKPDarwin PRIVATE -fblocks)
  endif()
  if(TKP_DARWIN_DESKTOP OR TKP_DARWIN_SECRETS)
    find_library(TKP_COREFOUNDATION CoreFoundation REQUIRED)
    target_link_libraries(TKPDarwin PRIVATE ${TKP_COREFOUNDATION})
  endif()
  if(TKP_DARWIN_DESKTOP)
    target_compile_definitions(TKPDarwin PRIVATE TKP_DARWIN_DESKTOP)
    find_library(TKP_IOKIT IOKit REQUIRED)
    target_link_libraries(TKPDarwin PRIVATE ${TKP_IOKIT})
  endif()
  if(TKP_DARWIN_SECRETS)
    target_compile_definitions(TKPDarwin PRIVATE TKP_DARWIN_SECRETS)
    find_library(TKP_SECURITY Security REQUIRED)
    target_link_libraries(TKPDarwin PRIVATE ${TKP_SECURITY})
  endif()
  set_target_properties(TKPDarwin PROPERTIES OUTPUT_NAME TunkiPlatformDarwin C_VISIBILITY_PRESET hidden)
  install(TARGETS TKPDarwin EXPORT TunkiPlatformTargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

if(TKP_BUILD_SWIFT)
  enable_language(Swift)
  if(NOT TARGET Bluetooth)
    list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake)
    find_package(Bluetooth QUIET)
  endif()
  if(NOT TARGET Bluetooth AND NOT TARGET Bluetooth::Bluetooth AND TKP_FETCH_BLUETOOTH)
    include(FetchContent)
    FetchContent_Declare(Bluetooth GIT_REPOSITORY https://github.com/PureSwift/Bluetooth.git GIT_TAG 8.2.1)
    FetchContent_GetProperties(Bluetooth)
    if(NOT bluetooth_POPULATED)
      FetchContent_Populate(Bluetooth)
      add_subdirectory(${bluetooth_SOURCE_DIR} ${bluetooth_BINARY_DIR} EXCLUDE_FROM_ALL)
    endif()
  endif()
  if(TARGET Bluetooth::Bluetooth)
    set(_tkp_bluetooth Bluetooth::Bluetooth)
  elseif(TARGET Bluetooth)
    set(_tkp_bluetooth Bluetooth)
  else()
    message(FATAL_ERROR "TKP_BUILD_SWIFT needs the Bluetooth package: install it where find_package(Bluetooth) finds it (CMAKE_PREFIX_PATH), or pass -DTKP_FETCH_BLUETOOTH=ON")
  endif()
  file(GLOB _tkp_swift_sources CONFIGURE_DEPENDS Swift/*.swift)
  add_library(TunkiPlatformSwift STATIC ${_tkp_swift_sources})
  set_target_properties(TunkiPlatformSwift PROPERTIES Swift_MODULE_NAME TunkiPlatform)
  target_compile_options(TunkiPlatformSwift PRIVATE
    "SHELL:-Xcc -fmodule-map-file=${CMAKE_CURRENT_SOURCE_DIR}/include/module.modulemap"
    "SHELL:-I ${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(TunkiPlatformSwift PUBLIC TKPHeaders ${_tkp_bluetooth})
endif()

if(TKP_BUILD_TESTS)
  enable_testing()
  add_executable(tkp_tests Tests/tkp_tests.c)
  target_link_libraries(tkp_tests PRIVATE TKPPOSIX Threads::Threads)
  add_test(NAME tkp_tests COMMAND tkp_tests)

  add_executable(tkp_loader_tests Tests/loader_tests.c)
  target_link_libraries(tkp_loader_tests PRIVATE TKPLoader)
  add_test(NAME tkp_loader_tests COMMAND tkp_loader_tests $<TARGET_FILE:TKPPOSIX>)

  if(TKP_BUILD_DARWIN)
    add_executable(tkp_darwin_tests Tests/darwin_tests.c)
    target_link_libraries(tkp_darwin_tests PRIVATE TKPLoader)
    foreach(feature WIFI BLUETOOTH DESKTOP SECRETS)
      if(TKP_DARWIN_${feature})
        target_compile_definitions(tkp_darwin_tests PRIVATE EXPECT_${feature})
      endif()
    endforeach()
    if(TKP_BUILD_SDL)
      target_compile_definitions(tkp_darwin_tests PRIVATE EXPECT_SDL)
    endif()
    add_test(NAME tkp_darwin_tests COMMAND tkp_darwin_tests $<TARGET_FILE:TKPDarwin>)
    set_tests_properties(tkp_darwin_tests PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy")
    if(TKP_DARWIN_WIFI)
      add_executable(tkp_darwin_wifi_tests Tests/darwin_wifi_tests.c)
      target_link_libraries(tkp_darwin_wifi_tests PRIVATE TKPHeaders)
      add_test(NAME tkp_darwin_wifi_tests COMMAND tkp_darwin_wifi_tests)
    endif()
    if(TKP_DARWIN_BLUETOOTH)
      add_executable(tkp_darwin_bluetooth_tests Tests/darwin_bluetooth_tests.c)
      target_compile_options(tkp_darwin_bluetooth_tests PRIVATE -fblocks)
      target_link_libraries(tkp_darwin_bluetooth_tests PRIVATE TKPHeaders Threads::Threads)
      add_test(NAME tkp_darwin_bluetooth_tests COMMAND tkp_darwin_bluetooth_tests)
      set_tests_properties(tkp_darwin_bluetooth_tests PROPERTIES TIMEOUT 15)
    endif()
  endif()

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
