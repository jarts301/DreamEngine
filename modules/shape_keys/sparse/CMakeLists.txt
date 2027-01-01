dream_add_module(shape_keys sparse SOURCES src/sparse_shape_keys.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_shape_keys_sparse_tests
        SOURCES
            tests/sparse_shape_keys_test.cpp
        LIBRARIES
            dream::module_shape_keys_sparse
    )
endif()
