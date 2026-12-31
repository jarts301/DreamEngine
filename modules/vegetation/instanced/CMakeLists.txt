dream_add_module(vegetation instanced SOURCES src/instanced_vegetation.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_vegetation_instanced_tests
        SOURCES
            tests/instanced_vegetation_test.cpp
        LIBRARIES
            dream::module_vegetation_instanced
    )
endif()
