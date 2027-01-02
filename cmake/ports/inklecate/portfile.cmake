# inklecate is inkle's own compiler for Ink (docs/adr/0196-dialogue.md), as they build it: a program
# for the build machine, which is in no game. vcpkg has no port of it.
set(VCPKG_POLICY_EMPTY_INCLUDE_FOLDER enabled)
set(VCPKG_BUILD_TYPE release)
# vcpkg would add a library path to the Mac's program, which needs none. That breaks its signature,
# and macOS ends a program whose signature is broken.
set(VCPKG_FIXUP_MACHO_RPATH OFF)

if(VCPKG_TARGET_IS_WINDOWS)
    set(system windows)
    set(hash 85ff97c7686da1a35fcd927378269c644c4d98e9444d26a3e2a31600dc79892d0baa972ae8e7496aa3b6b971bb818bd241f2cd70f1a77165ad7534d3741de1c8)
elseif(VCPKG_TARGET_IS_OSX)
    set(system mac)
    set(hash 5a0a8048ac04900027fad426c6d85035f813ad7e0b06ceabe4687e87af96247dadadd27714f13ca486d1f594841adf5133d54ee8cb9a06468c39036cc9dc6955)
else()
    set(system linux)
    set(hash c92c937f92b520d22aa658ca11d960f1bb95386b71ab9807712a9cb500160c009dfb4626e723d6e99e6d432b126debeaf995dc41d2bd974c819fa863c5df7b14)
endif()
vcpkg_download_distfile(ARCHIVE
    URLS "https://github.com/inkle/ink/releases/download/v${VERSION}/inklecate_${system}.zip"
    FILENAME "inklecate-${VERSION}-${system}.zip"
    SHA512 ${hash}
)
vcpkg_download_distfile(LICENSE
    URLS "https://raw.githubusercontent.com/inkle/ink/v${VERSION}/LICENSE.txt"
    FILENAME "inklecate-${VERSION}-LICENSE.txt"
    SHA512 d967dff5389c360de7d315b048584f2c4ad05577e6a673cf99a1d8bdf3f881b6fc10e114ecdcc178896b9dc7126d9dc52fb544b1934c21d8c05012b29b9d29d5
)
vcpkg_extract_source_archive(SOURCE_PATH ARCHIVE "${ARCHIVE}" NO_REMOVE_ONE_LEVEL)

set(program "inklecate${VCPKG_TARGET_EXECUTABLE_SUFFIX}")
file(INSTALL "${SOURCE_PATH}/${program}" DESTINATION "${CURRENT_PACKAGES_DIR}/tools/inklecate"
    FILE_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ
        WORLD_EXECUTE)
vcpkg_install_copyright(FILE_LIST "${LICENSE}")
