# Enlarges the scene while its frames are added up (ADR 0203), which keeps detail that no single
# smaller frame has. Three passes of fragment shaders, for any graphics card.
dream_add_module(upscaler temporal
    SOURCES src/temporal_upscaler.cpp
    SHADERS
        shaders/temporal_look.slang
        shaders/temporal_add.slang
        shaders/temporal_sharpen.slang
)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_upscaler_temporal_tests
        SOURCES
            tests/test_main.cpp
            tests/temporal_upscaler_test.cpp
        LIBRARIES
            dream::module_upscaler_temporal
    )
    # The device that writes down what is drawn.
    target_include_directories(dream_upscaler_temporal_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../../renderer/forward/tests)
endif()
