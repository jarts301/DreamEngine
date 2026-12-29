#include "dream/runtime/asset_manager.h"

#include "dream/core/clock.h"
#include "dream/core/log.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace dream::runtime {

core::Result<std::vector<std::byte>> AssetReads::read(std::string_view path) {
    if (m_paths == nullptr) {
        return m_files.read(path);
    }
    if (std::ranges::find(*m_paths, path) == m_paths->end()) {
        m_paths->emplace_back(path);
    }
    return m_files.read_on_any_thread(path);
}

// Threads of their own rather than the job system's: a file can take long to read, and a frame's
// jobs mustn't wait behind it.
class AssetManager::LoadingThreads {
public:
    explicit LoadingThreads(std::uint32_t count) {
        for (std::uint32_t index = 0; index < count; ++index) {
            m_threads.emplace_back([this] { work(); });
        }
    }
    // Ends what is being prepared, and nothing that waits.
    ~LoadingThreads() {
        {
            const std::lock_guard lock(m_mutex);
            m_stopping = true;
        }
        m_wake.notify_all();
        for (std::thread& thread : m_threads) {
            thread.join();
        }
    }
    LoadingThreads(const LoadingThreads&) = delete;
    LoadingThreads& operator=(const LoadingThreads&) = delete;

    void add(std::shared_ptr<detail::BackgroundLoad> load) {
        {
            const std::lock_guard lock(m_mutex);
            m_queue.push_back(std::move(load));
        }
        m_wake.notify_one();
    }

    void wait_for(const detail::BackgroundLoad& load) {
        std::unique_lock lock(m_mutex);
        m_prepared.wait(lock, [&] { return load.prepared.load(); });
    }

private:
    void work() {
        std::unique_lock lock(m_mutex);
        while (true) {
            m_wake.wait(lock, [this] { return m_stopping || !m_queue.empty(); });
            if (m_stopping) {
                return;
            }
            // The main thread keeps the load too until it is prepared. Letting go of it here first
            // means that what it holds, such as textures, is never freed on this thread.
            detail::BackgroundLoad& load = *m_queue.front();
            m_queue.pop_front();
            lock.unlock();
            if (!load.interest.expired()) {
                load.prepare();
            }
            lock.lock();
            load.prepared = true;
            m_prepared.notify_all();
        }
    }

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::condition_variable m_prepared;
    std::deque<std::shared_ptr<detail::BackgroundLoad>> m_queue;
    std::vector<std::thread> m_threads;
    bool m_stopping = false;
};

AssetManager::AssetManager(VirtualFileSystem& files) : m_files(files) {
    // Every file read while an asset loads is one it may come from, even a read that failed, since
    // the file may appear later.
    m_files.set_read_observer([this](std::string_view path) {
        if (!m_loading.empty()) {
            std::vector<std::string>& read = *m_loading.back().second;
            if (std::ranges::find(read, path) == read.end()) {
                read.emplace_back(path);
            }
        }
    });
}

AssetManager::~AssetManager() {
    stop_background_loads();
    m_files.set_read_observer({});
}

core::Error AssetManager::refused(std::string_view path) {
    return core::Error{core::ErrorCode::OutOfMemory,
                       std::format("Not loading '{}': memory is critically low", path)};
}

std::optional<detail::BackgroundHandle> AssetManager::find_background(const Key& key) const {
    for (const std::shared_ptr<detail::BackgroundLoad>& load : m_background) {
        // One nobody wants any more may have been skipped by its thread, so it isn't taken up.
        if (load->key == key) {
            if (std::shared_ptr<const void> interest = load->interest.lock()) {
                return detail::BackgroundHandle{load, std::move(interest)};
            }
        }
    }
    return std::nullopt;
}

detail::BackgroundHandle
AssetManager::start_background(std::shared_ptr<detail::BackgroundLoad> load) {
    detail::BackgroundHandle handle{load, std::make_shared<const char>('\0')};
    load->interest = handle.interest;
    if (m_thread_count > 0) {
        if (m_threads == nullptr) {
            m_threads = std::make_unique<LoadingThreads>(m_thread_count);
        }
        m_threads->add(load);
    }
    m_background.push_back(std::move(load));
    return handle;
}

void AssetManager::drop_unwanted() {
    std::erase_if(m_background, [](const std::shared_ptr<detail::BackgroundLoad>& load) {
        // A thread may still be preparing one that isn't prepared.
        return load->done || (load->interest.expired() && load->prepared);
    });
}

void AssetManager::update(double seconds) {
    m_seconds_left = seconds;
    if (m_background.empty()) {
        return;
    }
    DREAM_PROFILE_ZONE("Background loads");
    const core::TimePoint start = core::now();
    const auto time_left = [&] {
        m_seconds_left = seconds - std::chrono::duration<double>(core::now() - start).count();
        return m_seconds_left > 0.0;
    };
    // By index, since ending one can start another.
    for (std::size_t index = 0; index < m_background.size(); ++index) {
        const std::shared_ptr<detail::BackgroundLoad> load = m_background[index];
        if (!load->prepared && m_threads == nullptr) {
            if (!load->interest.expired()) {
                load->prepare();
            }
            load->prepared = true;
        }
        if (!load->prepared || load->interest.expired()) {
            continue;
        }
        while (!load->done) {
            load->done = load->finish();
            if (!time_left()) {
                drop_unwanted();
                return;
            }
        }
    }
    drop_unwanted();
}

void AssetManager::finish_background_loads() {
    while (!m_background.empty()) {
        if (m_threads != nullptr) {
            m_threads->wait_for(*m_background.front());
        }
        constexpr double k_all_of_it = 3600.0;
        update(k_all_of_it);
    }
    m_seconds_left = 0.0;
}

void AssetManager::stop_background_loads() {
    m_threads.reset();
    for (const std::shared_ptr<detail::BackgroundLoad>& load : m_background) {
        load->done = true;
        load->error = core::Error{core::ErrorCode::Unknown,
                                  std::format("Loading '{}' was called off", load->key.path)};
        // A game may keep its handle for longer than what the loaders use exists.
        load->prepare = {};
        load->finish = {};
    }
    m_background.clear();
}

std::shared_ptr<void> AssetManager::find_cached(const Key& key) const {
    const auto entry = m_cache.find(key);
    return entry == m_cache.end() ? nullptr : entry->second.slot.lock();
}

bool AssetManager::begin_loading(const Key& key, std::vector<std::string>& files) {
    if (std::ranges::any_of(m_loading, [&](const auto& loading) { return loading.first == key; })) {
        return false;
    }
    m_loading.emplace_back(key, &files);
    return true;
}

void AssetManager::end_loading() {
    m_loading.pop_back();
}

void AssetManager::store(Key key, const std::shared_ptr<void>& slot, std::vector<std::string> files,
                         std::function<core::Result<void>()> reload) {
    std::erase_if(m_cache, [](const auto& entry) { return entry.second.slot.expired(); });
    m_cache.insert_or_assign(key, Entry{slot, {}, std::move(reload)});
    set_files(key, std::move(files));
}

void AssetManager::set_files(const Key& key, std::vector<std::string> files) {
    const auto entry = m_cache.find(key);
    if (entry == m_cache.end()) {
        return;
    }
    entry->second.files.clear();
    for (std::string& file : files) {
        const std::optional<std::int64_t> version = m_files.version(file);
        entry->second.files.emplace_back(std::move(file), version);
    }
}

std::vector<std::string> AssetManager::reload_changed() {
    std::erase_if(m_cache, [](const auto& entry) { return entry.second.slot.expired(); });

    // Found first and reloaded after, since reloading can load other assets into the cache.
    std::vector<Key> changed;
    for (const auto& [key, entry] : m_cache) {
        const bool any_changed = std::ranges::any_of(entry.files, [&](const auto& file) {
            return file.second.has_value() && m_files.version(file.first) != file.second;
        });
        if (any_changed) {
            changed.push_back(key);
        }
    }

    std::vector<std::string> reloaded;
    for (const Key& key : changed) {
        const auto entry = m_cache.find(key);
        if (entry == m_cache.end()) {
            continue;
        }
        // Copied, since the reload replaces the entry's files.
        const std::function<core::Result<void>()> reload = entry->second.reload;
        if (const core::Result<void> result = reload(); result.has_value()) {
            DREAM_LOG_INFO("Reloaded '{}'", key.path);
            reloaded.push_back(key.path);
        } else {
            DREAM_LOG_ERROR("Could not reload '{}', so the last version stays: {}", key.path,
                            result.error().message);
            // Not tried again until a file changes once more.
            set_files(key, [&] {
                std::vector<std::string> files;
                for (const auto& file : entry->second.files) {
                    files.push_back(file.first);
                }
                return files;
            }());
        }
    }
    return reloaded;
}

} // namespace dream::runtime
