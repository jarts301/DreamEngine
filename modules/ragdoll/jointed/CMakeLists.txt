dream_add_module(ragdoll jointed SOURCES src/jointed_ragdoll.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_ragdoll_jointed_tests
        SOURCES
            tests/jointed_ragdoll_test.cpp
        LIBRARIES
            dream::module_ragdoll_jointed
    )
endif()
