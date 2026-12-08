#pragma once

#include <variant>

namespace dream::platform {

// The operating system's own window objects, passed to the graphics layer as plain pointers so
// neither side needs to know the other's backend. `std::monostate` means no real window exists.

struct Win32Window {
    void* instance = nullptr; // HINSTANCE
    void* window = nullptr;   // HWND
};

struct AndroidWindow {
    void* window = nullptr; // ANativeWindow*
};

// macOS and iOS: the Core Animation layer a window draws into, for Vulkan through MoltenVK and
// for Metal.
struct MetalLayer {
    void* layer = nullptr; // CAMetalLayer*
};

using NativeWindow = std::variant<std::monostate, Win32Window, AndroidWindow, MetalLayer>;

} // namespace dream::platform
