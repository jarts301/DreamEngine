# Analytics through PostHog, in its cloud or on one's own server (ADR 0108). Sends over the
# network, so an Android game that lists it asks for INTERNET.
dream_add_module(analytics posthog SOURCES src/posthog_analytics.cpp ANDROID_PERMISSIONS INTERNET)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_analytics_posthog_tests
        SOURCES
            tests/test_main.cpp
            tests/posthog_analytics_test.cpp
        LIBRARIES
            dream::module_analytics_posthog
    )
endif()
