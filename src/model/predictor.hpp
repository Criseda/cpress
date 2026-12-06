// The Predictor concept and the probability convention shared by the coder
// and every model.
#pragma once

#include <concepts>
#include <cstdint>
#include <optional>

namespace cpress::model {

// A prediction is P(next bit = 1) in kProbBits bits, kProbMin to kProbMax:
// never 0 or 4096, so no bit is impossible. Named with a `p12` suffix or
// prefix. Bytes are coded most significant bit first.
inline constexpr int kProbBits = 12;
inline constexpr std::uint32_t kProbOne = 1U << kProbBits;  // probability 1.0, never produced
inline constexpr std::uint32_t kProbMax = kProbOne - 1;
inline constexpr std::uint32_t kProbMin = 1;

// A model that predicts a stream of bits one at a time.
//
//   predict()    P(next bit = 1) as a p12 in [kProbMin, kProbMax].
//   update(bit)  learns the bit that was actually coded.
//
// The contract, which the concept cannot express:
//   - predict() and update(bit) alternate strictly, once per bit.
//   - predict() depends only on earlier bits, so the decoder can rebuild it.
//   - Equal construction and equal bits give equal predictions on every
//     platform: integer arithmetic only.
//   - Both are noexcept and allocation-free; construction may allocate.
template <typename P>
concept Predictor = requires(P& p, int bit) {
    { p.predict() } noexcept -> std::same_as<std::uint32_t>;
    { p.update(bit) } noexcept -> std::same_as<void>;
};

// A Predictor that can be told what is coming, to fetch memory early.
//
//   prefetch_after(byte, next)  at a byte boundary, the next two bytes known
//   prefetch_from_match()       at a byte boundary, bytes unknown: guess
//   prefetch_decoded(bits)      after a decoded bit, `bits` of the byte known
//
// All are hints: with or without them, predictions are identical. noexcept
// and allocation-free.
template <typename P>
concept Prefetching = Predictor<P> && requires(P& p, std::uint32_t byte, int bits) {
    { p.prefetch_after(byte, byte) } noexcept;
    { p.prefetch_from_match() } noexcept;
    { p.prefetch_decoded(bits) } noexcept;
};

// A Predictor that can code a byte it is sure of as one flag: "the byte is
// my guess". A flag that hits leaves the byte no bits.
//
//   offer_flag()      at each byte boundary: whether the byte has a flag
//   guess()           the byte claimed, and
//   predict_flag()    P(the byte is the guess); both only after offer_flag()
//                     returned true, before update_flag()
//   update_flag(hit)  the outcome; on a miss the bits follow
//   forced_bit()      before each bit: the bit, if any other would make the
//                     byte the ruled-out guess; learned, but not coded
//
// Both directions make the same calls in the same order. noexcept and
// allocation-free.
template <typename P>
concept Flagging = Predictor<P> && requires(P& p, const P& c, int hit) {
    { p.offer_flag() } noexcept -> std::same_as<bool>;
    { c.guess() } noexcept -> std::same_as<std::uint32_t>;
    { c.predict_flag() } noexcept -> std::same_as<std::uint32_t>;
    { p.update_flag(hit) } noexcept -> std::same_as<void>;
    { c.forced_bit() } noexcept -> std::same_as<std::optional<int>>;
};

}  // namespace cpress::model
