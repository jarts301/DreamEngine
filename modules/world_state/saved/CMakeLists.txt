dream_add_module(world_state saved SOURCES src/saved_world_state.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_world_state_saved_tests
        SOURCES
            tests/saved_world_state_test.cpp
        LIBRARIES
            dream::module_world_state_saved
    )
endif()
