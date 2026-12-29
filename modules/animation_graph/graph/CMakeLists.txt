dream_add_module(animation_graph graph SOURCES src/graph_animation.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_animation_graph_graph_tests
        SOURCES
            tests/graph_animation_test.cpp
        LIBRARIES
            dream::module_animation_graph_graph
    )
endif()
