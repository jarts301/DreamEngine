// Knows of no walls, so everyone walks straight to where they are going, such as in an open field.

#include "dream/core/math/vector.h"
#include "dream/core/module_registry.h"
#include "dream/navigation/navigation.h"

#include <cmath>
#include <memory>

namespace dream::modules {
namespace {

using namespace navigation;
using core::Vec3;

class NullNavigation final : public Navigation {
public:
    [[nodiscard]] core::Result<void> set_kinds(std::span<const WalkerKind> kinds) override {
        return validate(kinds);
    }

    PieceHandle add_piece(Surface /*surface*/) override {
        return PieceHandle{.index = m_next++, .generation = 1};
    }
    void remove_piece(PieceHandle /*piece*/) override {}

    void update() override {}
    void finish() override {}
    [[nodiscard]] std::uint64_t version() const override {
        return 1;
    }

    [[nodiscard]] std::optional<Vec3> nearest(std::uint32_t /*kind*/, Vec3 point,
                                              float /*reach*/) const override {
        return point;
    }

    Found find_path(std::uint32_t /*kind*/, Vec3 /*from*/, Vec3 to,
                    std::vector<Vec3>& corners) const override {
        corners = {to};
        return Found::Whole;
    }

    [[nodiscard]] std::optional<Vec3> random_place(std::uint32_t /*kind*/, Vec3 around,
                                                   float radius,
                                                   std::uint32_t seed) const override {
        // Each a golden angle on from the last, which spreads them evenly.
        const float angle = static_cast<float>(seed % 1024) * 2.399963f;
        const float out = radius * (0.5f + 0.5f * static_cast<float>(seed % 7) / 6.0f);
        return around + Vec3{std::cos(angle) * out, 0.0f, std::sin(angle) * out};
    }

private:
    std::uint32_t m_next = 0;
};

core::Result<std::unique_ptr<Navigation>> create(const core::Config& /*config*/) {
    return std::unique_ptr<Navigation>{std::make_unique<NullNavigation>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_navigation_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<Navigation>{.name = "null", .create = &create});
}

} // namespace dream::modules
