# vcpkg's own port at the engine's baseline, with empty-chunk.patch: a PNG whose first data chunk is
# empty made stb_image copy no bytes to a null address, which C doesn't allow though it does no harm
# (docs/adr/0142-sanitizers-and-fuzzing.md). Remove this overlay once the baseline has an stb that
# doesn't.
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO nothings/stb
    REF 2c980bb59875b0d32144a71867fbdebb2f77cd20 # committed on 2026-08-02
    SHA512 93db78589d836b5a8924ed0e980c6fd8d1dbc7e2d0489bc5a0fa4dedd73ed94332e5c814adc2976e89fab3f4cd96b5c46beae7b5dd55bc8374a91390d774b2b0
    HEAD_REF master
    PATCHES
        empty-chunk.patch
)

file(GLOB HEADER_FILES "${SOURCE_PATH}/*.h" "${SOURCE_PATH}/stb_vorbis.c")
file(COPY ${HEADER_FILES} DESTINATION "${CURRENT_PACKAGES_DIR}/include")

file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/FindStb.cmake" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/vcpkg-cmake-wrapper.cmake" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/usage" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")

# See https://github.com/nothings/stb/issues/2008
vcpkg_install_copyright(
    COMMENT "stb libraries are single files and licensed individually, please refer comments in each individual file for licensing."
    FILE_LIST "${SOURCE_PATH}/LICENSE"
)
