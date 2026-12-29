# Fighting: weapons and what they hit

How to give a character a weapon that hits the parts of others it passes through. The
[combat](../../samples/combat) sample has all of it. The design is in
[ADR 0162](../adr/0162-hit-detection.md). For walking and the camera, see
[Characters and cameras](characters.md), and for the attack's clip,
[Animation](animation.md#animation-graphs).

## Setting up

```toml
[modules.windows]
animation = ["ozz"]
animation_graph = ["graph"]
hit_detection = ["sweep"]

# Optional: names for what each weapon hits, 32 at most.
[hit_detection]
groups = ["heroes", "enemies"]
```

```cpp
// on_start, before loading the scene:
if (auto ready = m_hits.initialize(app); !ready.has_value()) {
    return ready;
}
m_hits.stop_at_walls(&m_physics, m_physics.layers({"level"}).value());   // Optional.

// on_update:
m_animation.update(*m_world, seconds);
for (const runtime::AnimationEvent& event : m_animation.events()) {
    if (event.name == "swing_begin") {
        registry.get<runtime::Weapon>(m_sword).begin();
    } else if (event.name == "swing_end") {
        registry.get<runtime::Weapon>(m_sword).end();
    }
}
m_world->update_transforms();
for (const runtime::WeaponHit& hit : m_hits.update(*m_world)) {
    // hit.victim, hit.part, hit.point, hit.normal, hit.attacker, hit.weapon
}
```

The order matters: the animation moves the hand, `update_transforms` the sword in it, and then `Hits`
looks at where the sword went. Each hit is also published on the app's event bus, as a `WeaponHit`.

## A weapon

```toml
[entities.sword]
parent = "hero"

[entities.sword.attached]      # Keeps it on a joint of its parent's model.
joint = "hand_r"
position = [0.0, 0.0, 0.0]
rotation = [90.0, 0.0, 0.0]

[entities.sword.weapon]
from = [0.0, 0.1, 0.0]         # The hand's end, and the tip, in the sword's own space.
to = [0.0, 1.0, 0.0]
radius = 0.05
groups = ["enemies"]           # All, unless given.
```

A weapon hits nothing until `begin()`, and each swing hits each character once. `end()` still counts
the way it went up to then. A fist or a claw is a weapon too: a short one, on a hand.

Mark the moments of the blow in the clip's [events file](animation.md#animation-events), from where
the blade starts to be dangerous to where it stops.

## Parts that can be hit

```toml
[entities.enemy_head]
parent = "enemy"

[entities.enemy_head.attached]
joint = "head"

[entities.enemy_head.hurt_box]
from = [0.0, 0.12, 0.0]        # `to` is the same unless given, for a ball.
radius = 0.14
part = "head"
groups = ["enemies"]           # The first group, unless given.
```

`hit.part` tells the game where, so a head can count for more. Three to six parts are enough for most
characters: a head, a chest and legs.

Whoever is at the top of the parents owns a weapon or a part: `hit.attacker` and `hit.victim`.
Nobody hits themselves. Set `owner` in code when the top isn't the character, such as for one who
rides a wagon.

## When something is wrong

`Hits::debug_draw(*m_world, m_renderer.debug_lines())` draws every weapon and part, and in red those
that are swinging. F does it in the sample.

| What you see | Why |
|---|---|
| Nothing is hit | `begin()` was never called, the groups don't match, or both have the same owner |
| The shapes aren't on the model | `attached` names a joint of the entity's **parent**, which needs the `animator` |
| Hits come a frame late | `Hits::update` runs before `update_transforms` |
| A character is hit after being moved elsewhere | Reset its parts' `before`, as the way there counts |
| Hits go through walls | Call `stop_at_walls` with the level's layers |

## What isn't there yet

- Shields that stop a weapon: give them a `hurt_box` with a `part` of their own, and let the game
  decide. The first part touched counts.
- Bullets: use `Physics3D::cast_ray`.
