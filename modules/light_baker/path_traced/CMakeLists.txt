dream_add_module(light_baker path_traced SOURCES src/path_traced_baker.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_light_baker_path_traced_tests
        SOURCES
            tests/path_traced_baker_test.cpp
        LIBRARIES
            dream::module_light_baker_path_traced
    )
endif()
