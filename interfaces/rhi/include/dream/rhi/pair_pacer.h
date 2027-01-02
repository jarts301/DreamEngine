#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace dream::rhi {

// When a frame's second picture is due (ADR 0204), for the thread of a graphics backend that shows
// them: half of what the last frames took after the first. Not for games.
class PairPacer {
public:
    using Clock = std::chrono::steady_clock;

    // The frame is drawn, and its first picture is about to be shown.
    void drawn(Clock::time_point now = Clock::now()) {
        // Longer than this between two frames is a pause, and no guide to the next one.
        constexpr Clock::duration k_longest = std::chrono::milliseconds(100);
        if (m_drawn.has_value()) {
            // A mean of the last few frames, as single ones vary.
            const Clock::duration took = now - *m_drawn;
            m_period = took > k_longest                      ? Clock::duration::zero()
                       : m_period == Clock::duration::zero() ? took
                                                             : m_period + (took - m_period) / 8;
        }
        m_drawn = now;
    }

    [[nodiscard]] Clock::time_point second_due() const {
        return m_drawn.value_or(Clock::time_point{}) + m_period / 2;
    }

    void wait_for_second() const {
        // What a sleep may take too long by, which is waited for awake.
        constexpr Clock::duration k_late = std::chrono::milliseconds(2);
        const Clock::time_point due = second_due();
        std::this_thread::sleep_until(due - k_late);
        while (Clock::now() < due) {
            std::this_thread::yield();
        }
    }

private:
    std::optional<Clock::time_point> m_drawn;
    Clock::duration m_period{};
};

// The thread that shows the frames of a graphics backend, each in its turn, with what each needs in
// `Frame` (ADR 0204). Not for games.
template <class Frame> class PairPresenter {
public:
    // Shows one frame, on this thread: it tells the pacer when the frame is drawn, and waits with
    // it before the second picture.
    using Show = std::function<void(const Frame&, PairPacer&)>;

    PairPresenter() = default;
    PairPresenter(const PairPresenter&) = delete;
    PairPresenter& operator=(const PairPresenter&) = delete;
    ~PairPresenter() {
        stop();
    }

    [[nodiscard]] bool running() const {
        return m_thread.joinable();
    }

    void start(Show show) {
        stop();
        m_thread = std::thread([this, show = std::move(show)] { run(show); });
    }

    // Once it has shown all that it was handed.
    void stop() {
        if (!running()) {
            return;
        }
        {
            const std::scoped_lock lock(m_mutex);
            m_stops = true;
        }
        m_changed.notify_all();
        m_thread.join();
        m_stops = false;
    }

    // Returns how many it was handed so far, for wait_shown.
    std::uint64_t hand(Frame frame) {
        std::uint64_t handed = 0;
        {
            const std::scoped_lock lock(m_mutex);
            m_to_show.push_back(std::move(frame));
            handed = ++m_handed;
        }
        m_changed.notify_all();
        return handed;
    }

    void wait_shown(std::uint64_t frames) {
        std::unique_lock lock(m_mutex);
        m_changed.wait(lock, [&] { return m_shown >= frames; });
    }

    void wait_all_shown() {
        std::unique_lock lock(m_mutex);
        m_changed.wait(lock, [&] { return m_shown >= m_handed; });
    }

private:
    void run(const Show& show) {
        PairPacer pacer;
        for (;;) {
            std::unique_lock lock(m_mutex);
            m_changed.wait(lock, [this] { return m_stops || !m_to_show.empty(); });
            if (m_to_show.empty()) {
                return;
            }
            const Frame frame = std::move(m_to_show.front());
            m_to_show.pop_front();
            lock.unlock();
            show(frame, pacer);
            lock.lock();
            ++m_shown;
            lock.unlock();
            m_changed.notify_all();
        }
    }

    std::thread m_thread;
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::deque<Frame> m_to_show;
    std::uint64_t m_handed = 0;
    std::uint64_t m_shown = 0;
    bool m_stops = false;
};

} // namespace dream::rhi
