dream_add_module(editor_panel null SOURCES src/null_panel.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_editor_panel_null_tests
        SOURCES
            tests/test_main.cpp
            tests/null_panel_test.cpp
        LIBRARIES
            dream::module_editor_panel_null
    )
    target_include_directories(dream_editor_panel_null_tests PRIVATE
        "${DreamEngine_SOURCE_DIR}/modules/editor_panel")
endif()
