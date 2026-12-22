# vcpkg's own port at the engine's baseline, with validate-overflow.patch: cgltf 1.15's validation
# let sizes overflow, so a crafted model passed it and was then read past its buffer
# (CVE-2026-75148, CVE-2026-32845 and CVE-2026-112019). It is cgltf's pull requests #293 and #296,
# which aren't merged yet (ADR 0139). unaligned-numbers.patch copies numbers out of a file instead
# of reading them where they are, which C allows only at some addresses (ADR 0142). Remove this
# overlay once the baseline has a cgltf release with all three.
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO jkuhlmann/cgltf
    REF "v${VERSION}"
    SHA512 9474b2ae79ac34015b21e4a20813bfc14ad037636304a28ce91011989202a11568b7f7201bca745701163e2c1077425065782a2aa265d53fe6edeb2e7d0e0b0a
    HEAD_REF master
    PATCHES
        validate-overflow.patch
        unaligned-numbers.patch
)

file(COPY "${SOURCE_PATH}/cgltf.h" DESTINATION "${CURRENT_PACKAGES_DIR}/include")
file(COPY "${SOURCE_PATH}/cgltf_write.h" DESTINATION "${CURRENT_PACKAGES_DIR}/include")

# Handle copyright
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
