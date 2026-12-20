#pragma once

#include "dream/core/result.h"
#include "dream/platform/platform.h"

#include <memory>

namespace dream::modules::sdl3 {

// Opens a WebSocket (ADR 0133) and waits until it is open: the system_http library's, with the
// system's own client, and on Android its framing over a connection Java's sockets open.
[[nodiscard]] core::Result<std::unique_ptr<platform::WebSocket>>
open_websocket(const platform::WebSocketRequest& request);

} // namespace dream::modules::sdl3
