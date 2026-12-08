// Mixer: combines stretched predictions of one bit (logistic.hpp) and
// learns online how far to trust each.
//
//   p12 = squash(sum of weight[i] * st[i])
//   after the bit: weight[i] += st[i] * (bit - p) * rate
//
// The update is gradient descent on the bit's coding cost: an input that
// argued for the bit that came gains weight.
//
// Weight sets: the caller selects one per bit, so trust can depend on
// context. With a decaying rate (codec 7 on), each set learns fast at first
// and settles to the base rate after 202 updates.
//
// Weights are 16.16 fixed point, clamped to +-kWeightLimit.
// Memory: weight_sets * Inputs * 4 bytes, or with a decaying rate one
// 64-byte line per set.
//
// Technique: the mixer of Matt Mahoney's PAQ7 and lpaq1; the derivation is
// in his Data Compression Explained, section 4.3.2.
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
#include <span>
#include <type_traits>
#include <vector>

namespace cpress::model {

inline constexpr int kWeightBits = 16;
inline constexpr std::int32_t kWeightOne = static_cast<std::int32_t>(1U << kWeightBits);

// Every weight starts here: six inputs at a quarter each already make a
// usable mix, before anything is learned.
inline constexpr std::int32_t kWeightInitial = kWeightOne / 4;

// Weights are clamped to +-8.0, for the decoder's sake: compression never
// needs it (on enwik8 no weight passes 1.6), but a crafted archive could
// otherwise walk a weight into signed overflow.
inline constexpr std::int32_t kWeightLimit = 8 * kWeightOne;

// The learning rate: a weight moves by st * error / 2^kLearningShift, rounded
// to nearest.
inline constexpr int kLearningShift = 13;
inline constexpr std::int32_t kLearningRounding =
    static_cast<std::int32_t>(1U << (kLearningShift - 1));

// A decaying rate is in sixteenths of the base rate: it starts at
// kRateInitial, 13.6 times the base, and falls to kRateFinal, the base.
inline constexpr int kRateBits = 4;
inline constexpr std::uint16_t kRateFinal = 1U << kRateBits;
inline constexpr std::uint16_t kRateInitial = 218;

namespace detail {

// A weight set, alone; or with its rate, one to a cache line, so that
// reading a set is one line and prefetching it fetches all of it.
template <std::size_t Inputs>
struct PlainRow {
    std::array<std::int32_t, Inputs> weights;
};
static_assert(sizeof(PlainRow<10>) == 40, "a plain mixer's layout is codecs 2 to 6's");

template <std::size_t Inputs>
struct alignas(kCacheLineBytes) DecayingRow {
    static constexpr std::size_t kUsedBytes =
        (Inputs * sizeof(std::int32_t)) + sizeof(std::uint16_t);
    static_assert(kUsedBytes <= kCacheLineBytes, "a set and its rate fit a cache line");

    std::array<std::int32_t, Inputs> weights;
    std::uint16_t rate;
    // The rest of the line, as a member so that no compiler pads silently.
    std::array<std::uint8_t, kCacheLineBytes - kUsedBytes> unused;
};

}  // namespace detail

// A mixer's learning rate: the base rate always, or one per weight set
// that starts at kRateInitial and decays to the base (codec 7 on).
enum class Rate : std::uint8_t { Fixed, Decaying };

template <std::size_t Inputs, Rate LearningRate = Rate::Fixed>
class Mixer {
public:
    using Stretched = std::array<std::int32_t, Inputs>;
    static constexpr bool kDecaying = LearningRate == Rate::Decaying;

    // Allocates `weight_sets` weight vectors, every weight at kWeightInitial,
    // and selects set 0. Throws std::bad_alloc if there is no memory.
    explicit Mixer(std::size_t weight_sets) : rows_(weight_sets, initial_row()) {
        assert(weight_sets > 0);
    }

    // Bytes a mixer of `weight_sets` sets allocates.
    [[nodiscard]] static constexpr std::uint64_t memory_bytes(std::size_t weight_sets) noexcept {
        return std::uint64_t{weight_sets} * sizeof(Row);
    }

    // Chooses the weight set that mix() and update() use. Call it between an
    // update() and the next mix().
    void select(std::size_t weight_set) noexcept {
        assert(weight_set < rows_.size());
        selected_ = weight_set;
    }

    // A hint: fetches a weight set that a select() is about to choose.
    // Changes nothing.
    void prefetch(std::size_t weight_set) const noexcept {
        assert(weight_set < rows_.size());
        model::prefetch(&rows_[weight_set]);
    }

    // P(next bit = 1) as a p12 in [kProbMin, kProbMax], given each input's
    // stretched prediction in [-kStretchMax, kStretchMax].
    [[nodiscard]] std::uint32_t mix(const Stretched& st) noexcept {
        // 64 bits: each product is at most kWeightLimit * kStretchMax < 2^30
        // in magnitude, so three of them can already pass 2^31.
        std::int64_t dot = 0;
        const Weights& weights = rows_[selected_].weights;
        // The inputs are kept one at a time in this loop, for speed; the plain
        // form is `st_ = st;` after it. MSVC copied the array wide, just after
        // the caller wrote it narrow, which stalls (a failed store forward).
        for (std::size_t i = 0; i < Inputs; ++i) {
            assert(st[i] >= -kStretchMax && st[i] <= kStretchMax);
            dot += std::int64_t{weights[i]} * st[i];
            st_[i] = st[i];
        }
        const std::int64_t mixed =
            std::clamp<std::int64_t>(dot >> kWeightBits, -kStretchMax, kStretchMax);
        p12_ = squash(static_cast<std::int32_t>(mixed));
        return p12_;
    }

    // Learns from the bit that the last mix() predicted.
    void update(int bit) noexcept {
        assert(bit == 0 || bit == 1);
        // In [-kProbMax, kProbMax]: p12_ is in [kProbMin, kProbMax].
        const std::int32_t error =
            static_cast<std::int32_t>(bit != 0 ? kProbOne : 0U) - static_cast<std::int32_t>(p12_);
        Row& row = rows_[selected_];
        if constexpr (kDecaying) {
            learn_decaying(row, error);
        } else {
            for (std::size_t i = 0; i < Inputs; ++i) {
                // 32 bits suffice: |st * error| < 2^23, so a step is at most
                // 2^10, and a weight at most kWeightLimit = 2^19.
                const std::int32_t step = ((st_[i] * error) + kLearningRounding) >> kLearningShift;
                row.weights[i] = clamp_weight(row.weights[i] + step);
            }
        }
    }

    // A set's current rate, in sixteenths of the base. For tests.
    [[nodiscard]] std::uint16_t rate(std::size_t weight_set) const noexcept
        requires kDecaying
    {
        assert(weight_set < rows_.size());
        return rows_[weight_set].rate;
    }

    // One set's weights. For tests.
    [[nodiscard]] std::span<const std::int32_t, Inputs> weights(
        std::size_t weight_set) const noexcept {
        assert(weight_set < rows_.size());
        return rows_[weight_set].weights;
    }

private:
    using Weights = std::array<std::int32_t, Inputs>;

    using Row =
        std::conditional_t<kDecaying, detail::DecayingRow<Inputs>, detail::PlainRow<Inputs>>;

    [[nodiscard]] static constexpr Row initial_row() noexcept {
        Row row{};
        row.weights.fill(kWeightInitial);
        if constexpr (kDecaying) row.rate = kRateInitial;
        return row;
    }

    // update() at the set's own rate, which then decays. At kRateFinal the
    // step equals the plain one.
    //
    // In 32 bits, with error * rate worked out once, for speed: one multiply
    // per input instead of two. kDecayingStepBound proves nothing overflows.
    void learn_decaying(Row& row, std::int32_t error) noexcept {
        const std::int32_t scaled_error = error * row.rate;
        if (row.rate > kRateFinal) --row.rate;
        for (std::size_t i = 0; i < Inputs; ++i) {
            const std::int32_t step =
                ((st_[i] * scaled_error) + kDecayingRounding) >> kDecayingShift;
            row.weights[i] = clamp_weight(row.weights[i] + step);
        }
    }

    // std::clamp(weight, -kWeightLimit, kWeightLimit), for speed: MSVC
    // compiled std::clamp, which returns a reference, to slower loops.
    [[nodiscard]] static constexpr std::int32_t clamp_weight(std::int32_t weight) noexcept {
        if (weight < -kWeightLimit) return -kWeightLimit;
        if (weight > kWeightLimit) return kWeightLimit;
        return weight;
    }

    static constexpr int kDecayingShift = kLearningShift + kRateBits;
    static constexpr std::int32_t kDecayingRounding = std::int32_t{1} << (kDecayingShift - 1);

    // The largest st * error * rate + rounding can be, in magnitude: |st| is
    // at most kStretchMax, |error| kProbMax and the rate kRateInitial.
    static constexpr std::int64_t kDecayingStepBound =
        (std::int64_t{kStretchMax} * kProbMax * kRateInitial) + kDecayingRounding;
    static_assert(kDecayingStepBound <= std::numeric_limits<std::int32_t>::max(),
                  "a decaying step is worked out in 32 bits");

    std::vector<Row> rows_;
    std::size_t selected_ = 0;
    Stretched st_{};                    // the inputs of the last mix()
    std::uint32_t p12_ = kProbOne / 2;  // the result of the last mix()
};

}  // namespace cpress::model
