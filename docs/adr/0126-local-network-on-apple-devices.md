# 0126. The local network on Apple devices

- Status: Accepted
- Date: 2026-12-17

## Context

[#123](https://github.com/jarts301/DreamEngine/issues/123) asks what happens to `arcade_duo`'s
local play on an iPhone: the local network permission iOS asks for, and searches. Tried on an
iPhone 11 with iOS 27.2.1, built for development, against a Mac on the same Wi-Fi:

- **Searches fail.** Every broadcast `enet` sends fails with `EHOSTUNREACH` ("No route to host"),
  from the game started with `devicectl` or from its icon, with or without
  `NSLocalNetworkUsageDescription`. iOS lets an app send broadcasts and multicasts only with the
  `com.apple.developer.networking.multicast` entitlement, which Apple grants on request to a paid
  developer account. The search failed silently: the game kept searching and found nothing.
- **Joining by address works**, and so does hosting on the iPhone with a Mac joining it. iOS never
  asked about the local network, and the game isn't listed under Settings, Privacy & Security,
  Local Network.
- **Joins to the Mac timed out at first.** The Mac was on the same network by Wi-Fi
  (`192.168.1.13`) and by a USB Ethernet adapter (`192.168.1.15`). Its host, on every address,
  answered the iPhone from `.15`, the address its routes send by, and ENet on the iPhone ignores
  answers from an address it didn't connect to. Joining `.15`, or hosting on `.13`, worked.

## Decision

- **`enet` declares `NSLocalNetworkUsageDescription`** in `ios/info.plist` and
  `macos/info.plist` (ADR 0106's fragments): "Finds and joins games on your network, and lets
  other players join yours." Apple asks apps that reach the local network to explain it, and the
  question may come on other versions of iOS and on macOS.
- **A search that can't broadcast fails**, with a reason: on iOS, that a search needs Apple's
  multicast entitlement and the player should join by address. `arcade_duo` already shows a
  search's error.
- **The multicast entitlement isn't declared.** A build whose profile lacks it won't sign, and
  requesting it needs an active developer account. A game that has it can add an
  `entitlements.plist` fragment of its own.
- **A host doesn't answer from the address it was reached at.** ENet sends from one socket without
  choosing the source address per packet (`IP_PKTINFO`), which would need a change in enet6. The
  networking guide says how to work around it. ADR 0127 later made the change, except on Windows.

- **`arcade_duo`'s online checks run on an iPhone.** Its eight checks, each a match in one program
  over memory, ENet, a dedicated server, local online services, lobbies and the relay, are listed
  with the line each must log in `device_checks.tsv` in the build, which its tests on a computer
  use too; `tools/iphone_checks.py` installs, runs and judges them. They needed the `headless`
  platform to keep its files in the app's `Library/Application Support` on iOS, as the app bundle,
  its folder elsewhere, is read-only there. All eight passed on the iPhone 11.

## Consequences

- iPhone players find matches by address, a dedicated server or the relay, until a game has the
  multicast entitlement; other devices still find an iPhone's host by searching.
- A refused local network permission couldn't be tried, since iOS never asked; #123 marks it not
  applicable until an iOS asks.
