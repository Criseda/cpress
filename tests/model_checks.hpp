// Checks every context-mixing text model is held to, whatever its codec:
// the hints fetch the keys the model then uses and change no byte, and the
// word length counts letters. Templates on the model; each model's test
// file calls them.
#pragma once

#include "check.hpp"

#include "codec/bitwise.hpp"
#include "model/history_table.hpp"
#include "model/predictor.hpp"
#include "model/run_table.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

namespace cpress::test {

// The inputs the hint tests run over: text, where matches run and the
// decoder's guess is often right, and random bytes, where it is not.
inline std::array<cpress::Bytes, 2> hint_inputs() {
    return {sample_text(8192), random_bytes(8192, 41)};
}

// Text one sentence long, repeated: after its first few copies a long
// match predicts every byte.
inline cpress::Bytes repeated_sentence(std::size_t count) {
    constexpr std::string_view kSentence = "The match model has seen this sentence before. ";
    cpress::Bytes text;
    while (text.size() < count) text.insert(text.end(), kSentence.begin(), kSentence.end());
    text.resize(count);
    return text;
}

// The word length: the letters since the last byte that is not one,
// counting the transform's codes (128 and up) as letters, as the word
// contexts do.
template <typename Model>
void test_word_length_counts_letters() {
    constexpr std::array<std::pair<std::string_view, std::uint32_t>, 5> kCases{
        {{"", 0}, {"the", 3}, {"the ", 0}, {"a Zebra", 5}, {"x\xC3\xBC", 3}}};
    for (const auto& [prefix, length] : kCases) {
        typename Model::ByteContext context;
        for (const char c : prefix)
            context = Model::next_context(context, static_cast<std::uint8_t>(c));
        CHECK(context.word_length == length);
    }
}

// Whether every table of `model` has selected the slot of its key in
// `keys`: in the bucket locate() gives the key, with the key's check. A
// RunTable may select a scratch slot for a run, so of one, whether it
// selected the key (run_table_test.cpp holds the slot to the key's line).
template <typename Model>
bool selects(const Model& model, const std::array<std::uint64_t, Model::kTables>& keys) {
    for (std::size_t i = 0; i < Model::kTables; ++i) {
        const typename Model::Table& table = model.table(i);
        if constexpr (std::is_same_v<typename Model::Table, model::RunTable>) {
            if (table.selected_key() != keys.at(i)) return false;
        } else {
            const model::HistoryTable::Location location = table.locate(keys.at(i));
            if (table.selected_slot() / model::HistoryTable::kWays != location.bucket ||
                table.selected_check() != location.check) {
                return false;
            }
        }
    }
    return true;
}

// Whether two byte contexts are the same: the word keys follow from the
// words.
template <typename Context>
bool same_context(const Context& a, const Context& b) {
    return a.history == b.history && a.words.word == b.words.word &&
           a.words.previous == b.words.previous && a.classes == b.classes &&
           a.word_length == b.word_length;
}

// Starts coding `byte` as the bitwise driver does: a Flagging model may
// code it as a flag first. Whether its bits follow.
template <typename Model>
bool start_byte(Model& model, std::uint8_t byte) {
    if constexpr (model::Flagging<Model>) {
        if (model.offer_flag()) {
            const int hit = byte == model.guess() ? 1 : 0;
            model.update_flag(hit);
            return hit == 0;
        }
    }
    return true;
}

// The keys are the keys. Before each byte, lookahead() from the true bytes,
// which is what prefetch_after() fetches, names the slot every table then
// selects at both nibbles of the byte after, and the context the model is
// in when that byte starts. A byte a flag codes selects no slots.
template <typename Model>
void test_prefetched_keys_are_the_keys_used() {
    for (const cpress::Bytes& data : hint_inputs()) {
        Model model(Model::kMinLevel);
        std::optional<typename Model::Lookahead> ahead;  // for the byte about to be coded
        bool first_nibbles = true;
        bool second_nibbles = true;
        bool contexts = true;
        for (std::size_t i = 0; i < data.size(); ++i) {
            std::optional<typename Model::Lookahead> after;
            if (i + 1 < data.size()) after = model.lookahead(data[i], data[i + 1]);
            if (ahead) contexts = contexts && same_context(ahead->context, model.context());
            if (!start_byte(model, data[i])) {
                ahead = after;
                continue;
            }
            for (int shift = 7; shift >= 0; --shift) {
                if (ahead && shift == 7)
                    first_nibbles = first_nibbles && selects(model, ahead->first_nibble);
                if (ahead && shift == 3)
                    second_nibbles = second_nibbles && selects(model, ahead->second_nibble);
                static_cast<void>(model.predict());
                model.update((data[i] >> shift) & 1);
            }
            ahead = after;
        }
        CHECK(first_nibbles);
        CHECK(second_nibbles);
        CHECK(contexts);
    }
}

// The decoder's candidates include what is used. After the bits
// prefetch_decoded() waits for, the candidate the byte's next bit picks
// is, for the second nibble, the slot every table selects, and, for the
// next byte, the context the model is in when it starts.
template <typename Model>
void test_decoded_candidates_are_the_keys_used() {
    static_assert(Model::kSecondNibbleBits < 4 && Model::kNextByteBits < 8);
    for (const cpress::Bytes& data : hint_inputs()) {
        Model model(Model::kMinLevel);
        bool second_nibbles = true;
        bool next_bytes = true;
        for (const std::uint8_t byte : data) {
            if (!start_byte(model, byte)) continue;
            std::array<std::array<std::uint64_t, Model::kTables>, 2> nibbles{};
            std::array<typename Model::ByteContext, 2> contexts{};
            for (int bits = 1; bits <= 8; ++bits) {
                static_cast<void>(model.predict());
                model.update((byte >> (8 - bits)) & 1);
                if (bits == Model::kSecondNibbleBits) nibbles = model.second_nibble_candidates();
                if (bits == Model::kNextByteBits) contexts = model.next_byte_candidates();
                if (bits == 4) {  // the second nibble's slots are selected now
                    const auto last_bit = static_cast<std::size_t>((byte >> 4) & 1);
                    second_nibbles = second_nibbles && selects(model, nibbles.at(last_bit));
                }
            }
            const auto last_bit = static_cast<std::size_t>(byte & 1);
            next_bytes = next_bytes && same_context(contexts.at(last_bit), model.context());
        }
        CHECK(second_nibbles);
        CHECK(next_bytes);
    }
}

// A Flagging model without its hints: Flagging, but not Prefetching, so
// the driver gives it none.
template <typename Model>
class Unhinted {
public:
    explicit Unhinted(int level) : model_(level) {}
    [[nodiscard]] std::uint32_t predict() noexcept {
        return model_.predict();
    }
    void update(int bit) noexcept {
        model_.update(bit);
    }
    [[nodiscard]] bool offer_flag() noexcept {
        return model_.offer_flag();
    }
    [[nodiscard]] std::uint32_t guess() const noexcept {
        return model_.guess();
    }
    [[nodiscard]] std::uint32_t predict_flag() const noexcept {
        return model_.predict_flag();
    }
    void update_flag(int hit) noexcept {
        model_.update_flag(hit);
    }
    [[nodiscard]] std::optional<int> forced_bit() const noexcept {
        return model_.forced_bit();
    }

private:
    Model model_;
};

// The hints change no byte. The driver gives a Flagging model every hint,
// and its flag a prefetch of its own; without them it codes the same
// payload, and each decodes the other's.
template <typename Model>
void test_flag_hints_change_no_byte() {
    for (const cpress::Bytes& data :
         {repeated_sentence(16384), sample_text(16384), random_bytes(4096, 0x41)}) {
        cpress::Bytes hinted;
        Model encoder(Model::kMinLevel);
        codec::encode_bitwise(encoder, data, hinted);
        cpress::Bytes plain;
        Unhinted<Model> plain_encoder(Model::kMinLevel);
        codec::encode_bitwise(plain_encoder, data, plain);
        CHECK(hinted == plain);

        cpress::Bytes decoded;
        Unhinted<Model> decoder(Model::kMinLevel);
        codec::decode_bitwise(decoder, hinted, data.size(), decoded);
        CHECK(decoded == data);
    }
}

}  // namespace cpress::test
