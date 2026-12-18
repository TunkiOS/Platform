# Finds an installed Bluetooth package (the Swift library with the Bluetooth
# module): the static library and the directory holding Bluetooth.swiftmodule.
#
# Defines Bluetooth::Bluetooth, and sets Bluetooth_FOUND. Search with
# CMAKE_PREFIX_PATH, or set Bluetooth_LIBRARY and Bluetooth_MODULE_DIR.
find_library(Bluetooth_LIBRARY NAMES Bluetooth PATH_SUFFIXES swift lib/swift)
find_path(Bluetooth_MODULE_DIR NAMES Bluetooth.swiftmodule
  PATH_SUFFIXES lib/swift lib/swift/macosx lib/swift/linux swift include)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(Bluetooth DEFAULT_MSG Bluetooth_LIBRARY Bluetooth_MODULE_DIR)

if(Bluetooth_FOUND AND NOT TARGET Bluetooth::Bluetooth)
  add_library(Bluetooth::Bluetooth STATIC IMPORTED)
  set_target_properties(Bluetooth::Bluetooth PROPERTIES
    IMPORTED_LOCATION "${Bluetooth_LIBRARY}"
    INTERFACE_COMPILE_OPTIONS "SHELL:-I ${Bluetooth_MODULE_DIR}")
endif()
mark_as_advanced(Bluetooth_LIBRARY Bluetooth_MODULE_DIR)
