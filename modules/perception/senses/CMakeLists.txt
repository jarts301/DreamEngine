dream_add_module(perception senses SOURCES src/senses_perception.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_perception_senses_tests
        SOURCES
            tests/senses_perception_test.cpp
        LIBRARIES
            dream::module_perception_senses
    )
endif()
