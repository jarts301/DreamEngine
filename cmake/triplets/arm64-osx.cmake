# vcpkg's built-in triplet of the same name, plus one rule: dependencies are built for the oldest
# macOS the engine supports, the CMAKE_OSX_DEPLOYMENT_TARGET of the macos presets (ADR 0084).
# Otherwise vcpkg builds them for the macOS of the machine building, and a game linking them may
# not start on an older Mac. Presets add this folder with VCPKG_OVERLAY_TRIPLETS.
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)

set(VCPKG_CMAKE_SYSTEM_NAME Darwin)
set(VCPKG_OSX_ARCHITECTURES arm64)
set(VCPKG_OSX_DEPLOYMENT_TARGET 13.3)
