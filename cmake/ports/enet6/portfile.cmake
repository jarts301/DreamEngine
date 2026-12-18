# enet6, ENet with dual-stack IPv4 and IPv6 and the same protocol, which vcpkg's own registry
# doesn't have (ADR 0125). ENet 1.3 only takes IPv4 addresses, and Apple reviews iPhone games on an
# IPv6-only network.
#
# local-address.patch makes a host answer each peer from the address the peer reached (ADR 0127):
# a machine on two connections to one network, such as a Mac on Wi-Fi and Ethernet, otherwise
# answers from the address its routes send by, and ENet ignores answers from an address it didn't
# connect to. On Windows it changes nothing yet.
vcpkg_check_linkage(ONLY_STATIC_LIBRARY)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO SirLynix/enet6
    REF "v${VERSION}"
    SHA512 a9ee5f0bf1c0de248f419f31664a53aff73ed7150fa76de50046ce94d3280f13bc05631649b8188b8a9a1292fea1c75a1edd6f5c0bc85ac8f5e3c466ce85ee0d
    HEAD_REF master
    PATCHES
        local-address.patch
)

vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}")
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/enet6)

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include" "${CURRENT_PACKAGES_DIR}/debug/share")
file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/enet6-config.cmake"
    DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
