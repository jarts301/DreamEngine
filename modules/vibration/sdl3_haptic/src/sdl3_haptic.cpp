// An Android phone's own vibrator, through SDL3 (zlib license) and its Java side, which the sdl3
// platform module brings (ADR 0155). Elsewhere it finds none and doesn't start, so the next module
// listed, usually `null`, is used.

#include "dream/core/module_registry.h"
#include "dream/vibration/vibration.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace dream::modules {
namespace {

using namespace vibration;

// SDL's name for the phone's vibrator. What else it lists are controllers, wheels and mice, which
// aren't the device itself.
constexpr std::string_view k_phone = "VIBRATOR_SERVICE";

class SdlVibration final : public Vibration {
public:
    // Takes over the haptic subsystem's initialization and `phone`.
    explicit SdlVibration(SDL_Haptic* phone) : m_phone(phone) {}

    SdlVibration(const SdlVibration&) = delete;
    SdlVibration& operator=(const SdlVibration&) = delete;

    ~SdlVibration() override {
        SDL_CloseHaptic(m_phone);
        SDL_QuitSubSystem(SDL_INIT_HAPTIC);
    }

    bool available() const override {
        return true;
    }

    bool vibrate(float strength, std::uint32_t milliseconds) override {
        // SDL's Java side takes a strength of 0 as a stop, and Android refuses a length of 0.
        const float wanted = milliseconds == 0 ? 0.0f : std::clamp(strength, 0.0f, 1.0f);
        return SDL_PlayHapticRumble(m_phone, wanted, std::clamp(milliseconds, 1u, 10'000u));
    }

private:
    SDL_Haptic* m_phone;
};

SDL_Haptic* open_phone() {
    int count = 0;
    SDL_HapticID* const ids = SDL_GetHaptics(&count);
    SDL_Haptic* phone = nullptr;
    for (int index = 0; ids != nullptr && index < count && phone == nullptr; ++index) {
        const char* const name = SDL_GetHapticNameForID(ids[index]);
        if (name != nullptr && name == k_phone) {
            phone = SDL_OpenHaptic(ids[index]);
        }
    }
    SDL_free(ids);
    return phone;
}

core::Result<std::unique_ptr<Vibration>> create(const core::Config& /*config*/) {
    if (!SDL_InitSubSystem(SDL_INIT_HAPTIC)) {
        return core::Error{core::ErrorCode::Unknown,
                           std::string("Could not start SDL's haptics: ") + SDL_GetError()};
    }
    SDL_Haptic* const phone = open_phone();
    if (phone == nullptr) {
        SDL_QuitSubSystem(SDL_INIT_HAPTIC);
        return core::Error{core::ErrorCode::NotFound, "This device has no vibrator"};
    }
    if (!SDL_InitHapticRumble(phone)) {
        const std::string problem = SDL_GetError();
        SDL_CloseHaptic(phone);
        SDL_QuitSubSystem(SDL_INIT_HAPTIC);
        return core::Error{core::ErrorCode::Unknown, "Could not use the vibrator: " + problem};
    }
    return std::unique_ptr<Vibration>{std::make_unique<SdlVibration>(phone)};
}

} // namespace

[[nodiscard]] core::Result<void> register_vibration_sdl3_haptic(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<Vibration>{.name = "sdl3_haptic", .create = &create});
}

} // namespace dream::modules
