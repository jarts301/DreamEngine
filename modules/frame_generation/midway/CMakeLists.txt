# Makes the picture halfway between two frames from how everything moved (ADR 0204). Fragment
# shaders only, for any graphics card.
dream_add_module(frame_generation midway
    SOURCES src/midway_frame_generation.cpp
    SHADERS
        shaders/midway_look.slang
        shaders/midway_tiles.slang
        shaders/midway_draw.slang
)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_frame_generation_midway_tests
        SOURCES
            tests/test_main.cpp
            tests/midway_frame_generation_test.cpp
        LIBRARIES
            dream::module_frame_generation_midway
    )
    # The device that writes down what is drawn.
    target_include_directories(dream_frame_generation_midway_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../../renderer/forward/tests)
endif()
