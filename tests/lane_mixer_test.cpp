// LaneMixer tests: the vector steps give what the plain ones do, it learns
// which input to trust, a new set starts from the parent, and the sizes are
// what memory_bytes() says.
#include "check.hpp"

#include "model/lane_mixer.hpp"
#include "model/logistic.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>

namespace cpress::test {
namespace {

using model::kMixerLanes;
using model::kRateLane;
using model::LaneMixer;
using model::Lanes;

// Inputs as a model gives them, weights and errors of every size, and each
// one at its limits.
void test_vector_steps_match_the_plain_ones() {
#if CPRESS_SSE2
    // NOLINTNEXTLINE(bugprone-random-generator-seed): a fixed seed keeps the test reproducible.
    std::mt19937_64 rng(0x55E2);
    const auto any = [&] { return static_cast<std::int16_t>(rng()); };
    const auto stretched = [&] {
        constexpr int kValues = (2 * model::kStretchMax) + 1;
        return static_cast<std::int16_t>(static_cast<int>(rng() % kValues) - model::kStretchMax);
    };
    bool same_sum = true;
    bool same_weights = true;
    for (int round = 0; round < 20'000; ++round) {
        Lanes weights{};
        Lanes inputs{};
        for (std::size_t i = 0; i < kMixerLanes; ++i) {
            weights.lane[i] = round == 0 ? std::int16_t{-32768} : any();
            inputs.lane[i] =
                round == 0 ? static_cast<std::int16_t>(-model::kStretchMax) : stretched();
        }
        const std::int16_t error = round == 0 ? std::int16_t{-32768} : any();
        same_sum = same_sum && model::detail::dot_plain(weights, inputs) ==
                                   model::detail::dot_sse2(weights, inputs);
        Lanes plain = weights;
        model::detail::learn_plain(plain, inputs, error);
        model::detail::learn_sse2(weights, inputs, error);
        same_weights = same_weights && plain.lane == weights.lane;
    }
    CHECK(same_sum);
    CHECK(same_weights);
#endif
}

void test_set_eight_lanes() {
    Lanes lanes{};
    model::set_eight_lanes(lanes, 8, {1, -2, 3, -4, 5, -6, model::kStretchMax, 0});
    CHECK((lanes.lane == std::array<std::int16_t, kMixerLanes>{0, 0, 0, 0, 0, 0, 0, 0, 1, -2, 3, -4,
                                                               5, -6, model::kStretchMax}));
}

// Input 0 is always right and input 1 never: the mix follows input 0, whose
// weight grows while input 1's falls below 0.
void test_learns_which_input_to_trust() {
    LaneMixer mixer(1, 2);
    mixer.select(0);
    std::int32_t mixed = 0;
    for (int i = 0; i < 500; ++i) {
        const int bit = i & 1;
        const std::int16_t right = bit != 0 ? 500 : -500;
        Lanes inputs{};
        inputs.lane[0] = right;
        inputs.lane[1] = static_cast<std::int16_t>(-right);
        mixed = mixer.mix(inputs);
        mixer.update(inputs, bit);
    }
    CHECK(mixed > 500);  // the last bit was a 1, and input 0 alone said 500
    CHECK(mixer.weights(0).lane[0] > LaneMixer::kWeightInitial);
    CHECK(mixer.weights(0).lane[1] < 0);
    CHECK(mixer.weights(0).lane[kRateLane] == LaneMixer::kRateFinal);
}

// A set's first use copies what the parent has learned by then, and the
// parent stops learning from a set that has grown up.
void test_a_new_set_starts_from_the_parent() {
    LaneMixer mixer(3, 1);
    Lanes inputs{};
    inputs.lane[0] = 400;
    const auto learn = [&](std::size_t set, int bits) {
        mixer.select(set);
        for (int i = 0; i < bits; ++i) {
            static_cast<void>(mixer.mix(inputs));
            mixer.update(inputs, 1);
        }
    };
    learn(0, 20);
    CHECK(mixer.parent().lane[0] > LaneMixer::kWeightInitial);
    mixer.select(1);
    CHECK(mixer.weights(1).lane[0] == mixer.parent().lane[0]);
    CHECK(mixer.weights(1).lane[kRateLane] == LaneMixer::kRateInitial);
    CHECK(mixer.weights(2).lane[kRateLane] == 0);  // still unused

    learn(0, LaneMixer::kRateInitial);
    const Lanes grown = mixer.parent();
    learn(0, 1);
    CHECK(mixer.parent().lane == grown.lane);
}

static_assert(LaneMixer::memory_bytes(1) == 128);

}  // namespace

void run_lane_mixer_tests() {
    test_vector_steps_match_the_plain_ones();
    test_set_eight_lanes();
    test_learns_which_input_to_trust();
    test_a_new_set_starts_from_the_parent();
}

}  // namespace cpress::test
