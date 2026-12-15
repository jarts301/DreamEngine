# Online services through a Nakama server (Apache 2.0) over its HTTP API, read with yyjson
# (ADR 0119). Requests go through the platform, so an Android game asks for INTERNET.
# GLOBAL because the game's final link needs this target, and it happens in another directory.
find_package(yyjson CONFIG REQUIRED GLOBAL)

dream_add_module(online_services nakama SOURCES src/nakama_online.cpp
    LIBRARIES yyjson::yyjson
    ANDROID_PERMISSIONS INTERNET)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_online_services_nakama_tests
        SOURCES
            tests/test_main.cpp
            tests/nakama_online_test.cpp
        LIBRARIES
            dream::module_online_services_nakama
    )
endif()
