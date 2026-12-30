dream_add_module(acoustics rooms SOURCES src/rooms_acoustics.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_acoustics_rooms_tests
        SOURCES
            tests/rooms_acoustics_test.cpp
        LIBRARIES
            dream::module_acoustics_rooms
    )
endif()
