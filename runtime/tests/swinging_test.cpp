#include "dream/runtime/swinging.h"

#include "dream/runtime/animation.h"
#include "dream/runtime/app.h"
#include "dream/runtime/renderer.h"
#include "dream/runtime/scene_loader.h"
#include "fake_platform.h"
#include "posed_animation.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <memory>
#include <ostream> // Needed for doctest to print std::string.
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using core::Mat4;
using core::Vec3;
using doctest::Approx;

namespace {

struct Asked {
    std::vector<std::vector<std::int32_t>> joints;
    std::vector<spring_bones::Chain> chains;
    std::vector<spring_bones::Ball> balls;
    spring_bones::Step step;
    int alive = 0;
    int made = 0;
    int moves = 0;
    int settled = 0;
};

// Lifts every joint by 1.
class FakeSprings final : public spring_bones::Springs {
public:
    explicit FakeSprings(Asked& asked) : m_asked(asked) {
        ++m_asked.alive;
        ++m_asked.made;
    }
    ~FakeSprings() override {
        --m_asked.alive;
    }
    void move(const spring_bones::Step& step, std::span<Mat4> joints) override {
        m_asked.step = step;
        ++m_asked.moves;
        for (Mat4& joint : joints) {
            joint = core::translation({0.0f, 1.0f, 0.0f}) * joint;
        }
    }
    void settle() override {
        ++m_asked.settled;
    }

private:
    Asked& m_asked;
};

class FakeSpringBones final : public spring_bones::SpringBones {
public:
    explicit FakeSpringBones(Asked& asked) : m_asked(asked) {}
    core::Result<std::unique_ptr<spring_bones::Springs>>
    create(const spring_bones::SpringsDesc& desc) override {
        m_asked.joints.clear();
        m_asked.chains.assign(desc.chains.begin(), desc.chains.end());
        m_asked.balls.assign(desc.balls.begin(), desc.balls.end());
        for (const spring_bones::Chain& chain : desc.chains) {
            m_asked.joints.emplace_back(chain.joints.begin(), chain.joints.end());
        }
        return std::unique_ptr<spring_bones::Springs>{std::make_unique<FakeSprings>(m_asked)};
    }

private:
    Asked& m_asked;
};

struct Fixture {
    FakeState platform;
    FakeDeviceState device_state;
    std::vector<Mat4> pose;
    Asked asked;
    const core::Config config = core::Config::parse("").value();
    App app{std::make_unique<FakePlatform>(platform), config,
            std::make_unique<FakeDevice>(device_state)};
    Animation animation;
    SwingingJoints joints;
    std::unique_ptr<World> world = std::make_unique<World>();
    Entity hero = world->create_entity();

    Fixture() {
        REQUIRE(animation.initialize(app, std::make_unique<PosedAnimation>(pose)).has_value());
        REQUIRE(joints.initialize(app, animation, std::make_unique<FakeSpringBones>(asked))
                    .has_value());
        registry().emplace<MeshRenderer>(hero, body_model(*app.device(), pose));
        registry().emplace<Animator>(hero);
        registry().emplace<Swinging>(hero).chains = {{.joints = {"thigh"}, .swings = 3.0f}};
    }
    Registry& registry() {
        return world->registry();
    }
    Swinging& swinging() {
        return registry().get<Swinging>(hero);
    }
};

} // namespace

TEST_CASE_FIXTURE(Fixture, "A chain goes down from the joint it hangs by to its tip") {
    registry().get<Transform>(hero).position = {3.0f, 0.0f, 0.0f};
    swinging().balls = {{.joint = "head", .radius = 0.2f}};
    animation.update(*world, 0.1);
    CHECK(asked.joints == std::vector<std::vector<std::int32_t>>{{1, 2, 3}});
    CHECK(asked.chains.at(0).swings == 3.0f);
    CHECK(asked.chains[0].end.y == Approx(-0.4f)); // As long as from the shin to the foot.
    CHECK(asked.balls.at(0).joint == 4);
    CHECK(asked.step.seconds == Approx(0.1f));
    CHECK(asked.step.to_world.columns[3].x == 3.0f);
    CHECK(asked.step.gravity.y == Approx(-9.81f));
    CHECK(asked.step.wind == Vec3{});
    // What it did to the pose is what shows.
    CHECK(registry().get<Animator>(hero).skinning.at(0).at(0).columns[3].y == Approx(2.0f));

    animation.update(*world, 0.1);
    CHECK(asked.made == 1);
    SUBCASE("made again when it changes") {
        swinging().chains.push_back({.joints = {"head"}, .end = Vec3{0.0f, 0.1f, 0.0f}});
        swinging().changed = true;
        animation.update(*world, 0.1);
        CHECK(asked.made == 2);
        CHECK(asked.alive == 1);
        CHECK(asked.joints.size() == 2);
        CHECK_FALSE(swinging().changed);
    }
    SUBCASE("until it is off") {
        swinging().enabled = false;
        animation.update(*world, 0.1);
        CHECK(asked.moves == 2);
        CHECK(asked.settled == 1);
    }
    SUBCASE("or gone") {
        registry().remove<Swinging>(hero);
        animation.update(*world, 0.1);
        CHECK(asked.alive == 0);
    }
    SUBCASE("in the wind") {
        registry().emplace<Wind>(hero, Wind{.direction = {0, 0, 2}, .strength = 2, .gusts = 0});
        animation.update(*world, 0.1);
        CHECK(asked.step.wind.z == Approx(12.0f));
        CHECK(asked.step.wind.x == 0.0f);
    }
}

TEST_CASE_FIXTURE(Fixture, "A chain that can't be made is said once, and the clips go on") {
    SUBCASE("for a joint that isn't there") {
        swinging().chains[0].joints = {"tail"};
    }
    SUBCASE("for a ball's") {
        swinging().balls = {{.joint = "tail"}};
    }
    SUBCASE("for one joint without an end") {
        swinging().chains[0].joints = {"head"};
    }
    SUBCASE("or where it forks at once") {
        swinging().chains[0].joints = {"hips"};
    }
    animation.update(*world, 0.1);
    animation.update(*world, 0.1);
    CHECK(swinging().failed);
    CHECK(asked.made == 0);
    CHECK(registry().get<Animator>(hero).skinning.at(0).at(0).columns[3].y == Approx(1.0f));
}

TEST_CASE_FIXTURE(Fixture, "Scene files give chains and balls") {
    const auto load = [&](std::string_view text) {
        const auto bytes = std::as_bytes(std::span(text));
        platform.assets["hair.toml"] = std::vector<std::byte>(bytes.begin(), bytes.end());
        return app.scenes().load("assets:/hair.toml");
    };
    const auto loaded =
        load("[entities.a.swinging.chains.hair]\njoints = [\"l\", \"r\"]\nswings = 4\n"
             "end = [0, 0.1, 0]\n[entities.a.swinging.balls.head]\njoint = \"head\"\n"
             "from = [0, 1, 0]\nradius = 0.3\n");
    REQUIRE_MESSAGE(loaded.has_value(), loaded.error().message);
    const World& scene = *loaded.value();
    const Swinging& made = scene.registry().get<Swinging>(scene.find("a"));
    REQUIRE(made.chains.size() == 1);
    CHECK(made.chains[0].joints == std::vector<std::string>{"l", "r"});
    CHECK(made.chains[0].swings == 4.0f);
    CHECK(made.chains[0].end == Vec3{0.0f, 0.1f, 0.0f});
    REQUIRE(made.balls.size() == 1);
    CHECK(made.balls[0].to == Vec3{0.0f, 1.0f, 0.0f});
    CHECK_FALSE(load("[entities.a.swinging]\nenabled = true\n").has_value());
    CHECK_FALSE(load("[entities.a.swinging.chains.b]\njoints = [\"l\"]\nswings = 0\n").has_value());
    CHECK_FALSE(load("[entities.a.swinging.chains.b]\njoints = []\n").has_value());
}
