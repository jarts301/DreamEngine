#pragma once

#include "dream/animation/animation.h"
#include "dream/core/math/matrix.h"
#include "dream/runtime/model.h"
#include "fake_device.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace dream::runtime::tests {

// Poses every model as the test last said, for what changes poses afterward.
class PosedAnimation final : public animation::AnimationSystem {
public:
    explicit PosedAnimation(std::vector<core::Mat4>& pose) : m_pose(pose) {}

    core::Result<animation::SkeletonHandle>
    create_skeleton(const animation::SkeletonDesc&) override {
        return animation::SkeletonHandle{.index = 0, .generation = 1};
    }
    core::Result<animation::ClipHandle> create_clip(animation::SkeletonHandle,
                                                    const animation::ClipDesc&) override {
        return animation::ClipHandle{.index = 0, .generation = 1};
    }
    std::string_view cooked_format() const override {
        return "posed 1";
    }
    core::Result<std::vector<std::byte>> cook_clip(animation::SkeletonHandle,
                                                   const animation::ClipDesc&,
                                                   const animation::CookOptions&) override {
        return std::vector<std::byte>{};
    }
    core::Result<animation::ClipHandle> create_cooked_clip(animation::SkeletonHandle,
                                                           std::span<const std::byte>) override {
        return animation::ClipHandle{.index = 0, .generation = 1};
    }
    core::Result<animation::PlayerHandle> create_player(animation::SkeletonHandle) override {
        return animation::PlayerHandle{.index = 0, .generation = 1};
    }
    void destroy_skeleton(animation::SkeletonHandle) override {}
    void destroy_clip(animation::ClipHandle) override {}
    void destroy_player(animation::PlayerHandle) override {}
    float duration(animation::ClipHandle) const override {
        return 0.0f;
    }
    void pose(animation::PlayerHandle, std::span<const animation::Layer>,
              std::span<core::Mat4> model_space) override {
        std::ranges::copy(m_pose, model_space.begin());
    }

private:
    std::vector<core::Mat4>& m_pose;
};

// A body of a hip, a thigh, a shin, a foot and a head, all in one row up, whose skin's matrices are
// its joints' in the model's space.
inline std::shared_ptr<const ModelAsset> body_model(rhi::Device& device,
                                                    std::vector<core::Mat4>& pose) {
    ModelData data;
    data.vertices.resize(3);
    data.indices = {0, 1, 2};
    data.materials.emplace_back();
    data.parts.push_back(
        ModelPart{.first_index = 0, .index_count = 3, .material = 0, .bounds = {}, .skin = 0});
    data.skeleton.names = {"hips", "thigh", "shin", "foot", "head"};
    data.skeleton.parents = {-1, 0, 1, 2, 0};
    const std::vector<float> heights{1.0f, 0.9f, 0.5f, 0.1f, 1.6f};
    pose.clear();
    for (std::size_t i = 0; i < heights.size(); ++i) {
        const std::int32_t parent = data.skeleton.parents[i];
        animation::JointTransform local;
        local.translation.y =
            heights[i] - (parent < 0 ? 0.0f : heights[static_cast<std::size_t>(parent)]);
        data.skeleton.rest_pose.push_back(local);
        pose.push_back(core::translation({0.0f, heights[i], 0.0f}));
    }
    data.skins.push_back(
        ModelSkin{.joints = {0, 1, 2, 3, 4}, .inverse_bind = std::vector<core::Mat4>(5)});
    return std::make_shared<const ModelAsset>(create_model_asset(device, data).value());
}

} // namespace dream::runtime::tests
