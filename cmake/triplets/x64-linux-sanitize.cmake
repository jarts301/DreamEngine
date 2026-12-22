# x64-linux with AddressSanitizer and the fuzzers' coverage in the libraries too (ADR 0142), so
# reading a broken file is checked inside the library that reads it. Clang builds them: the
# linux-sanitize preset sets CC and CXX.
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Linux)
set(VCPKG_BUILD_TYPE release)

set(VCPKG_C_FLAGS "-fsanitize=address -fsanitize=fuzzer-no-link -fno-omit-frame-pointer -g1")
set(VCPKG_CXX_FLAGS "${VCPKG_C_FLAGS} -D_GLIBCXX_ASSERTIONS")
set(VCPKG_LINKER_FLAGS "-fsanitize=address")
