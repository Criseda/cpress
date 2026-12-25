// record_length(): finds the length of the records binary data is made of,
// so that the byte one record back, the same field of the last record, can
// be a context.
//
// In records of n bytes a byte often equals the one n before it. So for each
// candidate distance it counts how often that holds, in kSamples samples
// spread over a window of recent bytes.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace cpress::model {

inline constexpr std::size_t kRecordWindowBytes = std::size_t{32} * 1024;
inline constexpr std::size_t kMinRecordBytes = 2;
inline constexpr std::size_t kMaxRecordBytes = 1100;

namespace detail {

inline constexpr std::size_t kSamples = 8;
inline constexpr std::size_t kSampleBytes = 256;
inline constexpr std::size_t kSampleSpacing = (kRecordWindowBytes - kMaxRecordBytes) / kSamples;
static_assert(kSampleSpacing >= kSampleBytes, "samples do not overlap");

// A record length is believed if it repeats this many more bytes than the
// average distance, of the kSamples * kSampleBytes compared.
inline constexpr std::uint32_t kLeastExcess = 60;

// How many sampled bytes of `window` equal the byte `distance` before them.
[[nodiscard]] inline std::uint32_t repeats_at(
    std::span<const std::uint8_t, kRecordWindowBytes> window, std::size_t distance) noexcept {
    std::uint32_t repeats = 0;
    for (std::size_t sample = 1; sample <= kSamples; ++sample) {
        const std::uint8_t* bytes = &window[kRecordWindowBytes - (sample * kSampleSpacing)];
        const std::uint8_t* earlier = bytes - distance;  // in the window: see kSampleSpacing
        for (std::size_t i = 0; i < kSampleBytes; ++i) {
            repeats += static_cast<std::uint32_t>(bytes[i] == earlier[i]);
        }
    }
    return repeats;
}

}  // namespace detail

// The length of the records in `window`, kMinRecordBytes to kMaxRecordBytes,
// or 0 if it does not look like records.
[[nodiscard]] inline std::size_t record_length(
    std::span<const std::uint8_t, kRecordWindowBytes> window) noexcept {
    // A distance of 1 counts towards the average but is no record.
    std::uint32_t total = detail::repeats_at(window, 1);
    std::size_t best = 0;
    std::uint32_t best_repeats = 0;
    for (std::size_t distance = kMinRecordBytes; distance <= kMaxRecordBytes; ++distance) {
        const std::uint32_t repeats = detail::repeats_at(window, distance);
        total += repeats;
        // Multiples of the record length repeat as well, so a longer one has
        // to be better by half.
        if (best == 0 || repeats > best_repeats + (best_repeats / 2)) {
            best = distance;
            best_repeats = repeats;
        }
    }
    const std::uint32_t average = total / static_cast<std::uint32_t>(kMaxRecordBytes);
    return best_repeats > average + detail::kLeastExcess ? best : 0;
}

}  // namespace cpress::model
