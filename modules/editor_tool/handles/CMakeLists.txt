dream_add_module(editor_tool handles SOURCES src/handles_tool.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_editor_tool_handles_tests
        SOURCES
            tests/test_main.cpp
            tests/handles_tool_test.cpp
        LIBRARIES
            dream::module_editor_tool_handles
            dream::interface_editor_panel
    )
    target_include_directories(dream_editor_tool_handles_tests PRIVATE
        "${DreamEngine_SOURCE_DIR}/modules/editor_panel")
endif()
