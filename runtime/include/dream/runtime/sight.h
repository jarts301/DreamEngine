#pragma once

#include "dream/core/math/bounds.h"
#include "dream/core/result.h"
#include "dream/visibility/visibility.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace dream::runtime {

class App;

// What the camera sees of a level's places, by the project's visibility module (ADR 0172). Give it
// to Renderer::set_sight, and models, lights and decals in places out of sight aren't drawn, though
// models still cast their shadows into those that are in sight. A Level has one, filled in from its
// file; a game without levels can fill in its own.
//
// What touches only places out of sight is left out, so a place's box must hold everything in it.
// What is in no place at all is always drawn.
class Sight {
public:
    Sight() = default;
    Sight(const Sight&) = delete;
    Sight& operator=(const Sight&) = delete;

    // Creates the configured visibility module. Fails if the project lists none.
    [[nodiscard]] core::Result<void> initialize(App& app);
    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(std::unique_ptr<visibility::Visibility> module);

    // Without openings, everything is seen.
    void set_places(std::vector<core::Aabb> places, std::vector<visibility::Opening> openings);
    // Whether one can see through an opening. They start open.
    void set_open(std::uint32_t opening, bool open);

    // Looks again from `view`, which Renderer::render does each frame.
    void look(const visibility::View& view);

    // As of the last look. True for an empty box, whose extent is unknown.
    [[nodiscard]] bool sees(const core::Aabb& box) const;
    [[nodiscard]] bool sees_place(std::uint32_t place) const;

private:
    std::unique_ptr<visibility::Visibility> m_visibility;
    std::vector<core::Aabb> m_places;
    std::vector<visibility::SeenPlace> m_seen;
    // Whether there is anything to leave out, and a look has been taken.
    bool m_has_openings = false;
    bool m_looked = false;
};

} // namespace dream::runtime
