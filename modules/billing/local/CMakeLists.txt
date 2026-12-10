# A store on the device, which sells what the configuration lists without charging, to build and
# test a game's purchases before it has a store's (ADR 0094).
dream_add_module(billing local SOURCES src/local_billing.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_billing_local_tests
        SOURCES
            tests/test_main.cpp
            tests/local_billing_test.cpp
        LIBRARIES
            dream::module_billing_local
    )
endif()
