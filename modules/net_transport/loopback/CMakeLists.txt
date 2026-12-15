# Every transport in the same program, connected through memory by port (ADR 0113): for tests, and
# for games' own checks. Nothing is lost or late, unless [network.simulate] says so.
dream_add_module(net_transport loopback SOURCES src/loopback_transport.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_net_transport_loopback_tests
        SOURCES
            tests/test_main.cpp
            tests/loopback_transport_test.cpp
        LIBRARIES
            dream::module_net_transport_loopback
    )
    # The checks every transport passes, in modules/net_transport/tests.
    target_include_directories(dream_net_transport_loopback_tests
        PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../..")
endif()
