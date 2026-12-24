// LaneMixer: Mixer (mixer.hpp) in 16-bit weights, 32 to a set, for a layer
// of mixers that share many inputs. A set is one cache line, and a mix or a
// learning step is a few vector instructions.
//
//   st = sum of weight[i] * input[i], weights in 2^-14
//   after the bit: weight[i] += input[i] * (bit - p) * rate
//
// Weight sets: the caller selects one per bit. Each has its own rate, which
// starts at kRateInitial and falls by one a bit to kRateFinal.
//
// Parent: one more set, which learns the same bits as every set that is
// still young. A set starts as a copy of it, so a context seen for the first
// time mixes as similar ones have learned to, not from nothing.
//
// Lanes: the last lane of a set holds its rate. Its input is always 0, so it
// adds nothing to the sum, and learning leaves it alone.
//
// The arithmetic saturates and rounds as SSE2's 16-bit instructions do. The
// plain C++ beside them is exact for any inputs, and lane_mixer_test.cpp
// holds the two to the same results.
//
// Memory: 64 bytes a set, and one more for the parent.
//
// Technique: 16-bit weights and their step are train() in Matt Mahoney's
// paq8l (2007); the parent is this project's own.
#pragma once

#include "model/logistic.hpp"
#include "model/predictor.hpp"
#include "model/prefetch.hpp"
#include "model/table_allocator.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>

// SSE2 is part of x86-64, so there is nothing to detect at run time.
#if defined(_M_X64) || defined(__SSE2__)
#define CPRESS_SSE2 1
#include <emmintrin.h>
#else
#define CPRESS_SSE2 0
#endif

namespace cpress::model {

inline constexpr std::size_t kMixerLanes = 32;
inline constexpr std::size_t kRateLane = kMixerLanes - 1;

// The inputs of a layer, or the weights of a set.
struct Lanes {
    std::array<std::int16_t, kMixerLanes> lane;
};
static_assert(sizeof(Lanes) == kCacheLineBytes, "a set is one line of its table");

namespace detail {

inline constexpr std::size_t kVectorLanes = 8;  // in 128 bits
inline constexpr int kLaneWeightBits = 14;

// The sum is worked out in 32 bits, whatever the weights.
static_assert(std::int64_t{kMixerLanes} * 32768 * kStretchMax <=
              std::numeric_limits<std::int32_t>::max());

[[nodiscard]] inline std::int32_t dot_plain(const Lanes& weights, const Lanes& inputs) noexcept {
    std::int32_t sum = 0;
    for (std::size_t i = 0; i < kMixerLanes; ++i) {
        sum += std::int32_t{weights.lane[i]} * inputs.lane[i];
    }
    return sum;
}

// weight += input * scaled_error / 2^15, rounded, and kept to 16 bits.
inline void learn_plain(Lanes& weights, const Lanes& inputs, std::int16_t scaled_error) noexcept {
    for (std::size_t i = 0; i < kMixerLanes; ++i) {
        const std::int32_t high = (std::int32_t{inputs.lane[i]} * 4 * scaled_error) >> 16;
        const std::int32_t weight = weights.lane[i] + ((high + 1) >> 1);
        weights.lane[i] = static_cast<std::int16_t>(std::clamp(weight, -32768, 32767));
    }
}

#if CPRESS_SSE2

// Eight lanes from `first` on.
[[nodiscard]] inline __m128i load(const Lanes& lanes, std::size_t first) noexcept {
    return _mm_loadu_si128(reinterpret_cast<const __m128i*>(&lanes.lane[first]));
}
inline void store(Lanes& lanes, std::size_t first, __m128i vector) noexcept {
    _mm_storeu_si128(reinterpret_cast<__m128i*>(&lanes.lane[first]), vector);
}

[[nodiscard]] inline std::int32_t dot_sse2(const Lanes& weights, const Lanes& inputs) noexcept {
    __m128i sums = _mm_setzero_si128();
    for (std::size_t i = 0; i < kMixerLanes; i += kVectorLanes) {
        sums = _mm_add_epi32(sums, _mm_madd_epi16(load(weights, i), load(inputs, i)));
    }
    sums = _mm_add_epi32(sums, _mm_shuffle_epi32(sums, _MM_SHUFFLE(1, 0, 3, 2)));
    sums = _mm_add_epi32(sums, _mm_shuffle_epi32(sums, _MM_SHUFFLE(2, 3, 0, 1)));
    return _mm_cvtsi128_si32(sums);
}

inline void learn_sse2(Lanes& weights, const Lanes& inputs, std::int16_t scaled_error) noexcept {
    const __m128i error = _mm_set1_epi16(scaled_error);
    const __m128i one = _mm_set1_epi16(1);
    for (std::size_t i = 0; i < kMixerLanes; i += kVectorLanes) {
        const __m128i high = _mm_mulhi_epi16(_mm_slli_epi16(load(inputs, i), 2), error);
        const __m128i step = _mm_srai_epi16(_mm_add_epi16(high, one), 1);
        store(weights, i, _mm_adds_epi16(load(weights, i), step));
    }
}

#endif

[[nodiscard]] inline std::int32_t dot(const Lanes& weights, const Lanes& inputs) noexcept {
#if CPRESS_SSE2
    return dot_sse2(weights, inputs);
#else
    return dot_plain(weights, inputs);
#endif
}

inline void learn(Lanes& weights, const Lanes& inputs, std::int16_t scaled_error) noexcept {
#if CPRESS_SSE2
    learn_sse2(weights, inputs, scaled_error);
#else
    learn_plain(weights, inputs, scaled_error);
#endif
}

}  // namespace detail

// Sets eight of `lanes`, from `first` on, a multiple of eight. For speed;
// the plain form assigns them one by one. Vector loads that follow narrow
// stores to the same bytes stall (a failed store forward).
inline void set_eight_lanes(Lanes& lanes, std::size_t first,
                            const std::array<std::int32_t, detail::kVectorLanes>& values) noexcept {
    assert(first % detail::kVectorLanes == 0 && first < kMixerLanes);
    const auto narrow = [&](std::size_t i) { return static_cast<std::int16_t>(values[i]); };
#if CPRESS_SSE2
    detail::store(lanes, first,
                  _mm_setr_epi16(narrow(0), narrow(1), narrow(2), narrow(3), narrow(4), narrow(5),
                                 narrow(6), narrow(7)));
#else
    for (std::size_t i = 0; i < values.size(); ++i) lanes.lane[first + i] = narrow(i);
#endif
}

class LaneMixer {
public:
    // Rates: a weight moves by input * error * rate / 2^19.
    static constexpr std::int16_t kRateInitial = 128;
    static constexpr std::int16_t kRateFinal = 24;
    static constexpr std::int16_t kParentRateFinal = 8;
    // The parent learns with a set until its rate has fallen to this.
    static constexpr std::int16_t kRateGrown = 40;

    // The weight each of a layer's first inputs starts with, 0.18.
    static constexpr std::int16_t kWeightInitial = 3000;

    // Allocates `weight_sets` sets; select() one first. The parent starts with
    // the first `weighted_inputs` inputs at kWeightInitial and the rest at 0.
    // Throws std::bad_alloc if there is no memory.
    LaneMixer(std::size_t weight_sets, std::size_t weighted_inputs) : sets_(weight_sets + 1) {
        assert(weight_sets > 0 && weighted_inputs <= kRateLane);
        Lanes& parent = sets_[parent_set()];
        std::fill_n(parent.lane.begin(), weighted_inputs, kWeightInitial);
        parent.lane[kRateLane] = kRateInitial;
    }

    [[nodiscard]] static constexpr std::uint64_t memory_bytes(std::size_t weight_sets) noexcept {
        return (std::uint64_t{weight_sets} + 1) * sizeof(Lanes);
    }

    // Chooses the set that mix() and update() use. One never used before
    // starts as the parent is now, at kRateInitial.
    void select(std::size_t weight_set) noexcept {
        assert(weight_set < parent_set());
        selected_ = weight_set;
        Lanes& set = sets_[weight_set];
        if (set.lane[kRateLane] != kNeverUsed) return;
        set = sets_[parent_set()];
        set.lane[kRateLane] = kRateInitial;
    }

    // A hint: fetches a set that a select() is about to choose.
    void prefetch(std::size_t weight_set) const noexcept {
        assert(weight_set < parent_set());
        model::prefetch(&sets_[weight_set]);
    }

    // The mix of `inputs`, each in [-kStretchMax, kStretchMax] and the rate
    // lane's 0: stretched, in the same range.
    [[nodiscard]] std::int32_t mix(const Lanes& inputs) noexcept {
        assert(inputs.lane[kRateLane] == 0);
        mixed_ = mix_with(sets_[selected_], inputs);
        return mixed_;
    }

    // Learns the bit the last mix() predicted, given the same `inputs`.
    void update(const Lanes& inputs, int bit) noexcept {
        assert(bit == 0 || bit == 1);
        Lanes& set = sets_[selected_];
        if (set.lane[kRateLane] > kRateGrown) {
            Lanes& parent = sets_[parent_set()];
            learn(parent, inputs, bit, mix_with(parent, inputs), kParentRateFinal);
        }
        learn(set, inputs, bit, mixed_, kRateFinal);
    }

    // A set, and the parent. For tests.
    [[nodiscard]] const Lanes& weights(std::size_t weight_set) const noexcept {
        return sets_[weight_set];
    }
    [[nodiscard]] const Lanes& parent() const noexcept {
        return sets_[parent_set()];
    }

private:
    // The rate of a set in zeroed memory. A rate in use is never 0.
    static constexpr std::int16_t kNeverUsed = 0;
    static_assert(kParentRateFinal > kNeverUsed && kRateFinal > kNeverUsed);

    // error * rate is scaled down by this, to fit 16 bits.
    static constexpr int kErrorShift = 4;
    static_assert((std::int32_t{kProbMax} * kRateInitial) >> kErrorShift <=
                  std::numeric_limits<std::int16_t>::max());

    [[nodiscard]] static std::int32_t mix_with(const Lanes& weights, const Lanes& inputs) noexcept {
        return std::clamp(detail::dot(weights, inputs) >> detail::kLaneWeightBits, -kStretchMax,
                          kStretchMax);
    }

    // Moves `weights` towards `bit`, which they predicted as `mixed`, at
    // their rate, which then falls towards `rate_final`.
    static void learn(Lanes& weights, const Lanes& inputs, int bit, std::int32_t mixed,
                      std::int16_t rate_final) noexcept {
        const std::int32_t error = static_cast<std::int32_t>(bit != 0 ? kProbOne : 0U) -
                                   static_cast<std::int32_t>(squash(mixed));
        const std::int16_t rate = weights.lane[kRateLane];
        detail::learn(weights, inputs, static_cast<std::int16_t>((error * rate) >> kErrorShift));
        if (rate > rate_final) weights.lane[kRateLane] = static_cast<std::int16_t>(rate - 1);
    }

    // The parent is the set after the caller's.
    [[nodiscard]] std::size_t parent_set() const noexcept {
        return sets_.size() - 1;
    }

    TableArray<Lanes> sets_;
    std::size_t selected_ = 0;
    std::int32_t mixed_ = 0;  // the result of the last mix()
};

}  // namespace cpress::model
