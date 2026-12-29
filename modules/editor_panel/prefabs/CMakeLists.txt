dream_add_module(editor_panel prefabs SOURCES src/prefabs_panel.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_editor_panel_prefabs_tests
        SOURCES
            tests/test_main.cpp
            tests/prefabs_panel_test.cpp
        LIBRARIES
            dream::module_editor_panel_prefabs
    )
    target_include_directories(dream_editor_panel_prefabs_tests PRIVATE
        "${DreamEngine_SOURCE_DIR}/modules/editor_panel")
endif()
