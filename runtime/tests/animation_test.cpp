#include "dream/runtime/animation.h"

#include "dream/runtime/app.h"
#include "dream/runtime/renderer.h"
#include "fake_device.h"
#include "fake_platform.h"

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

using namespace dream;
using namespace dream::runtime;
using namespace dream::runtime::tests;
using doctest::Approx;

namespace {

constexpr float k_quarter_turn = 1.5707963f;

// Poses every joint at a translation along X equal to the layers' weighted time, so a test can
// read back which clips played, when, and how much. Remembers what it was asked.
struct FakeAnimationState {
    std::vector<float> durations;
    std::vector<animation::Layer> last_layers;
    int players = 0;
    // How many clips were read as cooked, which for this fake is their duration's four bytes.
    int cooked = 0;
};

class FakeAnimation final : public animation::AnimationSystem {
public:
    explicit FakeAnimation(FakeAnimationState& state) : m_state(state) {}

    core::Result<animation::SkeletonHandle> create_skeleton(const animation::SkeletonDesc&) override {
        return animation::SkeletonHandle{.index = 0, .generation = 1};
    }
    core::Result<animation::ClipHandle> create_clip(animation::SkeletonHandle,
                                                    const animation::ClipDesc& desc) override {
        m_state.durations.push_back(desc.duration);
        return animation::ClipHandle{.index = static_cast<std::uint32_t>(m_state.durations.size()),
                                     .generation = 1};
    }
    std::string_view cooked_format() const override {
        return "fake 1";
    }
    core::Result<std::vector<std::byte>> cook_clip(animation::SkeletonHandle,
                                                   const animation::ClipDesc& desc,
                                                   const animation::CookOptions&) override {
        const auto bytes = std::as_bytes(std::span(&desc.duration, 1));
        return std::vector<std::byte>(bytes.begin(), bytes.end());
    }
    core::Result<animation::ClipHandle> create_cooked_clip(
        animation::SkeletonHandle, std::span<const std::byte> cooked) override {
        float duration = 0.0f;
        if (cooked.size() != sizeof(duration)) {
            return core::Error{core::ErrorCode::InvalidArgument, "not a fake cooked clip"};
        }
        std::memcpy(&duration, cooked.data(), sizeof(duration));
        ++m_state.cooked;
        m_state.durations.push_back(duration);
        return animation::ClipHandle{.index = static_cast<std::uint32_t>(m_state.durations.size()),
                                     .generation = 1};
    }
    core::Result<animation::PlayerHandle> create_player(animation::SkeletonHandle) override {
        ++m_state.players;
        return animation::PlayerHandle{.index = 0, .generation = 1};
    }
    void destroy_skeleton(animation::SkeletonHandle) override {}
    void destroy_clip(animation::ClipHandle) override {}
    void destroy_player(animation::PlayerHandle) override {
        --m_state.players;
    }
    float duration(animation::ClipHandle clip) const override {
        return m_state.durations[clip.index - 1];
    }
    void pose(animation::PlayerHandle, std::span<const animation::Layer> layers,
              std::span<core::Mat4> model_space) override {
        m_state.last_layers.assign(layers.begin(), layers.end());
        float x = 0.0f;
        for (const animation::Layer& layer : layers) {
            x += layer.time * layer.weight;
        }
        for (core::Mat4& joint : model_space) {
            joint = core::translation(core::Vec3{x, 0.0f, 0.0f});
        }
    }

private:
    FakeAnimationState& m_state;
};

// A model with one joint, one skin bound at rest, and clips "walk" (2 s) and "jump" (1 s, not
// looping in the tests) with the events of `events`, an events file, and with `cook` making each
// clip's cooked bytes, if given.
std::shared_ptr<const ModelAsset> animated_model(
    rhi::Device& device, std::string_view events = "",
    const std::function<void(ModelData&)>& cook = {}) {
    ModelData data;
    data.vertices.resize(3);
    data.indices = {0, 1, 2};
    data.materials.emplace_back();
    data.parts.push_back(
        ModelPart{.first_index = 0, .index_count = 3, .material = 0, .bounds = {}, .skin = 0});
    data.skeleton.parents = {-1};
    data.skeleton.rest_pose.emplace_back();
    data.skeleton.names = {"root"};
    data.skins.push_back(ModelSkin{.joints = {0}, .inverse_bind = {core::Mat4{}}});
    data.clips.push_back(ModelClip{.name = "walk", .duration = 2.0f, .tracks = {{}}});
    data.clips.push_back(ModelClip{.name = "jump", .duration = 1.0f, .tracks = {{}}});
    REQUIRE(read_clip_events(data, events).has_value());
    if (cook) {
        cook(data);
    }
    return std::make_shared<const ModelAsset>(create_model_asset(device, data).value());
}

// Footsteps at the start and middle of "walk", and "jump" leaving the ground halfway and landing
// at its end.
constexpr std::string_view k_events = R"(
[walk]
step_right = [1.0]
step_left = [0.0]

[jump]
lift = [0.5]
land = [1.0]
)";

// A model whose one joint is moved by its clips: "stride" carries it 2 m along +Z in 2 s, "turn"
// turns it a quarter turn to its left in 1 s, and "rise" lifts it 1 m in 1 s.
std::shared_ptr<const ModelAsset> moving_model(rhi::Device& device) {
    ModelData data;
    data.vertices.resize(3);
    data.indices = {0, 1, 2};
    data.materials.emplace_back();
    data.parts.push_back(
        ModelPart{.first_index = 0, .index_count = 3, .material = 0, .bounds = {}, .skin = 0});
    data.skeleton.parents = {-1};
    data.skeleton.rest_pose.emplace_back();
    data.skeleton.names = {"root"};
    data.skins.push_back(ModelSkin{.joints = {0}, .inverse_bind = {core::Mat4{}}});
    animation::JointTrack stride;
    stride.translations = {{.time = 0.0f, .value = {}}, {.time = 2.0f, .value = {0.0f, 0.0f, 2.0f}}};
    data.clips.push_back(ModelClip{.name = "stride", .duration = 2.0f, .tracks = {stride}});
    animation::JointTrack turn;
    turn.rotations = {{.time = 0.0f, .value = {}},
                      {.time = 1.0f,
                       .value = core::quat_from_axis_angle({0.0f, 1.0f, 0.0f}, k_quarter_turn)}};
    data.clips.push_back(ModelClip{.name = "turn", .duration = 1.0f, .tracks = {turn}});
    animation::JointTrack rise;
    rise.translations = {{.time = 0.0f, .value = {}}, {.time = 1.0f, .value = {0.0f, 1.0f, 0.0f}}};
    data.clips.push_back(ModelClip{.name = "rise", .duration = 1.0f, .tracks = {rise}});
    return std::make_shared<const ModelAsset>(create_model_asset(device, data).value());
}

struct Fixture {
    FakeState platform;
    FakeDeviceState device_state;
    const core::Config config = core::Config::parse("").value();
    App app{std::make_unique<FakePlatform>(platform), config,
            std::make_unique<FakeDevice>(device_state)};
    FakeAnimationState state;
    Animation animation;
    World world;
    Entity entity = world.create_entity();

    Fixture() {
        REQUIRE(animation.initialize(app, std::make_unique<FakeAnimation>(state)).has_value());
        world.registry().emplace<MeshRenderer>(entity, animated_model(*app.device()));
    }

    // Gives the entity the model whose clips move its root.
    void use_moving_model() {
        world.registry().emplace_or_replace<MeshRenderer>(entity, moving_model(*app.device()));
    }

    const Transform& transform() {
        return world.registry().get<Transform>(entity);
    }

    // Gives the entity the model whose clips have k_events.
    void use_events() {
        world.registry().emplace_or_replace<MeshRenderer>(entity,
                                                          animated_model(*app.device(), k_events));
    }

    // The names of the events the last update fired, in order.
    std::vector<std::string> fired() {
        std::vector<std::string> names;
        for (const AnimationEvent& event : animation.events()) {
            CHECK(event.entity == entity);
            names.emplace_back(event.name);
        }
        return names;
    }

    // The joint's X, from the skinning matrix the renderer would draw with.
    float posed_x() {
        const Animator& animator = world.registry().get<Animator>(entity);
        REQUIRE(animator.skinning.size() == 1);
        return animator.skinning[0][0].columns[3].x;
    }
};

struct FakeGraphsState {
    std::vector<animation_graph::GraphLayer> layers{{"body", {}}};
    std::vector<animation_graph::Play> plays;
    std::vector<std::string> calls;
    int graphs = 0;
    int instances = 0;
};

// Knows "speed" and "attack", and plays what the test says.
class FakeGraphs final : public animation_graph::AnimationGraphs {
public:
    explicit FakeGraphs(FakeGraphsState& state) : m_state(state) {}

    core::Result<animation_graph::GraphHandle>
    create_graph(std::string_view text,
                 std::span<const animation_graph::GraphClip> clips) override {
        ++m_state.graphs;
        if (text == "broken") {
            return core::Error{core::ErrorCode::InvalidArgument, "broken"};
        }
        m_state.calls.push_back(std::format("create {} {}", text, clips.size()));
        return animation_graph::GraphHandle{.index = 0, .generation = 1};
    }
    std::span<const animation_graph::GraphLayer>
    layers(animation_graph::GraphHandle) const override {
        return m_state.layers;
    }
    core::Result<animation_graph::InstanceHandle>
    create_instance(animation_graph::GraphHandle) override {
        ++m_state.instances;
        return animation_graph::InstanceHandle{.index = 0, .generation = 1};
    }
    void destroy_graph(animation_graph::GraphHandle) override {}
    void destroy_instance(animation_graph::InstanceHandle) override {
        --m_state.instances;
    }
    bool set(animation_graph::InstanceHandle, std::string_view name, float value) override {
        m_state.calls.push_back(std::format("{} {}", name, value));
        return name == "speed";
    }
    bool trigger(animation_graph::InstanceHandle, std::string_view name) override {
        m_state.calls.emplace_back(name);
        return name == "attack";
    }
    void update(animation_graph::InstanceHandle, float seconds,
                std::vector<animation_graph::Play>& plays) override {
        m_state.calls.push_back(std::format("update {}", seconds));
        plays = m_state.plays;
    }
    std::optional<animation_graph::LayerState> state(animation_graph::InstanceHandle,
                                                     std::uint32_t layer) const override {
        return animation_graph::LayerState{
            .name = m_state.layers[layer].name, .progress = 0.25f, .changing = layer == 1};
    }

private:
    FakeGraphsState& m_state;
};

AssetRef<AnimationGraphAsset> graph_asset(std::string text) {
    return std::make_shared<const AnimationGraphAsset>(AnimationGraphAsset{std::move(text)});
}

} // namespace

TEST_CASE_FIXTURE(Fixture, "Animation plays what an entity's graph chooses") {
    FakeGraphsState graphs;
    animation.set_graphs(std::make_unique<FakeGraphs>(graphs));
    use_events();
    world.registry().emplace<Animator>(entity, Animator{.clip = "jump", .speed = 2.0f});
    AnimatorGraph& graph = world.registry().emplace<AnimatorGraph>(entity);
    graph.graph = graph_asset("hero");
    graph.set("speed", 3.0f);
    graph.trigger("attack");
    graphs.plays = {
        {.clip = 0, .from = 0.9f, .step = 0.2f, .time = 1.1f, .weight = 0.75f, .leads = true},
        {.clip = 1, .from = 0.4f, .step = 0.2f, .time = 0.6f, .weight = 0.25f}};
    animation.update(world, 0.1);
    CHECK(graphs.calls ==
          std::vector<std::string>{"create hero 2", "speed 3", "attack", "update 0.2"});
    REQUIRE(state.last_layers.size() == 2);
    CHECK(state.last_layers[0].time == Approx(1.1f));
    CHECK(state.last_layers[0].weight == Approx(0.75f));
    CHECK(state.last_layers[0].joints.empty());
    // Only the clip that leads fires its events.
    CHECK(fired() == std::vector<std::string>{"step_right"});
    CHECK(graph.is_in("body"));
    CHECK(graph.states[0].progress == Approx(0.25f));

    // Values stay, and what happened doesn't happen again.
    graphs.calls.clear();
    animation.update(world, 0.1);
    CHECK(graphs.calls == std::vector<std::string>{"speed 3", "update 0.2"});

    // Without the component, the Animator's own clip again.
    world.registry().remove<AnimatorGraph>(entity);
    animation.update(world, 0.1);
    REQUIRE(state.last_layers.size() == 1);
    CHECK(state.last_layers[0].weight == Approx(1.0f));
    world.destroy_entity(entity);
    animation.update(world, 0.1);
    CHECK(graphs.instances == 0);
}

TEST_CASE_FIXTURE(Fixture, "Animation keeps a model at rest when its graph is broken") {
    FakeGraphsState graphs;
    animation.set_graphs(std::make_unique<FakeGraphs>(graphs));
    world.registry().emplace<Animator>(entity, Animator{.clip = "walk"});
    world.registry().emplace<AnimatorGraph>(entity).graph = graph_asset("broken");
    animation.update(world, 0.1);
    animation.update(world, 0.1);
    CHECK(graphs.graphs == 1);
    CHECK(state.last_layers.empty());
}

TEST_CASE_FIXTURE(Fixture, "Animation gives a graph's upper layer its joints") {
    FakeGraphsState graphs;
    graphs.layers.push_back({"arms", {"root"}});
    graphs.plays = {{.clip = 0, .layer = 0}, {.clip = 1, .layer = 1, .weight = 0.25f}};
    animation.set_graphs(std::make_unique<FakeGraphs>(graphs));
    world.registry().emplace<Animator>(entity);
    world.registry().emplace<AnimatorGraph>(entity).graph = graph_asset("hero");
    animation.update(world, 0.1);
    REQUIRE(state.last_layers.size() == 2);
    // The body keeps what the arms, a quarter in, leave.
    REQUIRE(state.last_layers[0].joints.size() == 1);
    CHECK(state.last_layers[0].joints[0] == Approx(0.75f));
    CHECK(state.last_layers[1].joints[0] == Approx(1.0f));
    CHECK(world.registry().get<AnimatorGraph>(entity).states[1].changing);
}

TEST_CASE_FIXTURE(Fixture, "Animation blends the root motion a graph's clips make") {
    FakeGraphsState graphs;
    use_moving_model();
    // Half of "stride", at 1 m a second, and half standing where "rise" has no way to go.
    graphs.plays = {
        {.clip = 0, .from = 0.0f, .step = 0.5f, .time = 0.5f, .weight = 0.5f, .leads = true},
        {.clip = 2, .from = 0.0f, .step = 0.0f, .time = 0.0f, .weight = 0.5f}};
    animation.set_graphs(std::make_unique<FakeGraphs>(graphs));
    world.registry().emplace<Animator>(entity, Animator{.root_motion = RootMotion::Transform});
    world.registry().emplace<AnimatorGraph>(entity).graph = graph_asset("hero");
    animation.update(world, 0.5);
    CHECK(transform().position.z == Approx(0.25f));
}

TEST_CASE_FIXTURE(Fixture, "Animation keeps attached entities on their joint") {
    world.registry().emplace<Animator>(entity, Animator{.clip = "walk"});
    const Entity sword = world.create_entity();
    REQUIRE(world.set_parent(sword, entity).has_value());
    world.registry().emplace<AttachedToJoint>(
        sword, AttachedToJoint{.joint = "root", .position = {0.0f, 2.0f, 0.0f}});
    world.registry().get<Transform>(sword).scale = {3.0f, 3.0f, 3.0f};
    const Entity lost = world.create_entity();
    REQUIRE(world.set_parent(lost, entity).has_value());
    world.registry().emplace<AttachedToJoint>(lost, AttachedToJoint{.joint = "tail"});

    animation.update(world, 0.5);
    const Transform& held = world.registry().get<Transform>(sword);
    CHECK(held.position.x == Approx(0.5f));
    CHECK(held.position.y == Approx(2.0f));
    CHECK(held.scale.x == Approx(3.0f));
    CHECK(world.registry().get<AttachedToJoint>(lost).failed);
    CHECK_FALSE(world.registry().get<AttachedToJoint>(sword).failed);
}

TEST_CASE_FIXTURE(Fixture, "Animation moves a clip on, loops it, and poses the model") {
    world.registry().emplace<Animator>(entity, Animator{.clip = "walk"});
    animation.update(world, 0.5);
    CHECK(posed_x() == Approx(0.5f));
    animation.update(world, 2.0); // Past the 2 s clip's end, it starts again.
    CHECK(world.registry().get<Animator>(entity).time == Approx(0.5f));
    CHECK(state.players == 1);
}

TEST_CASE_FIXTURE(Fixture, "Animation stops a clip that doesn't loop on its last pose") {
    world.registry().emplace<Animator>(entity, Animator{.clip = "jump", .loop = false});
    animation.update(world, 3.0);
    const Animator& animator = world.registry().get<Animator>(entity);
    CHECK(animator.time == Approx(1.0f));
    CHECK_FALSE(animator.playing);
}

TEST_CASE_FIXTURE(Fixture, "Animation fades from the last clip to the next") {
    world.registry().emplace<Animator>(entity, Animator{.clip = "walk"});
    animation.update(world, 1.0);
    REQUIRE(animation.play(world, entity, "jump", 0.5f).has_value());
    animation.update(world, 0.25);

    // Halfway through the fade: walk, a quarter second on, and jump, from its start, half each.
    REQUIRE(state.last_layers.size() == 2);
    CHECK(state.last_layers[0].weight == Approx(0.5f));
    CHECK(state.last_layers[0].time == Approx(1.25f));
    CHECK(state.last_layers[1].weight == Approx(0.5f));
    CHECK(state.last_layers[1].time == Approx(0.25f));

    animation.update(world, 0.5);
    CHECK(state.last_layers.size() == 1);

    CHECK_FALSE(animation.play(world, entity, "fly").has_value());
}

TEST_CASE_FIXTURE(Fixture, "Animation lets go of entities that stop animating") {
    world.registry().emplace<Animator>(entity, Animator{.clip = "walk"});
    animation.update(world, 0.1);
    CHECK(state.players == 1);
    world.registry().remove<Animator>(entity);
    animation.update(world, 0.1);
    CHECK(state.players == 0);
}

TEST_CASE_FIXTURE(Fixture, "Animation names a model's clips and their lengths") {
    const ModelAsset& model = *world.registry().get<MeshRenderer>(entity).model;
    CHECK(Animation::clip_names(model) == std::vector<std::string_view>{"walk", "jump"});
    CHECK(Animation::duration(model, "jump") == Approx(1.0f));
    CHECK(Animation::duration(model, "fly") == 0.0f);
}

TEST_CASE_FIXTURE(Fixture, "Animation reads clips cooked in its module's form, and builds others") {
    // Cooked by this module, as the build would cook them: "walk" right and "jump" damaged.
    const auto cooked = [](ModelData& data) {
        const float walk = 2.0f;
        const auto bytes = std::as_bytes(std::span(&walk, 1));
        data.clips[0].cooked.assign(bytes.begin(), bytes.end());
        data.clips[1].cooked.assign(3, std::byte{0});
        data.cooked_clip_format = "fake 1";
    };
    world.registry().emplace_or_replace<MeshRenderer>(entity,
                                                      animated_model(*app.device(), "", cooked));
    world.registry().emplace<Animator>(entity, Animator{.clip = "walk"});
    animation.update(world, 0.5);
    // "walk" is read; "jump", which can't be, is built from its keys.
    CHECK(state.cooked == 1);
    CHECK(state.durations == std::vector<float>{2.0f, 1.0f});
    CHECK(posed_x() == Approx(0.5f));
}

TEST_CASE_FIXTURE(Fixture, "Animation builds clips cooked in another module's form") {
    const auto cooked = [](ModelData& data) {
        for (ModelClip& clip : data.clips) {
            clip.cooked.assign(4, std::byte{0});
        }
        data.cooked_clip_format = "other 1";
    };
    world.registry().emplace_or_replace<MeshRenderer>(entity,
                                                      animated_model(*app.device(), "", cooked));
    world.registry().emplace<Animator>(entity, Animator{.clip = "walk"});
    animation.update(world, 0.5);
    CHECK(state.cooked == 0);
    CHECK(state.durations == std::vector<float>{2.0f, 1.0f});
}

TEST_CASE_FIXTURE(Fixture, "Root motion carries the entity on as the clip's root moves") {
    use_moving_model();
    world.registry().emplace<Animator>(entity, Animator{.clip = "stride"});
    animation.update(world, 0.5);
    CHECK(transform().position.z == Approx(0.5f));
    // Past the clip's end and on from its start: 1.5 m to the end, 0.5 m after.
    animation.update(world, 2.0);
    CHECK(transform().position.z == Approx(2.5f));
    const Animator& animator = world.registry().get<Animator>(entity);
    CHECK(animator.root_moved.z == Approx(2.0f));
    CHECK(animator.root_moved.x == Approx(0.0f));
    // The pose stays over the entity: the fake module put the joint at X = time, and the root
    // motion took it back to where it was at rest.
    CHECK(posed_x() == Approx(0.0f));
}

TEST_CASE_FIXTURE(Fixture, "Root motion follows the entity's turn and scale") {
    use_moving_model();
    Transform& placed = world.registry().get<Transform>(entity);
    placed.rotation = core::quat_from_axis_angle({0.0f, 1.0f, 0.0f}, k_quarter_turn);
    placed.scale = {2.0f, 2.0f, 2.0f};
    world.registry().emplace<Animator>(entity, Animator{.clip = "stride"});
    animation.update(world, 0.5);
    // Its +Z is the world's +X, and each meter of the clip is two.
    CHECK(transform().position.x == Approx(1.0f));
    CHECK(transform().position.z == Approx(0.0f).epsilon(0.001));
}

TEST_CASE_FIXTURE(Fixture, "Root motion turns the entity, and moves it as it faces") {
    use_moving_model();
    world.registry().emplace<Animator>(entity, Animator{.clip = "turn"});
    animation.update(world, 0.5);
    const core::Vec3 forward = core::rotate(transform().rotation, {0.0f, 0.0f, 1.0f});
    CHECK(forward.x == Approx(std::sqrt(0.5f)));
    CHECK(forward.z == Approx(std::sqrt(0.5f)));
    CHECK(world.registry().get<Animator>(entity).root_turned == Approx(k_quarter_turn / 2.0f));

    // Facing a quarter turn left, a stride goes along +X.
    animation.update(world, 0.5);
    REQUIRE(animation.play(world, entity, "stride", 0.0f).has_value());
    animation.update(world, 1.0);
    CHECK(transform().position.x == Approx(1.0f));
    CHECK(transform().position.z == Approx(0.0f).epsilon(0.001));
}

TEST_CASE_FIXTURE(Fixture, "Root motion plays backwards, and leaves heights in the pose") {
    use_moving_model();
    world.registry().emplace<Animator>(entity, Animator{.clip = "stride", .time = 1.0f,
                                                        .speed = -1.0f});
    animation.update(world, 0.5);
    CHECK(transform().position.z == Approx(-0.5f));

    REQUIRE(animation.play(world, entity, "rise", 0.0f).has_value());
    world.registry().get<Animator>(entity).speed = 1.0f;
    animation.update(world, 0.5);
    CHECK(transform().position.y == Approx(0.0f));
    CHECK(transform().position.z == Approx(-0.5f));
}

TEST_CASE_FIXTURE(Fixture, "Root motion is blended while one clip fades into the next") {
    use_moving_model();
    world.registry().emplace<Animator>(entity, Animator{.clip = "stride"});
    animation.update(world, 0.5);
    REQUIRE(animation.play(world, entity, "turn", 1.0f).has_value());
    // Halfway through the fade, each has half the say: half of the stride's half meter, and half
    // of the turn's first half.
    animation.update(world, 0.5);
    const Animator& animator = world.registry().get<Animator>(entity);
    CHECK(animator.root_moved.z == Approx(0.5f * 0.5f));
    CHECK(animator.root_turned == Approx(k_quarter_turn * 0.5f * 0.5f));
}

TEST_CASE_FIXTURE(Fixture, "Root motion can be only reported, or left in the pose") {
    use_moving_model();
    world.registry().emplace<Animator>(
        entity, Animator{.clip = "stride", .root_motion = RootMotion::Delta});
    animation.update(world, 0.5);
    CHECK(transform().position.z == Approx(0.0f));
    CHECK(world.registry().get<Animator>(entity).root_moved.z == Approx(0.5f));
    CHECK(posed_x() == Approx(0.0f));

    world.registry().get<Animator>(entity).root_motion = RootMotion::Off;
    animation.update(world, 0.5);
    CHECK(transform().position.z == Approx(0.0f));
    CHECK(world.registry().get<Animator>(entity).root_moved.z == Approx(0.0f));
    CHECK(posed_x() == Approx(1.0f));
}

TEST_CASE_FIXTURE(Fixture, "Root motion leaves clips that don't move the root alone") {
    world.registry().emplace<Animator>(entity, Animator{.clip = "walk"});
    animation.update(world, 0.5);
    CHECK(transform().position.z == Approx(0.0f));
    CHECK(posed_x() == Approx(0.5f));
}

TEST_CASE_FIXTURE(Fixture, "Scene files set root motion") {
    const auto loaded = app.scenes().parse(R"(
[entities.hero.animator]
clip = "walk"
root_motion = "delta"
root_joint = "hips"
)");
    REQUIRE(loaded.has_value());
    World& scene = *loaded.value();
    const Animator& animator = scene.registry().get<Animator>(scene.find("hero"));
    CHECK(animator.root_motion == RootMotion::Delta);
    CHECK(animator.root_joint == "hips");

    CHECK_FALSE(app.scenes()
                    .parse("[entities.hero.animator]\nroot_motion = \"sideways\"\n")
                    .has_value());
}

TEST_CASE("Animation events are read from the file beside a model") {
    CHECK(clip_events_path("models/walker.glb") == "models/walker.events.toml");
    CHECK(clip_events_path("models.v2/walker") == "models.v2/walker.events.toml");

    ModelData data;
    data.clips.push_back(ModelClip{.name = "walk", .duration = 1.0f, .tracks = {}});
    data.clips.push_back(ModelClip{.name = "Armature|run", .duration = 0.5f, .tracks = {}});
    REQUIRE(read_clip_events(data, R"(
[walk]
step = [0.5, 0.0]
wave = [0.25, 1]

["Armature|run"]
step = []
)").has_value());
    const std::vector<ClipEvent>& walk = data.clips[0].events;
    REQUIRE(walk.size() == 4);
    CHECK(walk[0].time == 0.0f);
    CHECK(walk[0].name == "step");
    CHECK(walk[1].name == "wave");
    CHECK(walk[2].time == 0.5f);
    CHECK(walk[3].time == 1.0f);
    CHECK(data.clips[1].events.empty());

    // A mistake leaves every clip as it was.
    for (const std::string_view bad : {"[fly]\nflap = [0.1]\n", "[walk]\nstep = [1.5]\n",
                                       "[walk]\nstep = [-0.1]\n", "[walk]\nstep = 0.5\n",
                                       "[walk]\nstep = [\"left\"]\n", "[walk.left]\nstep = [0.1]\n",
                                       "[walk\n"}) {
        CAPTURE(bad);
        CHECK_FALSE(read_clip_events(data, bad).has_value());
        CHECK(data.clips[0].events.size() == 4);
    }
}

TEST_CASE_FIXTURE(Fixture, "Animation events fire as a clip passes them") {
    use_events();
    world.registry().emplace<Animator>(entity, Animator{.clip = "walk"});
    animation.update(world, 0.5);
    CHECK(fired() == std::vector<std::string>{"step_left"});
    animation.update(world, 0.5); // Up to the right step, but not over it.
    CHECK(fired().empty());
    animation.update(world, 0.5);
    CHECK(fired() == std::vector<std::string>{"step_right"});
    REQUIRE(animation.events().size() == 1);
    CHECK(animation.events()[0].clip == "walk");
    CHECK(animation.events()[0].time == 1.0f);

    // Round the loop's end to its start.
    animation.update(world, 1.0);
    CHECK(fired() == std::vector<std::string>{"step_left"});
}

TEST_CASE_FIXTURE(Fixture, "Animation events fire once each in a long frame") {
    use_events();
    world.registry().emplace<Animator>(entity, Animator{.clip = "walk", .time = 0.5f});
    animation.update(world, 7.0); // Three and a half laps.
    CHECK(fired() == std::vector<std::string>{"step_right", "step_left"});
    CHECK(world.registry().get<Animator>(entity).time == Approx(1.5f));

    // A clip that doesn't loop fires its last moment as it runs out, and then nothing.
    REQUIRE(animation.play(world, entity, "jump", 0.0f, false).has_value());
    animation.update(world, 3.0);
    CHECK(fired() == std::vector<std::string>{"lift", "land"});
    animation.update(world, 1.0);
    CHECK(fired().empty());
}

TEST_CASE_FIXTURE(Fixture, "Animation events fire backward when a clip plays backward") {
    use_events();
    world.registry().emplace<Animator>(entity,
                                       Animator{.clip = "walk", .time = 1.5f, .speed = -1.0f});
    animation.update(world, 0.5); // Down to the right step, but not over it.
    CHECK(fired().empty());
    animation.update(world, 0.5);
    CHECK(fired() == std::vector<std::string>{"step_right"});
    animation.update(world, 1.5); // Through the start, round to the end.
    CHECK(fired() == std::vector<std::string>{"step_left"});
    animation.update(world, 2.0); // A whole lap, starting at the right step.
    CHECK(fired() == std::vector<std::string>{"step_right", "step_left"});

    // Backward, a clip that doesn't loop runs out at its start.
    REQUIRE(animation.play(world, entity, "jump", 0.0f, false).has_value());
    Animator& animator = world.registry().get<Animator>(entity);
    animator.time = 1.0f;
    animation.update(world, 2.0);
    CHECK(fired() == std::vector<std::string>{"land", "lift"});
}

TEST_CASE_FIXTURE(Fixture, "Animation events come only from the clip fading in, and playing") {
    use_events();
    world.registry().emplace<Animator>(entity, Animator{.clip = "walk", .time = 0.9f});
    REQUIRE(animation.play(world, entity, "jump", 1.0f, false).has_value());
    animation.update(world, 0.6); // Walk, fading out, passes its right step too.
    CHECK(fired() == std::vector<std::string>{"lift"});

    world.registry().get<Animator>(entity).playing = false;
    animation.update(world, 1.0);
    CHECK(fired().empty());
    world.registry().get<Animator>(entity).playing = true;
    animation.update(world, 0.0);
    CHECK(fired().empty());
}
