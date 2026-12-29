dream_add_module(level_streaming areas SOURCES src/areas_level_streaming.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_level_streaming_areas_tests
        SOURCES
            tests/areas_level_streaming_test.cpp
        LIBRARIES
            dream::module_level_streaming_areas
    )
endif()
