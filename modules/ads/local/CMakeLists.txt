# Ads played without showing one, to build and test a game's ads before it has an ad network's
# (ADR 0096).
dream_add_module(ads local SOURCES src/local_ads.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_ads_local_tests
        SOURCES
            tests/test_main.cpp
            tests/local_ads_test.cpp
        LIBRARIES
            dream::module_ads_local
    )
endif()
