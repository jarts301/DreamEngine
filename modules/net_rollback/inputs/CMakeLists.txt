# Rollback from inputs alone, guessing the others' until they come (ADR 0120).
dream_add_module(net_rollback inputs SOURCES src/inputs_rollback.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_net_rollback_inputs_tests
        SOURCES
            tests/test_main.cpp
            tests/inputs_rollback_test.cpp
        LIBRARIES
            dream::module_net_rollback_inputs
    )
endif()
