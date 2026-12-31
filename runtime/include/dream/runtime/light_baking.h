#pragma once

#include "dream/core/result.h"
#include "dream/light_baker/light_baker.h"
#include "dream/runtime/baked_light.h"
#include "dream/texture_decoder/texture_decoder.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace dream::runtime {

class App;
class VirtualFileSystem;
class World;

// Works out the light of a world's rooms, its BakedLight components, with the project's light_baker
// module (ADR 0187), chosen by its `light_baker` list in dream.toml, such as
// `light_baker = ["path_traced", "null"]`. It is for making a level: a finished game reads the
// files and lists no module. The editor's "Bake light" does this too:
//
//     on_start:   renderer.initialize(app);
//                 baking.initialize(app);
//     on_update:  if (app.input().was_pressed("bake")) {
//                     baking.start(world);              // Goes on beside the game.
//                 }
//                 if (baking.update(world)) {           // Done: the rooms show their light.
//                     baking.save("assets");            // The project's own folder.
//                 }
//
// What stands still counts: every MeshRenderer's model, but for skinned parts, blended materials,
// what casts no shadows, bodies that move, and those with `in_baked_light` off. So do the lamps,
// the first DirectionalLight, and the environment or the sun's `ambient`. How finely it looks is
// set by:
//
//     [light_baking]
//     rays = 2048          # From each point. More have less noise, and take longer.
//     bounces = 4          # From wall to wall.
//     picture_rays = 256   # For each of a reflection's 32,768 pixels.
//
// Destroy it before the App stops. docs/guides/baked-light.md explains it.
class LightBaking {
public:
    LightBaking();
    ~LightBaking();

    LightBaking(const LightBaking&) = delete;
    LightBaking& operator=(const LightBaking&) = delete;

    [[nodiscard]] core::Result<void> initialize(App& app);

    // The same with a given module, for tests or a game that makes its own.
    [[nodiscard]] core::Result<void> initialize(App& app,
                                                std::unique_ptr<light_baker::LightBaker> module);

    // Starts to work out the light of every room in `world`, in place of what it was doing. Call it
    // after World::update_transforms. Fails when there is no room, or a room's settings can't be.
    [[nodiscard]] core::Result<void> start(const World& world);

    // Call it each frame. Once all is worked out, it gives the rooms their light and returns true,
    // once. A failure is logged, and leaves the rooms as they were.
    bool update(World& world);

    // Waits until it is, for a tool without a window.
    void wait() const;

    [[nodiscard]] bool busy() const noexcept {
        return m_work.valid();
    }
    // From 0 to 1.
    [[nodiscard]] float progress() const noexcept;
    void stop();

    // Writes the light of the last baking to files under `folder`, which stands for "assets:/", and
    // returns how many.
    [[nodiscard]] core::Result<std::size_t> save(const std::filesystem::path& folder) const;

    // The rooms of the last baking.
    struct Made {
        // As BakedLight::file.
        std::string file;
        std::shared_ptr<const BakedLightAsset> light;
    };
    [[nodiscard]] const std::vector<Made>& made() const noexcept {
        return m_made;
    }

private:
    struct Asked;
    struct Progress;

    static core::Result<std::vector<Made>> work(light_baker::LightBaker& module,
                                                texture_decoder::TextureDecoder* textures,
                                                const VirtualFileSystem& files, const Asked& asked,
                                                Progress& progress);

    std::unique_ptr<light_baker::LightBaker> m_module;
    const VirtualFileSystem* m_files = nullptr;
    light_baker::Effort m_effort{};
    std::uint32_t m_picture_rays = 256;
    // Reads the images that the build cooked. Null when the project lists none.
    std::unique_ptr<texture_decoder::TextureDecoder> m_textures;
    std::shared_ptr<Progress> m_progress;
    // Uses m_module on its thread, so it is destroyed, which waits for it, before that.
    std::future<core::Result<std::vector<Made>>> m_work;
    std::vector<Made> m_made;
};

} // namespace dream::runtime
