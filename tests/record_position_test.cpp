// RecordPosition: the byte above and the column, before a record length is
// found, in records, at their ends, and after bytes that are not binary.
#include "check.hpp"

#include "model/record_position.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>

namespace cpress::test {
namespace {

using model::kRecordWindowBytes;
using model::RecordPosition;
using Place = RecordPosition::Place;

constexpr std::size_t kRecord = 28;

// A stream that has just ended with a window of records.
struct Records {
    cpress::Bytes bytes = sample_records(kRecordWindowBytes, kRecord);
    void copy_last(std::span<std::uint8_t> last) const noexcept {
        std::ranges::copy_n(bytes.begin(), std::ssize(last), last.begin());
    }
};

void advance(RecordPosition& position) {
    static const Records records;
    position.advance(records);
}

// Advances over a window of records, so that their length is found.
RecordPosition in_records() {
    RecordPosition position;
    for (std::size_t i = 0; i < kRecordWindowBytes; ++i) {
        CHECK(position.record_bytes() == 0);
        advance(position);
    }
    CHECK(position.record_bytes() == kRecord);
    return position;
}

void test_before_a_length_is_found() {
    RecordPosition position;
    for (std::uint64_t i = 0; i < 10; ++i) {
        CHECK(position.place(0) ==
              (Place{.above = RecordPosition::kDefaultRecordBytes, .column = 0}));
        CHECK(position.place(1) ==
              (Place{.above = RecordPosition::kDefaultRecordBytes - 1, .column = 0}));
        CHECK(position.column_or_default() == i % RecordPosition::kDefaultRecordBytes);
        advance(position);
    }
}

// The place one byte ahead is the place once that byte is reached: the same
// column, and a distance one shorter as seen from one byte earlier.
void test_columns_in_records() {
    RecordPosition position = in_records();
    std::uint64_t column = kRecordWindowBytes % kRecord;
    for (std::size_t i = 0; i < 3 * kRecord; ++i) {
        CHECK(position.place(0) == (Place{.above = kRecord, .column = column}));
        CHECK(position.column_or_default() == column);
        column = (column + 1) % kRecord;
        CHECK(position.place(1) == (Place{.above = kRecord - 1, .column = column}));
        advance(position);
    }
}

void test_resumes_after_other_bytes() {
    RecordPosition position = in_records();
    constexpr std::uint64_t kSkipped = 100;
    for (std::uint64_t i = 0; i < kSkipped; ++i) position.skip();
    position.resume();
    CHECK(position.record_bytes() == kRecord);
    CHECK(position.place(0).column == (kRecordWindowBytes + kSkipped) % kRecord);
}

}  // namespace

void run_record_position_tests() {
    test_before_a_length_is_found();
    test_columns_in_records();
    test_resumes_after_other_bytes();
}

}  // namespace cpress::test
