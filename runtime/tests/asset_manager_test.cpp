#include "dream/runtime/asset_manager.h"
#include "dream/runtime/hot_reload.h"

#include "fake_platform.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <format>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <string>
#include <thread>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using dream::runtime::tests::FakePlatform;
using dream::runtime::tests::FakeState;

namespace {

struct TextAsset {
    std::string text;
};

// A different asset type that reads the same files.
struct LengthAsset {
    std::size_t length = 0;
};

// Depends on the TextAsset named by its own file's contents.
struct LinkAsset {
    AssetRef<TextAsset> target;
};

// Depends on itself through the LinkLoop named by its file.
struct LinkLoop {
    int unused = 0;
};

std::vector<std::byte> bytes(std::string_view text) {
    const auto view = std::as_bytes(std::span(text));
    return {view.begin(), view.end()};
}

std::string read_text(AssetLoadContext& context, core::Error& error, bool& ok) {
    auto file = context.files.read(context.path);
    ok = file.has_value();
    if (!ok) {
        error = file.error();
        return {};
    }
    return std::string(reinterpret_cast<const char*>(file.value().data()), file.value().size());
}

struct Fixture {
    FakeState state;
    FakePlatform platform{state};
    VirtualFileSystem files{platform};
    AssetManager assets{files};
    int text_loads = 0;

    Fixture() {
        assets.register_loader<TextAsset>(
            [this](AssetLoadContext& context) -> core::Result<TextAsset> {
                ++text_loads;
                core::Error error;
                bool ok = false;
                std::string text = read_text(context, error, ok);
                if (!ok) {
                    return error;
                }
                return TextAsset{std::move(text)};
            });
    }
};

} // namespace

TEST_CASE_FIXTURE(Fixture, "AssetManager loads through the registered loader") {
    state.assets["a.txt"] = bytes("hello");

    const auto asset = assets.load<TextAsset>("assets:/a.txt");

    REQUIRE(asset.has_value());
    CHECK(asset.value()->text == "hello");
}

TEST_CASE_FIXTURE(Fixture, "AssetManager shares one copy while it is in use") {
    state.assets["a.txt"] = bytes("hello");

    const auto first = assets.load<TextAsset>("assets:/a.txt");
    const auto second = assets.load<TextAsset>("assets:/a.txt");

    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    CHECK(first.value().get() == second.value().get());
    CHECK(text_loads == 1);
}

TEST_CASE_FIXTURE(Fixture, "AssetManager frees an asset nobody is using and can load it again") {
    state.assets["a.txt"] = bytes("hello");

    {
        const auto asset = assets.load<TextAsset>("assets:/a.txt");
        REQUIRE(asset.has_value());
        CHECK(assets.is_loaded<TextAsset>("assets:/a.txt"));
    }
    CHECK_FALSE(assets.is_loaded<TextAsset>("assets:/a.txt"));

    const auto reloaded = assets.load<TextAsset>("assets:/a.txt");
    REQUIRE(reloaded.has_value());
    CHECK(text_loads == 2);
}

TEST_CASE_FIXTURE(Fixture, "AssetManager reports a failed load and retries it next time") {
    const auto missing = assets.load<TextAsset>("assets:/late.txt");
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().code == core::ErrorCode::NotFound);
    CHECK(missing.error().message.find("late.txt") != std::string::npos);

    state.assets["late.txt"] = bytes("here now");
    CHECK(assets.load<TextAsset>("assets:/late.txt").has_value());
}

TEST_CASE_FIXTURE(Fixture, "AssetManager needs a loader for the type") {
    const auto asset = assets.load<LengthAsset>("assets:/a.txt");
    REQUIRE_FALSE(asset.has_value());
    CHECK(asset.error().code == core::ErrorCode::InvalidArgument);
}

TEST_CASE_FIXTURE(Fixture, "AssetManager keeps different types of one file apart") {
    state.assets["a.txt"] = bytes("hello");
    assets.register_loader<LengthAsset>(
        [](AssetLoadContext& context) -> core::Result<LengthAsset> {
            const auto file = context.files.read(context.path);
            if (!file.has_value()) {
                return file.error();
            }
            return LengthAsset{file.value().size()};
        });

    const auto text = assets.load<TextAsset>("assets:/a.txt");
    const auto length = assets.load<LengthAsset>("assets:/a.txt");

    REQUIRE(text.has_value());
    REQUIRE(length.has_value());
    CHECK(text.value()->text == "hello");
    CHECK(length.value()->length == 5);
}

TEST_CASE_FIXTURE(Fixture, "AssetManager lets one asset load another and keep it alive") {
    state.assets["link"] = bytes("assets:/target.txt");
    state.assets["target.txt"] = bytes("the target");
    assets.register_loader<LinkAsset>([](AssetLoadContext& context) -> core::Result<LinkAsset> {
        core::Error error;
        bool ok = false;
        const std::string target = read_text(context, error, ok);
        if (!ok) {
            return error;
        }
        auto loaded = context.assets.load<TextAsset>(target);
        if (!loaded.has_value()) {
            return loaded.error();
        }
        return LinkAsset{loaded.value()};
    });

    const auto link = assets.load<LinkAsset>("assets:/link");

    REQUIRE(link.has_value());
    CHECK(link.value()->target->text == "the target");
    CHECK(assets.is_loaded<TextAsset>("assets:/target.txt"));
}

TEST_CASE_FIXTURE(Fixture, "AssetManager stops an asset that depends on itself") {
    state.assets["a"] = bytes("assets:/b");
    state.assets["b"] = bytes("assets:/a");
    assets.register_loader<LinkLoop>([](AssetLoadContext& context) -> core::Result<LinkLoop> {
        core::Error error;
        bool ok = false;
        const std::string next = read_text(context, error, ok);
        if (!ok) {
            return error;
        }
        const auto loaded = context.assets.load<LinkLoop>(next);
        if (!loaded.has_value()) {
            return loaded.error();
        }
        return LinkLoop{};
    });

    const auto looped = assets.load<LinkLoop>("assets:/a");

    REQUIRE_FALSE(looped.has_value());
    CHECK(looped.error().message.find("depends on itself") != std::string::npos);

    // The failure leaves no trace, so an unrelated load still works.
    state.assets["ok.txt"] = bytes("fine");
    CHECK(assets.load<TextAsset>("assets:/ok.txt").has_value());
}

TEST_CASE_FIXTURE(Fixture, "AssetManager rejects unsafe paths through the file system") {
    const auto asset = assets.load<TextAsset>("assets:/../secret");
    REQUIRE_FALSE(asset.has_value());
    CHECK(asset.error().code == core::ErrorCode::InvalidArgument);
}

TEST_CASE_FIXTURE(Fixture, "AssetManager reloads an asset whose file changed, for every reference") {
    state.reports_versions = true;
    state.assets["a.txt"] = bytes("first");
    const AssetRef<TextAsset> one = assets.load<TextAsset>("assets:/a.txt").value();
    const AssetRef<TextAsset> two = assets.load<TextAsset>("assets:/a.txt").value();
    CHECK(assets.reload_changed().empty());
    CHECK(text_loads == 1);

    state.assets["a.txt"] = bytes("second");
    state.asset_versions["a.txt"] = 2;
    CHECK(assets.reload_changed() == std::vector<std::string>{"assets:/a.txt"});
    CHECK(text_loads == 2);
    CHECK(one->text == "second");
    CHECK(two->text == "second");
    CHECK(one.version() == 1);
    CHECK(one == two);
    // Once is enough.
    CHECK(assets.reload_changed().empty());

    SUBCASE("a failed reload keeps the last version, until the file changes again") {
        state.assets["a.txt"] = bytes("third");
        state.asset_versions["a.txt"] = 3;
        assets.register_loader<TextAsset>([](AssetLoadContext&) -> core::Result<TextAsset> {
            return core::Error{core::ErrorCode::ParseError, "broken"};
        });
        CHECK(assets.reload_changed().empty());
        CHECK(one->text == "second");
        CHECK(one.version() == 1);
        CHECK(assets.reload_changed().empty());
    }
}

TEST_CASE_FIXTURE(Fixture, "AssetManager doesn't reload assets nobody uses, or that can't change") {
    state.assets["a.txt"] = bytes("first");
    SUBCASE("released") {
        state.reports_versions = true;
        { const auto released = assets.load<TextAsset>("assets:/a.txt"); }
        state.asset_versions["a.txt"] = 2;
        CHECK(assets.reload_changed().empty());
    }
    SUBCASE("the platform can't tell") {
        const auto kept = assets.load<TextAsset>("assets:/a.txt");
        state.asset_versions["a.txt"] = 2;
        CHECK(assets.reload_changed().empty());
    }
    CHECK(text_loads == 1);
}

TEST_CASE_FIXTURE(Fixture, "AssetManager reloads a dependency, which its users then see") {
    state.reports_versions = true;
    state.assets["link"] = bytes("assets:/target.txt");
    state.assets["target.txt"] = bytes("the target");
    int link_loads = 0;
    assets.register_loader<LinkAsset>(
        [&link_loads](AssetLoadContext& context) -> core::Result<LinkAsset> {
            ++link_loads;
            core::Error error;
            bool ok = false;
            const std::string target = read_text(context, error, ok);
            if (!ok) {
                return error;
            }
            auto loaded = context.assets.load<TextAsset>(target);
            if (!loaded.has_value()) {
                return loaded.error();
            }
            return LinkAsset{loaded.value()};
        });
    const AssetRef<LinkAsset> link = assets.load<LinkAsset>("assets:/link").value();

    // The target's file belongs to the target, not to the link that loaded it.
    state.assets["target.txt"] = bytes("changed");
    state.asset_versions["target.txt"] = 2;
    CHECK(assets.reload_changed() == std::vector<std::string>{"assets:/target.txt"});
    CHECK(link_loads == 1);
    CHECK(link->target->text == "changed");
}

TEST_CASE_FIXTURE(Fixture, "AssetManager watches files an asset looked for but didn't find") {
    state.reports_versions = true;
    state.assets["plain.txt"] = bytes("plain");
    // Prefers a cooked file, as model textures do.
    assets.register_loader<LengthAsset>([](AssetLoadContext& context) -> core::Result<LengthAsset> {
        auto file = context.files.read("assets:/cooked.txt");
        if (!file.has_value()) {
            file = context.files.read("assets:/plain.txt");
        }
        if (!file.has_value()) {
            return file.error();
        }
        return LengthAsset{file.value().size()};
    });
    const AssetRef<LengthAsset> asset = assets.load<LengthAsset>("assets:/thing").value();
    CHECK(asset->length == 5);

    state.assets["cooked.txt"] = bytes("cooked!");
    CHECK(assets.reload_changed() == std::vector<std::string>{"assets:/thing"});
    CHECK(asset->length == 7);
}

TEST_CASE("Hot reload settings come from [hot_reload]") {
    const core::Config on =
        core::Config::parse("[hot_reload]\nenabled = true\ninterval_ms = 250\n").value();
    const core::Result<HotReloadSettings> settings = HotReloadSettings::from_config(on);
    REQUIRE(settings.has_value());
    CHECK(settings.value().enabled);
    CHECK(settings.value().interval_ms == 250);

    const core::Config off = core::Config::parse("[hot_reload]\nenabled = false\n").value();
    CHECK_FALSE(HotReloadSettings::from_config(off).value().enabled);
    CHECK(HotReloadSettings::from_config(off).value().interval_ms == 500);

    const core::Config bad = core::Config::parse("[hot_reload]\ninterval_ms = 10\n").value();
    CHECK_FALSE(HotReloadSettings::from_config(bad).has_value());
}

namespace {

// Prepares on a loading thread, and finishes in as many steps as the file has letters.
struct SlowAsset {
    std::string text;
    std::thread::id prepared_on;
};

struct BackgroundFixture : Fixture {
    std::atomic<int> prepared = 0;
    int steps = 0;

    BackgroundFixture() {
        state.assets["a.txt"] = bytes("abc");
        state.assets["b.txt"] = bytes("de");
        assets.register_background_loader<SlowAsset>(
            [this](AssetPrepareContext& context) -> core::Result<AssetFinisher<SlowAsset>> {
                const auto file = context.files.read(context.path);
                if (!file.has_value()) {
                    return file.error();
                }
                ++prepared;
                const std::string text(reinterpret_cast<const char*>(file.value().data()),
                                       file.value().size());
                return AssetFinisher<SlowAsset>(
                    [this, text, thread = std::this_thread::get_id(), left = text.size()](
                        AssetLoadContext&) mutable -> core::Result<std::optional<SlowAsset>> {
                        ++steps;
                        if (--left > 0) {
                            return std::optional<SlowAsset>();
                        }
                        return std::optional<SlowAsset>(SlowAsset{text, thread});
                    });
            });
    }
};

} // namespace

TEST_CASE_FIXTURE(BackgroundFixture,
                  "A background load prepares on its thread and ends in update") {
    const auto pending = assets.load_in_background<SlowAsset>("assets:/a.txt");
    CHECK_FALSE(pending.done());
    CHECK_FALSE(pending.result().has_value());
    // A second one joins it.
    const auto same = assets.load_in_background<SlowAsset>("assets:/a.txt");
    CHECK(assets.background_count() == 1);

    assets.finish_background_loads();

    REQUIRE(pending.done());
    REQUIRE(pending.result().has_value());
    CHECK(pending.result().value()->text == "abc");
    CHECK(pending.result().value()->prepared_on != std::this_thread::get_id());
    CHECK(same.result().value() == pending.result().value());
    CHECK(prepared == 1);
    CHECK(steps == 3);
    CHECK(assets.background_count() == 0);
    // In memory now, so load() finds it and another background load is over at once.
    CHECK(assets.load<SlowAsset>("assets:/a.txt").value() == pending.result().value());
    CHECK(assets.load_in_background<SlowAsset>("assets:/a.txt").done());
    CHECK(prepared == 1);
}

TEST_CASE_FIXTURE(BackgroundFixture, "Without loading threads, update prepares") {
    assets.set_loading_threads(0);
    const auto pending = assets.load_in_background<SlowAsset>("assets:/b.txt");
    for (int frame = 0; frame < 10 && !pending.done(); ++frame) {
        CHECK(steps == frame);
        assets.update(0.0);
    }
    REQUIRE(pending.result().has_value());
    CHECK(pending.result().value()->prepared_on == std::this_thread::get_id());
}

TEST_CASE_FIXTURE(BackgroundFixture, "load runs a background loader at once") {
    const auto asset = assets.load<SlowAsset>("assets:/a.txt");
    REQUIRE(asset.has_value());
    CHECK(asset.value()->text == "abc");
    CHECK(steps == 3);
}

TEST_CASE_FIXTURE(BackgroundFixture, "load doesn't wait for the same asset on its way") {
    const auto pending = assets.load_in_background<SlowAsset>("assets:/a.txt");
    const auto asset = assets.load<SlowAsset>("assets:/a.txt");
    REQUIRE(asset.has_value());
    assets.finish_background_loads();
    CHECK(pending.result().value() == asset.value());
}

TEST_CASE_FIXTURE(BackgroundFixture, "A background load that fails says why") {
    const auto pending = assets.load_in_background<SlowAsset>("assets:/missing.txt");
    assets.finish_background_loads();
    REQUIRE(pending.done());
    REQUIRE_FALSE(pending.result().has_value());
    CHECK(pending.result().error().code == core::ErrorCode::NotFound);
    CHECK(pending.result().error().message.starts_with("Could not load 'assets:/missing.txt': "));
}

TEST_CASE_FIXTURE(BackgroundFixture, "Letting go of a background load calls it off") {
    {
        const auto pending = assets.load_in_background<SlowAsset>("assets:/a.txt");
    }
    assets.finish_background_loads();
    CHECK(steps == 0);
    CHECK(assets.background_count() == 0);
    CHECK_FALSE(assets.is_loaded<SlowAsset>("assets:/a.txt"));
}

TEST_CASE_FIXTURE(BackgroundFixture, "Stopping ends the threads, and loads can start again") {
    const auto pending = assets.load_in_background<SlowAsset>("assets:/a.txt");
    assets.stop_background_loads();
    CHECK(assets.background_count() == 0);
    REQUIRE(pending.done());
    CHECK_FALSE(pending.result().has_value());

    const auto again = assets.load_in_background<SlowAsset>("assets:/a.txt");
    assets.finish_background_loads();
    CHECK(again.result().has_value());
}

TEST_CASE_FIXTURE(BackgroundFixture, "A type without a background loader loads at once") {
    const auto pending = assets.load_in_background<TextAsset>("assets:/a.txt");
    REQUIRE(pending.done());
    CHECK(pending.result().value()->text == "abc");
}

TEST_CASE_FIXTURE(BackgroundFixture, "A background asset reloads when its file changes") {
    state.reports_versions = true;
    const auto pending = assets.load_in_background<SlowAsset>("assets:/a.txt");
    assets.finish_background_loads();
    const AssetRef<SlowAsset> asset = pending.result().value();
    CHECK(assets.reload_changed().empty());

    state.assets["a.txt"] = bytes("new");
    state.asset_versions["a.txt"] = 2;
    CHECK(assets.reload_changed().size() == 1);
    CHECK(asset->text == "new");
}

TEST_CASE_FIXTURE(BackgroundFixture, "While collecting, load starts what is missing and fails") {
    AssetCollection collection;
    assets.set_collecting(&collection);
    CHECK_FALSE(assets.load<SlowAsset>("assets:/a.txt").has_value());
    CHECK_FALSE(assets.load<SlowAsset>("assets:/b.txt").has_value());
    CHECK_FALSE(assets.load<SlowAsset>("assets:/a.txt").has_value());
    CHECK(collection.missed() == 3);
    CHECK(assets.background_count() == 2);
    CHECK_FALSE(collection.ready());
    // One that can't load in the background does so at once.
    CHECK(assets.load<TextAsset>("assets:/a.txt").has_value());
    CHECK(collection.missed() == 3);

    assets.finish_background_loads();
    CHECK(collection.ready());
    CHECK(assets.load<SlowAsset>("assets:/a.txt").has_value());
    CHECK(collection.missed() == 3);
    // It keeps what it found until it goes.
    CHECK(assets.is_loaded<SlowAsset>("assets:/b.txt"));
    assets.set_collecting(nullptr);
    collection = {};
    CHECK_FALSE(assets.is_loaded<SlowAsset>("assets:/b.txt"));
}

TEST_CASE_FIXTURE(BackgroundFixture, "An asset that can't load isn't missing but wrong") {
    AssetCollection collection;
    assets.set_collecting(&collection);
    CHECK_FALSE(assets.load<SlowAsset>("assets:/missing.txt").has_value());
    assets.finish_background_loads();
    const auto again = assets.load<SlowAsset>("assets:/missing.txt");
    REQUIRE_FALSE(again.has_value());
    CHECK(again.error().code == core::ErrorCode::NotFound);
    CHECK(collection.missed() == 1);
    assets.set_collecting(nullptr);
}

TEST_CASE_FIXTURE(BackgroundFixture, "Many background loads at once each give their own asset") {
    assets.set_loading_threads(4);
    std::vector<PendingAsset<SlowAsset>> loads;
    for (std::size_t index = 0; index < 200; ++index) {
        const std::string name = std::format("many_{}.txt", index);
        state.assets[name] = bytes(name);
    }
    for (std::size_t index = 0; index < 200; ++index) {
        loads.push_back(
            assets.load_in_background<SlowAsset>(std::format("assets:/many_{}.txt", index)));
    }
    while (assets.background_count() > 0) {
        assets.update(0.001);
    }
    for (std::size_t index = 0; index < 200; ++index) {
        REQUIRE(loads[index].result().has_value());
        CHECK(loads[index].result().value()->text == std::format("many_{}.txt", index));
    }
}
