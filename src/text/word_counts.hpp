// WordCounts: how often each distinct word of an input occurs, from which
// the word transform chooses its dictionary. An input may hold any number
// of distinct words, so a word costs as few bytes as is simple.
//
// A word has a record, in the order the words were first seen:
//
//   size  field
//   8     its count, in the machine's own byte order
//   1     its length
//   ...   its letters
//
// Records are packed into chunks and never move. An open-addressing hash
// table with linear probing finds them.
//
// Memory: a word's letters, 9 bytes, and its share of the table: 11 bytes
// when that is three quarters full, 21 when it has just doubled.
#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace cpress::text {

class WordCounts {
public:
    // The longest word a record's length byte can state.
    static constexpr std::size_t kMaxLetters = std::numeric_limits<std::uint8_t>::max();

    WordCounts() : slots_(kFirstSlots, kEmpty) {}

    // Counts one more `word`, of at most kMaxLetters. Throws std::bad_alloc
    // if there is no memory, and is then of no more use.
    void add(std::string_view word) {
        assert(word.size() <= kMaxLetters);
        const std::uint64_t hash = hash_of(word);
        std::uint64_t& slot = slots_[find(word, hash)];
        if (slot != kEmpty) {
            char* const record = record_at(slot);
            store_count(record, load_count(record) + 1);
            return;
        }
        slot = slot_for(hash, append(word));
        ++words_;
        if (words_ * kMostFullDenominator > slots_.size() * kMostFullNumerator) grow();
    }

    // Calls visit(word, count) for each distinct word, in the order they
    // were first seen. A word is a view, valid while this lives.
    template <typename Visit>
    void for_each(Visit visit) const {
        for_each_record([&](std::uint64_t /*position*/, const char* record) {
            visit(word_of(record), load_count(record));
        });
    }

private:
    // A slot is empty, or a record's position in its low kPositionBits and
    // above them the top bits of the word's hash, which tell most words
    // apart without reading their records.
    static constexpr std::uint64_t kEmpty = std::numeric_limits<std::uint64_t>::max();
    static constexpr int kPositionBits = 48;
    static constexpr std::uint64_t kPositionMask = (std::uint64_t{1} << kPositionBits) - 1;

    // The table's size is a power of two, and it doubles once it is more
    // than three quarters full.
    static constexpr std::size_t kFirstSlots = std::size_t{1} << 12;
    static constexpr std::size_t kMostFullNumerator = 3;
    static constexpr std::size_t kMostFullDenominator = 4;

    // A position is a chunk's index, then an offset in it.
    static constexpr int kChunkBits = 20;
    static constexpr std::size_t kChunkBytes = std::size_t{1} << kChunkBits;

    static constexpr std::size_t kCountBytes = sizeof(std::uint64_t);
    static constexpr std::size_t kLettersOffset = kCountBytes + 1;
    static_assert(kLettersOffset + kMaxLetters <= kChunkBytes, "a record fits in a chunk");

    [[nodiscard]] static std::uint64_t hash_of(std::string_view word) noexcept {
        return std::hash<std::string_view>{}(word);
    }
    [[nodiscard]] static std::uint64_t slot_for(std::uint64_t hash,
                                                std::uint64_t position) noexcept {
        assert(position < kPositionMask);  // so that no slot in use equals kEmpty
        return (hash & ~kPositionMask) | position;
    }

    [[nodiscard]] static std::uint64_t load_count(const char* record) noexcept {
        std::uint64_t count = 0;
        std::memcpy(&count, record, kCountBytes);
        return count;
    }
    static void store_count(char* record, std::uint64_t count) noexcept {
        std::memcpy(record, &count, kCountBytes);
    }
    [[nodiscard]] static std::string_view word_of(const char* record) noexcept {
        const auto letters = static_cast<std::uint8_t>(record[kCountBytes]);
        return {record + kLettersOffset, letters};
    }

    [[nodiscard]] char* record_at(std::uint64_t slot) noexcept {
        const std::uint64_t position = slot & kPositionMask;
        std::string& chunk = chunks_[static_cast<std::size_t>(position >> kChunkBits)];
        return chunk.data() + (position & (kChunkBytes - 1));
    }

    // The index of the slot that holds `word`, or of the empty one where it
    // belongs. There is always an empty one: the table is never full.
    [[nodiscard]] std::size_t find(std::string_view word, std::uint64_t hash) noexcept {
        const std::size_t mask = slots_.size() - 1;
        std::size_t i = static_cast<std::size_t>(hash) & mask;
        while (slots_[i] != kEmpty) {
            const bool same_top_bits = ((slots_[i] ^ hash) & ~kPositionMask) == 0;
            if (same_top_bits && word_of(record_at(slots_[i])) == word) break;
            i = (i + 1) & mask;
        }
        return i;
    }

    // Adds a record of `word`, counted once, and returns its position.
    std::uint64_t append(std::string_view word) {
        const std::size_t bytes = kLettersOffset + word.size();
        if (chunks_.empty() || chunks_.back().size() + bytes > kChunkBytes) {
            chunks_.emplace_back().reserve(kChunkBytes);
        }
        std::string& chunk = chunks_.back();
        const std::size_t offset = chunk.size();
        chunk.append(kCountBytes, '\0');
        chunk.push_back(static_cast<char>(word.size()));
        chunk.append(word);
        store_count(chunk.data() + offset, 1);
        return (std::uint64_t{chunks_.size() - 1} << kChunkBits) | offset;
    }

    // Doubles the table, filling the new one from the records. The old one
    // is freed first, so that the two are never held at once.
    void grow() {
        const std::size_t size = slots_.size() * 2;
        slots_ = std::vector<std::uint64_t>();
        slots_.resize(size, kEmpty);
        for_each_record([&](std::uint64_t position, const char* record) {
            const std::uint64_t hash = hash_of(word_of(record));
            std::size_t i = static_cast<std::size_t>(hash) & (size - 1);
            while (slots_[i] != kEmpty) i = (i + 1) & (size - 1);
            slots_[i] = slot_for(hash, position);
        });
    }

    // Calls visit(position, record) for each record, in order.
    template <typename Visit>
    void for_each_record(Visit visit) const {
        for (std::size_t i = 0; i < chunks_.size(); ++i) {
            const std::string& chunk = chunks_[i];
            std::size_t offset = 0;
            while (offset < chunk.size()) {
                const char* const record = chunk.data() + offset;
                visit((std::uint64_t{i} << kChunkBits) | offset, record);
                offset += kLettersOffset + word_of(record).size();
            }
        }
    }

    std::vector<std::uint64_t> slots_;
    std::vector<std::string> chunks_;  // each of capacity kChunkBytes, so records stay put
    std::size_t words_ = 0;            // distinct words, one record each
};

}  // namespace cpress::text
