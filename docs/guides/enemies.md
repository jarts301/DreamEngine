# Enemies: finding ways, noticing and deciding

How to make someone who walks around walls, sees and hears the player, and decides what to do about
it. The [enemies](../../samples/enemies) sample has all of it. The design is in ADRs
[0177](../adr/0177-navigation.md), [0178](../adr/0178-perception.md) and
[0179](../adr/0179-behavior.md). For walking itself, see [Characters and cameras](characters.md), and
for what a swing hits, [Fighting](fighting.md).

The three parts work without each other: a companion may only need to find ways, and a camera on a
wall only to see.

## Setting up

```toml
[modules.windows]
physics3d = ["jolt"]
navigation = ["recast"]
perception = ["senses"]
behavior = ["tree"]

[physics3d]
layers = ["level", "people"]

# All optional:
[navigation]
layers = ["level"]             # What is part of the level. All static bodies, if absent.

[navigation.walkers.person]    # Each kind of walker, with the sizes of its character.
radius = 0.3
height = 1.7
step_height = 0.4
max_slope = 45.0

[perception]
groups = ["heroes", "monsters"]
```

```cpp
// on_start, before loading the scene:
if (auto ready = m_navigation.initialize(app); !ready.has_value()) {
    return ready;
}
if (auto ready = m_perception.initialize(app); !ready.has_value()) {
    return ready;
}
if (auto ready = m_behaviors.initialize(app, &m_navigation, &m_perception); !ready.has_value()) {
    return ready;
}
m_perception.stop_at_walls(&m_physics, m_physics.layers({"level"}).value());
m_behaviors.on("attack", [this](const runtime::BehaviorAction& now) { return attack(now); });

// Once the scene is loaded, so that the first ways are there:
m_navigation.finish(*m_world);

// on_update, in this order: what they notice, what they decide, where they walk.
m_world->update_transforms();
m_perception.update(*m_world, seconds);
m_behaviors.update(*m_world, seconds);
m_navigation.update(*m_world, seconds);
```

## An enemy

```toml
[entities.guard.transform]
position = [6.0, 0.0, -6.0]

[entities.guard.character]
radius = 0.3
height = 1.7
layers = ["people"]

[entities.guard.navigator]
kind = "person"                # The rest is optional.
speed = 1.5
turn_speed = 360.0             # Degrees per second to where it walks, or 0 to turn it yourself.
reach = 0.3                    # How near its goal it stops, in meters.

[entities.guard.watcher]
looks_for = ["heroes"]
eyes = [0.0, 1.6, 0.0]
sight = 14.0
angle = 110.0                  # From side to side.
close = 1.2                    # It notices anyone this near.
hearing = 1.0                  # 0 for deaf.
notice_seconds = 0.3
forget_seconds = 8.0

[entities.guard.behavior]
plan = "assets:/behaviors/guard.behavior.toml"
patrol = ["post_a", "post_b"]  # Entities whose places it goes to in turn.
```

And the one it looks for:

```toml
[entities.hero.noticeable]
groups = ["heroes"]
points = [0.0, 1.6, 0.0,  0.0, 0.9, 0.0]   # Places on it to see, three numbers each.
```

## Going somewhere

A `Navigator` can be used by itself:

```cpp
auto& navigator = registry.get<runtime::Navigator>(guard);
navigator.go_to(place);        // As often as you like, such as after someone who moves.
if (navigator.state == runtime::Navigator::State::Arrived) { ... }
navigator.stop();
```

It is `Blocked` once it is as near as it can get, or can't get anywhere, and goes on trying. While it
has a goal it sets `Character3D::walk`. After `stop` that is the game's again.

**The level** is every static body in the layers set, so a new wall in a scene needs nothing more.
Areas that [load around the player](levels.md) add their ways as they come. Bodies that move are not
part of it. For a door or a barricade, add a box that closes the way:

```toml
[entities.door.navigation_blocker]
half_extents = [0.6, 1.1, 0.1]
```

Turn its `enabled` off while the door is open. A blocker that moves counts again where it comes to
rest.

`m_navigation.module()` answers questions of the game's own, such as `nearest`, `find_path` and
`random_place`.

## Seeing and hearing

A watcher grows surer of someone in its sight, faster when they are near and in front of it, and has
noticed them at 1. A noise makes it surer too, so it comes to look:

```cpp
m_perception.make_noise(feet, running ? 9.0f : 2.0f, m_hero);   // Heard this far away, in meters.
m_perception.make_noise(vase, 14.0f);                           // Nobody's.
registry.get<runtime::Noticeable>(m_hero).visible = in_the_dark ? 0.3f : 1.0f;

if (const auto known = m_perception.surest(guard); known.has_value() && known->noticed) {
    // known->entity, known->position where it was last, known->sees, known->seconds since then
}
m_perception.tell(other_guard, m_hero, known->position);        // Calls another one.
```

Through a wall, a noise carries half as far. `[perception.senses]` changes that with `walls = 0.5`, and
how much a noise counts with `noise = 0.6`.

## Deciding

A plan is a tree of nodes. This guard attacks, chases or walks its rounds:

```toml
[values]                       # What it chooses by: numbers, and true or false.
sees = false
noticed = false
distance = 1000.0

[tree]
start = "guard"

[nodes.guard]                  # The first of these that can be done. One further up interrupts.
first = ["attack", "chase", "rounds"]

[nodes.attack]
when = ["sees", "distance < 1.4"]
do = "attack"
keep = true                    # Is finished, even if they step away.
cooldown = 0.6                 # Seconds until it can be done again.

[nodes.chase]
when = "noticed"
do = "go_to"
to = "noticed"                 # What isn't the tree's own is a setting of the action.
speed = 2.3
reach = 1.1

[nodes.rounds]
steps = ["next_post", "stand"] # One after the other.
repeat = true                  # On and on, or a number of times.

[nodes.next_post]
do = "go_to"
to = "patrol"
result = "done"                # Even if it couldn't get there, so the rounds go on.

[nodes.stand]
do = "wait"
seconds = 1.0
more = 1.5                     # Up to this much longer, by chance.
```

A node has one of these:

| | |
|---|---|
| `do` | An action |
| `first` | The first inside that can be done |
| `steps` | Those inside, one after the other, until one fails |
| `together` | Those inside at once, until the first of them ends |
| `random` | One of those inside, by chance |

and any of these: `when`, one condition or a list that must all hold, such as `"sees"`, `"!sees"` or
`"distance <= 3"`; `keep`; `cooldown`; `at_most`, the longest it may take, in seconds; `repeat`; and
`result`.

**The runtime sets these values**, for the plans that list them:

| Value | |
|---|---|
| `sees`, `hears` | Whether it does, for whom it knows best |
| `noticed` | Whether it has noticed someone, who may be out of sight by now |
| `suspects` | Whether it knows of something without having noticed anyone |
| `distance` | How far away that is, or was last, in meters; 1000 for nothing |
| `unseen` | Seconds since then; 1000 for nothing |
| `patrols` | Whether it has a patrol |

Set your own with `registry.get<runtime::Behavior>(guard).set("hurt", 1.0f)`.

**It carries out these actions:**

| Action | Settings |
|---|---|
| `go_to` | `to`: `noticed`, `near_noticed`, `patrol`, `home`, `around_home` or an entity's name; `radius` for the two around something; `speed`; `reach` |
| `turn_to` | `to`, as above, or `by` in degrees, to the left; `speed`, in degrees per second |
| `wait` | `seconds`, `more` |
| `forget` | |

**The rest are the game's:**

```cpp
behavior::Status attack(const runtime::BehaviorAction& now) {
    if (now.stops) {           // It was cut short. The answer doesn't matter.
        return behavior::Status::Failed;
    }
    if (now.begins) {
        registry.get<runtime::AnimatorGraph>(body_of(now.entity)).trigger("attack");
    }
    return now.elapsed > 0.8f ? behavior::Status::Done : behavior::Status::Running;
}
```

It is called each frame until it is `Done` or `Failed`. Settings of its own are in
`now.action.number("power", 1.0f)`, and likewise `text` and `flag`.

Behavior files reload while the game runs, so an enemy can be tuned as it hunts you.

## Finding out why

```cpp
m_navigation.debug_draw(*m_world, m_renderer.debug_lines());   // Where they can go, and their ways.
m_perception.debug_draw(*m_world, m_renderer.debug_lines());   // What they see.
```

A watcher's sight is white, yellow once it suspects something, and red once it has noticed someone.
`Behavior::doing` says what an entity is up to, such as `guard > search > go_to_last`.

| | |
|---|---|
| It never moves | It needs a `character`, and physics must step. Is there blue ground under it? |
| No blue ground | The floor must be a `static` body in one of `navigation.layers` |
| It stops at a door that is open | Turn the door's `navigation_blocker` off, and check that the way is wider than the walker |
| It walks into a crate | Only static bodies count. Give the crate a `navigation_blocker` |
| It sees through walls | Call `stop_at_walls` with the walls' layer |
| It never sees anyone | It looks along its own -Z. Check `looks_for` and the other's `groups` |

## What it doesn't do yet

Nobody jumps, climbs ladders or swims to get somewhere, and there is no picture of a plan in the
editor.
