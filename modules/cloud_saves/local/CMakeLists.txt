# Cloud saves kept on the device, for games without a store's, and to build and test a game's
# saves, conflicts included, before it has one (ADR 0095).
dream_add_module(cloud_saves local SOURCES src/local_cloud_saves.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_cloud_saves_local_tests
        SOURCES
            tests/test_main.cpp
            tests/local_cloud_saves_test.cpp
        LIBRARIES
            dream::module_cloud_saves_local
    )
endif()
