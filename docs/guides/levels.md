# Levels that load around the player

A large place can be made of areas, each a scene of its own, that load and unload while the player
walks from one to the next, without a loading screen. The [places](../../samples/places) sample has
four rooms in a row. The design is in [ADR 0170](../adr/0170-loading-in-the-background.md) and
[ADR 0171](../adr/0171-level-streaming.md), and that of the later sections in ADRs
[0172](../adr/0172-visibility.md), [0173](../adr/0173-world-state.md) and
[0174](../adr/0174-interaction.md).

## A level

List the module, with its settings if the defaults don't suit:

```toml
[modules.windows]
level_streaming = ["areas"]

[level_streaming.areas]
doors = 1             # How many doors ahead to load.
keep_seconds = 10.0   # How long an area stays once it is no longer near.
distance = 0.0        # Also load areas this near, in meters, that no door leads to.
```

A level file names its areas, such as `assets/levels/house.toml`:

```toml
[areas.hall]
scene = "assets:/scenes/hall.toml"
min = [-5.0, -1.0, 0.0]     # The box that says when the player is in it.
max = [5.0, 4.0, 10.0]
doors = ["corridor"]        # The areas one can walk to from here. One side is enough.

[areas.corridor]
scene = "assets:/scenes/corridor.toml"
min = [-5.0, -1.0, -8.0]
max = [5.0, 4.0, 0.0]
always = false              # true keeps it loaded.
```

All of the scenes share the world's coordinates: a crate in the corridor is where its scene says, not
relative to the corridor's box. What belongs to no area goes in a scene that is always there: the
player, the camera, the sun, and the walls and doors that two areas share.

What several rooms have, such as a lamp, can be a prefab, which each room's scene has a copy of. See
[The editor](editor.md#prefabs).

## In the game

```cpp
core::Result<void> on_start(runtime::App& app) override {
    // The renderer, physics and so on first, as they add the components the scenes use.
    if (auto ready = m_level.initialize(app); !ready.has_value()) {
        return ready;
    }
    // ... load the base scene into m_world ...
    if (auto opened = m_level.open("assets:/levels/house.toml", *m_world); !opened.has_value()) {
        return opened;
    }
    // The first areas must be there before the player is.
    m_level.update(player_position(), 0.0f);
    m_level.finish_loading();
    return {};
}

void on_update(runtime::App&, const core::FrameTime& time) override {
    m_level.update(player_position(), static_cast<float>(time.delta_seconds));
}
```

**Doors.** Open a door only while the areas on both of its sides are there:

```cpp
const bool open = player_is_near(door) && m_level.is_ready("hall") && m_level.is_ready("corridor");
```

On a slow disk the player waits a moment at the door, and never walks into an empty room. A corridor
between two large rooms gives the second time to load.

**What an area's entities are.** Each has an `InArea`. Take it off something the player picks up, and
it stays when its area goes. Give it to something made while playing, and it goes with the area.

**Events.** `AreaLoaded` comes once an area is there, and `AreaUnloading` while its entities still
are. An area that comes back is as its scene has it, unless the game
[remembers](#rooms-that-remember) it.

**Jumping elsewhere,** such as after dying: move the player behind a black screen, then call
`update` and `finish_loading`. `keep("vault")` loads an area ahead, wherever the player is, until
`keep("vault", false)`.

## Bundles

A scene in a bundle ([ADR 0047](../adr/0047-asset-database-and-bundles.md)) has its bundle opened
before its area loads, and closed after it unloads. A bundle also takes the models that only it
needs, and a model that two bundles need stays in the base. A scene that is always there isn't
counted unless it is in a bundle too, so give it one, as the sample does, and mount that one in
`on_start`.

## Not drawing what is behind walls

List `visibility = ["portals"]`, and say in the level file what one can see through:

```toml
[openings.hall_door]
between = ["hall", "corridor"]
min = [-1.0, 0.0, 0.0]      # Around the hole in the wall. It may be flat, as here.
max = [1.0, 2.4, 0.0]
```

```cpp
m_renderer.set_sight(&m_level.sight());                   // Once, in on_start.
m_level.set_open("hall_door", door_opens_at_all);         // As the door moves.
```

A room is then drawn only where an open door or a window shows it. `Renderer::last_hidden_count`
says how much was left out.

- An area's `min` and `max` must hold everything in it. What sticks out disappears with the area.
- Give an opening to every window too. Areas joined by `doors` without one see all of each other.
- What is out of sight still casts shadows, so set `casts_shadows = false` on small things that
  don't need any.

## Rooms that remember

List `world_state = ["saved"]`, and mark what should stay as the player left it:

```toml
[entities.key.remembered]       # Gone once it is taken, and else where it was left.

[entities.chest.remembered]
place = false                   # Always where the scene has it, for what doesn't move.
```

```cpp
m_memory.initialize(app);                    // Before loading scenes.
m_level.remember_in(&m_memory);              // Before opening the level.

m_world->destroy_entity(key);                // Taken. That is all.
m_memory.set(*m_world, chest, "open", true); // Whatever else the game wants to know.
```

When an area is back, at `AreaLoaded`, show what the game kept:
`if (m_memory.is_set(*m_world, chest, "open"))`. Values of the whole game need no entity:
`m_memory.set("chapter", std::int64_t{2})`.

**In saves.** With a `Saves` ([ADR 0097](../adr/0097-saves.md)):

```cpp
m_level.note_places();                       // How the loaded areas are now.
m_saves.save("slot1", m_memory.write());

m_level.close();                             // Loading a save, or beginning anew with clear().
m_memory.read(loaded.data);
m_level.open("assets:/levels/house.toml", *m_world);
```

Things are known by their level, area and name, so renaming one makes saves forget it. A crate that
was pushed into the next room still belongs to its own, and goes with it.

## Things to use

List `interaction = ["nearest"]`, with its settings if the defaults don't suit:

```toml
[interaction.nearest]
angle = 70.0    # How far to either side of where the player looks, in degrees.
keep = 0.15     # How much better another must be to be chosen instead, from 0 to 1.
```

```toml
[entities.lever.interactable]
action = "pull"          # A word for the game to tell it by. All of these are optional.
reach = 1.5              # Meters from the player's chest.
offset = [0.0, 0.2, 0.0] # Where the hand goes, in the entity's own space.
hold_seconds = 0.0       # More than 0 to hold the button.
priority = 0             # Higher ones are chosen before nearer ones.
```

```cpp
m_interactions.initialize(app);              // Before loading scenes.
m_interactions.stop_at_walls(&m_physics, m_physics.layers({"level"}).value());

// Each frame, after World::update_transforms:
m_interactions.update(*m_world, {.position = chest_height, .forward = camera_way}, m_hero,
                      app.input().is_down("use"), seconds);
```

`current()` is what the player would use, to show a button or an outline, and `progress()` how much
of the hold is done. The App publishes `Interacted`, with the entity and its `action`, and the game
does the rest.

## Loading in the background without a level

```cpp
m_next = app.assets().load_in_background<runtime::ModelAsset>("assets:/models/statue.glb");
// Each frame:
if (m_next.done()) {
    if (const auto statue = m_next.result(); statue.has_value()) { /* ... */ }
}
```

`app.scenes().load_in_background(path)` does the same for a scene and all it names; call its `update`
each frame until it returns true, then `take_world()`. The App spends some time of each frame on
what only the main thread can do:

```toml
[loading]
threads = 2          # By default 2, or 1 on a PC with up to four cores.
milliseconds = 2.0   # More loads sooner, and leaves less for the frame.
```

Models, textures, environments, sounds and collision models load this way. A type of the game's own
does with `register_background_loader`; one with `register_loader` still loads at once.

A component's reader may run several times while a scene loads in the background, so it must only
fill in the entity it is given. To name another entity, use `context.find(name)`, which looks in
the scene's own first, as another area may have one of the same name.

## When something is wrong

| What you see | Why |
|---|---|
| A door never opens | The area failed to load, and the log says why; or the box doesn't hold the place where the player stands |
| A room is missing through a door or a window | It has no opening in the level file, or one that is too small or never set open. Leave out `set_sight` to see whether that is it |
| A thing isn't where it was left, or is back after it was taken | It has no `remembered`, or the area's scene names it differently now |
| A short stop as an area loads | A component's reader that loads something at once, a very large texture, or a shader compiled for the first time. [A profile](../reports/reading-profiles.md) names them: look for "Load asset" on the main thread |
| Stops every half second during development | Hot reloading looks for changed files. Packaged games don't, and `[hot_reload] enabled = false` turns it off |
| Something falls through the floor | It is in an area that is there while its floor isn't. Put it in the same area as the floor |

Editing an area's scene while the game runs loads it again.
