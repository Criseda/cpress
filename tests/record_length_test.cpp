// record_length(): finds the length of records, the shortest one and not
// its multiples, and finds none where there are none.
#include "check.hpp"

#include "model/record_length.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace cpress::test {
namespace {

using model::kRecordWindowBytes;

std::size_t length_in(const cpress::Bytes& window) {
    return model::record_length(
        std::span<const std::uint8_t, kRecordWindowBytes>(window.data(), kRecordWindowBytes));
}

void test_finds_records() {
    for (const std::size_t length :
         {std::size_t{8}, std::size_t{28}, std::size_t{333}, model::kMaxRecordBytes}) {
        CHECK(length_in(sample_records(kRecordWindowBytes, length)) == length);
    }
}

void test_finds_none() {
    CHECK(length_in(random_bytes(kRecordWindowBytes, 0x4EC)) == 0);
    CHECK(length_in(sample_records(kRecordWindowBytes, model::kMaxRecordBytes + 1)) == 0);
    // One value throughout repeats at every distance alike.
    CHECK(length_in(cpress::Bytes(kRecordWindowBytes, 7)) == 0);
}

}  // namespace

void run_record_length_tests() {
    test_finds_records();
    test_finds_none();
}

}  // namespace cpress::test
