# enet6 installs its targets but no package file, so this port provides one. Its targets name no
# include folder either: its CMakeLists.txt reads CMAKE_INSTALL_INCLUDEDIR before setting it.
include("${CMAKE_CURRENT_LIST_DIR}/enet6Targets.cmake")
get_filename_component(_enet6_prefix "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set_property(TARGET enet6::enet6 APPEND PROPERTY INTERFACE_INCLUDE_DIRECTORIES
    "${_enet6_prefix}/include")
unset(_enet6_prefix)
