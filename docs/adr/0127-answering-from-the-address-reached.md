# 0127. A host answers from the address it was reached at

- Status: Accepted
- Date: 2026-12-17

## Context

A host on every network (ADR 0125) has one socket bound to `::`, and ENet sends from it without
choosing a source address, so the system picks one: the address of the connection its routes send
by. A machine with two connections to one network, such as a Mac on Wi-Fi (`192.168.1.13`) and
Ethernet (`192.168.1.15`), then answered an iPhone that joined `.13` from `.15`. ENet on the
guest ignores datagrams from an address it didn't connect to, so the join timed out with "No host
answered there" (ADR 0126). The workaround was to join the other address, or host on one.

## Decision

- **The enet6 overlay port carries `local-address.patch`.** A host asks its socket for each
  datagram's destination address (`IP_RECVPKTINFO`, `IPV6_RECVPKTINFO`), keeps it with the peer
  that sent it, and sends to that peer from it (`IP_PKTINFO`, `IPV6_PKTINFO`). An address the
  system won't send from, such as one that has gone, sends as before. The port's version becomes
  `6.1.4#1`.
- **The patch adds functions rather than changing enet6's**: `enet_socket_enable_local_address`,
  `enet_socket_receive_local` and `enet_socket_send_local`, and fields at the end of `ENetPeer`
  and `ENetHost`. Its sockets and calls are otherwise enet6's own.
- **On Windows it changes nothing yet.** Windows reports and chooses these addresses through
  `WSARecvMsg` and `WSASendMsg`, which enet6 doesn't use; its new functions behave as the old.
  A Windows PC with two connections to one network still answers from one.
- **A Linux test covers it.** Every `127.x.x.x` address is a Linux machine's own, and a guest
  joining `127.0.0.2` sends from `127.0.0.1`: a host on every network that answered from the
  address it sends by would never be joined. macOS and Windows have only `127.0.0.1` without
  setup, so the test runs on Linux, in CI's Linux jobs.

## Consequences

- An iPhone joins a Mac host on Wi-Fi and Ethernet at either address, with no `bind`.
- The patch could be offered to enet6, which would let the port drop it.
- Windows remains to do, with `WSARecvMsg` and `WSASendMsg`, if a PC with two connections to one
  network hosts.
