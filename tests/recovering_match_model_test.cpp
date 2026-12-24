// RecoveringMatchModel tests: a repeat is predicted to its end and across a
// changed byte, until too many bets are wrong; the longer of two repeats is
// found; and nothing older than the buffer is used.
#include "check.hpp"

#include "model/recovering_match_model.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace cpress::test {
namespace {

using model::RecoveringMatchModel;

// Sizes with room to spare, so that no two contexts of these short texts
// share a hash slot.
constexpr int kBufferBits = 16;
constexpr int kHashBits = 16;
constexpr std::uint32_t kMinLength = 4;

// A match model and what the text model keeps for it: the bytes so far.
struct Driven {
    RecoveringMatchModel model{kBufferBits, kHashBits, kMinLength};
    std::uint64_t history = 0;
};

// Feeds a byte as the text model does. Whether a match ran and expected
// every bit of it.
bool feed_byte(Driven& driven, std::uint8_t byte) {
    std::uint32_t partial = 1;
    for (int shift = 7; shift >= 0; --shift) {
        const int bit = (byte >> shift) & 1;
        static_cast<void>(driven.model.predict(partial));
        driven.model.update(bit);
        partial = (partial * 2) + static_cast<std::uint32_t>(bit);
    }
    const bool agreed = driven.model.length() > 0;
    driven.history = (driven.history << 8) | byte;
    driven.model.push_byte(driven.history);
    return agreed;
}

template <typename Text>
void feed(Driven& driven, const Text& text) {
    for (const auto c : text) static_cast<void>(feed_byte(driven, static_cast<std::uint8_t>(c)));
}

// Whether, from here on, a match expects each byte of `text`, and says so
// ahead of it.
bool expects(Driven& driven, std::string_view text) {
    bool right = true;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto byte = static_cast<std::uint8_t>(text[i]);
        right = right && driven.model.predicted_byte(0) == byte;
        if (i + 1 < text.size()) {
            right =
                right && driven.model.predicted_byte(1) == static_cast<std::uint8_t>(text[i + 1]);
        }
        right = feed_byte(driven, byte) && right;
    }
    return right;
}

constexpr std::string_view kText =
    "A match model bets that the byte which followed these bytes last time "
    "follows them again; this sentence is long enough to prove it.";

void test_predicts_a_repeat_to_its_end() {
    Driven driven;
    feed(driven, kText);
    feed(driven, kText.substr(0, kMinLength));
    CHECK(driven.model.length() == kMinLength);
    CHECK(expects(driven, kText.substr(kMinLength)));
    CHECK(driven.model.mixer_context() == RecoveringMatchModel::kMixerContexts - 1);
}

// Learned from a few repeats, both predictions lean towards the bit
// expected; without a match both say nothing.
void test_predictions_learn_to_trust_the_match() {
    Driven driven;
    const RecoveringMatchModel::Prediction none = driven.model.predict(1);
    CHECK(none.by_length == 0);
    CHECK(none.by_expected == 0);
    for (int i = 0; i < 20; ++i) feed(driven, kText);
    const std::uint32_t expected = driven.model.predicted_byte(0);
    const RecoveringMatchModel::Prediction prediction = driven.model.predict(1);
    const int sign = (expected & 0x80) != 0 ? 1 : -1;
    CHECK(prediction.by_length * sign > 200);
    CHECK(prediction.by_expected * sign > 200);
}

// The repeat with one byte changed: that byte is not expected, the next
// one is, though no lookup can have found the place again yet.
void test_goes_on_after_a_changed_byte() {
    constexpr std::size_t kChanged = 40;
    Driven driven;
    feed(driven, kText);
    feed(driven, kText.substr(0, kChanged));
    CHECK(!feed_byte(driven, '#'));
    CHECK(driven.model.length() == 1);
    CHECK(expects(driven, kText.substr(kChanged + 1)));
}

// Sixteen wrong bets in a row end the match, and fifteen do not.
void test_gives_up_after_sixteen_misses() {
    constexpr std::size_t kChanged = 40;
    Driven driven;
    feed(driven, kText);
    feed(driven, kText.substr(0, kChanged));
    // Bytes the text does not hold, no two alike, so nothing matches them.
    for (std::uint8_t byte = 0x80; byte < 0x80 + 15; ++byte) {
        static_cast<void>(feed_byte(driven, byte));
    }
    CHECK(driven.model.length() == 1);
    CHECK(driven.model.predicted_byte(0) == static_cast<std::uint8_t>(kText[kChanged + 15]));
    static_cast<void>(feed_byte(driven, 0x80 + 15));
    CHECK(driven.model.length() == 0);
}

// "one two three four five" is followed by 'A', and later its last bytes,
// after others, by 'B'. After the whole of it again, the longer repeat
// wins over the more recent.
void test_finds_the_longer_repeat() {
    constexpr std::string_view kLong = "one two three four five";
    Driven driven;
    feed(driven, std::string(kLong) + "A; and another five" + "B; ");
    feed(driven, kLong);
    CHECK(driven.model.length() >= kLong.size());
    CHECK(driven.model.predicted_byte(0) == 'A');
}

// With a minimum of six, five bytes that agree are no match.
void test_min_length_can_change() {
    for (const auto& [min_length, length] : {std::pair{4U, 5U}, std::pair{6U, 0U}}) {
        Driven driven;
        driven.model.set_min_length(min_length);
        feed(driven, std::string_view("[abcde1] (abcde"));
        CHECK(driven.model.length() == length);
    }
}

void test_bytes_back() {
    Driven driven;
    feed(driven, std::string_view("0123456789"));
    CHECK(driven.model.byte_back(1) == '9');
    CHECK(driven.model.byte_back(10) == '0');
    cpress::Bytes last(4);
    driven.model.copy_last(last);
    CHECK((last == cpress::Bytes{'6', '7', '8', '9'}));
}

// Feeds `size` random bytes, then the first few of them again, to a model
// whose buffer holds 1 KiB. Whether that finds a match.
bool found_at_distance(std::size_t size) {
    constexpr int kSmallBuffer = 10;
    const cpress::Bytes block = random_bytes(size, 0xB10C);
    Driven driven{.model = RecoveringMatchModel(kSmallBuffer, kHashBits, kMinLength)};
    feed(driven, block);
    feed(driven, cpress::ByteView(block).first(kMinLength));
    return driven.model.length() > 0;
}

// A copy at distance d has 1024 - d bytes before it still in the buffer,
// and needs kMinLength of them to agree. With ASan this also shows that
// wrapping round the buffer reads nothing outside it.
void test_nothing_older_than_the_buffer_is_used() {
    CHECK(found_at_distance(1024 - kMinLength));
    CHECK(!found_at_distance(1024 - kMinLength + 1));
    CHECK(!found_at_distance(1024));
}

}  // namespace

void run_recovering_match_model_tests() {
    test_predicts_a_repeat_to_its_end();
    test_predictions_learn_to_trust_the_match();
    test_goes_on_after_a_changed_byte();
    test_gives_up_after_sixteen_misses();
    test_finds_the_longer_repeat();
    test_min_length_can_change();
    test_bytes_back();
    test_nothing_older_than_the_buffer_is_used();
}

}  // namespace cpress::test
