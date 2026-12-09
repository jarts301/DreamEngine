# vcpkg's built-in triplet of the same name, plus one rule: dependencies are built for the oldest
# iOS the engine supports, the CMAKE_OSX_DEPLOYMENT_TARGET of the ios presets (ADR 0088). Otherwise
# vcpkg builds them for its SDK's newest. Presets add this folder with VCPKG_OVERLAY_TRIPLETS.
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)

set(VCPKG_CMAKE_SYSTEM_NAME iOS)
set(VCPKG_OSX_ARCHITECTURES arm64)
set(VCPKG_OSX_DEPLOYMENT_TARGET 16.3)
