# GLOBAL because the game's final link needs this target, and it happens in another directory.
find_package(RmlUi CONFIG REQUIRED GLOBAL)
# Orders text running right to left (ADR 0107). Apache 2.0.
find_package(SheenBidi CONFIG REQUIRED GLOBAL)

dream_add_module(ui rmlui
    SOURCES src/rmlui_game_ui.cpp src/shapes.cpp src/text_order.cpp
    LIBRARIES RmlUi::Core SheenBidi::SheenBidi
)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_ui_rmlui_tests
        SOURCES
            tests/rmlui_test.cpp
            tests/shapes_test.cpp
            tests/text_order_test.cpp
        LIBRARIES
            dream::module_ui_rmlui
    )
    target_include_directories(dream_ui_rmlui_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/src")
    # The tests load a real font and the engine's settings menu, read from the source tree.
    target_compile_definitions(dream_ui_rmlui_tests PRIVATE
        DREAM_TEST_FONT="${DreamEngine_SOURCE_DIR}/samples/assets/fonts/LatoLatin-Regular.ttf"
        DREAM_TEST_MENU="${DreamEngine_SOURCE_DIR}/runtime/assets/settings_menu/dream")
endif()
