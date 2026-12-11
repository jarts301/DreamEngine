// Saves kept in memory for the run only (ADR 0097), for demos and kiosks that start afresh every
// time, and for tests.

#include "dream/core/module_registry.h"
#include "dream/save_storage/save_storage.h"

#include <chrono>
#include <format>
#include <map>
#include <memory>
#include <string>

namespace dream::modules {
namespace {

using namespace save_storage;

class NullStorage final : public SaveStorage {
public:
    core::Result<void> start(const core::UserFiles& /*files*/) override {
        return {};
    }

    core::Result<void> write(std::string_view slot, std::uint32_t version, std::string_view data,
                             std::string_view description) override {
        if (version == 0) {
            return core::Error{core::ErrorCode::InvalidArgument, "Save versions start at 1"};
        }
        const auto now = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch());
        m_saves[std::string(slot)] = Save{.info = SaveInfo{.version = version,
                                                           .description = std::string(description),
                                                           .saved_at = now.count()},
                                          .data = std::string(data)};
        return {};
    }

    core::Result<Save> read(std::string_view slot) const override {
        const auto found = m_saves.find(slot);
        if (found == m_saves.end()) {
            return core::Error{core::ErrorCode::NotFound,
                               std::format("Nothing is saved in '{}'", slot)};
        }
        return found->second;
    }

    core::Result<void> remove(std::string_view slot) override {
        if (const auto found = m_saves.find(slot); found != m_saves.end()) {
            m_saves.erase(found);
        }
        return {};
    }

private:
    std::map<std::string, Save, std::less<>> m_saves;
};

core::Result<std::unique_ptr<SaveStorage>> create(const core::Config& /*config*/) {
    return std::unique_ptr<SaveStorage>{std::make_unique<NullStorage>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_save_storage_null(core::ModuleRegistry& registry) {
    return registry.add(core::ModuleDescriptor<SaveStorage>{.name = "null", .create = &create});
}

} // namespace dream::modules
