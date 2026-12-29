dream_add_module(visibility portals SOURCES src/portals_visibility.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_visibility_portals_tests
        SOURCES
            tests/portals_visibility_test.cpp
        LIBRARIES
            dream::module_visibility_portals
    )
endif()
