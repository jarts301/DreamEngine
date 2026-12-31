# 0097. Saves: versions, damage and the cloud

- Status: Accepted
- Date: 2026-12-10

## Context

Games keep their players' progress in the user folder, through `VirtualFileSystem::write`,
which the platform already writes through a temporary file and a rename. That keeps a crash from
leaving half a file, but not everything: a power cut can leave the renamed file empty before the
system wrote it out, a storage card can corrupt it, and nothing tells a damaged save from a good
one. A game's save format also changes between versions, and players' old saves must still load.
[ADR 0095](0095-leaderboards-and-cloud-saves.md) added `cloud_saves`, a store's copy shared by a
player's devices, and left the device's own saves to this step.

## Decision

- **`save_storage::SaveStorage`**, a module interface: `write(slot, version, data, description)`,
  `read(slot)` and `remove(slot)`, answering at once, unlike the store services: a save is small
  and on the device, and a game must know it was kept before it goes on. A read fails with
  `NotFound` when nothing is saved, `ParseError` when every copy is damaged, and `IoError` when the
  folder can't be read. Slot names are letters, digits, `_` and `-`.
- **`local_files`** keeps two files per slot, `user:/saves/<slot>.a.sav` and `.b.sav`, written in
  turn, so a write never touches the latest good copy. Each starts with `dreamsave1` and a CRC-32
  of the rest: a sequence number, the version, the time, the size, the description, and the data.
  Reading takes the good copy with the highest sequence, and says when it had to pass over a
  damaged one (`from_backup`), so a game can tell the player recent progress was lost. When the
  folder can't be read, writing fails rather than guess which copy is safe to replace.
  `Platform::read_file` tells the two apart: `NotFound` for a file that isn't there, and `IoError`
  for one that is and can't be read, as while another program holds it. And `write_user_file`
  replaces a file only once the new one is closed, since on a full disk that is what fails.
- **`null`** keeps saves in memory for the run, for demos that start afresh and for tests.
- **The runtime's `Saves`** is what games use. It is given the game's current save format version
  and a migration per older version, each upgrading data from one version to the next; loading an
  old save runs them in turn and says which version it came from. A save from a newer version of
  the game is refused, not guessed at. Loading doesn't write: the slot stays old until the game
  saves. `Saves` fails to initialize when the project lists no `save_storage` module, since a game
  that saves can't do without one; the other services fall back to `null` instead.
- **Cloud copies go through `cloud_saves`.** With a `CloudSaves` attached, each save is also sent
  to the cloud, with its version in front (`dreamsave <version>` and a line), since the cloud keeps
  bytes only. `download(slot)` asks for the cloud's copy; `update` upgrades it and keeps it on the
  device, answering with `Downloaded`, `NotInCloud` or `Failed`. Conflicts stay the cloud's
  events; `Saves::resolve` passes the game's choice on, and keeping theirs downloads the cloud's
  copy.
- **Checked** by `local_files`' tests, which damage the latest copy four ways (cut short, zeroed,
  a byte changed, a broken header) and fail reads and writes; the runtime's tests of migrations and
  cloud copies; and the `saves` sample, which writes a version 1 save, loads and upgrades it, saves
  it, cuts the latest copy in half and loads the older one, and downloads its cloud copy. Its
  checks run it with `local_files` and the `local` cloud, and with `null` and no cloud, on Windows,
  and it ran on the A52s and the Redmi.

## Consequences

- A game's progress survives power cuts and old versions of the game alike, with one call to
  save and one to load. Writing a save is synchronous; a game whose saves are large enough to
  stall a frame can split them into slots.
- `local_files` uses two files per slot; removing a slot empties them, since the user folder can't
  delete files.
- The store's clouds, Steam Cloud, Play Games saved games and iCloud, are `cloud_saves` modules,
  written with the first store modules.
- Settings and input bindings keep their own files; they can move onto `Saves` when a game wants
  them in the cloud too.
