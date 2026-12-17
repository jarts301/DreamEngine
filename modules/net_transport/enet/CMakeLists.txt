# UDP through ENet (MIT), as enet6, its fork with dual-stack IPv4 and IPv6: connections, reliable
# and unreliable channels, and searches on the local network (ADR 0114, 0125).
# GLOBAL because the game's final link needs this target, and it happens in another directory.
find_package(enet6 CONFIG REQUIRED GLOBAL)

dream_add_module(net_transport enet SOURCES src/enet_transport.cpp
    LIBRARIES enet6::enet6
    ANDROID_PERMISSIONS INTERNET)
if(WIN32)
    # ENet's sockets and timers.
    target_link_libraries(dream_module_net_transport_enet PRIVATE ws2_32 winmm)
endif()

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_net_transport_enet_tests
        SOURCES
            tests/test_main.cpp
            tests/enet_transport_test.cpp
        LIBRARIES
            dream::module_net_transport_enet
    )
    # The checks every transport passes, in modules/net_transport/tests.
    target_include_directories(dream_net_transport_enet_tests
        PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../..")
endif()
