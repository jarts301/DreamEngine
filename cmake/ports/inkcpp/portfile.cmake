# inkcpp runs stories written in Ink (docs/adr/0196-dialogue.md). vcpkg has no port of it. This is its
# main branch rather than its last release, 0.1.12, which lacks many fixes made since, and can't read
# a save once the story has changed.
vcpkg_check_linkage(ONLY_STATIC_LIBRARY)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO JBenda/inkcpp
    REF a9251cf10b74d2f426c5713bfb5672cb7d25992a
    SHA512 b1b1afc0a8ffd704505dd0efe8ce77834eb18ac321e3176103eea30e6a931f831869345965a8137b6be7b22cd77ed53965b96f1513e8749b122eaea9cd56dfbe
    HEAD_REF master
)
file(COPY "${CURRENT_PORT_DIR}/CMakeLists.txt" DESTINATION "${SOURCE_PATH}")

vcpkg_check_features(OUT_FEATURE_OPTIONS OPTIONS FEATURES tools INKCPP_TOOLS)
vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}" OPTIONS ${OPTIONS})
vcpkg_cmake_install()
vcpkg_cmake_config_fixup()
if("tools" IN_LIST FEATURES)
    vcpkg_copy_tools(TOOL_NAMES inkcpp_cl AUTO_CLEAN)
endif()
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include" "${CURRENT_PACKAGES_DIR}/debug/share")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE.txt")
