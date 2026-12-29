#include "pipeline_cache.h"

#include "dream/core/log.h"
#include "dream/core/sha256.h"

#include <algorithm>
#include <format>
#include <string_view>

namespace dream::runtime {
namespace {

// Changes with what the file holds.
constexpr std::string_view k_mark = "DREAMPC1";
// More than this holds pipelines of many older versions of the game, so it starts again.
constexpr std::size_t k_most_bytes = std::size_t{64} * 1024 * 1024;

} // namespace

std::vector<std::byte> PipelineCache::pack(std::span<const std::byte> cache) {
    std::vector<std::byte> file;
    const core::Sha256Digest digest = core::sha256(cache);
    const auto mark = std::as_bytes(std::span(k_mark));
    const auto check = std::as_bytes(std::span(digest));
    file.reserve(mark.size() + check.size() + cache.size());
    file.insert(file.end(), mark.begin(), mark.end());
    file.insert(file.end(), check.begin(), check.end());
    file.insert(file.end(), cache.begin(), cache.end());
    return file;
}

std::optional<std::span<const std::byte>> PipelineCache::unpack(std::span<const std::byte> file) {
    constexpr std::size_t k_header = k_mark.size() + sizeof(core::Sha256Digest);
    if (file.size() <= k_header ||
        !std::ranges::equal(file.first(k_mark.size()), std::as_bytes(std::span(k_mark)))) {
        return std::nullopt;
    }
    const std::span<const std::byte> cache = file.subspan(k_header);
    const core::Sha256Digest digest = core::sha256(cache);
    if (!std::ranges::equal(file.subspan(k_mark.size(), sizeof(digest)),
                            std::as_bytes(std::span(digest)))) {
        return std::nullopt;
    }
    return cache;
}

core::Result<void> PipelineCache::start(const core::Config& config, rhi::Device* device,
                                        VirtualFileSystem& files) {
    constexpr std::string_view k_setting = "rhi.pipeline_cache";
    const std::optional<bool> wanted = config.get_bool(k_setting);
    if (!wanted.has_value() && config.contains(k_setting)) {
        return core::Error{core::ErrorCode::InvalidArgument,
                           "Setting 'rhi.pipeline_cache' must be true or false"};
    }
    if (!wanted.value_or(false) || device == nullptr) {
        return {};
    }
    // One for each kind of shader code, so changing the graphics API keeps the other's.
    m_path = std::format("user:/cache/pipelines{}", device->shader_file_suffix());
    std::vector<std::byte> file;
    if (core::Result<std::vector<std::byte>> read = files.read(m_path); read.has_value()) {
        file = std::move(read).value();
    }
    std::optional<std::span<const std::byte>> kept = unpack(file);
    if (kept.has_value() && kept->size() > k_most_bytes) {
        kept.reset();
    } else if (!kept.has_value() && !file.empty()) {
        DREAM_LOG_WARNING("The kept pipelines aren't whole, so they are made again");
    }
    if (!device->use_pipeline_cache(kept.value_or(std::span<const std::byte>{}))) {
        return {};
    }
    m_device = device;
    m_saved_size = kept.has_value() ? kept->size() : 0;
    DREAM_LOG_INFO("Pipelines are kept between runs: {} KB so far", m_saved_size / 1024);
    return {};
}

void PipelineCache::save(VirtualFileSystem& files) {
    if (m_device == nullptr) {
        return;
    }
    const std::vector<std::byte> cache = m_device->pipeline_cache();
    if (cache.empty() || cache.size() == m_saved_size) {
        return;
    }
    if (const core::Result<void> written = files.write(m_path, pack(cache)); !written.has_value()) {
        DREAM_LOG_WARNING("Could not keep the pipelines: {}", written.error().message);
        return;
    }
    m_saved_size = cache.size();
}

} // namespace dream::runtime
