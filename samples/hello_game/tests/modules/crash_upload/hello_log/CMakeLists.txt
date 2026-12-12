# A module of the game's own, kept in a folder the game passes as MODULE_DIRS (ADR 0093). It checks
# that the engine finds and builds such a module, and on Android packages what it declares: its
# Java code, which calls an Android library, its resources and its manifest elements. On Macs and
# iPhones it has Objective-C++ that calls Swift and reads a key its Info.plist fragment adds, and
# entitlements (ADR 0106).
set(sources src/hello_log.cpp)
if(APPLE)
    enable_language(Swift)
    list(APPEND sources src/hello_log_apple.mm src/hello_log.swift)
endif()
dream_add_module(crash_upload hello_log
    SOURCES ${sources}
    ANDROID_DEPENDENCIES androidx.annotation:annotation:1.9.1
    APPLE_FRAMEWORKS Foundation)
