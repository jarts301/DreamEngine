dream_add_module(sky atmosphere SOURCES src/atmosphere_sky.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_sky_atmosphere_tests
        SOURCES
            tests/atmosphere_sky_test.cpp
        LIBRARIES
            dream::module_sky_atmosphere
    )
endif()
