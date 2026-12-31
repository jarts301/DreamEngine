dream_add_module(water waves SOURCES src/wind_waves.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_water_waves_tests
        SOURCES
            tests/wind_waves_test.cpp
        LIBRARIES
            dream::module_water_waves
    )
endif()
