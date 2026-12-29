dream_add_module(hit_detection sweep SOURCES src/sweep_hit_detection.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_hit_detection_sweep_tests
        SOURCES
            tests/sweep_hit_detection_test.cpp
        LIBRARIES
            dream::module_hit_detection_sweep
    )
endif()
