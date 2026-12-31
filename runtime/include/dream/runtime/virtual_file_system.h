#pragma once

#include "dream/asset_source/asset_source.h"
#include "dream/core/result.h"
#include "dream/core/user_files.h"
#include "dream/platform/platform.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace dream::runtime {

// One way of naming files on every platform:
//
//     assets:/textures/rock.png    Read-only files shipped with the game.
//     user:/saves/slot1.dat        Writable storage that survives between runs.
//
// Paths use forward slashes and can't contain "." or ".." parts, empty parts, backslashes or
// colons, so a path can't reach outside its root.
class VirtualFileSystem {
public:
    // `platform` must outlive this object.
    explicit VirtualFileSystem(platform::Platform& platform) : m_platform(platform) {}

    [[nodiscard]] core::Result<std::vector<std::byte>> read(std::string_view path) const;

    // The same from any thread, without telling the read observer. One file is read at a time.
    [[nodiscard]] core::Result<std::vector<std::byte>>
    read_on_any_thread(std::string_view path) const;

    // `size` of a file's bytes from `offset` on, from any thread, for reading little of a large
    // one. IoError when it hasn't that many.
    [[nodiscard]] core::Result<std::vector<std::byte>>
    read_part_on_any_thread(std::string_view path, std::uint64_t offset, std::size_t size) const;

    // Only "user:/" paths can be written.
    [[nodiscard]] core::Result<void> write(std::string_view path,
                                           std::span<const std::byte> data) const;

    // The "user:/" files as text, for modules that keep something between runs, such as the store
    // modules' `local` backends (ADR 0094). It refers to this object, which must outlive it.
    [[nodiscard]] core::UserFiles user_files() const;

    // A number that changes when the file does, 0 when it doesn't exist, or nothing when the
    // platform can't tell. See platform::Platform::file_version.
    [[nodiscard]] std::optional<std::int64_t> version(std::string_view path) const;

    // Called with the path of every read, whether it succeeds or not, so the asset manager can
    // tell which files an asset came from. Empty for none.
    void set_read_observer(std::function<void(std::string_view path)> observer) {
        m_read_observer = std::move(observer);
    }

    // A folder on disk whose files are "assets:/" files too, read before the platform's: a
    // project's own assets, as the editor reads them (ADR 0046). The last added is read first.
    void add_asset_folder(std::filesystem::path folder);

    // Where "assets:/" files come from, after the asset folders, in place of the platform: the
    // project's asset_source module, such as "bundles" (ADR 0047). Null for the platform. It must
    // outlive this object's reads.
    void set_asset_source(asset_source::AssetSource* source) noexcept {
        m_asset_source = source;
    }

private:
    [[nodiscard]] std::optional<std::filesystem::path>
    in_asset_folders(std::string_view relative) const;

    platform::Platform& m_platform;
    std::vector<std::filesystem::path> m_asset_folders;
    asset_source::AssetSource* m_asset_source = nullptr;
    std::function<void(std::string_view)> m_read_observer;
    // Platforms, archives and asset sources may keep a place in an open file.
    mutable std::mutex m_reading;
};

} // namespace dream::runtime
