#include "dream/core/config.h"
#include "dream/core/math/vector.h"
#include "dream/core/module_registry.h"
#include "dream/core/profile.h"
#include "dream/core/result.h"
#include "dream/light_baker/light_baker.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <numeric>
#include <span>
#include <string>
#include <utility>
#include <vector>

// Follows light back from where it arrives (ADR 0187), as Kajiya's path tracing (1986) does. From
// each surface a path meets, it looks at every lamp and the sun, and goes on one way at random,
// more often the ways that matter more to a matte surface. Triangles are kept in a tree of boxes,
// split where Wald's binned surface area heuristic (2007) says.

namespace dream::modules {
namespace {

using core::Vec2;
using core::Vec3;
using core::Vec4;

constexpr float k_pi = 3.14159265358979f;
constexpr float k_far = std::numeric_limits<float>::max();
constexpr std::size_t k_leaf_triangles = 4;
constexpr std::size_t k_bins = 12;
constexpr std::size_t k_deepest = 60;

Vec3 times(Vec3 a, Vec3 b) {
    return {a.x * b.x, a.y * b.y, a.z * b.z};
}

float along(Vec3 v, int axis) {
    return axis == 0 ? v.x : axis == 1 ? v.y : v.z;
}

Vec3 smaller(Vec3 a, Vec3 b) {
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
}

Vec3 larger(Vec3 a, Vec3 b) {
    return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
}

struct Box {
    Vec3 low{k_far, k_far, k_far};
    Vec3 high{-k_far, -k_far, -k_far};

    void add(Vec3 point) {
        low = smaller(low, point);
        high = larger(high, point);
    }
    void add(const Box& other) {
        low = smaller(low, other.low);
        high = larger(high, other.high);
    }
    // Half of its surface.
    [[nodiscard]] float area() const {
        const Vec3 size = high - low;
        return size.x < 0.0f ? 0.0f : size.x * size.y + size.y * size.z + size.z * size.x;
    }
};

// Numbers that look random, and are the same for the same start: PCG, by O'Neill (2014).
class Random {
public:
    explicit Random(std::uint64_t start)
        : m_state(start * 6364136223846793005ULL + 1442695040888963407ULL) {
        (void)next();
    }
    // From 0 to just below 1.
    [[nodiscard]] float number() {
        return static_cast<float>(next() >> 8) * (1.0f / 16777216.0f);
    }

private:
    std::uint32_t next() {
        const std::uint64_t old = m_state;
        m_state = old * 6364136223846793005ULL + 1442695040888963407ULL;
        const auto mixed = static_cast<std::uint32_t>(((old >> 18U) ^ old) >> 27U);
        return std::rotr(mixed, static_cast<int>(old >> 59U));
    }
    std::uint64_t m_state;
};

std::uint64_t start_of(Vec3 point, std::uint64_t which) {
    std::uint64_t hash = 14695981039346656037ULL ^ which;
    for (const float value : {point.x, point.y, point.z}) {
        hash = (hash ^ std::bit_cast<std::uint32_t>(value + 0.0f)) * 1099511628211ULL;
        hash ^= hash >> 29U;
    }
    return hash;
}

// Two directions square to `normal` and each other: Duff and others (2017).
std::pair<Vec3, Vec3> beside(Vec3 normal) {
    const float sign = std::copysign(1.0f, normal.z);
    const float a = -1.0f / (sign + normal.z);
    const float b = normal.x * normal.y * a;
    return {Vec3{1.0f + sign * normal.x * normal.x * a, sign * b, -sign * normal.x},
            Vec3{b, sign + normal.y * normal.y * a, -normal.y}};
}

struct Ray {
    Vec3 from;
    Vec3 way;
    Vec3 over; // One over each part of the way.
};

Ray ray(Vec3 from, Vec3 way) {
    const auto inverse = [](float value) {
        return 1.0f / (std::abs(value) > 1e-12f ? value : std::copysign(1e-12f, value));
    };
    return {from, way, {inverse(way.x), inverse(way.y), inverse(way.z)}};
}

struct Hit {
    float distance = k_far;
    std::uint32_t triangle = 0;
    // How much of the second and the third corner.
    float second = 0.0f;
    float third = 0.0f;
    bool back = false;
};

class Traced final : public light_baker::LitPlace {
public:
    explicit Traced(light_baker::Place place) : m_place(std::move(place)) {
        DREAM_PROFILE_ZONE("Sort a place's triangles");
        const std::size_t count = m_place.triangles.size();
        std::vector<Box> boxes(count);
        std::vector<Vec3> middles(count);
        for (std::size_t index = 0; index < count; ++index) {
            for (const std::uint32_t corner : m_place.triangles[index].corners) {
                boxes[index].add(m_place.vertices[corner].position);
            }
            middles[index] = (boxes[index].low + boxes[index].high) * 0.5f;
        }
        std::vector<std::uint32_t> order(count);
        std::iota(order.begin(), order.end(), 0U);
        m_nodes.reserve(count * 2 + 1);
        if (count > 0) {
            split(order, 0, count, boxes, middles, 0);
        }
        m_corners.reserve(count);
        for (const std::uint32_t index : order) {
            const light_baker::Triangle& triangle = m_place.triangles[index];
            const Vec3 a = m_place.vertices[triangle.corners[0]].position;
            const Vec3 to_b = m_place.vertices[triangle.corners[1]].position - a;
            const Vec3 to_c = m_place.vertices[triangle.corners[2]].position - a;
            const light_baker::Surface& surface = m_place.surfaces[triangle.surface];
            m_corners.push_back({.a = a,
                                 .to_b = to_b,
                                 .to_c = to_c,
                                 .index = index,
                                 .holes = surface.cutoff > 0.0f && surface.image >= 0});
        }
    }

    void gather(std::span<const Vec3> points, const light_baker::Effort& effort,
                std::span<light_baker::Probe> probes) const override {
        DREAM_PROFILE_ZONE("Gather light");
        for (std::size_t index = 0; index < std::min(points.size(), probes.size()); ++index) {
            probes[index] = gathered(points[index], effort);
        }
    }

    void look(Vec3 from, std::span<const Vec3> directions, const light_baker::Effort& effort,
              std::span<Vec3> light) const override {
        DREAM_PROFILE_ZONE("Look at a lit place");
        const std::uint32_t rays = std::max(effort.rays, 1U);
        for (std::size_t index = 0; index < std::min(directions.size(), light.size()); ++index) {
            // From the direction, so that the parts a caller splits the work in don't matter.
            Random random(start_of(directions[index], 7));
            Vec3 sum{};
            for (std::uint32_t turn = 0; turn < rays; ++turn) {
                float distance = 0.0f;
                bool back = false;
                sum =
                    sum + arriving(from, directions[index], effort.bounces, random, distance, back);
            }
            light[index] = sum / static_cast<float>(rays);
        }
    }

private:
    struct Node {
        Box box;
        // A leaf's first triangle, or the second of the two inside. The first follows it.
        std::uint32_t first = 0;
        std::uint32_t count = 0; // 0 when it isn't a leaf.
    };
    struct Corners {
        Vec3 a;
        Vec3 to_b;
        Vec3 to_c;
        std::uint32_t index = 0;
        bool holes = false;
    };

    void split(std::vector<std::uint32_t>& order, std::size_t from, std::size_t to,
               const std::vector<Box>& boxes, const std::vector<Vec3>& middles, std::size_t depth) {
        const std::size_t place = m_nodes.size();
        m_nodes.emplace_back();
        Box box;
        Box spread;
        for (std::size_t at = from; at < to; ++at) {
            box.add(boxes[order[at]]);
            spread.add(middles[order[at]]);
        }
        m_nodes[place].box = box;
        const std::size_t count = to - from;
        const auto leaf = [&] {
            m_nodes[place].first = static_cast<std::uint32_t>(from);
            m_nodes[place].count = static_cast<std::uint32_t>(count);
        };
        if (count <= k_leaf_triangles || depth >= k_deepest) {
            leaf();
            return;
        }

        int best_axis = -1;
        std::size_t best_bin = 0;
        float best_cost = k_far;
        for (int axis = 0; axis < 3; ++axis) {
            const float low = along(spread.low, axis);
            const float size = along(spread.high, axis) - low;
            if (!(size > 0.0f)) {
                continue;
            }
            std::array<Box, k_bins> bins{};
            std::array<std::size_t, k_bins> counts{};
            for (std::size_t at = from; at < to; ++at) {
                const std::size_t bin = bin_of(along(middles[order[at]], axis), low, size);
                bins[bin].add(boxes[order[at]]);
                ++counts[bin];
            }
            std::array<float, k_bins> after{};
            Box right;
            std::size_t right_count = 0;
            for (std::size_t bin = k_bins - 1; bin > 0; --bin) {
                right.add(bins[bin]);
                right_count += counts[bin];
                after[bin - 1] = right.area() * static_cast<float>(right_count);
            }
            Box left;
            std::size_t left_count = 0;
            for (std::size_t bin = 0; bin + 1 < k_bins; ++bin) {
                left.add(bins[bin]);
                left_count += counts[bin];
                const float cost = left.area() * static_cast<float>(left_count) + after[bin];
                if (left_count > 0 && left_count < count && cost < best_cost) {
                    best_cost = cost;
                    best_axis = axis;
                    best_bin = bin;
                }
            }
        }
        std::size_t middle = from + count / 2;
        if (best_axis >= 0) {
            const float low = along(spread.low, best_axis);
            const float size = along(spread.high, best_axis) - low;
            const auto start = order.begin() + static_cast<std::ptrdiff_t>(from);
            const auto end = order.begin() + static_cast<std::ptrdiff_t>(to);
            const auto found = std::partition(start, end, [&](std::uint32_t index) {
                return bin_of(along(middles[index], best_axis), low, size) <= best_bin;
            });
            middle = from + static_cast<std::size_t>(found - start);
        }
        split(order, from, middle, boxes, middles, depth + 1);
        m_nodes[place].first = static_cast<std::uint32_t>(m_nodes.size());
        split(order, middle, to, boxes, middles, depth + 1);
    }

    static std::size_t bin_of(float value, float low, float size) {
        const float share = (value - low) / size * static_cast<float>(k_bins);
        return std::min(static_cast<std::size_t>(std::max(share, 0.0f)), k_bins - 1);
    }

    // How far away the box starts, or k_far when the ray misses it before `nearest`.
    static float meets(const Box& box, const Ray& ray, float nearest) {
        const Vec3 one = times(box.low - ray.from, ray.over);
        const Vec3 two = times(box.high - ray.from, ray.over);
        const Vec3 in = smaller(one, two);
        const Vec3 out = larger(one, two);
        const float starts = std::max({in.x, in.y, in.z, 0.0f});
        // A little wider, as rounding would let rays through where boxes touch.
        const float ends = std::min({out.x, out.y, out.z}) * 1.000001f;
        return starts <= ends && starts < nearest ? starts : k_far;
    }

    // The nearest triangle on the way, or with `any`, one that is.
    [[nodiscard]] bool trace(const Ray& ray, float farthest, bool any, Hit& hit) const {
        hit.distance = farthest;
        bool found = false;
        if (m_nodes.empty() || meets(m_nodes[0].box, ray, hit.distance) == k_far) {
            return false;
        }
        std::array<std::pair<std::uint32_t, float>, k_deepest + 4> waiting;
        std::size_t waits = 0;
        std::uint32_t at = 0;
        while (true) {
            const Node& node = m_nodes[at];
            if (node.count > 0) {
                for (std::uint32_t index = node.first; index < node.first + node.count; ++index) {
                    if (meets_triangle(m_corners[index], ray, hit)) {
                        found = true;
                        if (any) {
                            return true;
                        }
                    }
                }
            } else {
                std::uint32_t near = at + 1;
                std::uint32_t far = node.first;
                float near_starts = meets(m_nodes[near].box, ray, hit.distance);
                float far_starts = meets(m_nodes[far].box, ray, hit.distance);
                if (far_starts < near_starts) {
                    std::swap(near, far);
                    std::swap(near_starts, far_starts);
                }
                if (near_starts != k_far) {
                    if (far_starts != k_far) {
                        waiting[waits++] = {far, far_starts};
                    }
                    at = near;
                    continue;
                }
            }
            do {
                if (waits == 0) {
                    return found;
                }
                --waits;
            } while (waiting[waits].second >= hit.distance);
            at = waiting[waits].first;
        }
    }

    // Möller and Trumbore (1997).
    [[nodiscard]] bool meets_triangle(const Corners& triangle, const Ray& ray, Hit& hit) const {
        const Vec3 p = core::cross(ray.way, triangle.to_c);
        const float size = core::dot(triangle.to_b, p);
        if (std::abs(size) < 1e-14f) {
            return false;
        }
        const float over = 1.0f / size;
        const Vec3 from = ray.from - triangle.a;
        const float second = core::dot(from, p) * over;
        if (second < 0.0f || second > 1.0f) {
            return false;
        }
        const Vec3 q = core::cross(from, triangle.to_b);
        const float third = core::dot(ray.way, q) * over;
        if (third < 0.0f || second + third > 1.0f) {
            return false;
        }
        const float distance = core::dot(triangle.to_c, q) * over;
        if (!(distance > 0.0f) || distance >= hit.distance) {
            return false;
        }
        const Hit now{distance, triangle.index, second, third, size < 0.0f};
        if (triangle.holes) {
            const light_baker::Surface& surface =
                m_place.surfaces[m_place.triangles[triangle.index].surface];
            if (sampled(surface.image, uv_at(now)).w < surface.cutoff) {
                return false;
            }
        }
        hit = now;
        return true;
    }

    [[nodiscard]] Vec2 uv_at(const Hit& hit) const {
        const std::array<std::uint32_t, 3>& corners = m_place.triangles[hit.triangle].corners;
        const Vec2 a = m_place.vertices[corners[0]].uv;
        const Vec2 b = m_place.vertices[corners[1]].uv;
        const Vec2 c = m_place.vertices[corners[2]].uv;
        const float first = 1.0f - hit.second - hit.third;
        return {a.x * first + b.x * hit.second + c.x * hit.third,
                a.y * first + b.y * hit.second + c.y * hit.third};
    }

    [[nodiscard]] Vec4 sampled(std::int32_t image, Vec2 uv) const {
        const light_baker::Image& picture = m_place.images[static_cast<std::size_t>(image)];
        const auto texel = [](float at, std::uint32_t size) {
            const float share = at - std::floor(at);
            return std::min(static_cast<std::uint32_t>(share * static_cast<float>(size)), size - 1);
        };
        return picture.texels[std::size_t{texel(uv.y, picture.height)} * picture.width +
                              texel(uv.x, picture.width)];
    }

    [[nodiscard]] Vec3 colored(Vec3 color, std::int32_t image, Vec2 uv) const {
        if (image < 0) {
            return color;
        }
        const Vec4 texel = sampled(image, uv);
        return times(color, {texel.x, texel.y, texel.z});
    }

    [[nodiscard]] Vec3 from_outside(Vec3 way) const {
        const light_baker::Image& sky = m_place.sky;
        if (sky.texels.empty()) {
            return m_place.around;
        }
        const float u = std::atan2(way.x, -way.z) / (2.0f * k_pi) + 0.5f;
        const float v = std::acos(std::clamp(way.y, -1.0f, 1.0f)) / k_pi;
        const auto x =
            std::min(static_cast<std::uint32_t>(u * static_cast<float>(sky.width)), sky.width - 1);
        const auto y = std::min(static_cast<std::uint32_t>(v * static_cast<float>(sky.height)),
                                sky.height - 1);
        const Vec4 texel = sky.texels[std::size_t{y} * sky.width + x];
        return {texel.x, texel.y, texel.z};
    }

    // What lamps and the sun give a surface, as a white one gives it off.
    [[nodiscard]] Vec3 shone_on(Vec3 point, Vec3 normal) const {
        Vec3 sum{};
        const auto hidden = [&](Vec3 way, float distance) {
            Hit hit;
            return trace(ray(point, way), distance, true, hit);
        };
        if (m_place.sun.has_value()) {
            const float facing = core::dot(normal, m_place.sun->to_sun);
            if (facing > 0.0f && !hidden(m_place.sun->to_sun, k_far)) {
                sum = sum + m_place.sun->light * facing;
            }
        }
        for (const light_baker::Lamp& lamp : m_place.lamps) {
            const Vec3 offset = lamp.position - point;
            const float distance2 = core::dot(offset, offset);
            if (distance2 >= lamp.range * lamp.range || !(distance2 > 1e-8f)) {
                continue;
            }
            const float distance = std::sqrt(distance2);
            const Vec3 way = offset / distance;
            const float facing = core::dot(normal, way);
            if (facing <= 0.0f) {
                continue;
            }
            // As forward.slang's lights fall off.
            const float ratio = distance2 / (lamp.range * lamp.range);
            const float window = std::max(1.0f - ratio * ratio, 0.0f);
            float strength = facing * window * window / std::max(distance2, 1e-4f);
            if (lamp.direction.has_value()) {
                const float cosine = -core::dot(way, *lamp.direction);
                const float t =
                    std::clamp((cosine - lamp.outer_cosine) /
                                   std::max(lamp.inner_cosine - lamp.outer_cosine, 1e-6f),
                               0.0f, 1.0f);
                strength *= t * t * (3.0f - 2.0f * t);
            }
            if (strength > 0.0f && !hidden(way, distance * 0.9999f)) {
                sum = sum + lamp.light * strength;
            }
        }
        return sum;
    }

    // The light that comes to `from` along `-way`, by one path. Says how far away its first surface
    // is, and whether that is the back of one.
    [[nodiscard]] Vec3 arriving(Vec3 from, Vec3 way, std::uint32_t bounces, Random& random,
                                float& distance, bool& back) const {
        Vec3 sum{};
        Vec3 left{1.0f, 1.0f, 1.0f};
        distance = k_far;
        back = false;
        for (std::uint32_t bounce = 0;; ++bounce) {
            Hit hit;
            if (!trace(ray(from, way), k_far, false, hit)) {
                return sum + times(left, from_outside(way));
            }
            const light_baker::Triangle& triangle = m_place.triangles[hit.triangle];
            const light_baker::Surface& surface = m_place.surfaces[triangle.surface];
            const bool behind = hit.back && !surface.double_sided;
            if (bounce == 0) {
                distance = hit.distance;
                back = behind;
            }
            if (behind) {
                return sum; // Inside of something, where it is dark.
            }
            const Vec3 a = m_place.vertices[triangle.corners[0]].position;
            const Vec3 b = m_place.vertices[triangle.corners[1]].position;
            const Vec3 c = m_place.vertices[triangle.corners[2]].position;
            const Vec3 normal =
                core::normalized(core::cross(b - a, c - a)) * (hit.back ? -1.0f : 1.0f);
            const Vec2 uv = uv_at(hit);
            sum = sum + times(left, colored(surface.glow, surface.glow_image, uv));
            left = times(left, colored(surface.color, surface.image, uv));

            // Off the surface by more than rounding can put the point behind it.
            const Vec3 point = from + way * hit.distance;
            const float size =
                std::max({std::abs(point.x), std::abs(point.y), std::abs(point.z), 1.0f});
            const Vec3 off = point + normal * (size * 2e-5f);
            sum = sum + times(left, shone_on(off, normal));
            if (bounce >= bounces) {
                return sum;
            }
            // Paths that carry little end at random, and those that go on carry the more.
            const float most = std::max({left.x, left.y, left.z});
            if (bounce >= 1) {
                const float goes_on = std::min(most, 0.95f);
                if (random.number() >= goes_on) {
                    return sum;
                }
                left = left / goes_on;
            }
            const float share = random.number();
            const float turn = 2.0f * k_pi * random.number();
            const float out = std::sqrt(share);
            const auto [across, up] = beside(normal);
            way = core::normalized(across * (out * std::cos(turn)) + up * (out * std::sin(turn)) +
                                   normal * std::sqrt(1.0f - share));
            from = off;
        }
    }

    [[nodiscard]] light_baker::Probe gathered(Vec3 point, const light_baker::Effort& effort) const {
        using light_baker::k_distance_side;
        light_baker::Probe probe;
        Random random(start_of(point, 1));
        const std::uint32_t rays = std::max(effort.rays, 8U);
        const float turned = random.number();
        std::array<float, std::size_t{k_distance_side} * k_distance_side> weights{};
        Vec3 all{};
        std::array<Vec3, 3> sides{};
        std::uint32_t backs = 0;
        for (std::uint32_t index = 0; index < rays; ++index) {
            // Evenly over a ball, along a spiral.
            const float height =
                1.0f - 2.0f * (static_cast<float>(index) + 0.5f) / static_cast<float>(rays);
            const float level = std::sqrt(std::max(1.0f - height * height, 0.0f));
            const float around =
                2.0f * k_pi * (static_cast<float>(index) * 0.61803398875f + turned);
            const Vec3 way{level * std::cos(around), height, level * std::sin(around)};
            float distance = 0.0f;
            bool back = false;
            const Vec3 light = arriving(point, way, effort.bounces, random, distance, back);
            all = all + light;
            sides[0] = sides[0] + light * way.x;
            sides[1] = sides[1] + light * way.y;
            sides[2] = sides[2] + light * way.z;
            backs += back ? 1U : 0U;

            // Seen from inside of something, what is near counts as nearer still, so that the
            // point isn't used through its walls.
            const float seen = std::min(back ? distance * 0.2f : distance, effort.farthest);
            for (std::uint32_t y = 0; y < k_distance_side; ++y) {
                for (std::uint32_t x = 0; x < k_distance_side; ++x) {
                    const Vec3 there = light_baker::fold(
                        {(static_cast<float>(x) + 0.5f) / static_cast<float>(k_distance_side),
                         (static_cast<float>(y) + 0.5f) / static_cast<float>(k_distance_side)});
                    const float near = std::max(core::dot(there, way), 0.0f);
                    const float near2 = near * near;
                    const float near4 = near2 * near2;
                    const float weight = near4 * near4 * near4 * near4;
                    if (weight < 1e-4f) {
                        continue;
                    }
                    const std::size_t texel = std::size_t{y} * k_distance_side + x;
                    probe.distances[texel].x += seen * weight;
                    probe.distances[texel].y += seen * seen * weight;
                    weights[texel] += weight;
                }
            }
        }
        for (std::size_t texel = 0; texel < weights.size(); ++texel) {
            if (weights[texel] > 0.0f) {
                probe.distances[texel].x /= weights[texel];
                probe.distances[texel].y /= weights[texel];
            } else {
                probe.distances[texel] = {effort.farthest, effort.farthest * effort.farthest};
            }
        }
        const float share = 1.0f / static_cast<float>(rays);
        probe.buried = static_cast<float>(backs) * share;
        // What a matte surface receives of light that changes slowly around it: Ramamoorthi and
        // Hanrahan (2001), up to the first order.
        probe.light[0] = all * share;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            probe.light[axis + 1] = sides[axis] * (2.0f * share);
        }
        // Strong light from one side would leave less than nothing on the other.
        const auto held = [&](float Vec3::* part) {
            const Vec3 slope{probe.light[1].*part, probe.light[2].*part, probe.light[3].*part};
            const float steep = core::length(slope);
            const float most = probe.light[0].*part;
            if (steep > most) {
                for (std::size_t axis = 1; axis < 4; ++axis) {
                    probe.light[axis].*part *= most / steep;
                }
            }
        };
        held(&Vec3::x);
        held(&Vec3::y);
        held(&Vec3::z);
        return probe;
    }

    light_baker::Place m_place;
    std::vector<Node> m_nodes;
    // In the tree's order.
    std::vector<Corners> m_corners;
};

core::Error problem(std::string text) {
    return core::Error{core::ErrorCode::InvalidArgument, std::move(text)};
}

class PathTracedBaker final : public light_baker::LightBaker {
public:
    core::Result<std::unique_ptr<light_baker::LitPlace>> light(light_baker::Place place) override {
        const auto whole = [](const light_baker::Image& image) {
            return image.texels.size() == std::size_t{image.width} * image.height;
        };
        for (const light_baker::Image& image : place.images) {
            if (!whole(image) || image.texels.empty()) {
                return problem("A place's image has no texels, or not as many as its size says");
            }
        }
        if (!whole(place.sky)) {
            return problem("The sky's image has not as many texels as its size says");
        }
        const auto images = static_cast<std::int64_t>(place.images.size());
        for (const light_baker::Surface& surface : place.surfaces) {
            if (surface.image >= images || surface.glow_image >= images) {
                return problem("A place's surface has an image that isn't there");
            }
        }
        for (const light_baker::Vertex& vertex : place.vertices) {
            if (!std::isfinite(vertex.position.x + vertex.position.y + vertex.position.z) ||
                !std::isfinite(vertex.uv.x + vertex.uv.y)) {
                return problem("A place's vertex isn't a number");
            }
        }
        for (const light_baker::Triangle& triangle : place.triangles) {
            if (triangle.surface >= place.surfaces.size() ||
                std::ranges::any_of(triangle.corners, [&](std::uint32_t corner) {
                    return corner >= place.vertices.size();
                })) {
                return problem("A place's triangle has a corner or a surface that isn't there");
            }
        }
        return std::unique_ptr<light_baker::LitPlace>{std::make_unique<Traced>(std::move(place))};
    }
};

core::Result<std::unique_ptr<light_baker::LightBaker>> create(const core::Config& /*config*/) {
    return std::unique_ptr<light_baker::LightBaker>{std::make_unique<PathTracedBaker>()};
}

} // namespace

[[nodiscard]] core::Result<void> register_light_baker_path_traced(core::ModuleRegistry& registry) {
    return registry.add(
        core::ModuleDescriptor<light_baker::LightBaker>{.name = "path_traced", .create = &create});
}

} // namespace dream::modules
