#include "dream/runtime/cinematics.h"

#include "dream/dialogue/dialogue.h"
#include "dream/runtime/app.h"
#include "dream/runtime/audio.h"
#include "dream/runtime/conversation.h"
#include "dream/runtime/faces.h"
#include "dream/runtime/physics_3d.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/world.h"
#include "fake_audio.h"
#include "fake_device.h"
#include "fake_physics.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <ostream> // Needed for doctest to print std::string.
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using core::Vec3;
using doctest::Approx;

namespace {

// A cinematic is the path of one sound, and a test tells it what to do each update.
class FakeCinematics final : public cinematics::Cinematics {
public:
    core::Result<cinematics::CinematicHandle> create_cinematic(std::string_view text) override {
        if (text == "bad") {
            return core::Error{core::ErrorCode::InvalidArgument, "it is bad"};
        }
        sound = {std::string(text)};
        return cinematics::CinematicHandle{.index = ++made, .generation = 1};
    }
    void destroy_cinematic(cinematics::CinematicHandle) override {}
    std::span<const std::string> sounds(cinematics::CinematicHandle) const override {
        return sound;
    }
    float length(cinematics::CinematicHandle) const override {
        return 9.0f;
    }
    void play(cinematics::CinematicHandle) override {
        ++plays;
        playing = true;
        now = 0.0f;
    }
    void stop() override {
        playing = false;
    }
    void update(float seconds, cinematics::Stage& stage) override {
        now += seconds;
        if (next) {
            next(stage);
        }
    }
    void skip(cinematics::Stage& stage) override {
        ++skips;
        update(0.0f, stage);
    }
    bool is_playing() const override {
        return playing;
    }
    float time() const override {
        return now;
    }

    std::uint32_t made = 0;
    int plays = 0;
    int skips = 0;
    bool playing = false;
    float now = 0.0f;
    std::vector<std::string> sound;
    std::function<void(cinematics::Stage&)> next;
};

// Three lines, and then two answers, of which each has a line of its own.
class FakeDialogue final : public dialogue::Dialogue {
public:
    std::string_view file_extension() const override {
        return "made";
    }
    core::Result<dialogue::StoryHandle> create_story(std::span<const std::byte>) override {
        return dialogue::StoryHandle{.index = 0, .generation = 1};
    }
    void destroy_story(dialogue::StoryHandle) override {}
    void set_function(dialogue::StoryHandle, std::string_view, dialogue::Function) override {}
    core::Result<void> start(dialogue::StoryHandle, std::string_view) override {
        said = 0;
        answered = false;
        return {};
    }
    core::Result<std::optional<dialogue::Line>> next(dialogue::StoryHandle) override {
        return std::optional(dialogue::Line{.text = std::to_string(++said), .tags = {}});
    }
    bool goes_on(dialogue::StoryHandle) const override {
        return said < 3;
    }
    std::span<const dialogue::Line> choices(dialogue::StoryHandle) const override {
        return said == 3 ? answers : std::span<const dialogue::Line>{};
    }
    core::Result<void> choose(dialogue::StoryHandle, std::size_t) override {
        answered = true;
        return {};
    }
    std::optional<dialogue::Value> variable(dialogue::StoryHandle,
                                            std::string_view) const override {
        return std::nullopt;
    }
    core::Result<void> set_variable(dialogue::StoryHandle, std::string_view,
                                    const dialogue::Value&) override {
        return {};
    }
    core::Result<std::vector<std::byte>> save(dialogue::StoryHandle) const override {
        return std::vector<std::byte>{};
    }
    core::Result<void> load(dialogue::StoryHandle, std::span<const std::byte>) override {
        return {};
    }

    int said = 0;
    bool answered = false;
    std::vector<dialogue::Line> two{{.text = "a", .tags = {}}, {.text = "b", .tags = {}}};
    std::span<const dialogue::Line> answers{two};
};

std::shared_ptr<const ModelAsset> person(rhi::Device& device) {
    ModelData data;
    data.vertices.resize(3);
    data.indices = {0, 1, 2};
    data.materials.emplace_back();
    data.parts.push_back(
        ModelPart{.first_index = 0, .index_count = 3, .material = 0, .bounds = {}, .skin = 0});
    data.skeleton.names = {"hips"};
    data.skeleton.parents = {-1};
    data.skeleton.rest_pose.emplace_back();
    data.skins.push_back(ModelSkin{.joints = {0}, .inverse_bind = std::vector<core::Mat4>(1)});
    data.clips.push_back(ModelClip{.name = "idle", .duration = 2.0f, .tracks = {{}}});
    data.clips.push_back(ModelClip{.name = "wave", .duration = 1.0f, .tracks = {{}}});
    return std::make_shared<const ModelAsset>(create_model_asset(device, data).value());
}

constexpr const char* k_path = "assets:/meeting.cine.toml";

struct Fixture {
    FakeState platform;
    FakeDeviceState device_state;
    FakeAudioState audio_state;
    FakePhysics3DState physics_state;
    core::Config config = core::Config::parse("").value();
    App app{std::make_unique<FakePlatform>(platform), config,
            std::make_unique<FakeDevice>(device_state)};
    Audio audio;
    Conversation talk;
    Physics3D physics;
    World world;
    Entity camera = world.create_entity("camera");
    Entity guard = world.create_entity("guard");
    runtime::Cinematics cinematics;
    FakeCinematics* module = nullptr;

    Fixture() {
        const auto put = [&](const char* path, std::string_view text) {
            const auto bytes = std::as_bytes(std::span(text));
            platform.assets[path] = std::vector<std::byte>(bytes.begin(), bytes.end());
        };
        put("creak.wav", "some sound");
        put("meeting.cine.toml", "assets:/creak.wav");
        put("silent.cine.toml", "assets:/missing.wav");
        put("bad.cine.toml", "bad");
        put("story.made", "story");
        REQUIRE(audio.initialize(app, std::make_unique<FakeAudio>(audio_state)).has_value());
        REQUIRE(talk.initialize(app, nullptr, std::make_unique<FakeDialogue>()).has_value());
        REQUIRE(talk.open("assets:/story.ink").has_value());
        talk.set_options({.letters_per_second = 0.0f});
        auto made = std::make_unique<FakeCinematics>();
        module = made.get();
        REQUIRE(cinematics
                    .initialize(app, {.audio = &audio, .conversation = &talk, .physics = &physics},
                                std::move(made))
                    .has_value());
        registry().emplace<Camera>(camera);
        registry().get<Transform>(camera).position = {0.0f, 2.0f, 8.0f};
        registry().emplace<PointLight>(guard);
    }
    Registry& registry() {
        return world.registry();
    }
    Transform& at(Entity entity) {
        return registry().get<Transform>(entity);
    }
    void play() {
        REQUIRE(cinematics.play(k_path).has_value());
    }
    void update(std::function<void(cinematics::Stage&)> what, float seconds = 0.1f) {
        module->next = std::move(what);
        cinematics.update(world, seconds);
    }
    void end() {
        update([this](cinematics::Stage&) { module->playing = false; });
        CHECK_FALSE(cinematics.is_playing());
    }
};

void check(Vec3 value, Vec3 expected) {
    CHECK(value.x == Approx(expected.x));
    CHECK(value.y == Approx(expected.y));
    CHECK(value.z == Approx(expected.z));
}

Vec3 forward(const Transform& transform) {
    return core::rotate(transform.rotation, {0.0f, 0.0f, -1.0f});
}

} // namespace

TEST_CASE_FIXTURE(Fixture, "A cinematic borrows the camera and gives it back") {
    registry().get<Camera>(camera).target = Vec3{0.0f, 2.0f, 0.0f};
    at(guard).position = {3.0f, 0.0f, 0.0f};
    play();
    CHECK(cinematics.is_playing());
    CHECK(cinematics.length() == 9.0f);
    const cinematics::View view{.position = {0.0f, 1.0f, 4.0f},
                                .follow = "guard",
                                .target = {0.0f, 1.0f, 0.0f},
                                .look_at = "guard",
                                .vertical_fov_degrees = 30.0f};
    update([&](cinematics::Stage& stage) { stage.frame({.view = view}); });
    CHECK(module->now == 0.0f); // The first frame is its first moment.
    check(at(camera).position, {3.0f, 1.0f, 4.0f});
    check(forward(at(camera)), {0.0f, 0.0f, -1.0f});
    CHECK_FALSE(registry().get<Camera>(camera).target.has_value());
    CHECK(registry().get<Camera>(camera).vertical_fov_degrees == 30.0f);

    SUBCASE("as it was") {
        end();
        check(at(camera).position, {0.0f, 2.0f, 8.0f});
        CHECK(registry().get<Camera>(camera).target == Vec3{0.0f, 2.0f, 0.0f});
        CHECK(registry().get<Camera>(camera).vertical_fov_degrees == 60.0f);
    }
    SUBCASE("where the game has moved it since") {
        at(camera).position = {0.0f, 2.0f, 6.0f};
        registry().get<Camera>(camera).target.reset();
        update([&](cinematics::Stage& stage) { stage.frame({.view = view, .share = 0.5f}); });
        check(at(camera).position, {1.5f, 1.5f, 5.0f});
        // Once more, without the game moving it: half of the same, not of what was made of it.
        update([&](cinematics::Stage& stage) { stage.frame({.view = view, .share = 0.5f}); });
        check(at(camera).position, {1.5f, 1.5f, 5.0f});
        end();
        check(at(camera).position, {0.0f, 2.0f, 6.0f});
    }
    SUBCASE("between two shots") {
        update([&](cinematics::Stage& stage) {
            stage.frame({.view = {.position = {1.0f, 0.0f, 0.0f}, .target = {1.0f, 0.0f, -1.0f}},
                         .before = cinematics::View{.position = {},
                                                    .target = {-1.0f, 0.0f, 0.0f},
                                                    .vertical_fov_degrees = 55.0f},
                         .weight = 0.5f});
        });
        check(at(camera).position, {0.5f, 0.0f, 0.0f});
        check(forward(at(camera)), {-std::sqrt(0.5f), 0.0f, -std::sqrt(0.5f)});
        CHECK(registry().get<Camera>(camera).vertical_fov_degrees == Approx(50.0f));
    }
    SUBCASE("when it is stopped") {
        cinematics.stop();
        CHECK(cinematics.is_playing());
        update({});
        CHECK_FALSE(cinematics.is_playing());
        CHECK_FALSE(module->playing);
        check(at(camera).position, {0.0f, 2.0f, 8.0f});
    }
    SUBCASE("and not in another world") {
        World other;
        const Entity its = other.create_entity("camera");
        other.registry().emplace<Camera>(its);
        cinematics.update(other, 0.1f);
        CHECK_FALSE(cinematics.is_playing());
        check(other.registry().get<Transform>(its).position, {});
    }
}

TEST_CASE_FIXTURE(Fixture, "People come from where they are, with their bodies") {
    at(guard).position = {2.0f, 0.0f, 0.0f};
    registry().emplace<Animator>(guard);
    play();
    update([](cinematics::Stage& stage) {
        stage.place("guard", {.position = Vec3{4.0f, 0.0f, 0.0f}, .weight = 0.0f, .begins = true});
        stage.place("nobody", {.position = Vec3{}});
    });
    check(at(guard).position, {2.0f, 0.0f, 0.0f});
    CHECK(registry().get<Animator>(guard).root_motion == RootMotion::Delta);
    update([](cinematics::Stage& stage) {
        stage.place("guard", {.position = Vec3{4.0f, 0.0f, 0.0f},
                              .rotation_degrees = Vec3{0.0f, 90.0f, 0.0f},
                              .weight = 0.5f});
    });
    check(at(guard).position, {3.0f, 0.0f, 0.0f});
    check(core::rotate(at(guard).rotation, {0.0f, 0.0f, 1.0f}),
          {std::sqrt(0.5f), 0.0f, std::sqrt(0.5f)});
    end();
    check(at(guard).position, {3.0f, 0.0f, 0.0f});
    CHECK(registry().get<Animator>(guard).root_motion == RootMotion::Transform);
}

TEST_CASE_FIXTURE(Fixture, "Faces show what a cinematic has them show, until it ends") {
    Face& face = registry().emplace<Face>(guard);
    face.show("frown", 0.5f);
    play();
    update([](cinematics::Stage& stage) {
        stage.face("guard", "smile", 0.2f);
        stage.face("guard", "frown", 1.0f);
        stage.face("camera", "smile", 1.0f); // It has none.
    });
    update([](cinematics::Stage& stage) { stage.face("guard", "smile", 0.8f); });
    CHECK(face.shows.at("smile") == 0.8f);
    CHECK(face.shows.at("frown") == 1.0f);
    end();
    CHECK_FALSE(face.shows.contains("smile"));
    CHECK(face.shows.at("frown") == 0.5f);
}

TEST_CASE_FIXTURE(Fixture, "People play its clips, and then go on as before") {
    registry().emplace<MeshRenderer>(guard, person(*app.device()));
    Animator& animator = registry().emplace<Animator>(guard);
    animator.clip = "idle";
    animator.time = 0.7f;
    bool stays = false;
    const auto wave = [&](cinematics::Stage& stage) {
        stage.clip({.entity = "guard", .clip = "wave", .speed = 0.5f, .stays = stays}, 0.6f);
        stage.clip({.entity = "guard", .clip = "dance"}, 0.0f); // It has none.
    };
    SUBCASE("with a clip") {
        play();
        update(wave);
        update(wave);
        CHECK(animator.clip == "wave");
        CHECK(animator.time == Approx(0.25f)); // Animation adds this frame's own 0.1 s.
        CHECK(animator.speed == 0.5f);
        CHECK_FALSE(animator.loop);
        end();
        CHECK(animator.clip == "idle");
        CHECK(animator.fading_clip == "wave");
        CHECK(animator.time == 0.7f);
        CHECK(animator.loop);
        CHECK(animator.speed == 1.0f);
    }
    SUBCASE("unless it stays") {
        stays = true;
        play();
        update(wave);
        end();
        CHECK(animator.clip == "wave");
    }
    SUBCASE("with a graph") {
        registry().emplace<AnimatorGraph>(guard).set("speed", 2.0f);
        play();
        update(wave);
        CHECK_FALSE(registry().all_of<AnimatorGraph>(guard));
        end();
        REQUIRE(registry().all_of<AnimatorGraph>(guard));
        CHECK(registry().get<AnimatorGraph>(guard).values.at("speed") == 2.0f);
        CHECK(animator.speed == 1.0f);
    }
    SUBCASE("but not when they are gone") {
        play();
        update(wave);
        world.destroy_entity(guard);
        end();
    }
}

TEST_CASE_FIXTURE(Fixture, "Lights, sounds, events and values are carried out") {
    at(guard).position = {1.0f, 0.0f, 0.0f};
    play();
    update([](cinematics::Stage& stage) {
        stage.light("guard", {.intensity = 3.0f, .color = {}});
        stage.light("camera", {.intensity = 3.0f, .color = {}}); // It has none.
        stage.sound({.sound = "assets:/creak.wav", .volume = 0.5f});
        stage.sound({.sound = "assets:/creak.wav", .entity = "guard", .loop = true});
        stage.event("door");
        stage.value("black", 0.25f);
    });
    CHECK(registry().get<PointLight>(guard).intensity == 3.0f);
    CHECK(registry().get<PointLight>(guard).color == Vec3{1.0f, 1.0f, 1.0f});
    REQUIRE(audio_state.voices.size() == 2);
    const auto& first = audio_state.voices.begin()->second;
    CHECK(first.volume == 0.5f);
    CHECK_FALSE(first.position.has_value());
    CHECK(audio_state.voices.rbegin()->second.position == Vec3{1.0f, 0.0f, 0.0f});
    REQUIRE(cinematics.events().size() == 1);
    CHECK(cinematics.events()[0] == "door");
    CHECK(cinematics.value("black") == 0.25f);
    CHECK(cinematics.value("white", 1.0f) == 1.0f);

    SUBCASE("until the end") {
        end();
        CHECK(audio_state.voices.size() == 1); // The one that looped is gone.
        CHECK(cinematics.events().empty());
        CHECK(cinematics.value("black") == 0.0f);
        CHECK(registry().get<PointLight>(guard).intensity == 3.0f);
    }
    SUBCASE("or a skip") {
        cinematics.skip();
        end();
        CHECK(module->skips == 1);
        CHECK(audio_state.voices.empty());
    }
}

TEST_CASE_FIXTURE(Fixture, "A conversation goes on with the cinematic") {
    using cinematics::Until;
    play();
    bool went = false;
    bool waits = false;
    const auto go = [&](std::string_view place, Until until) {
        return [&went, &waits, place, until](cinematics::Stage& stage) {
            went = stage.talk(place);
            waits = stage.is_waiting(until);
        };
    };
    const auto ask = [&](Until until) {
        return [&waits, until](cinematics::Stage& stage) { waits = stage.is_waiting(until); };
    };
    update(go("meeting", Until::Line));
    CHECK(talk.line().text == "1");
    CHECK(went);
    CHECK(waits);
    update(ask(Until::Line));
    CHECK(waits);
    talk.advance(); // The player's press.
    update(ask(Until::Line));
    CHECK_FALSE(waits);
    CHECK(talk.line().text == "2");
    update(go("", Until::Line)); // It is there already.
    CHECK(talk.line().text == "2");
    CHECK(waits);
    update(go("", Until::End));
    CHECK(talk.line().text == "3");
    CHECK(talk.choices().size() == 2);

    // No further without an answer, even when skipped.
    update(go("", Until::End));
    CHECK_FALSE(went);
    CHECK(talk.line().text == "3");
    cinematics.skip();
    update(go("", Until::End));
    CHECK_FALSE(went);
    CHECK(waits);

    SUBCASE("until it is over") {
        CHECK(talk.choose(0));
        CHECK(talk.line().text == "4");
        update(go("", Until::End)); // Not past what the answer led to.
        CHECK(went);
        CHECK(talk.line().text == "4");
        talk.stop();
        update(ask(Until::End));
        CHECK_FALSE(waits);
    }
    SUBCASE("and a skip says all up to the next answer") {
        update(go("meeting", Until::Line));
        CHECK(talk.line().text == "1");
        cinematics.skip();
        update(ask(Until::End));
        CHECK(talk.line().text == "3");
        CHECK(waits);
    }
}

TEST_CASE_FIXTURE(Fixture, "A file that can't be played is said") {
    CHECK_FALSE(cinematics.play("assets:/none.cine.toml").has_value());
    const auto bad = cinematics.play("assets:/bad.cine.toml");
    REQUIRE_FALSE(bad.has_value());
    CHECK(bad.error().message.find("it is bad") != std::string::npos);
    CHECK_FALSE(cinematics.play("assets:/silent.cine.toml").has_value());
    CHECK_FALSE(cinematics.is_playing());
    CHECK(cinematics.load(k_path).has_value());
    cinematics.skip();
    cinematics.stop();
    update({});
    CHECK(module->plays == 0);
    play();
    update({});
    CHECK(module->plays == 1);
    play(); // From the start.
    update({}, 1.0f);
    CHECK(module->plays == 2);
    CHECK(cinematics.time() == 0.0f);
}
