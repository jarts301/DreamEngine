#pragma once

#include "dream/core/config.h"
#include "dream/core/result.h"
#include "dream/rhi/rhi.h"
#include "dream/runtime/virtual_file_system.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace dream::runtime {

// Keeps the device's pipelines between runs in the player's folder, when the project sets
// `[rhi] pipeline_cache = true` (ADR 0168), so the next start and the first time something is seen
// wait less for the driver.
class PipelineCache {
public:
    // Hands the device what an earlier run kept. Before any pipeline is made. Without the setting,
    // or on a device that keeps none, this and save do nothing.
    [[nodiscard]] core::Result<void> start(const core::Config& config, rhi::Device* device,
                                           VirtualFileSystem& files);

    // Writes the file again if there is more to keep. For when the app goes to the background, as
    // phones may end it there, and when it stops.
    void save(VirtualFileSystem& files);

    // What the file holds: the bytes after a digest of them, as drivers trust what they are given.
    [[nodiscard]] static std::vector<std::byte> pack(std::span<const std::byte> cache);
    // Nothing when they aren't whole.
    [[nodiscard]] static std::optional<std::span<const std::byte>>
    unpack(std::span<const std::byte> file);

private:
    // Null when nothing is kept.
    rhi::Device* m_device = nullptr;
    std::string m_path;
    std::size_t m_saved_size = 0;
};

} // namespace dream::runtime
