// The x86 step: calls of one function get the same operand wherever they
// are, and every block comes back, code or not.
#include "check.hpp"

#include "codec/x86_targets.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <random>

namespace cpress::test {
namespace {

using codec::make_targets_absolute;
using codec::make_targets_relative;

// Two calls of the address 0x12345, from places 0x20 bytes apart; then the
// same block 0x1000 bytes further into the input, whose targets are too.
void test_targets_are_absolute() {
    cpress::Bytes block(0x40, 0x90);
    const auto call = [&](std::size_t at, std::uint32_t target) {
        const std::uint32_t distance = target - static_cast<std::uint32_t>(at + 5);
        block.at(at) = 0xE8;
        for (std::size_t i = 0; i < 4; ++i) {
            block.at(at + 1 + i) = static_cast<std::uint8_t>(distance >> (8 * i));
        }
    };
    call(0x08, 0x12345);
    call(0x28, 0x12345);

    const auto operand = [](const cpress::Bytes& bytes, std::size_t at) {
        return std::array{bytes.at(at + 1), bytes.at(at + 2), bytes.at(at + 3), bytes.at(at + 4)};
    };
    cpress::Bytes absolute = block;
    make_targets_absolute(absolute, 0);
    CHECK((operand(absolute, 0x08) == std::array<std::uint8_t, 4>{0x01, 0x23, 0x45, 0x00}));
    CHECK(operand(absolute, 0x28) == operand(absolute, 0x08));

    cpress::Bytes further = block;
    make_targets_absolute(further, 0x1000);
    CHECK((operand(further, 0x08) == std::array<std::uint8_t, 4>{0x01, 0x33, 0x45, 0x00}));
}

bool comes_back(const cpress::Bytes& block, std::uint64_t position) {
    cpress::Bytes copy = block;
    make_targets_absolute(copy, position);
    make_targets_relative(copy, position);
    return copy == block;
}

// Bytes drawn from the few the step looks at, so that instructions overlap
// at every distance and one's operand holds another's opcode and marker. A
// step that scans forward both ways fails this.
void test_every_block_comes_back() {
    constexpr std::array<std::uint8_t, 6> kBytes{0xE8, 0xE9, 0x0F, 0x80, 0x00, 0xFF};
    // NOLINTNEXTLINE(bugprone-random-generator-seed): a fixed seed keeps the test reproducible.
    std::mt19937_64 rng(0xE8E9);
    int failed = 0;
    for (int round = 0; round < 20'000; ++round) {
        cpress::Bytes block(rng() % 40);
        std::ranges::generate(block, [&] {
            return rng() % 8 == 0 ? static_cast<std::uint8_t>(rng() >> 56)
                                  : kBytes.at(rng() % kBytes.size());
        });
        if (!comes_back(block, rng() >> (rng() % 64))) ++failed;
    }
    CHECK(failed == 0);
    CHECK(comes_back(sample_code(100'000), 12'345));
    CHECK(comes_back(random_bytes(100'000, 0x86), ~std::uint64_t{0}));
}

}  // namespace

void run_x86_targets_tests() {
    test_targets_are_absolute();
    test_every_block_comes_back();
}

}  // namespace cpress::test
