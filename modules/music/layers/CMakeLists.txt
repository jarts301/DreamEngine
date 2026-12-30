dream_add_module(music layers SOURCES src/layers_music.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_music_layers_tests
        SOURCES
            tests/layers_music_test.cpp
        LIBRARIES
            dream::module_music_layers
    )
endif()
