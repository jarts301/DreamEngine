#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

namespace dream::online_services {

// Skill ratings (ADR 0131), with Glicko-2 (Glickman, "Example of the Glicko-2 system", 2013): a
// rating, how sure it is, and how much the player's results vary. A new player is 1500 and unsure,
// so their first few matches move them far; each match then moves them less. Every backend rates
// with these, as tools/online/modules/dream.lua does in Lua, so ratings agree whichever runs.
struct Rating {
    double value = 1500.0;
    // Lower is surer: 350 at first, never below k_least_deviation.
    double deviation = 350.0;
    double volatility = 0.06;
    std::uint32_t matches = 0;

    friend bool operator==(const Rating&, const Rating&) = default;
};

// So a player who stops improving or getting worse can still move.
inline constexpr double k_least_deviation = 30.0;
inline constexpr double k_most_deviation = 350.0;
// Glicko-2's system constant, how much volatility may change: 0.3 to 1.2; 0.5 is common.
inline constexpr double k_rating_tau = 0.5;

// One game against an opponent: `score` 1 for a win, 0.5 for a draw, 0 for a loss.
struct Game {
    Rating opponent;
    double score = 0.0;
};

// `player`'s rating after `games`, played at once as one rating period.
[[nodiscard]] inline Rating rate(const Rating& player, std::span<const Game> games) {
    constexpr double scale = 173.7178;
    const double mu = (player.value - 1500.0) / scale;
    const double phi = player.deviation / scale;
    const double sigma = player.volatility;
    Rating after = player;
    after.matches = player.matches + 1;
    if (games.empty()) {
        return after;
    }
    const auto g = [](double deviation) {
        return 1.0 /
               std::sqrt(1.0 + 3.0 * deviation * deviation / (std::numbers::pi * std::numbers::pi));
    };
    double inverse_v = 0.0;
    double sum = 0.0;
    for (const Game& game : games) {
        const double mu_j = (game.opponent.value - 1500.0) / scale;
        const double g_j = g(game.opponent.deviation / scale);
        const double expected = 1.0 / (1.0 + std::exp(-g_j * (mu - mu_j)));
        inverse_v += g_j * g_j * expected * (1.0 - expected);
        sum += g_j * (game.score - expected);
    }
    const double v = 1.0 / inverse_v;
    const double delta = v * sum;

    // The new volatility, by the Illinois algorithm of the paper's step 5.
    const double a = std::log(sigma * sigma);
    const auto f = [&](double x) {
        const double ex = std::exp(x);
        const double d = phi * phi + v + ex;
        return ex * (delta * delta - d) / (2.0 * d * d) - (x - a) / (k_rating_tau * k_rating_tau);
    };
    double low = a;
    double high = 0.0;
    if (delta * delta > phi * phi + v) {
        high = std::log(delta * delta - phi * phi - v);
    } else {
        double k = 1.0;
        while (f(a - k * k_rating_tau) < 0.0) {
            k += 1.0;
        }
        high = a - k * k_rating_tau;
    }
    double f_low = f(low);
    double f_high = f(high);
    for (int step = 0; step < 100 && std::abs(high - low) > 1e-6; ++step) {
        const double c = low + (low - high) * f_low / (f_high - f_low);
        const double f_c = f(c);
        if (f_c * f_high <= 0.0) {
            low = high;
            f_low = f_high;
        } else {
            f_low /= 2.0;
        }
        high = c;
        f_high = f_c;
    }
    const double new_sigma = std::exp(low / 2.0);
    const double phi_star = std::sqrt(phi * phi + new_sigma * new_sigma);
    const double new_phi = 1.0 / std::sqrt(1.0 / (phi_star * phi_star) + 1.0 / v);
    const double new_mu = mu + new_phi * new_phi * sum;

    after.value = new_mu * scale + 1500.0;
    after.deviation = std::clamp(new_phi * scale, k_least_deviation, k_most_deviation);
    after.volatility = new_sigma;
    return after;
}

// Every player's rating after a match where each scored `scores[i]`: each player against each
// other one, a higher score winning and the same a draw, all from the ratings before.
[[nodiscard]] inline std::vector<Rating> rate_match(std::span<const Rating> before,
                                                    std::span<const std::int32_t> scores) {
    std::vector<Rating> after;
    after.reserve(before.size());
    for (std::size_t i = 0; i < before.size(); ++i) {
        std::vector<Game> games;
        for (std::size_t j = 0; j < before.size(); ++j) {
            if (j != i && j < scores.size() && i < scores.size()) {
                games.push_back(Game{.opponent = before[j],
                                     .score = scores[i] > scores[j]    ? 1.0
                                              : scores[i] == scores[j] ? 0.5
                                                                       : 0.0});
            }
        }
        after.push_back(rate(before[i], games));
    }
    return after;
}

// How far apart ranked matchmaking lets two players' ratings be: `start` at first, widening by
// `per_second` as they wait, so no one waits forever.
struct RatingGap {
    double start = 100.0;
    double per_second = 25.0;
};

// Whether two waiting players may play: each one's gap must reach the other.
[[nodiscard]] inline bool close_enough(const RatingGap& gap, double a, double a_waited_seconds,
                                       double b, double b_waited_seconds) {
    const double waited = std::max(0.0, std::min(a_waited_seconds, b_waited_seconds));
    return std::abs(a - b) <= gap.start + gap.per_second * waited;
}

} // namespace dream::online_services
