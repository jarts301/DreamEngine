// The program's entry point. dream_add_game compiles this directly into each game, because a linker
// would discard it from a static library on Android, where nothing refers to it by name.

#include "dream/runtime/program.h"

// dream_add_game gives each game its version (ADR 0048).
#ifndef DREAM_GAME_VERSION
#define DREAM_GAME_VERSION ""
#endif

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__ANDROID__)

#include <filesystem>
#include <system_error>

// Found by name and called by the Android activity, which passes the app's private files folder
// after the program name. It becomes the working directory, because Android starts apps in one they
// can't write to, so that files written to relative paths, such as profiles, can be saved.
extern "C" __attribute__((visibility("default"))) int dream_android_main(int argc, char* argv[]) {
    dream::runtime::set_game_version(DREAM_GAME_VERSION);
    if (argc > 1 && argv[1] != nullptr) {
        std::error_code error;
        std::filesystem::current_path(argv[1], error);
    }
    return dream::runtime::run_program();
}

#elif defined(__APPLE__) && TARGET_OS_IPHONE

#include <cstdlib>
#include <filesystem>
#include <system_error>

#if defined(DREAM_START_THROUGH_SDL)
// SDL's, which starts UIKit and calls the function it is given once the app has launched; declared
// here, since dream_add_game links SDL only through the platform module. A game without it, on the
// null platform, runs directly.
extern "C" int SDL_RunApp(int argc, char* argv[], int (*main_function)(int, char**),
                          void* reserved);
#endif

namespace {

// iOS starts apps in /, which they can't write to, so files written to relative paths, such as
// profiles, go to the app's Library/Application Support folder, as Android's go to its private
// files folder.
int run_ios_game(int argc, char** argv) {
    dream::runtime::set_program_arguments(argc, argv);
    dream::runtime::set_game_version(DREAM_GAME_VERSION);
    if (const char* const home = std::getenv("HOME")) {
        const std::filesystem::path folder =
            std::filesystem::path(home) / "Library" / "Application Support";
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        std::filesystem::current_path(folder, error);
    }
    // iOS has no way for apps to quit: once this returns, UIKit carries on with nothing drawing,
    // and the app stays open with a black screen. So the process ends with the game, which has
    // shut down and saved what it keeps. Games should rather leave quitting to the Home gesture
    // on iPhones, as on Android.
    std::exit(dream::runtime::run_program());
}

} // namespace

int main(int argc, char** argv) {
#if defined(DREAM_START_THROUGH_SDL)
    return SDL_RunApp(argc, argv, &run_ios_game, nullptr);
#else
    return run_ios_game(argc, argv);
#endif
}

#else

int main(int argc, char** argv) {
    dream::runtime::set_program_arguments(argc, argv);
    dream::runtime::set_game_version(DREAM_GAME_VERSION);
    return dream::runtime::run_program();
}

#endif
