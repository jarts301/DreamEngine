dream_add_module(interaction nearest SOURCES src/nearest_interaction.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_interaction_nearest_tests
        SOURCES
            tests/nearest_interaction_test.cpp
        LIBRARIES
            dream::module_interaction_nearest
    )
endif()
