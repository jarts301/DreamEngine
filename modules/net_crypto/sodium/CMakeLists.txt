# Encryption with libsodium (ISC): X25519 key exchange, BLAKE2b and ChaCha20-Poly1305 (ADR 0118).
# GLOBAL because the game's final link needs this target, and it happens in another directory.
find_package(unofficial-sodium CONFIG REQUIRED GLOBAL)

dream_add_module(net_crypto sodium SOURCES src/sodium_crypto.cpp
    LIBRARIES unofficial-sodium::sodium)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_net_crypto_sodium_tests
        SOURCES
            tests/test_main.cpp
            tests/sodium_crypto_test.cpp
        LIBRARIES
            dream::module_net_crypto_sodium
    )
endif()
