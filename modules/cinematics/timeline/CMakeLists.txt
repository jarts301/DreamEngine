dream_add_module(cinematics timeline SOURCES src/timeline_cinematics.cpp src/track.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_cinematics_timeline_tests
        SOURCES
            tests/timeline_cinematics_test.cpp
        LIBRARIES
            dream::module_cinematics_timeline
    )
endif()
