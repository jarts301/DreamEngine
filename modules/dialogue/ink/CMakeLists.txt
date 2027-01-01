# The runtime that plays stories written in Ink (ADR 0196).
# GLOBAL, as games in other folders link the module.
find_package(inkcpp CONFIG REQUIRED GLOBAL)

# inkcpp reports mistakes with exceptions, which the engine is built without, so what calls it is
# built with them, apart from the rest. No exception leaves it.
add_library(dream_ink_story STATIC src/ink_story.cpp)
target_compile_features(dream_ink_story PRIVATE cxx_std_20)
set_target_properties(dream_ink_story PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(dream_ink_story PRIVATE inkcpp::inkcpp)
if(MSVC)
    target_compile_options(dream_ink_story PRIVATE /W4 /permissive- /utf-8 /EHsc)
    target_compile_definitions(dream_ink_story PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    target_compile_options(dream_ink_story PRIVATE -Wall -Wextra)
endif()

dream_add_module(dialogue ink
    SOURCES src/ink_dialogue.cpp
    LIBRARIES dream_ink_story)

if(DREAM_BUILD_TESTS)
    # The stories the tests read, compiled as a game's are.
    set(stories "${CMAKE_CURRENT_BINARY_DIR}/stories")
    dream_compile_stories(dream_dialogue_ink_test_stories "${stories}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/stories")
    dream_add_test(dream_dialogue_ink_tests
        SOURCES
            tests/ink_dialogue_test.cpp
        LIBRARIES
            dream::module_dialogue_ink
    )
    add_dependencies(dream_dialogue_ink_tests dream_dialogue_ink_test_stories)
    target_compile_definitions(dream_dialogue_ink_tests PRIVATE
        DREAM_TEST_STORIES="${stories}")
endif()
