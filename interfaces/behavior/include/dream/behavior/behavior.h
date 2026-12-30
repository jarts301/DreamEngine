#pragma once

#include "dream/core/config.h"
#include "dream/core/handle.h"
#include "dream/core/result.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace dream::behavior {

// Decides what an enemy, or anyone the player doesn't move, does next (ADR 0179): it chooses among
// actions that the game carries out, such as going somewhere or attacking, by values that the game
// sets, such as whether it sees the player. How it is described is the module's own.

struct PlanTag;
struct MindTag;
// What a file describes, such as how a guard behaves.
using PlanHandle = core::Handle<PlanTag>;
// One who follows a plan.
using MindHandle = core::Handle<MindTag>;

enum class Status : std::uint8_t { Running, Done, Failed };

// Something to do, with the settings the plan gives it.
struct Action {
    std::string name;
    std::vector<std::pair<std::string, core::ConfigValue>> settings;
    // Tells it from others of the same name in the plan, such as to keep how far each has got.
    std::uint32_t id = 0;

    [[nodiscard]] const core::ConfigValue* setting(std::string_view key) const {
        for (const auto& [name_of, value] : settings) {
            if (name_of == key) {
                return &value;
            }
        }
        return nullptr;
    }
    [[nodiscard]] float number(std::string_view key, float fallback) const {
        const core::ConfigValue* const value = setting(key);
        if (value == nullptr) {
            return fallback;
        }
        if (const auto* real = std::get_if<double>(value)) {
            return static_cast<float>(*real);
        }
        const auto* whole = std::get_if<std::int64_t>(value);
        return whole != nullptr ? static_cast<float>(*whole) : fallback;
    }
    // Valid as long as the action.
    [[nodiscard]] std::string_view text(std::string_view key,
                                        std::string_view fallback = {}) const {
        const core::ConfigValue* const value = setting(key);
        const auto* text = value != nullptr ? std::get_if<std::string>(value) : nullptr;
        return text != nullptr ? std::string_view(*text) : fallback;
    }
    [[nodiscard]] bool flag(std::string_view key, bool fallback) const {
        const core::ConfigValue* const value = setting(key);
        const auto* flag = value != nullptr ? std::get_if<bool>(value) : nullptr;
        return flag != nullptr ? *flag : fallback;
    }
};

// Who carries the actions out.
class Actor {
public:
    virtual ~Actor() = default;

    // Called in each update while the action goes on, `begins` in the first of them.
    [[nodiscard]] virtual Status act(const Action& action, bool begins, float seconds) = 0;
    // It was cut short, by something more important or by the plan. Not called for one that ended.
    virtual void stop(const Action& action) = 0;
};

class Behaviors {
public:
    static constexpr std::string_view k_module_interface = "behavior";

    virtual ~Behaviors() = default;

    // From a file's text. Fails on a mistake in it, saying where.
    [[nodiscard]] virtual core::Result<PlanHandle> create_plan(std::string_view text) = 0;
    // Every action it may ask for, such as to check that the game knows them all.
    [[nodiscard]] virtual std::span<const Action> actions(PlanHandle plan) const = 0;

    // `seed` is for what the plan leaves to chance, so that two don't do the same.
    [[nodiscard]] virtual core::Result<MindHandle> create_mind(PlanHandle plan,
                                                               std::uint32_t seed) = 0;

    // A plan outlives its minds. Neither calls Actor::stop.
    virtual void destroy_plan(PlanHandle plan) = 0;
    virtual void destroy_mind(MindHandle mind) = 0;

    // A number, or a flag, which is on unless 0. False if the plan has none with that name.
    virtual bool set(MindHandle mind, std::string_view name, float value) = 0;

    // Moves on by `seconds`, carrying out what it decides. The actor must not call this module.
    virtual void update(MindHandle mind, float seconds, Actor& actor) = 0;
    // Cuts short whatever goes on, and begins again at the next update.
    virtual void reset(MindHandle mind, Actor& actor) = 0;

    // What it is doing, from the plan's own names, such as "hunt > chase", to show while a game is
    // made.
    [[nodiscard]] virtual std::string describe(MindHandle mind) const = 0;
};

} // namespace dream::behavior
