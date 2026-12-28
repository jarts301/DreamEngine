if(NOT IOS)
    message(FATAL_ERROR "The 'core_haptics' vibration backend can only be built for iPhones. "
                        "Remove it from the [modules.${DREAM_PLATFORM}] table, or list it only "
                        "under [modules.ios].")
endif()

dream_add_module(vibration core_haptics
    SOURCES src/core_haptics.mm
    APPLE_FRAMEWORKS CoreHaptics Foundation
)
