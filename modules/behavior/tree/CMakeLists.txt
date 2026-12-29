dream_add_module(behavior tree
    SOURCES
        src/read_tree.cpp
        src/tree_behavior.cpp
)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_behavior_tree_tests
        SOURCES
            tests/tree_behavior_test.cpp
        LIBRARIES
            dream::module_behavior_tree
    )
endif()
