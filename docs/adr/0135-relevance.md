# 0135. Each guest sent only what it may see

- Status: Accepted
- Date: 2026-12-20

## Context

ADR 0115's replication sends every guest the host's whole world. A changed program can then show
its player anything in it: units under fog of war, the cards in another player's hand, an enemy
behind a wall. For two players in an open arena this doesn't matter, as both see everything, but
any game with hidden information needs the host to leave out what a player may not see. A large
world also needs it for bandwidth: a guest needs the things near it more often than those far
away. Issue #132 is done when an arcade_duo check proves a guest never receives an entity it may
not see.

## Decision

### Relevance, a component

`runtime::Relevance` on a replicated entity says which guests it goes to:

| Rule | Sent to |
|---|---|
| `Everyone` | every guest, as before |
| `Near` | guests with a viewpoint within `distance`, or `[replication] near_distance` |
| `Owner` | only the guest that owns it, as cards in a hand |
| `Team` | only guests that `set_team` put on its `team` |
| `Game` | the guests `Replication::is_relevant(world, entity, peer)` says |

Entities without one follow `[replication] relevance`, `"everyone"` by default or `"near"`. A
guest is always sent the entities it owns, as it predicts them. The host's own world is whole.

A guest's **viewpoints** are the entities it owns, and the point `set_viewpoint(peer, where)` gives,
as its camera. `Near` looks them up in a grid of `near_distance` cells, so the cost grows with the
entities and the viewpoints near each, not with every pair.

`Replication::in_sight(physics, from, to, target)` casts a ray through `Physics3D`, so a `Game`
rule can go by line of sight. A game decides what it may see from: the eyes, every corner of a
unit, or the last place seen.

### Each guest's own view

`net_replication` gains `host_write_filtered_state(peer, filter, message)` with a `PeerFilter`: the
ids the guest may see, with a priority each, and a byte budget. The `snapshot` backend keeps, for
each guest, the views it sent, and writes each new one as changes from the view the guest
confirmed. An entity the guest may no longer see is removed from it, as when the host destroys it;
one that comes back is sent whole, and the guest's `on_spawn` sees it again. A guest's bytes never
carry an entity that its filter left out, and nothing on the wire changes: the guest reads a view
as it read a whole state.

A backend says it can filter with `host_filters()`. The runtime gives no game's relevance to one
that can't: rather than send what guests may not see, it sends nothing and logs why. `null` sends
nothing anyway, so it says it can.

### Bandwidth

`[replication] bytes_per_second` gives each guest a budget, divided among the states a second.
Entities go most important first:

- A guest's own are always sent.
- Others go by `Relevance::priority`, divided by `1 + distance / near_distance` from the guest's
  nearest viewpoint.
- An entity whose changes didn't fit stays in the guest's view as it last had it. Its priority
  then grows by its own for each state it waits, so far entities still come, less often.

Without a budget every change a guest may see goes in each state, as before.

## Consequences

- Games with fog of war, hands of cards or hidden roles can keep them hidden from changed
  programs. What a game sends in its own messages, such as scores, is the game's to filter.
- Nothing changes for games that use no relevance: the host sends whole states as before, through
  the same calls.
- Each guest with relevance costs the host a copy of up to `[replication] history` views. A guest
  seeing 200 entities of 60 bytes keeps about 0.8 MB at the default 64.
- An entity that comes back into view is sent whole, and blends from where it appears, not from
  where it was last seen.
- `arcade_duo`'s `secrets` check gives each seat a mark over a crate, on its own team. It requires
  each guest to have been sent its own mark, never the other's, and the host to have left marks
  out.
- An out-of-tree `net_replication` backend keeps working for games without relevance. For games
  with it, it needs `host_filters()` and `host_write_filtered_state`.
