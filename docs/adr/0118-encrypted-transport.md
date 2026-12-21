# 0118. Encrypted transport: `net_crypto` with libsodium, and every message sealed

- Status: Accepted
- Date: 2026-12-15

## Context

Online play's first three steps (ADR 0114, 0115, 0117) connect players on one network and to a
dedicated server, but send everything as it is: anyone on the way can read a match, change its
messages or send their own. The phase's plan put an encrypted transport before step 4, online
services, as step 4 is the first to leave the local network, and before players could be told a
server in a container was safe to put on the internet.

What the transport carries is small, frequent messages, some unreliable: lost, late or out of
order. ENet has no encryption, and the planned transports (`gns`, `websocket`) differ in what they
have. An encryption that works the same over all of them must sit above the transport.

## Decision

### An interface for the cryptography

A new interface, `net_crypto`, has the few pieces the encryption needs: key pairs for X25519 key
exchange, the two keys a pair of ends agree on (one for each way), a 32-byte hash, and
authenticated encryption with associated data, which fails to open anything changed. Its backends:

- `sodium`, with libsodium (ISC), from vcpkg on every platform: `crypto_kx`, BLAKE2b
  (`crypto_generichash`) and ChaCha20-Poly1305 in its IETF form, fast on phones without AES
  instructions.
- `null`, which encrypts nothing.

The protocol lives in the runtime, not the backend, so a second backend (a platform's own, or one
for consoles) only provides the primitives.

### The runtime's EncryptedTransport

`EncryptedTransport` wraps any transport, as `SimulatedTransport` does, and `Network` puts it
outermost: what the simulated network loses and reorders is what the encryption must handle. A
project that lists a `net_crypto` backend that is available is encrypted; one that doesn't is warned
at start that its messages aren't.

When a connection opens:

1. The client sends `Hello`: a version and a key pair's public key made for this connection.
2. The host answers `Welcome`: its own key for this connection and its **identity**, a lasting
   key pair's public key.
3. Each end runs the key exchange twice, the client's connection key with the host's connection
   key and with the host's identity, and hashes each way's two keys together. Only the holder of
   the identity's secret key can make the same keys, and the connection keys make each
   connection's keys new, so a secret key stolen later doesn't open old traffic.
4. The client sends `Ready`, sealed, and the game hears `Connected`; the host's game hears it when
   the client's first sealed message arrives.

A client with `network.encryption.server_key` refuses a host with another identity, and its game
hears `Disconnected`. Without it, a client accepts any identity and logs it, so the player can pin
it next time: right on a local network, where a match is found by a search, and the job of step 4's
matchmaking on the internet, which will hand out the key with the address.

Every message after the handshake is sealed with a counter of its own channel and delivery, which
with the channel and delivery makes its nonce; the header is checked as associated data. A message
gains 25 bytes: its kind, its counter and a 16-byte tag. A message that was changed, sealed for
another connection, channel or delivery, or seen before, is dropped and counted. Reliable messages
must arrive in order, as the transport delivers them; unreliable ones may arrive out of order,
within a window of 256.

So a transport must report each message as the kind it was sent as, of any size. ENet by default
makes an unreliable message too big for one datagram, about 1,350 bytes, a reliable one: the other
end then dropped every such message. The `enet` module asks it to split them as unreliable instead.

A peer that doesn't encrypt, encrypts with another version, or doesn't finish the handshake in 10
seconds is disconnected, and a host's game never hears of it. Searches of the local network are not
encrypted: they say which game a host runs and its port, nothing more.

### Identities

Each end makes an identity when its network starts. With `network.encryption.key_file`, a user file,
it keeps the identity's secret key there, and reads it back each later start: a dedicated server
keeps it in its data folder, which a container keeps in a volume, and logs the public key, so
players and matchmaking can check it. A player's game needs no lasting identity.

### The sample and CI

`arcade_duo` lists `net_crypto = ["sodium", "null"]` everywhere and its server keeps its key in
`server_key.txt`. Its checks, over loopback, ENet and the server, run encrypted, and its report
says `encrypted=yes` and how many messages were refused. CI reads the key the container's server
logs, plays a match with the guests insisting on it, and checks that guests insisting on another
key are refused.

## Consequences

- Every project with a network should list `net_crypto`; one without is warned and sends plain
  messages, which is still right for a test bench. Both ends must list the same: an encrypting host
  disconnects a peer that doesn't encrypt, and a peer that doesn't encrypt reads the host's
  handshake as a game message.
- Traffic grows by 25 bytes a message: for `arcade_duo`'s 20 states a second to each guest, half
  a kilobyte a second on its 7.3.
- Clients don't prove who they are: anyone can still join a server. Accounts come with step 4, and
  what a client may do is the rest of step 6: server authority, rate limits and cheat detection.
- libsodium is the eighth library a server container builds. vcpkg builds it with autotools: on a
  Mac and on Linux, including CI's Android job and the server's Dockerfile, autoconf,
  autoconf-archive, automake and libtool must be installed; on Windows vcpkg fetches them.
