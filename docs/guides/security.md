# Security: trusting no player

Any player can change their copy of a game. Encryption ([Networking](networking.md#encryption))
keeps others on the network from reading or changing messages, but a changed program sends what it
likes: floods of messages, inputs faster than the game steps, throws from where the player isn't.
The defence is a host or dedicated server that decides what happens and checks everything players
send. The design is in [ADR 0121](../adr/0121-security.md), with bans in
[ADR 0122](../adr/0122-accounts-friends-lobbies.md), and `samples/arcade_duo` shows it.

## In short

- The host decides. Players send only what they do, never what happened ([Networking](networking.md#who-decides)).
- The runtime limits how much each player sends a host, and how fast their inputs are played,
  in every game.
- The game checks each input in `on_input` and refuses what no player could do.
- With `anti_cheat`, the runtime scores each player's reports, warns them, then disconnects them,
  and with online services can ban their account.

## Limits on what players send

A host's `Network` drops messages from a player who sends too much, before the game sees them, and
logs it. There is nothing to add; change the limits if a game sends a lot:

```toml
[network.limits]
messages_per_second = 300   # From each player; 0 for no limit.
bytes_per_second = 262144
largest_message = 65536
```

A player may send a second's worth at once; after that, what is over the limit is dropped.
`Network::refused()` counts the messages dropped. A guest doesn't limit its host.

## Inputs at the game's speed

`Replication`'s host plays each guest's inputs one a step. It catches up with inputs held up by the
network, up to a second's worth, but a guest that sends more inputs than the game steps, a speed
hack, has the extra ones dropped. `stats().inputs_dropped` counts them.

## Checking inputs

The host's `on_input` is where a game decides what an input may do. Refuse any input no honest
player can send, and say why:

```cpp
m_replication.on_input = [this](runtime::World& world, net_transport::PeerId peer,
                                std::span<const std::byte> input) {
    const std::optional<Throw> thrown = read_throw(input);
    if (!thrown) {
        m_replication.reject_input(peer, "a throw that can't be read");
        return;
    }
    if (const char* problem = throw_problem(*thrown, world)) {
        m_replication.reject_input(peer, problem);
        return;
    }
    spawn_ball(world, *thrown);
};
```

What to check depends on the game, but the questions are the same:

- **Can it be read?** Check sizes before reading, and refuse numbers that aren't numbers
  (`std::isfinite`).
- **Could the player be there?** Compare positions with where the host has the player, allowing for
  the network's delay. `arcade_duo` requires a throw to start at the camera's eye.
- **Could the player do it?** Directions of length 1, speeds no faster than the game allows, aim
  within what the player can see. `arcade_duo` refuses throws more than 60° from where the camera
  looks.
- **Could they do it now?** Cooldowns, ammunition and money are the host's, never the player's.
  `arcade_duo` allows a throw every quarter second, with two saved up.

A refused input is simply not played. `stats().inputs_rejected` counts them.

## Warning and disconnecting

List `anti_cheat` to act on what is reported:

```toml
[modules.windows]
anti_cheat = ["server", "null"]

[modules.server]
anti_cheat = ["server"]

[anti_cheat]
warn_at = 50              # A player's score that warns them, once.
kick_at = 100             # The score that disconnects them.
forgive_per_second = 2    # How fast the score falls, so an honest player's rare report is forgotten.

[anti_cheat.weights]      # Points for each report; these are the defaults.
too_many_messages = 10
too_many_bytes = 10
message_too_large = 25
too_many_inputs = 10
invalid_input = 10
desync = 0                # As often the network's fault, or the engine's, as a player's.
```

Then join it to the host's network and replication:

```cpp
#include "dream/runtime/anti_cheat.h"

runtime::AntiCheat m_anti_cheat;   // Declared after what it watches.

// In on_start, after the network and replication:
if (core::Result<void> ready = m_anti_cheat.initialize(app, m_network); !ready.has_value()) {
    return ready;
}
m_anti_cheat.watch(m_replication);
m_anti_cheat.on_kick = [this](net_transport::PeerId peer, std::string_view reason) {
    send_reason(peer, reason);   // Sent before the disconnect, so it arrives first.
};

// Each frame, after the network's events:
m_anti_cheat.update();
```

A game can report what only it can see with `m_anti_cheat.report(peer, anti_cheat::Kind::InvalidInput, "why")`.
`on_warn` gives a warning to pass on. Without `anti_cheat`, or with `null`, reports are only
counted and logged.

Rollback games watch their `Rollback` instead: it reports inputs from further ahead than an honest
program can be, and desyncs ([Rollback](rollback.md)).

### Bans

A kick can also ban the player's account, so they can't come back with a new connection:

```toml
[anti_cheat]
ban_minutes = 10          # 0, the default, only disconnects.
```

```cpp
m_anti_cheat.use_bans(m_server_online);                    // The server's OnlineServices.
m_anti_cheat.set_account(peer, verified.from.id);          // From PlayerVerified.
```

A server learns a peer's account from the session token the player sends it, through
`verify_player` ([Online services](online-services.md#who-a-player-is-and-bans)); a peer whose
account isn't known is only disconnected. A banned player can't sign in or find a match until the
ban ends, and a server that verifies them gets `Banned`, to disconnect them.

## Testing

`dream_arcade_duo_cheat_check` is a test to copy. A server and two guests play in one program at
75 ms and 5% loss, and the second guest cheats: it floods the server, runs its steps four times
faster, then throws from elsewhere, too fast, with numbers that aren't numbers, backwards and too
often. It passes when every cheat is refused, the cheater is disconnected and told why, its
account is banned and matchmaking then refuses it, and the honest guest plays on and scores:

```
duo: peers=1 ... crates_match=yes ... kicked=1 told=yes rules_broken=5 refused_throws=9 limited=2121 dropped_inputs=161 honest_score=3 verified=2 ... banned=yes
```

Check also that honest play sets nothing off: `arcade_duo`'s other checks refuse nothing.

Code that reads messages should survive anything: the engine's readers are given thousands of
broken and random messages from a fixed seed in their tests, and a game's own message readers
deserve the same. The engine's are also run by fuzzers, which look for messages that crash them
([Fuzzing](fuzzing.md)).

## Not yet

- Cheats that change no message, such as aim bots: they need detection on the player's machine.
  Seeing through walls is stopped where the game sends each player only what they may see
  ([Networking](networking.md#sending-each-player-only-what-they-may-see)).
- Limits on a player's new connections, before they are connected.
