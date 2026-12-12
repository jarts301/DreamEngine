// A game's own crash_upload module, which only says it was made, for the engine's check that games
// can add modules (ADR 0093), and on Macs and iPhones what its Objective-C++ and Swift say
// (ADR 0106).

#include "dream/core/log.h"
#include "dream/core/module_registry.h"
#include "dream/crash_upload/crash_upload.h"

#include <memory>

#if defined(__APPLE__)
#include "hello_log_apple.h"
#endif

namespace dream::modules {
namespace {

using namespace crash_upload;

class HelloLogUploader final : public CrashUploader {
public:
    bool sends() const override {
        return false;
    }

    core::Result<void> upload(const Report& /*report*/, const Sender& /*send*/) override {
        return {};
    }
};

core::Result<std::unique_ptr<CrashUploader>> create(const core::Config& /*config*/) {
    DREAM_LOG_INFO("The game's own module 'hello_log' is ready");
#if defined(__APPLE__)
    DREAM_LOG_INFO("{}", hello_log_apple_report());
#endif
    return std::unique_ptr<CrashUploader>{std::make_unique<HelloLogUploader>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_crash_upload_hello_log(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<CrashUploader>{.name = "hello_log", .create = &create});
}

} // namespace dream::modules
