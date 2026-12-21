# 0133. Nakama's realtime socket, for lobbies and friends as they change

- Status: Accepted
- Date: 2026-12-19

## Context

ADR 0119 reached Nakama over HTTP alone, because every platform already sends HTTP requests and
the engine had no WebSocket client. ADRs 0122 and 0131 kept to it: a player's lobby is asked for
every second and their friends every five, so a member's ready, a message or an invite arrives up
to a poll late, and every waiting player costs a request a second. Issue #131 is done when a
lobby's changes reach its members within a round trip.

Nakama's own clients keep its realtime socket open, a WebSocket on the same port as its API, over
which it sends notifications that server code can send to any player. The engine needs a
WebSocket client on every platform it runs on: Windows, Linux (servers, containers and SteamOS),
Macs, iPhones and Android.

## Decision

### WebSockets in system_http, the systems' own where they have them

`system_http`, which already sends HTTP requests with each system's own client, gains a
`WebSocket`: text messages each way, pings answered without the engine seeing them, a blocking
`receive`, and a `close` from any thread that ends it.

- On Windows, WinHTTP's WebSocket (Windows 8 and later).
- On Macs and iPhones, `NSURLSessionWebSocketTask`.
- On Linux, the distributions' libcurl, loaded when first needed as for HTTP, is mostly built
  without its WebSocket support (Ubuntu 24.04's has none). libcurl opens the connection and its TLS
  in its connect-only mode, and the library frames the messages itself (`websocket.cpp`, RFC
  6455: the opening request and its `Sec-WebSocket-Accept`, masked frames, messages in parts,
  pings and closes).
- On Android, which has no WebSocket in the system, Java's `Socket` and `SSLSocket` open the
  connection through JNI, with Java's certificate checks and the host's name checked against the
  certificate, and the same framing runs over it (`system_http::websocket_over`).

So the engine still ships no HTTP or TLS library. The framing is tested against a server scripted
in memory, with split frames, messages in parts, pings, closes and broken frames, and the Windows,
Linux and Mac clients against a real server when `DREAM_TEST_WEBSOCKET_URL` names one. On a Mac and
an iPhone 11, `arcade_duo` met in a lobby through Nakama over the socket as CI does.

A WebSocket library (IXWebSocket, libwebsockets) would have been less code, but brings its own TLS,
mbedTLS or OpenSSL, with certificate stores to keep on Windows and Android.

### An optional capability of the platform

`Platform::open_websocket` is optional, as `post_http` is: the `sdl3` and `headless` platforms have
it; others fail it. `online_services::Context` gains `open_socket`, which the runtime fills from the
platform. A backend without it, or a platform that can't, works as before.

### The module notifies; HTTP stays for the rest

`tools/online/modules/dream.lua` sends notifications, kept for no one who isn't connected:

- 101 to each member when a lobby changes (members, ready, data, owner, a message, a start, or a
  member who timed out), carrying what `dream_lobby_status` answers, with the lobby's last
  messages;
- 102 to a player when a friend starts or stops doing something, goes offline or comes back, asks
  to be friends, accepts, removes them, or invites them: a word to ask `dream_presence` again,
  whose answer is per player.

They are sent after the change is written, so a change tried again isn't told twice. What a call
will tell goes with that call's own state, never in a table of the module's: Nakama runs calls in
parallel over one copy of those, which lost notifications and could crash it. Every call
stays an RPC over HTTP: the socket only listens.

### The nakama backend keeps the socket open

Once a player has signed in, `nakama` opens `/ws` with the session's token on a thread of its own.
A lobby notification is taken as `dream_lobby_status`'s answer would be, where only a newer version
of the lobby counts, since an answer and a notification may cross; a friends' notification asks for
presence at once. While the socket is open the lobby is asked for only every `realtime_poll_seconds`
(5), still often enough to keep the member in the lobby, and in case a notification is lost.
The socket is pinged with Nakama's own ping every 15 seconds and closed after 40 seconds without a
word; it opens again after one second, then waiting longer after each failure, up to 30 seconds,
with polling as before meanwhile and the lobby and friends asked for as soon as it opens.
`realtime()` says whether it is open, and `realtime = false` turns it off. A dedicated server, which
never signs in as a player, opens none.

## Consequences

- A member's ready, a message, a start or an invite reaches the others within a round trip, plus
  the one RPC that friends' notifications ask for.
- Players in lobbies make a request every 5 seconds rather than every second.
- Checks: `system_http`'s framing tests; the backend's tests with a socket the test drives;
  `tools/online/test_module.py` hears the module's notifications through a WebSocket of its own;
  and CI meets in a lobby through Nakama with polling every 10 seconds, which passes only when the
  guests are given their server within 8 seconds over the socket.
- Matchmaking still asks each second while a player waits: Nakama's own matchmaker would notify
  over the socket, but knows nothing of dedicated servers.
- The socket also gives #130's hole punching a way to exchange addresses quickly.
