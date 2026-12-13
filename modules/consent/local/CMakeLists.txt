# A consent form played without showing one, to build and test a game before it has Apple's or an
# ad network's (ADR 0108).
dream_add_module(consent local SOURCES src/local_consent.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_consent_local_tests
        SOURCES
            tests/test_main.cpp
            tests/local_consent_test.cpp
        LIBRARIES
            dream::module_consent_local
    )
endif()
