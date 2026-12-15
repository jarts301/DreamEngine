# Online services within one program (ADR 0119): signing in always works, and matchmaking hands
# out the server offered in the same program, or the one in the settings. For tests and checks.
dream_add_module(online_services local SOURCES src/local_online.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_online_services_local_tests
        SOURCES
            tests/test_main.cpp
            tests/local_online_test.cpp
        LIBRARIES
            dream::module_online_services_local
    )
endif()
