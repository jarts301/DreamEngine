# dr_libs from 2026-11-26, ahead of vcpkg's registry, which has one from 2026-03-03: a crafted WAV
# file made that one loop forever, the same mistake as miniaudio's CVE-2026-150624, and a FLAC
# file could ask for any amount of memory (CVE-2026-32836, ADR 0139). Otherwise vcpkg's own port.
# Remove this overlay once the baseline has a dr_libs at least as new.
# Header-only library
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO mackron/dr_libs
    REF dfbebc36e7a17a0f9511798c1bd77d96f0e74413
    SHA512 bd9a3feb9b214a1d0746623f3b60bb6fd5634ccd73f623ca4000804ae2012c6c51d6715619fa7b8fa464a80d1486b8602f493b98b7c44336f8aeb6d0b9ff3cb6
    HEAD_REF master
)

# Copy the header files
file(GLOB HEADER_FILES "${SOURCE_PATH}/*.h")
file(COPY ${HEADER_FILES} DESTINATION "${CURRENT_PACKAGES_DIR}/include")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
