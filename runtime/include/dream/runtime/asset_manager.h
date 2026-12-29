#pragma once

#include "dream/core/profile.h"
#include "dream/core/result.h"
#include "dream/runtime/virtual_file_system.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::runtime {

class AssetManager;
template <typename T> class PendingAsset;

namespace detail {

// Where every reference to one asset finds its current version, so a reload reaches them all.
template <typename T> struct AssetSlot {
    std::shared_ptr<const T> current;
    std::uint32_t version = 0;
};

} // namespace detail

// A shared, read-only asset. It is freed when the last reference goes away.
//
// When hot reloading replaces the asset, every reference sees the new one from then on, between
// frames. Code that built something of its own from an asset, such as a pipeline from a shader,
// can compare version() with the one it built from.
template <typename T> class AssetRef {
public:
    AssetRef() = default;
    AssetRef(std::nullptr_t) noexcept {} // NOLINT: an empty reference, as with a pointer.

    // An asset not loaded by an AssetManager, which never reloads.
    AssetRef(std::shared_ptr<const T> asset) // NOLINT: stands in for the pointer it wraps.
        : m_slot(asset ? std::make_shared<detail::AssetSlot<T>>(
                             detail::AssetSlot<T>{std::move(asset), 0})
                       : nullptr) {}

    [[nodiscard]] const T* get() const noexcept {
        return m_slot ? m_slot->current.get() : nullptr;
    }
    [[nodiscard]] const T& operator*() const noexcept {
        return *get();
    }
    [[nodiscard]] const T* operator->() const noexcept {
        return get();
    }
    [[nodiscard]] explicit operator bool() const noexcept {
        return get() != nullptr;
    }
    [[nodiscard]] friend bool operator==(const AssetRef& ref, std::nullptr_t) noexcept {
        return ref.get() == nullptr;
    }
    [[nodiscard]] friend bool operator==(const AssetRef& a, const AssetRef& b) noexcept {
        return a.m_slot == b.m_slot;
    }

    // How many times the asset has been reloaded.
    [[nodiscard]] std::uint32_t version() const noexcept {
        return m_slot ? m_slot->version : 0;
    }

private:
    friend class AssetManager;
    friend class PendingAsset<T>;

    explicit AssetRef(std::shared_ptr<detail::AssetSlot<T>> slot) : m_slot(std::move(slot)) {}

    std::shared_ptr<detail::AssetSlot<T>> m_slot;
};

struct AssetLoadContext {
    std::string_view path;
    VirtualFileSystem& files;

    // For loading the other assets this one depends on.
    AssetManager& assets;
};

template <typename T> using AssetLoader = std::function<core::Result<T>(AssetLoadContext&)>;

// How a loader that prepares on another thread reads files, from any thread.
class AssetReads {
public:
    // Keeps the path of each file read in `paths`, or tells the files' read observer without one,
    // which only the main thread may.
    AssetReads(const VirtualFileSystem& files, std::vector<std::string>* paths)
        : m_files(files), m_paths(paths) {}

    [[nodiscard]] core::Result<std::vector<std::byte>> read(std::string_view path);

private:
    const VirtualFileSystem& m_files;
    std::vector<std::string>* m_paths;
};

struct AssetPrepareContext {
    std::string_view path;
    AssetReads& files;
};

// What is left of a load for the main thread, such as creating textures. Called until it gives the
// asset, once a frame or more, so a long one gives nothing after each part of its work.
template <typename T> using AssetFinisher =
    std::function<core::Result<std::optional<T>>(AssetLoadContext&)>;

// The part of a load that any thread may do: reading, parsing and decoding. It must touch nothing
// that the main thread changes.
template <typename T> using AssetPreparer =
    std::function<core::Result<AssetFinisher<T>>(AssetPrepareContext&)>;

namespace detail {

// Identifies an asset type without RTTI. Not const, so a linker can't merge two of them.
template <typename T> inline char g_asset_tag = 0;

struct AssetKey {
    const void* type = nullptr;
    std::string path;

    auto operator<=>(const AssetKey&) const = default;
};

// One load in the background.
struct BackgroundLoad {
    AssetKey key;
    // Runs on a loading thread, then sets `prepared`.
    std::function<void()> prepare;
    // Runs on the main thread after it, until it returns true: then the load is over.
    std::function<bool()> finish;
    std::atomic<bool> prepared = false;
    // The rest is the main thread's. The asset's slot, or why there is none, once `done`.
    bool done = false;
    std::shared_ptr<void> slot;
    std::optional<core::Error> error;
    // Expires when nobody waits for the asset any more.
    std::weak_ptr<const void> interest;
};

struct BackgroundHandle {
    std::shared_ptr<BackgroundLoad> load;
    std::shared_ptr<const void> interest;
};

} // namespace detail

// An asset on its way from AssetManager::load_in_background. Letting go of every copy of it calls
// the load off.
template <typename T> class PendingAsset {
public:
    PendingAsset() = default;

    // Whether result() has an answer.
    [[nodiscard]] bool done() const noexcept {
        return m_handle.load != nullptr && m_handle.load->done;
    }
    [[nodiscard]] core::Result<AssetRef<T>> result() const {
        if (!done()) {
            return core::Error{core::ErrorCode::InvalidArgument, "The asset is still loading"};
        }
        if (m_handle.load->error.has_value()) {
            return *m_handle.load->error;
        }
        return AssetRef<T>(std::static_pointer_cast<detail::AssetSlot<T>>(m_handle.load->slot));
    }

private:
    friend class AssetManager;

    explicit PendingAsset(detail::BackgroundHandle handle) : m_handle(std::move(handle)) {}

    detail::BackgroundHandle m_handle;
};

// The assets that something needs and doesn't have yet, found by trying: while one is given to
// AssetManager::set_collecting, load() starts what isn't in memory in the background and fails, so
// the caller tries again once they are ready(). It keeps those it got in memory.
class AssetCollection {
public:
    // Whether every load it started is over.
    [[nodiscard]] bool ready() const {
        for (const auto& [key, handle] : m_loads) {
            if (!handle.load->done) {
                return false;
            }
        }
        return true;
    }
    // How many times load() failed only because the asset isn't here yet.
    [[nodiscard]] std::size_t missed() const noexcept {
        return m_missed;
    }

private:
    friend class AssetManager;

    std::map<detail::AssetKey, detail::BackgroundHandle> m_loads;
    std::vector<std::shared_ptr<void>> m_kept;
    std::size_t m_missed = 0;
};

// Loads each asset once, and shares it for as long as anything is using it.
//
// load() loads immediately, on the calling thread, which must be the main thread.
// load_in_background() reads and decodes on threads of its own, and leaves what needs the main
// thread for update(), which the App calls each frame (ADR 0170). Each asset type needs a loader,
// and an asset must be movable. A game's references are released when the game object is destroyed,
// which happens before the graphics device goes away.
class AssetManager {
public:
    // Watches what `files` reads, to know which files each asset comes from.
    explicit AssetManager(VirtualFileSystem& files);
    ~AssetManager();

    AssetManager(const AssetManager&) = delete;
    AssetManager& operator=(const AssetManager&) = delete;

    // Replaces any loader already registered for T.
    template <typename T> void register_loader(AssetLoader<T> loader) {
        m_loaders.insert_or_assign(
            &detail::g_asset_tag<T>,
            std::shared_ptr<const void>(std::make_shared<AssetLoader<T>>(std::move(loader))));
    }

    // As register_loader, for a type that can also load in the background: `prepare` runs on a
    // loading thread and the function it returns on the main one. load() runs both at once.
    template <typename T> void register_background_loader(AssetPreparer<T> prepare) {
        auto shared = std::make_shared<const AssetPreparer<T>>(std::move(prepare));
        register_loader<T>([shared](AssetLoadContext& context) -> core::Result<T> {
            AssetReads files(context.files, nullptr);
            AssetPrepareContext preparing{context.path, files};
            const core::Result<AssetFinisher<T>> finish = (*shared)(preparing);
            if (!finish.has_value()) {
                return finish.error();
            }
            while (true) {
                core::Result<std::optional<T>> asset = finish.value()(context);
                if (!asset.has_value()) {
                    return asset.error();
                }
                if (asset.value().has_value()) {
                    return std::move(*asset.value());
                }
            }
        });
        m_preparers.insert_or_assign(&detail::g_asset_tag<T>, std::move(shared));
    }

    // Returns the existing asset if `path` is already loaded as a T. A failed load is not
    // remembered, so a later call tries again.
    template <typename T> [[nodiscard]] core::Result<AssetRef<T>> load(std::string_view path) {
        const void* const type = &detail::g_asset_tag<T>;
        Key key{type, std::string(path)};
        // What a loader loads for its own asset must be there at once.
        const bool collecting = m_collecting != nullptr && m_loading.empty();

        if (const std::shared_ptr<void> cached = find_cached(key)) {
            if (collecting) {
                m_collecting->m_kept.push_back(cached);
            }
            return AssetRef<T>(std::static_pointer_cast<detail::AssetSlot<T>>(cached));
        }
        if (collecting && m_preparers.contains(type)) {
            return collect<T>(key);
        }

        if (m_refusing_loads) {
            return refused(path);
        }

        std::vector<std::string> files;
        core::Result<T> loaded = run_loader<T>(key, files);
        if (!loaded.has_value()) {
            return loaded.error();
        }

        auto slot = add_asset<T>(key, std::move(loaded).value(), std::move(files));
        if (collecting) {
            m_collecting->m_kept.push_back(slot);
        }
        return AssetRef<T>(std::move(slot));
    }

    // Starts loading `path` on a loading thread, or gives the asset at once if it is in memory. A
    // type without a background loader loads now, on this thread. update() ends the load.
    template <typename T> [[nodiscard]] PendingAsset<T> load_in_background(std::string_view path) {
        const void* const type = &detail::g_asset_tag<T>;
        Key key{type, std::string(path)};
        if (std::optional<detail::BackgroundHandle> found = find_background(key)) {
            return PendingAsset<T>(std::move(*found));
        }

        auto load = std::make_shared<detail::BackgroundLoad>();
        load->key = key;
        const auto preparer = m_preparers.find(type);
        std::shared_ptr<void> cached = find_cached(key);
        if (cached != nullptr || preparer == m_preparers.end() || m_refusing_loads) {
            load->done = true;
            if (cached != nullptr) {
                load->slot = std::move(cached);
            } else if (m_refusing_loads) {
                load->error = refused(path);
            } else if (core::Result<AssetRef<T>> now = this->load<T>(path); now.has_value()) {
                load->slot = now.value().m_slot;
            } else {
                load->error = now.error();
            }
            return PendingAsset<T>(detail::BackgroundHandle{std::move(load), nullptr});
        }

        // What the thread leaves for the main one.
        struct Prepared {
            std::vector<std::string> files;
            core::Result<AssetFinisher<T>> finish = AssetFinisher<T>{};
        };
        auto prepared = std::make_shared<Prepared>();
        load->prepare = [prepared, key, &files = std::as_const(m_files),
                         prepare =
                             std::static_pointer_cast<const AssetPreparer<T>>(preparer->second)] {
            DREAM_PROFILE_ZONE_DETAIL("Prepare asset", key.path);
            AssetReads reads(files, &prepared->files);
            AssetPrepareContext context{key.path, reads};
            prepared->finish = (*prepare)(context);
        };
        // Owned by the load, so it points at it plainly.
        load->finish = [this, prepared, to = load.get()] {
            return finish_background<T>(*to, prepared->finish, prepared->files);
        };
        return PendingAsset<T>(start_background(std::move(load)));
    }

    // Threads for background loads, started with the first, or 0 to prepare in update() instead.
    // Change it before the first load.
    void set_loading_threads(std::uint32_t count) noexcept {
        m_thread_count = count;
    }

    // Ends background loads whose preparing is over, for about `seconds`, and at least one step of
    // one. The App calls it between frames.
    void update(double seconds);
    // What update() left of its time, for other loading work in the same frame, such as building a
    // scene.
    [[nodiscard]] double seconds_left() const noexcept {
        return m_seconds_left;
    }
    // How many background loads aren't over.
    [[nodiscard]] std::size_t background_count() const noexcept {
        return m_background.size();
    }
    // Waits until every background load is over, such as behind a loading screen.
    void finish_background_loads();
    // Calls every background load off and ends the threads, which mustn't outlive what the loaders
    // use. The App calls it as the game ends.
    void stop_background_loads();

    // See AssetCollection. Null, as at the start, for load() to load.
    void set_collecting(AssetCollection* collection) noexcept {
        m_collecting = collection;
    }

    // Hot reloading: loads again every asset still in use whose files changed since it was loaded,
    // as far as the platform can tell, and returns the paths of those reloaded. An asset that fails
    // to reload keeps its last version, and the failure is logged. Call it between frames.
    std::vector<std::string> reload_changed();

    // While on, loading an asset that isn't already in memory fails with ErrorCode::OutOfMemory
    // instead of allocating for it, so a load fails cleanly rather than the program running out.
    // Assets already loaded are still returned. The App turns it on while memory pressure is
    // critical (docs/adr/0018-memory-budgets.md).
    void set_refusing_loads(bool refusing) noexcept {
        m_refusing_loads = refusing;
    }

    [[nodiscard]] bool is_refusing_loads() const noexcept {
        return m_refusing_loads;
    }

    // Whether `path` is currently in memory as a T.
    template <typename T> [[nodiscard]] bool is_loaded(std::string_view path) const {
        return find_cached(Key{&detail::g_asset_tag<T>, std::string(path)}) != nullptr;
    }

private:
    using Key = detail::AssetKey;

    template <typename T> std::shared_ptr<detail::AssetSlot<T>>
    add_asset(const Key& key, T asset, std::vector<std::string> files) {
        auto slot = std::make_shared<detail::AssetSlot<T>>(
            detail::AssetSlot<T>{std::make_shared<const T>(std::move(asset)), 0});
        // Reloading runs the loader again into the same slot, if anything still uses it.
        std::function<core::Result<void>()> reload = [this, key, weak = std::weak_ptr(slot)] {
            const std::shared_ptr<detail::AssetSlot<T>> live = weak.lock();
            if (!live) {
                return core::Result<void>{};
            }
            std::vector<std::string> read;
            core::Result<T> again = run_loader<T>(key, read);
            if (!again.has_value()) {
                return core::Result<void>{again.error()};
            }
            live->current = std::make_shared<const T>(std::move(again).value());
            ++live->version;
            set_files(key, std::move(read));
            return core::Result<void>{};
        };
        store(key, slot, std::move(files), std::move(reload));
        return slot;
    }

    template <typename T> [[nodiscard]] core::Result<AssetRef<T>> collect(const Key& key) {
        const auto known = m_collecting->m_loads.find(key);
        PendingAsset<T> pending = known != m_collecting->m_loads.end()
                                      ? PendingAsset<T>(known->second)
                                      : load_in_background<T>(key.path);
        if (known == m_collecting->m_loads.end()) {
            m_collecting->m_loads.emplace(key, pending.m_handle);
        }
        if (!pending.done()) {
            ++m_collecting->m_missed;
        }
        return pending.result();
    }

    // One step of ending a load. True when it is over.
    template <typename T> bool finish_background(detail::BackgroundLoad& load,
                                                 const core::Result<AssetFinisher<T>>& finish,
                                                 std::vector<std::string>& files) {
        // Loaded meanwhile by load().
        if (std::shared_ptr<void> cached = find_cached(load.key)) {
            load.slot = std::move(cached);
            return true;
        }
        const auto fail = [&](const core::Error& error) {
            load.error = core::Error{
                error.code, std::format("Could not load '{}': {}", load.key.path, error.message)};
            return true;
        };
        if (!finish.has_value()) {
            return fail(finish.error());
        }
        if (!begin_loading(load.key, files)) {
            return fail(core::Error{core::ErrorCode::InvalidArgument, "it depends on itself"});
        }
        DREAM_PROFILE_ZONE_DETAIL("Finish asset", load.key.path);
        AssetLoadContext context{load.key.path, m_files, *this};
        core::Result<std::optional<T>> asset = finish.value()(context);
        end_loading();
        if (!asset.has_value()) {
            return fail(asset.error());
        }
        if (!asset.value().has_value()) {
            return false;
        }
        load.slot = add_asset<T>(load.key, std::move(*asset.value()), std::move(files));
        return true;
    }

    class LoadingThreads;

    // A loaded asset, the files it was read from with their versions then, and how to reload it.
    struct Entry {
        std::weak_ptr<void> slot;
        std::vector<std::pair<std::string, std::optional<std::int64_t>>> files;
        std::function<core::Result<void>()> reload;
    };

    template <typename T>
    [[nodiscard]] core::Result<T> run_loader(const Key& key, std::vector<std::string>& files) {
        const auto loader = m_loaders.find(key.type);
        if (loader == m_loaders.end()) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("No loader can read the asset '{}'", key.path)};
        }
        if (!begin_loading(key, files)) {
            return core::Error{core::ErrorCode::InvalidArgument,
                               std::format("The asset '{}' depends on itself", key.path)};
        }

        // Only loads that happen are measured; finding a loaded asset is too quick to matter.
        DREAM_PROFILE_ZONE_DETAIL("Load asset", key.path);
        AssetLoadContext context{key.path, m_files, *this};
        core::Result<T> loaded =
            (*static_cast<const AssetLoader<T>*>(loader->second.get()))(context);
        end_loading();
        if (!loaded.has_value()) {
            return core::Error{loaded.error().code, std::format("Could not load '{}': {}",
                                                                key.path, loaded.error().message)};
        }
        return loaded;
    }

    [[nodiscard]] static core::Error refused(std::string_view path);
    // The load of `key` under way, if one is.
    [[nodiscard]] std::optional<detail::BackgroundHandle> find_background(const Key& key) const;
    [[nodiscard]] detail::BackgroundHandle
    start_background(std::shared_ptr<detail::BackgroundLoad> load);
    // Forgets the loads that nobody waits for any more.
    void drop_unwanted();

    [[nodiscard]] std::shared_ptr<void> find_cached(const Key& key) const;
    [[nodiscard]] bool begin_loading(const Key& key, std::vector<std::string>& files);
    void end_loading();
    void store(Key key, const std::shared_ptr<void>& slot, std::vector<std::string> files,
               std::function<core::Result<void>()> reload);
    void set_files(const Key& key, std::vector<std::string> files);

    VirtualFileSystem& m_files;
    std::map<const void*, std::shared_ptr<const void>> m_loaders;
    std::map<Key, Entry> m_cache;
    // The assets being loaded, innermost last, each with the files its own loader read.
    std::vector<std::pair<Key, std::vector<std::string>*>> m_loading;
    bool m_refusing_loads = false;

    // For the types that load in the background, each an AssetPreparer.
    std::map<const void*, std::shared_ptr<const void>> m_preparers;
    // Those not over, in the order they were asked for.
    std::vector<std::shared_ptr<detail::BackgroundLoad>> m_background;
    std::unique_ptr<LoadingThreads> m_threads;
    std::uint32_t m_thread_count = 1;
    double m_seconds_left = 0.0;
    AssetCollection* m_collecting = nullptr;
};

} // namespace dream::runtime
