dream_add_module(texture_streaming mips SOURCES src/mips_texture_streaming.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_texture_streaming_mips_tests
        SOURCES
            tests/mips_texture_streaming_test.cpp
            tests/test_main.cpp
        LIBRARIES
            dream::module_texture_streaming_mips
    )
endif()
