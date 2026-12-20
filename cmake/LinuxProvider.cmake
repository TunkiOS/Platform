# The Linux platform library built by CMake itself, against Swift packages
# already installed for the target: nothing is downloaded and SwiftPM isn't run.
#
# DBus and SQLite are found like Bluetooth (FindBluetooth.cmake): search with
# CMAKE_PREFIX_PATH, or set <Module>_LIBRARY and <Module>_MODULE_DIR. Modules
# that they import have to be where the compiler looks, or named in
# CMAKE_Swift_FLAGS.
#
# The sources and the compilation conditions are those of the package's Linux
# trait (Package.swift).

if(CMAKE_VERSION VERSION_LESS 3.24)
  message(FATAL_ERROR "TKP_SYSTEM_PACKAGES needs CMake 3.24 or newer")
endif()
if(TKP_KSCREEN)
  message(FATAL_ERROR "TKP_KSCREEN is only built by SwiftPM: turn TKP_SYSTEM_PACKAGES off")
endif()

enable_language(Swift)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3>=3.2)

function(tkp_find_swift_package name)
  find_library(${name}_LIBRARY NAMES ${name} PATH_SUFFIXES swift swift/linux)
  find_path(${name}_MODULE_DIR NAMES ${name}.swiftmodule
    PATH_SUFFIXES swift swift/linux swift/linux/${CMAKE_SYSTEM_PROCESSOR}
                  lib/swift/linux lib/swift/linux/${CMAKE_SYSTEM_PROCESSOR})
  if(NOT ${name}_LIBRARY OR NOT ${name}_MODULE_DIR)
    message(FATAL_ERROR "The Swift package module ${name} was not found: set ${name}_LIBRARY and ${name}_MODULE_DIR")
  endif()
  add_library(tkp_system_${name} SHARED IMPORTED)
  set_target_properties(tkp_system_${name} PROPERTIES
    IMPORTED_LOCATION "${${name}_LIBRARY}"
    INTERFACE_COMPILE_OPTIONS "$<$<COMPILE_LANGUAGE:Swift>:SHELL:-I ${${name}_MODULE_DIR}>")
endfunction()
tkp_find_swift_package(DBus)
tkp_find_swift_package(SQLite)

# C targets, with the module maps SwiftPM would have written for them.
set(_tkp_module_flags
  "SHELL:-Xcc -fmodule-map-file=${CMAKE_CURRENT_SOURCE_DIR}/include/module.modulemap"
  "SHELL:-Xcc -fmodule-map-file=${CMAKE_CURRENT_SOURCE_DIR}/Backend/CSDL3/module.modulemap"
  "SHELL:-I ${CMAKE_CURRENT_SOURCE_DIR}/include"
  "SHELL:-I ${CMAKE_CURRENT_SOURCE_DIR}/Backend/CSDL3"
  "SHELL:-Xcc -I${CMAKE_CURRENT_SOURCE_DIR}/include")
foreach(dir IN LISTS SDL3_INCLUDE_DIRS)
  list(APPEND _tkp_module_flags "SHELL:-Xcc -I${dir}")
endforeach()

function(tkp_provider_c_library target module directory)
  add_library(${target} STATIC ${ARGN})
  set_target_properties(${target} PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
  target_include_directories(${target} PRIVATE ${directory}/include)
  target_link_libraries(${target} PUBLIC TKPHeaders PRIVATE Threads::Threads PkgConfig::SDL3 ${CMAKE_DL_LIBS})
  set(map "${CMAKE_CURRENT_BINARY_DIR}/tkp-modules/${module}.modulemap")
  file(WRITE "${map}" "module ${module} {\n    header \"${CMAKE_CURRENT_SOURCE_DIR}/${directory}/include/${module}.h\"\n    export *\n}\n")
  set_property(GLOBAL APPEND PROPERTY TKP_PROVIDER_MODULE_FLAGS "SHELL:-Xcc -fmodule-map-file=${map}")
endfunction()

# TKPBackendCore's module and header have different names.
add_library(tkp_provider_backend STATIC ${_tkp_backend_core_sources})
set_target_properties(tkp_provider_backend PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
target_include_directories(tkp_provider_backend PRIVATE Backend/Core/include)
target_compile_definitions(tkp_provider_backend PRIVATE TKP_SDL)
target_link_libraries(tkp_provider_backend PUBLIC TKPHeaders PRIVATE Threads::Threads PkgConfig::SDL3 ${CMAKE_DL_LIBS} m)
set(_tkp_backend_map "${CMAKE_CURRENT_BINARY_DIR}/tkp-modules/TKPBackendCore.modulemap")
file(WRITE "${_tkp_backend_map}" "module TKPBackendCore {\n    header \"${CMAKE_CURRENT_SOURCE_DIR}/Backend/Core/include/TKPBackend.h\"\n    export *\n}\n")

tkp_provider_c_library(tkp_provider_file_os TKPFileOS Backend/FileOS Backend/FileOS/file_os.c)
tkp_provider_c_library(tkp_provider_file_media TKPFileMedia Backend/FileMedia
  Backend/FileMedia/file_media.c Backend/FileMedia/ffmpeg.c Backend/FileMedia/tags.c)
tkp_provider_c_library(tkp_provider_linux_core TKPLinuxCore Linux/Core Linux/Core/linux.c)
target_include_directories(tkp_provider_linux_core PRIVATE Backend/Core/include)

set(_tkp_provider_definitions Linux LinuxCore SDL DBus MediaLibrary FileAccess)
if(TKP_XRANDR)
  pkg_check_modules(XRANDR REQUIRED IMPORTED_TARGET xrandr x11)
  target_compile_definitions(tkp_provider_backend PRIVATE TKP_XRANDR)
  target_link_libraries(tkp_provider_backend PRIVATE PkgConfig::XRANDR)
  list(APPEND _tkp_provider_definitions XRandR)
endif()
if(TKP_WLR)
  pkg_check_modules(WLR REQUIRED IMPORTED_TARGET wayland-client)
  target_compile_definitions(tkp_provider_backend PRIVATE TKP_WLR)
  target_link_libraries(tkp_provider_backend PRIVATE PkgConfig::WLR)
  list(APPEND _tkp_provider_definitions WaylandOutputManagement)
endif()
if(TKP_MUTTER)
  target_compile_definitions(tkp_provider_backend PRIVATE TKP_SERVICE_MONITORS)
  list(APPEND _tkp_provider_definitions MutterDisplayConfig)
endif()

get_property(_tkp_c_module_flags GLOBAL PROPERTY TKP_PROVIDER_MODULE_FLAGS)
list(APPEND _tkp_module_flags ${_tkp_c_module_flags} "SHELL:-Xcc -fmodule-map-file=${_tkp_backend_map}")

function(tkp_provider_swift_target target module)
  set_target_properties(${target} PROPERTIES
    Swift_MODULE_NAME ${module}
    Swift_MODULE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tkp-swift/${module}"
    POSITION_INDEPENDENT_CODE ON)
  target_compile_definitions(${target} PRIVATE ${_tkp_provider_definitions})
  target_compile_options(${target} PRIVATE "SHELL:-swift-version 5" ${_tkp_module_flags})
endfunction()

file(GLOB _tkp_catalog_sources CONFIGURE_DEPENDS Backend/FileCatalog/*.swift)
add_library(tkp_provider_file_catalog STATIC ${_tkp_catalog_sources})
tkp_provider_swift_target(tkp_provider_file_catalog TKPFileCatalog)
target_link_libraries(tkp_provider_file_catalog PUBLIC
  TKPHeaders tkp_provider_file_os tkp_provider_file_media tkp_system_SQLite PkgConfig::SDL3)

file(GLOB _tkp_dbus_sources CONFIGURE_DEPENDS Linux/DBus/*.swift)
add_library(tkp_provider_linux_dbus STATIC ${_tkp_dbus_sources})
tkp_provider_swift_target(tkp_provider_linux_dbus TKPLinuxDBus)
target_link_libraries(tkp_provider_linux_dbus PUBLIC
  TKPHeaders tkp_provider_backend tkp_provider_file_catalog tkp_system_DBus)

file(GLOB _tkp_provider_sources CONFIGURE_DEPENDS Linux/Swift/*.swift)
add_library(TKPPlatform SHARED ${_tkp_provider_sources})
add_library(TunkiPlatform::Platform ALIAS TKPPlatform)
tkp_provider_swift_target(TKPPlatform TunkiPlatformLinux)
set_target_properties(TKPPlatform PROPERTIES OUTPUT_NAME TunkiPlatform)
target_link_libraries(TKPPlatform PRIVATE
  "$<LINK_LIBRARY:WHOLE_ARCHIVE,tkp_provider_backend,tkp_provider_file_os,tkp_provider_file_media,tkp_provider_linux_core,tkp_provider_file_catalog,tkp_provider_linux_dbus>"
  TKPHeaders tkp_system_DBus tkp_system_SQLite PkgConfig::SDL3)
# The same exports and lifetime as the SwiftPM product: the Swift runtime keeps
# process-lifetime state, so the library stays loaded once opened.
target_link_options(TKPPlatform PRIVATE
  "SHELL:-Xlinker --version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/TunkiPlatform.exports"
  "SHELL:-Xlinker --undefined-version"
  "SHELL:-Xlinker -z -Xlinker nodelete")
install(TARGETS TKPPlatform LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
