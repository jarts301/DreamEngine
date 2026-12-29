# AMD FidelityFX Super Resolution 1 (ADR 0167): a pass that enlarges along edges, and one that
# sharpens. For any graphics card, as it needs only fragment shaders.
dream_add_module(upscaler fsr
    SOURCES src/fsr_upscaler.cpp
    SHADERS shaders/fsr_enlarge.slang shaders/fsr_sharpen.slang
)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_upscaler_fsr_tests
        SOURCES
            tests/test_main.cpp
            tests/fsr_upscaler_test.cpp
        LIBRARIES
            dream::module_upscaler_fsr
    )
    # The device that writes down what is drawn.
    target_include_directories(dream_upscaler_fsr_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../../renderer/forward/tests)
endif()
