# Levels that load around the player

A large place can be made of areas, each a scene of its own, that load and unload while the player
walks from one to the next, without a loading screen. The [places](../../samples/places) sample has
four rooms in a row. The design is in [ADR 0170](../adr/0170-loading-in-the-background.md) and
[ADR 0171](../adr/0171-level-streaming.md).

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
are, to write down what the game wants to remember. An area that comes back is as its scene has it.

**Jumping elsewhere,** such as after dying: move the player behind a black screen, then call
`update` and `finish_loading`. `keep("vault")` loads an area ahead, wherever the player is, until
`keep("vault", false)`.

## Bundles

A scene in a bundle ([ADR 0047](../adr/0047-asset-database-and-bundles.md)) has its bundle opened
before its area loads, and closed after it unloads. A bundle also takes the models that only it
needs, and a model that two bundles need stays in the base. A scene that is always there isn't
counted unless it is in a bundle too, so give it one, as the sample does, and mount that one in
`on_start`.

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
| A short stop as an area loads | A component's reader that loads something at once, a very large texture, or a shader compiled for the first time. [A profile](../reports/reading-profiles.md) names them: look for "Load asset" on the main thread |
| Stops every half second during development | Hot reloading looks for changed files. Packaged games don't, and `[hot_reload] enabled = false` turns it off |
| Something falls through the floor | It is in an area that is there while its floor isn't. Put it in the same area as the floor |

Editing an area's scene while the game runs loads it again.
