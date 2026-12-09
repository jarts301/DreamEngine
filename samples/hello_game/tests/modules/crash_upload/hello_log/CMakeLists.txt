# A module of the game's own, kept in a folder the game passes as MODULE_DIRS (ADR 0093). It checks
# that the engine finds and builds such a module, and on Android packages what it declares: its
# Java code, which calls an Android library, its resources and its manifest elements.
dream_add_module(crash_upload hello_log
    SOURCES src/hello_log.cpp
    ANDROID_DEPENDENCIES androidx.annotation:annotation:1.9.1)
