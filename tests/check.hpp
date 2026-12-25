// Minimal test harness shared by every test group: CHECK, the counters,
// helpers for test data and for driving models, and the declarations of the
// groups that tests/main.cpp runs.
#pragma once

#include "cpress/cpress.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <random>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace cpress::test {

// Counts every CHECK and every failed one. Inline so all groups share them.
inline int g_checks = 0;
inline int g_failures = 0;

// A failed CHECK is counted and reported; the test keeps running so one run
// shows every failure.
#define CHECK(condition)                                                                          \
    do {                                                                                          \
        ++::cpress::test::g_checks;                                                               \
        if (!(condition)) {                                                                       \
            ++::cpress::test::g_failures;                                                         \
            std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: " << #condition << "\n"; \
        }                                                                                         \
    } while (false)

// True if `f` throws cpress::Error.
template <typename F>
bool throws_error(F&& f) {
    try {
        std::forward<F>(f)();
    } catch (const Error&) {
        return true;
    }
    return false;
}

// `count` bytes from a generator seeded with `seed`: the same bytes on every
// platform, so a test that uses them reproduces.
inline cpress::Bytes random_bytes(std::size_t count, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    cpress::Bytes data(count);
    for (std::uint8_t& byte : data) {
        byte = static_cast<std::uint8_t>(rng() >> 56);
    }
    return data;
}

// `count` bytes of text made of a few words in a seeded order: it repeats
// with variations, as real text does, so that a model's contexts, words and
// matches all come into play.
inline cpress::Bytes sample_text(std::size_t count) {
    constexpr std::array<std::string_view, 8> kWords{"the ", "model ", "predicts ", "each ",
                                                     "bit ", "of ",    "text, ",    "Again. "};
    std::mt19937_64 rng(count);
    cpress::Bytes text;
    while (text.size() < count) {
        const std::string_view word = kWords.at(rng() % kWords.size());
        text.insert(text.end(), word.begin(), word.end());
    }
    text.resize(count);
    return text;
}

// `count` bytes shaped like x86 code: a few opcodes and operands, and calls
// of eight functions from everywhere, each a distance from the call.
inline cpress::Bytes sample_code(std::size_t count) {
    constexpr std::array<std::uint8_t, 6> kOpcodes{0x55, 0x8B, 0x89, 0x5D, 0xC3, 0x90};
    std::mt19937_64 rng(count);
    cpress::Bytes code;
    while (code.size() < count) {
        for (std::uint64_t n = 2 + (rng() % 12); n > 0; --n) {
            code.push_back(kOpcodes.at(rng() % kOpcodes.size()));
            code.push_back(static_cast<std::uint8_t>(0xC0 + (rng() % 32)));
        }
        const auto target = static_cast<std::uint32_t>((rng() % 8) * 4096);
        const std::uint32_t distance = target - static_cast<std::uint32_t>(code.size() + 5);
        code.push_back(0xE8);
        for (int shift = 0; shift < 32; shift += 8) {
            code.push_back(static_cast<std::uint8_t>(distance >> shift));
        }
    }
    code.resize(count);
    return code;
}

// `count` bytes of records of `record_bytes`, at least 8: a counter of two
// bytes, two random bytes, and the rest the same in every record.
inline cpress::Bytes sample_records(std::size_t count, std::size_t record_bytes) {
    std::mt19937_64 rng(count);
    const cpress::Bytes fixed = random_bytes(record_bytes, 0xF1E1D);
    cpress::Bytes records(count);
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t record = i / record_bytes;
        switch (const std::size_t column = i % record_bytes) {
            case 0:
            case 1:
                records[i] = static_cast<std::uint8_t>(record >> (8 * column));
                break;
            case 2:
            case 3:
                records[i] = static_cast<std::uint8_t>(rng() >> 56);
                break;
            default:
                records[i] = fixed[column];
                break;
        }
    }
    return records;
}

// The prediction at every bit of `data`, coded through `model` most
// significant bit first, as the bitwise driver codes it. `before_byte(i)` is
// called before byte i and `after_bit(k)` after the kth bit of each byte,
// 1 to 8, where the driver gives its hints.
template <typename Model, typename BeforeByte, typename AfterBit>
std::vector<std::uint32_t> predictions(Model& model, cpress::ByteView data, BeforeByte before_byte,
                                       AfterBit after_bit) {
    std::vector<std::uint32_t> p12s;
    p12s.reserve(data.size() * 8);
    for (std::size_t i = 0; i < data.size(); ++i) {
        before_byte(i);
        for (int shift = 7; shift >= 0; --shift) {
            p12s.push_back(model.predict());
            model.update((data[i] >> shift) & 1);
            after_bit(8 - shift);
        }
    }
    return p12s;
}

template <typename Model, typename BeforeByte>
std::vector<std::uint32_t> predictions(Model& model, cpress::ByteView data,
                                       BeforeByte before_byte) {
    return predictions(model, data, before_byte, [](int /*bits*/) {});
}

template <typename Model>
std::vector<std::uint32_t> predictions(Model& model, cpress::ByteView data) {
    return predictions(model, data, [](std::size_t /*byte*/) {});
}

// True if `address` is a multiple of `alignment`.
inline bool is_aligned(const void* address, std::size_t alignment) {
    return std::bit_cast<std::uintptr_t>(address) % alignment == 0;
}

// Test groups, run in this order by main(). `files` are extra command-line
// arguments: paths to round-trip through every codec.
void run_coder_tests();
void run_order0_tests();
void run_logistic_tests();
void run_counter_tests();
void run_context_table_tests();
void run_mixer_tests();
void run_byte_classes_tests();
void run_mix6_tests();
void run_state_table_tests();
void run_probability_map_tests();
void run_table_allocator_tests();
void run_history_table_tests();
void run_run_table_tests();
void run_match_model_tests();
void run_recovering_match_model_tests();
void run_lane_mixer_tests();
void run_followers_tests();
void run_record_length_tests();
void run_record_position_tests();
void run_apm_tests();
void run_context_mix_tests();
void run_words5_model_tests();
void run_words6_model_tests();
void run_flag_model_tests();
void run_golden_tests();
void run_itch_schema_tests();
void run_residual_tests();
void run_field_coder_tests();
void run_order_table_tests();
void run_message_model_tests();
void run_stream_tests();
void run_message_file_tests();
void run_word_counts_tests();
void run_word_transform_tests();
void run_block_profile_tests();
void run_x86_targets_tests();
void run_segments_tests();
void run_little_endian_tests();
void run_roundtrip_tests(std::span<const char* const> files);

}  // namespace cpress::test
