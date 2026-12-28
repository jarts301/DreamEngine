# GLOBAL because the game's final link needs SDL's targets, and it happens in another directory.
# The platform module, which it needs on Android for SDL's Java side, may have found it already.
find_package(SDL3 CONFIG REQUIRED GLOBAL)

dream_add_module(vibration sdl3_haptic
    SOURCES src/sdl3_haptic.cpp
    LIBRARIES SDL3::SDL3
    ANDROID_PERMISSIONS VIBRATE
)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_vibration_sdl3_haptic_tests
        SOURCES
            tests/test_main.cpp
            tests/sdl3_haptic_test.cpp
        LIBRARIES
            dream::module_vibration_sdl3_haptic
    )
endif()
