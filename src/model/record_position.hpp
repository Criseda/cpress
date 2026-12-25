// RecordPosition: where the byte about to be coded falls in the records
// that binary data is made of: which byte is above it, the same field of
// the record before, and which column it is in.
//
// Every kRecordWindowBytes of the stream it looks for the record length
// again (record_length.hpp). Until one is found, the byte above is
// kDefaultRecordBytes back.
//
// Bytes that are not binary are only counted. After them, resume().
#pragma once

#include "model/record_length.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace cpress::model {

// Holds the bytes coded so far, and copies out as many of the last as asked.
template <typename T>
concept CodedBytes = requires(const T& coded, std::span<std::uint8_t> last) {
    { coded.copy_last(last) } noexcept;
};

class RecordPosition {
public:
    static constexpr std::uint64_t kDefaultRecordBytes = 4;

    // Throws std::bad_alloc if there is no memory.
    RecordPosition() : window_(kRecordWindowBytes) {}

    [[nodiscard]] static constexpr std::uint64_t memory_bytes() noexcept {
        return kRecordWindowBytes;
    }

    // A byte that is not binary has been coded.
    void skip() noexcept {
        ++position_;
    }

    // A binary byte has been coded, the last of `coded`, which is read only
    // when the length is due to be looked for.
    template <CodedBytes Coded>
    void advance(const Coded& coded) noexcept {
        ++position_;
        if (record_bytes_ != 0 && ++column_ == record_bytes_) column_ = 0;
        if (position_ % kRecordWindowBytes != 0) return;
        coded.copy_last(window_);
        record_bytes_ = record_length(std::span<const std::uint8_t, kRecordWindowBytes>(window_));
        resume();
    }

    // Finds the column again, after skip() or a new record length.
    void resume() noexcept {
        column_ = record_bytes_ == 0 ? 0 : position_ % record_bytes_;
    }

    // The record length found last, or 0.
    [[nodiscard]] std::uint64_t record_bytes() const noexcept {
        return record_bytes_;
    }

    // The byte above and the column, for the byte `ahead` bytes after the
    // one about to be coded: 0 or 1. The byte above is given as a distance
    // back from the one about to be coded. The column is 0 without a record
    // length.
    struct Place {
        std::uint64_t above;
        std::uint64_t column;

        friend bool operator==(const Place&, const Place&) = default;
    };
    [[nodiscard]] Place place(std::uint64_t ahead) const noexcept {
        static_assert(kMinRecordBytes > 1, "the byte above the next one is known");
        assert(ahead <= 1);
        const std::uint64_t record = record_bytes_ != 0 ? record_bytes_ : kDefaultRecordBytes;
        const std::uint64_t column = column_ + ahead;
        return {.above = record - ahead, .column = column >= record_bytes_ ? 0 : column};
    }

    // The column of the byte about to be coded; without a record length, in
    // records of kDefaultRecordBytes.
    [[nodiscard]] std::uint64_t column_or_default() const noexcept {
        return record_bytes_ != 0 ? column_ : position_ % kDefaultRecordBytes;
    }

private:
    std::uint64_t position_ = 0;        // bytes of the stream so far
    std::uint64_t record_bytes_ = 0;    // the record length, or 0
    std::uint64_t column_ = 0;          // position_ in the record; 0 without one
    std::vector<std::uint8_t> window_;  // the bytes record_length() looks at
};

}  // namespace cpress::model
