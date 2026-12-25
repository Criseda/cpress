// Container-level tests: checksum vectors, round trips for every codec, and
// rejection of corrupted archives.
#include "check.hpp"
#include "itch_sample.hpp"
#include "words6_at_level.hpp"

#include "codec/bitwise.hpp"
#include "codec/buffer_stream.hpp"
#include "codec/messages.hpp"
#include "cpress/cpress.hpp"
#include "cpress/io.hpp"
#include "itch/message_model.hpp"
#include "itch/schema.hpp"
#include "model/frozen/context_mix.hpp"
#include "model/frozen/mix6.hpp"
#include "model/frozen/order0.hpp"
#include "model/predictor.hpp"
#include "model/words5_model.hpp"
#include "model/words6_model.hpp"
#include "text/word_transform.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cpress::test {
namespace {

cpress::Bytes bytes_of(std::string_view text) {
    return {text.begin(), text.end()};
}

struct Sample {
    std::string name;
    cpress::Bytes data;
};

std::vector<Sample> samples() {
    std::vector<Sample> out;
    out.push_back({"empty", {}});
    out.push_back({"one byte", {0x42}});
    out.push_back({"zeros 64 KiB", cpress::Bytes(std::size_t{64} * 1024, 0)});
    out.push_back({"random 1 MiB", random_bytes(std::size_t{1024} * 1024, 0x5EED)});

    cpress::Bytes every_byte(256);
    for (std::size_t i = 0; i < every_byte.size(); ++i) {
        every_byte[i] = static_cast<std::uint8_t>(i);
    }
    out.push_back({"every byte value", std::move(every_byte)});

    std::string text;
    for (int i = 0; i < 2000; ++i) {
        text += "the quick brown fox jumps over the lazy dog. ";
    }
    out.push_back({"repetitive text", bytes_of(text)});

    // Not text: market data, which codec 4 parses and the others see as
    // bytes. The six samples above are the other way round: none is ITCH,
    // so codec 4 takes them through its escape.
    out.push_back({"itch messages", itch_sample({.messages = 20'000, .seed = 0x17C4})});
    return out;
}

void test_crc32() {
    CHECK(cpress::crc32(bytes_of("")) == 0x00000000u);
    CHECK(cpress::crc32(bytes_of("123456789")) == 0xCBF43926u);
    CHECK(cpress::crc32(bytes_of("The quick brown fox jumps over the lazy dog")) == 0x414FA339u);
}

void test_codec_registry() {
    CHECK(!cpress::codecs().empty());
    for (const cpress::Codec& codec : cpress::codecs()) {
        CHECK(cpress::find_codec(codec.id) == &codec);
        CHECK(cpress::find_codec(codec.name) == &codec);
    }
    CHECK(cpress::find_codec(std::uint8_t{0xFF}) == nullptr);
    CHECK(cpress::find_codec(std::string_view{"no-such-codec"}) == nullptr);
}

void round_trip(const cpress::Codec& codec, const std::string& name, const cpress::Bytes& data) {
    try {
        const cpress::Bytes archive = cpress::compress(data, codec);
        const cpress::Header header = cpress::read_header(archive);
        CHECK(header.version == cpress::kFormatVersion);
        CHECK(header.codec_id == codec.id);
        CHECK(header.original_size == data.size());
        CHECK(header.crc32 == cpress::crc32(data));
        CHECK(cpress::decompress(archive) == data);
    } catch (const std::exception& e) {
        ++g_failures;
        std::cerr << "round trip threw for codec '" << codec.name << "', sample '" << name
                  << "': " << e.what() << "\n";
    }
}

void test_round_trips(const std::vector<Sample>& inputs) {
    for (const cpress::Codec& codec : cpress::codecs()) {
        for (const Sample& sample : inputs) {
            round_trip(codec, sample.name, sample.data);
        }
    }
}

// Every kind of damage must be rejected with cpress::Error, never accepted
// and never allowed to crash.
void test_corruption() {
    const cpress::Bytes data = random_bytes(4096, 0xBAD);
    for (const cpress::Codec& codec : cpress::codecs()) {
        const cpress::Bytes good = cpress::compress(data, codec);
        CHECK(cpress::decompress(good) == data);

        auto damaged = [&](auto&& mutate) {
            cpress::Bytes copy = good;
            mutate(copy);
            return throws_error([&] { (void)cpress::decompress(copy); });
        };

        // Mutations use at(): a mistake in an offset fails loudly instead of
        // writing out of bounds.
        auto flip = [](std::size_t index) {  // inverts every bit of one byte
            return [index](cpress::Bytes& a) {
                a.at(index) = static_cast<std::uint8_t>(~a.at(index));
            };
        };
        auto set = [](std::size_t index, std::uint8_t value) {
            return [index, value](cpress::Bytes& a) { a.at(index) = value; };
        };

        CHECK(throws_error([] { (void)cpress::decompress(cpress::Bytes{}); }));
        CHECK(damaged([](cpress::Bytes& a) { a.resize(10); }));    // short header
        CHECK(damaged(flip(0)));                                   // magic
        CHECK(damaged(set(4, 2)));                                 // version
        CHECK(damaged(set(5, 0xFF)));                              // codec id
        CHECK(damaged(set(6, 1)));                                 // reserved
        CHECK(damaged(flip(8)));                                   // original size
        CHECK(damaged(flip(16)));                                  // checksum
        CHECK(damaged(flip(cpress::kHeaderSize)));                 // payload
        CHECK(damaged([](cpress::Bytes& a) { a.pop_back(); }));    // truncated
        CHECK(damaged([](cpress::Bytes& a) { a.push_back(0); }));  // trailing byte
    }
}

// A driver's decoder, as the limit tests call it: appends the `size` bytes
// that `payload` stands for to `output`, or throws cpress::Error.
using DecodePayload =
    std::function<void(cpress::ByteView payload, std::uint64_t size, cpress::Bytes& output)>;

// The untrusted-input rules that every driver's decoder keeps, whatever it
// decodes. `max_expansion` is the driver's limit on output bytes per payload
// byte, and `payload` is what its encoder wrote for `data`.
void check_decode_limits(const DecodePayload& decode, std::uint64_t max_expansion,
                         const cpress::Bytes& data, const cpress::Bytes& payload) {
    // The text of the Error `decode` throws, or "" if it does not throw.
    auto error_of = [&](const cpress::Bytes& bytes, std::uint64_t size) -> std::string {
        try {
            cpress::Bytes out;
            decode(bytes, size, out);
        } catch (const cpress::Error& e) {
            return e.what();
        }
        return {};
    };
    auto rejects = [&](const cpress::Bytes& bytes, std::uint64_t size) {
        return !error_of(bytes, size).empty();
    };
    auto over_limit = [&](const cpress::Bytes& bytes, std::uint64_t size) {
        return error_of(bytes, size).find("more data") != std::string::npos;
    };

    // Bounded expansion: four payload bytes may stand for at most four
    // times the limit, and a huge claim is rejected before anything is
    // allocated. (Within the limit a bogus payload is still rejected, by
    // another rule, once the decoder is given it.)
    const cpress::Bytes four_zeros(4, 0);
    const std::uint64_t limit = std::uint64_t{4} * max_expansion;
    CHECK(!rejects(four_zeros, 0));
    CHECK(!over_limit(four_zeros, limit));
    CHECK(over_limit(four_zeros, limit + 1));
    CHECK(over_limit(four_zeros, std::numeric_limits<std::uint64_t>::max()));

    // The limit holds for what is left all the way through, not only on
    // entry. A random payload claiming the most the limit allows passes the
    // entry check, then spends its bytes far faster than the claim requires
    // and is rejected with next to nothing decoded.
    const cpress::Bytes garbage = random_bytes(std::size_t{64} * 1024, 0xB16);
    cpress::Bytes output;
    CHECK(throws_error([&] { decode(garbage, garbage.size() * max_expansion, output); }));
    CHECK(output.size() < max_expansion);

    // No overrun, even when there is nothing to decode.
    CHECK(rejects({}, 0));
    CHECK(rejects(cpress::Bytes(3, 0), 0));
    // Runs out of payload: no four bytes can stand for the limit, which is
    // what makes it safe. (A smaller claim may decode: a model sure enough
    // of what it decodes can find 100 bytes in four zeros.)
    CHECK(rejects(four_zeros, limit));

    // Exact consumption: a byte too many or too few is noticed.
    cpress::Bytes decoded;
    CHECK(!throws_error([&] { decode(payload, data.size(), decoded); }));
    CHECK(decoded == data);

    cpress::Bytes extended = payload;
    extended.push_back(0);
    CHECK(rejects(extended, data.size()));
    cpress::Bytes truncated = payload;
    truncated.pop_back();
    CHECK(rejects(truncated, data.size()));
}

// The rules of decode_bitwise, exercised directly rather than through the
// container.
void test_decode_bitwise_limits() {
    const DecodePayload decode = [](cpress::ByteView payload, std::uint64_t size,
                                    cpress::Bytes& output) {
        codec::decode_bitwise<model::frozen::Order0>(payload, size, output);
    };
    const cpress::Bytes data = random_bytes(1000, 0xD474);
    cpress::Bytes payload;
    codec::encode_bitwise<model::frozen::Order0>(data, payload);
    check_decode_limits(decode, codec::kMaxExpansion, data, payload);

    // A Flagging model is held to its own, higher limit.
    static_assert(codec::kMaxExpansionFor<model::frozen::Words2Model> ==
                  codec::kMaxFlaggedExpansion);
    static_assert(codec::kMaxExpansionFor<model::frozen::Words3Model> ==
                  codec::kMaxFlaggedExpansion);
    static_assert(codec::kMaxExpansionFor<model::frozen::Words4Model> ==
                  codec::kMaxFlaggedExpansion);
    static_assert(codec::kMaxExpansionFor<model::Words5Model> == codec::kMaxFlaggedExpansion);
    static_assert(codec::kMaxExpansionFor<model::Words6Model> == codec::kMaxFlaggedExpansion);
    const DecodePayload decode_flagged = [](cpress::ByteView coded, std::uint64_t size,
                                            cpress::Bytes& output) {
        model::frozen::Words2Model predictor(model::frozen::Words2Model::kMinLevel);
        codec::decode_bitwise(predictor, coded, size, output);
    };
    cpress::Bytes flagged_payload;
    model::frozen::Words2Model encoder(model::frozen::Words2Model::kMinLevel);
    codec::encode_bitwise(encoder, data, flagged_payload);
    check_decode_limits(decode_flagged, codec::kMaxFlaggedExpansion, data, flagged_payload);

    // Memory follows the payload and the bytes actually decoded, not the
    // claim. This claim is too modest to be caught early, so the decoder runs
    // until the payload ends. What was allocated by then is the capped
    // reserve, or one step of vector growth past the bytes decoded.
    constexpr std::uint64_t kModestExpansion = 64;
    static_assert(kModestExpansion > codec::kReserveExpansion);
    const cpress::Bytes garbage = random_bytes(std::size_t{64} * 1024, 0xB16);
    cpress::Bytes output;
    CHECK(throws_error([&] { decode(garbage, garbage.size() * kModestExpansion, output); }));
    CHECK(output.size() < garbage.size() * kModestExpansion);
    CHECK(output.capacity() <=
          std::max<std::uint64_t>(garbage.size() * codec::kReserveExpansion, output.size() * 2));
}

// What codec 4 writes after its level byte for `data`, with the model at
// `level`. The encoder's model is gone before this returns.
cpress::Bytes message_payload(const cpress::Bytes& data, int level) {
    cpress::Bytes payload;
    itch::MessageModel model(level);
    codec::SpanSource source(data);
    codec::VectorSink sink(payload);
    CHECK(codec::encode_messages(model, source, sink) == data.size());
    return payload;
}

// The same rules for decode_messages, whose limit is higher: a message can
// cost fewer bits than it has bytes.
void test_decode_messages_limits() {
    constexpr int kLevel = itch::MessageModel::kMinLevel;
    static_assert(codec::kMaxMessageExpansion > codec::kMaxExpansion);
    const DecodePayload decode = [](cpress::ByteView payload, std::uint64_t size,
                                    cpress::Bytes& output) {
        itch::MessageModel model(kLevel);
        codec::SpanSource source(payload);
        codec::VectorSink sink(output);
        codec::decode_messages(model, source, payload.size(), size, sink);
    };
    const cpress::Bytes data = itch_sample({.messages = 200, .seed = 0x11D});
    check_decode_limits(decode, codec::kMaxMessageExpansion, data, message_payload(data, kLevel));
}

// The most confident model the coder allows: every bit is a 1, predicted at
// kProbMax. No model can expand a payload further.
struct AlwaysOne {
    [[nodiscard]] static std::uint32_t predict() noexcept {
        return model::kProbMax;
    }
    static void update(int /*bit*/) noexcept {}
};

// The most confident Flagging model: it offers a flag on every byte, for
// the guess 0xFF, at kProbMax. A byte costs it one decision where
// AlwaysOne spends eight.
struct AlwaysFlag {
    [[nodiscard]] static std::uint32_t predict() noexcept {
        return model::kProbMax;
    }
    static void update(int /*bit*/) noexcept {}
    [[nodiscard]] static bool offer_flag() noexcept {
        return true;
    }
    [[nodiscard]] static std::uint32_t guess() noexcept {
        return 0xFF;
    }
    [[nodiscard]] static std::uint32_t predict_flag() noexcept {
        return model::kProbMax;
    }
    static void update_flag(int /*hit*/) noexcept {}
    [[nodiscard]] static std::optional<int> forced_bit() noexcept {
        return std::nullopt;
    }
};
static_assert(model::Flagging<AlwaysFlag>);

// Codes 1 MiB of `fill` through P and checks that it expands by more than
// `least_expansion`, stays under P's ceiling, and still decodes.
template <model::Predictor P>
void check_extreme_expansion(std::uint8_t fill, std::uint64_t least_expansion) {
    const cpress::Bytes data(std::size_t{1024} * 1024, fill);
    cpress::Bytes payload;
    codec::encode_bitwise<P>(data, payload);
    CHECK(data.size() > least_expansion * payload.size());
    CHECK(data.size() < codec::kMaxExpansionFor<P> * payload.size());

    cpress::Bytes decoded;
    CHECK(!throws_error([&] { codec::decode_bitwise<P>(payload, data.size(), decoded); }));
    CHECK(decoded == data);
}

// kMaxExpansion must sit above the greatest expansion a valid payload can
// reach, or decode_bitwise would reject real archives. All-ones bytes through
// AlwaysOne are that extreme; all-zeros bytes through order0 show how near a
// real model comes to it. A Flagging model goes further, past four times
// kMaxExpansion, and kMaxFlaggedExpansion must sit above that.
void test_expansion_ceiling() {
    check_extreme_expansion<AlwaysOne>(0xFF, 2000);
    check_extreme_expansion<model::frozen::Order0>(0x00, 1000);
    check_extreme_expansion<AlwaysFlag>(0xFF, 4 * codec::kMaxExpansion);
}

// The payload of a codec with a memory level for `data`, with the model at
// `level`: what the codec writes, except that the level is the caller's
// choice. The encoder's model is gone before it returns, so a decoder that
// follows does not hold two at once.
using PayloadAtLevel = cpress::Bytes (*)(const cpress::Bytes& data, int level);

// For codecs 2 and 3, which run their model through the bitwise driver.
template <model::Predictor Model>
cpress::Bytes bitwise_payload_at(const cpress::Bytes& data, int level) {
    cpress::Bytes payload{static_cast<std::uint8_t>(level)};
    Model predictor(level);
    codec::encode_bitwise(predictor, data, payload);
    return payload;
}

// For codecs 5 to 9, which code a word stream: the level, the stream's size
// in the 8 bytes cpress.hpp gives it, then `stream` as the bitwise driver
// codes it, whether or not the word transform could have written it.
template <model::Predictor Model>
cpress::Bytes stream_payload_at(const cpress::Bytes& stream, int level) {
    cpress::Bytes payload{static_cast<std::uint8_t>(level)};
    for (int byte = 0; byte < 8; ++byte) {
        payload.push_back(static_cast<std::uint8_t>(stream.size() >> (8 * byte)));
    }
    Model predictor(level);
    codec::encode_bitwise(predictor, stream, payload);
    return payload;
}

// The same, for the word stream of `data`.
template <model::Predictor Model>
cpress::Bytes words_payload_at(const cpress::Bytes& data, int level) {
    return stream_payload_at<Model>(text::forward(data), level);
}

// For codec 4.
cpress::Bytes message_payload_at(const cpress::Bytes& data, int level) {
    cpress::Bytes payload{static_cast<std::uint8_t>(level)};
    const cpress::Bytes coded = message_payload(data, level);
    payload.insert(payload.end(), coded.begin(), coded.end());
    return payload;
}

// For codec 10, at its smallest level only.
cpress::Bytes segments_payload_at(const cpress::Bytes& data, int level) {
    CHECK(level == model::Words6Model::kMinLevel);
    cpress::Bytes payload;
    words6_at_level<model::Words6Model::kMinLevel>().encode(data, payload);
    return payload;
}

// The level byte is untrusted: one outside the model's limits is rejected,
// as is a payload too short to have one.
template <typename Model>
void test_level_byte(std::string_view codec_name, PayloadAtLevel payload_at) {
    const cpress::Codec* codec = cpress::find_codec(codec_name);
    CHECK(codec != nullptr);
    if (codec == nullptr) return;

    const cpress::Bytes data = bytes_of("the level byte comes first");
    const cpress::Bytes good = payload_at(data, Model::kMinLevel);
    auto rejects = [&](const cpress::Bytes& payload) {
        cpress::Bytes output;
        return throws_error([&] { codec->decode(payload, data.size(), output); });
    };
    CHECK(!rejects(good));
    CHECK(rejects({}));

    for (const int level : {0, Model::kMinLevel - 1, Model::kMaxLevel + 1, 255}) {
        cpress::Bytes payload = good;
        payload.at(0) = static_cast<std::uint8_t>(level);
        CHECK(rejects(payload));
    }
}

// The decoder uses the level the archive states, not the one this encoder
// would have chosen: the same small input decodes at the smallest level and
// at the largest. The second allocates everything a level byte can ask for,
// which makes it the test that reaches the decoder's allocation limit.
template <typename Model>
void test_decodes_any_level(std::string_view codec_name, PayloadAtLevel payload_at) {
    const cpress::Codec* codec = cpress::find_codec(codec_name);
    CHECK(codec != nullptr);
    if (codec == nullptr) return;

    const cpress::Bytes data = bytes_of("a small input, coded with a model of any size");
    for (const int level : {Model::kMinLevel, Model::kMaxLevel}) {
        const cpress::Bytes payload = payload_at(data, level);
        CHECK(payload.at(0) == static_cast<std::uint8_t>(level));
        cpress::Bytes decoded;
        CHECK(!throws_error([&] { codec->decode(payload, data.size(), decoded); }));
        CHECK(decoded == data);
    }
}

// A well-formed word stream that stands for no bytes at all: a layout of two
// code bytes, so eight three-byte codes, a dictionary of eight words of
// `letters` letters, and no text.
cpress::Bytes dictionary_of_nothing(std::size_t letters) {
    constexpr std::size_t kWords = 8;
    cpress::Bytes stream{1, 0x80, 0x81, 1, 2, 3, 0, 0};
    for (std::size_t i = 0; i < kWords; ++i) {
        stream.insert(stream.end(), letters, 'a');
        stream.push_back('\n');
    }
    stream.push_back('\n');
    return stream;
}

// A dictionary costs time and memory to decode and gives no output, so its
// size is held to the original size, which a caller can see: before that, 56
// KB claiming 0 bytes took 46 s to decode, and was accepted.
template <typename Model>
void test_dictionary_is_held_to_the_original_size(std::string_view codec_name) {
    const cpress::Codec* codec = cpress::find_codec(codec_name);
    CHECK(codec != nullptr);
    if (codec == nullptr) return;

    const auto refuses = [&](const cpress::Bytes& stream) {
        const cpress::Bytes payload = stream_payload_at<Model>(stream, Model::kMinLevel);
        cpress::Bytes output;
        return throws_error([&] { codec->decode(payload, 0, output); });
    };
    const cpress::Bytes small = dictionary_of_nothing(text::kMinWordLetters);
    const cpress::Bytes large = dictionary_of_nothing(text::kMaxWordLetters);
    CHECK(small.size() <= text::max_stream_size(0));
    CHECK(large.size() > text::max_stream_size(0));
    CHECK(!refuses(small));
    CHECK(refuses(large));
}

// The offsets at which the framed messages of `stream` start: the places
// where something can go in without cutting a message in two.
std::vector<std::size_t> message_starts(cpress::ByteView stream) {
    std::vector<std::size_t> starts;
    std::size_t at = 0;
    while (const itch::MessageLayout* layout = itch::framed_message_at(stream.subspan(at))) {
        starts.push_back(at);
        at += itch::kLengthPrefixBytes + layout->length;
    }
    return starts;
}

// Codec 4 takes any bytes. What is a message it parses; everything else goes
// through its escape a byte at a time, and the two alternate freely. Each
// input here leaves the stream of well-formed messages in a different way.
void test_itch_mixed_input() {
    const cpress::Codec* codec = cpress::find_codec(std::string_view{"itch"});
    CHECK(codec != nullptr);
    if (codec == nullptr) return;

    constexpr std::size_t kMessages = 3'000;
    const cpress::Bytes messages = itch_sample({.messages = kMessages, .seed = 0x3D});
    const std::vector<std::size_t> starts = message_starts(messages);
    CHECK(starts.size() == kMessages);
    if (starts.size() != kMessages) return;
    // NOLINTNEXTLINE(bugprone-random-generator-seed): a fixed seed keeps the test reproducible.
    std::mt19937_64 rng(0x5911CE);

    // Random bytes between messages, a few at a time, at about one message
    // in fifty.
    cpress::Bytes spliced;
    for (std::size_t i = 0; i < kMessages; ++i) {
        if (rng() % 50 == 0) {
            for (std::uint64_t n = 1 + (rng() % 16); n > 0; --n) {
                spliced.push_back(static_cast<std::uint8_t>(rng() >> 56));
            }
        }
        const std::size_t end = i + 1 < kMessages ? starts[i + 1] : messages.size();
        spliced.insert(spliced.end(), messages.begin() + static_cast<std::ptrdiff_t>(starts[i]),
                       messages.begin() + static_cast<std::ptrdiff_t>(end));
    }
    CHECK(spliced.size() > messages.size());

    cpress::Bytes cut_short = messages;
    cut_short.resize(messages.size() - 5);

    // A length that is not the length of the type after it: not a message.
    cpress::Bytes wrong_prefix = messages;
    wrong_prefix.at(starts[1'000] + 1) += 1;

    // The byte that codec 4 uses for its escape, where a type should be.
    cpress::Bytes type_zero = messages;
    type_zero.at(starts[2'000] + itch::kLengthPrefixBytes) = 0;

    // Well-formed messages that make no sense: every type, with every field
    // random, so that no order is known, no stock repeats and no difference
    // is small.
    constexpr std::size_t kSensible = 500;
    constexpr std::size_t kRounds = 40;
    cpress::Bytes senseless(messages.begin(),
                            messages.begin() + static_cast<std::ptrdiff_t>(starts[kSensible]));
    for (std::size_t round = 0; round < kRounds; ++round) {
        for (const itch::MessageLayout& layout : itch::kLayouts) {
            const cpress::Bytes message = random_itch_message(layout.type, rng);
            senseless.insert(senseless.end(), message.begin(), message.end());
        }
    }
    CHECK(count_itch_messages(senseless) == kSensible + (kRounds * itch::kLayouts.size()));

    round_trip(*codec, "random bytes between messages", spliced);
    round_trip(*codec, "a message cut short", cut_short);
    round_trip(*codec, "a prefix that is not the length of its type", wrong_prefix);
    round_trip(*codec, "a type byte of zero", type_zero);
    round_trip(*codec, "messages with random fields", senseless);
}

// `count` random mutations of the archive `codec` makes of `data`. Each
// must either be rejected with cpress::Error or decode normally; anything
// else (another exception type, a crash, a hang, a sanitizer report) is a
// bug. Seeded, so a failure reproduces.
void check_mutations(const cpress::Codec& codec, const cpress::Bytes& data, int count) {
    const cpress::Bytes good = cpress::compress(data, codec);
    std::mt19937_64 rng(0xFACADE + codec.id);
    int rejected = 0;
    for (int i = 0; i < count; ++i) {
        cpress::Bytes archive = good;
        switch (rng() % 4) {
            case 0:  // flip one bit anywhere
                archive.at(rng() % archive.size()) ^= static_cast<std::uint8_t>(1U << (rng() % 8));
                break;
            case 1:  // truncate
                archive.resize(rng() % archive.size());
                break;
            case 2:  // append bytes
                for (std::uint64_t n = 1 + (rng() % 8); n > 0; --n) {
                    archive.push_back(static_cast<std::uint8_t>(rng() >> 56));
                }
                break;
            default:  // overwrite one header byte
                archive.at(rng() % cpress::kHeaderSize) = static_cast<std::uint8_t>(rng() >> 56);
                break;
        }
        try {
            const cpress::Bytes out = cpress::decompress(archive);
            CHECK(out.size() == cpress::read_header(archive).original_size);
        } catch (const cpress::Error&) {
            ++rejected;
        } catch (const std::exception& e) {
            CHECK(false && "decompress threw something other than cpress::Error");
            std::cerr << "codec '" << codec.name << "': " << e.what() << "\n";
        }
    }
    // Almost every mutation damages the archive; if few were rejected the
    // test is not exercising anything.
    CHECK(rejected > count / 2);
}

// 10,000 mutations of one archive for each bitwise codec, on a short text:
// every mutation costs a decode, and the length changes nothing the test
// proves. Codec 4 gets 1,500, of messages with a few stray bytes, since its
// smallest model is larger; its 608-byte archive is still hit all over.
// Codec 10 would choose a level above its smallest, so it is given that.
void test_mutations() {
    constexpr int kMutations = 10'000;
    constexpr int kMessageMutations = 1'500;
    constexpr int kSentences = 5;
    std::string text;
    for (int i = 0; i < kSentences; ++i) {
        text += "mutation testing: the quick brown fox " + std::to_string(i * i) + ". ";
    }

    cpress::Bytes messages = itch_sample({.messages = 100, .seed = 0xFACADE});
    messages.insert(messages.end(), {0x00, 0x24, 0x41});

    for (const cpress::Codec& codec : cpress::codecs()) {
        if (codec.id == kWords6Id) {
            constexpr int kLevel = model::Words6Model::kMinLevel;
            check_mutations(words6_at_level<kLevel>(), messages, kMessageMutations);
        } else if (codec.encode_stream == nullptr) {
            check_mutations(codec, bytes_of(text), kMutations);
        } else {
            check_mutations(codec, messages, kMessageMutations);
        }
    }
}

// The archive bytes must not depend on the compiler or platform. These are
// CRC-32s of whole archives, recorded once; CI runs them on MSVC, GCC and
// Clang. A change here means the output of the codec changed: from the first
// tag on, that needs a new codec id (see docs/style.md, Format stability).
struct ArchiveChecksum {
    std::string_view sample;
    std::uint32_t crc32;
};

using ArchiveChecksums = std::array<ArchiveChecksum, 7>;

constexpr ArchiveChecksums kOrder0Checksums{{
    {"empty", 0xe2ccc027},
    {"one byte", 0x87d73a85},
    {"zeros 64 KiB", 0x0825ae3a},
    {"random 1 MiB", 0xea105de5},
    {"every byte value", 0x7455b768},
    {"repetitive text", 0xe13ff503},
    {"itch messages", 0x5d52c615},
}};

constexpr ArchiveChecksums kMix6Checksums{{
    {"empty", 0x92f3c34d},
    {"one byte", 0xdbd12293},
    {"zeros 64 KiB", 0x8ea6845f},
    {"random 1 MiB", 0x0ef3d68f},
    {"every byte value", 0xe3c6c63a},
    {"repetitive text", 0x09956ca7},
    {"itch messages", 0x6c282edd},
}};

constexpr ArchiveChecksums kMix9Checksums{{
    {"empty", 0xf794f80b},
    {"one byte", 0x2ca7f407},
    {"zeros 64 KiB", 0xdb995407},
    {"random 1 MiB", 0x92dff496},
    {"every byte value", 0x8f56f7c7},
    {"repetitive text", 0xe3662933},
    {"itch messages", 0xda7541e1},
}};

constexpr ArchiveChecksums kItchChecksums{{
    {"empty", 0x16d05e98},
    {"one byte", 0x72501d59},
    {"zeros 64 KiB", 0x0743596d},
    {"random 1 MiB", 0x2b9af7ca},
    {"every byte value", 0x891e1357},
    {"repetitive text", 0x40582d6f},
    {"itch messages", 0xe250f8f1},
}};

constexpr ArchiveChecksums kWordsChecksums{{
    {"empty", 0xe0298fae},
    {"one byte", 0x34c2376a},
    {"zeros 64 KiB", 0x573b1dfb},
    {"random 1 MiB", 0x21926f0e},
    {"every byte value", 0x7ec09e64},
    {"repetitive text", 0x0fd7f7d7},
    {"itch messages", 0x04309642},
}};

constexpr ArchiveChecksums kWordsFlagChecksums{{
    {"empty", 0x272b6105},
    {"one byte", 0x75014fe4},
    {"zeros 64 KiB", 0x44255c7d},
    {"random 1 MiB", 0x6b9b9e47},
    {"every byte value", 0xc6e331e7},
    {"repetitive text", 0xbcbec371},
    {"itch messages", 0xf9ec629a},
}};

constexpr ArchiveChecksums kWordsClassChecksums{{
    {"empty", 0xc951b29d},
    {"one byte", 0x92ba308e},
    {"zeros 64 KiB", 0x42109392},
    {"random 1 MiB", 0xc6f8937a},
    {"every byte value", 0xe5b2456d},
    {"repetitive text", 0x30a95f61},
    {"itch messages", 0x6035406a},
}};

constexpr ArchiveChecksums kWordsLayerChecksums{{
    {"empty", 0xaadbb351},
    {"one byte", 0x6c72856d},
    {"zeros 64 KiB", 0x0b867b0b},
    {"random 1 MiB", 0x394f4f18},
    {"every byte value", 0x3d2ed394},
    {"repetitive text", 0x1426cf2d},
    {"itch messages", 0xb717f66c},
}};

constexpr ArchiveChecksums kWordsRunChecksums{{
    {"empty", 0x136ef313},
    {"one byte", 0xa8b30874},
    {"zeros 64 KiB", 0x408410c6},
    {"random 1 MiB", 0x846a5a94},
    {"every byte value", 0xcea62a0f},
    {"repetitive text", 0x5ab95e17},
    {"itch messages", 0x6e35912a},
}};

constexpr ArchiveChecksums kSegmentsChecksums{{
    {"empty", 0x4cee6315},
    {"one byte", 0xeb570f40},
    {"zeros 64 KiB", 0xf9cf6f8a},
    {"random 1 MiB", 0x7566f06b},
    {"every byte value", 0xcd4e120d},
    {"repetitive text", 0x8e105a1b},
    {"itch messages", 0x30c752fd},
}};

void check_determinism(std::string_view codec_name, const ArchiveChecksums& checksums,
                       const std::vector<Sample>& inputs) {
    const cpress::Codec* codec = cpress::find_codec(codec_name);
    CHECK(codec != nullptr);
    if (codec == nullptr) return;

    CHECK(inputs.size() == checksums.size());
    for (const Sample& sample : inputs) {
        const auto expected =
            std::ranges::find_if(checksums, [&](const auto& c) { return c.sample == sample.name; });
        CHECK(expected != checksums.end());
        if (expected == checksums.end()) continue;

        const std::uint32_t actual = cpress::crc32(cpress::compress(sample.data, *codec));
        CHECK(actual == expected->crc32);
        if (actual != expected->crc32) {
            std::cerr << "  " << codec_name << " archive CRC-32 of '" << sample.name << "' is 0x"
                      << std::hex << actual << std::dec << "\n";
        }
    }
}

void test_determinism(const std::vector<Sample>& inputs) {
    check_determinism("order0", kOrder0Checksums, inputs);
    check_determinism("mix6", kMix6Checksums, inputs);
    check_determinism("mix9", kMix9Checksums, inputs);
    check_determinism("itch", kItchChecksums, inputs);
    check_determinism("words", kWordsChecksums, inputs);
    check_determinism("words2", kWordsFlagChecksums, inputs);
    check_determinism("words3", kWordsClassChecksums, inputs);
    check_determinism("words4", kWordsLayerChecksums, inputs);
    check_determinism("words5", kWordsRunChecksums, inputs);
    check_determinism("words6", kSegmentsChecksums, inputs);
}

// Bytes needed to code `data` with the best possible order-0 model, i.e.
// its byte-histogram entropy. Floating point is fine in tests.
double order0_entropy_bytes(const cpress::Bytes& data) {
    std::array<std::size_t, 256> counts{};
    for (const std::uint8_t byte : data) ++counts[byte];
    double bits = 0;
    for (const std::size_t count : counts) {
        if (count != 0) {
            const auto n = static_cast<double>(count);
            bits -= n * std::log2(n / static_cast<double>(data.size()));
        }
    }
    return bits / 8;
}

// The sample called `name`. Every caller names one that exists.
const Sample& sample_named(const std::vector<Sample>& inputs, std::string_view name) {
    return *std::ranges::find_if(inputs, [&](const Sample& s) { return s.name == name; });
}

// The size of the archive the codec called `codec_name` makes of `data`.
double archive_size(std::string_view codec_name, const cpress::Bytes& data) {
    const cpress::Codec* codec = cpress::find_codec(codec_name);
    CHECK(codec != nullptr);
    if (codec == nullptr) return 0;
    return static_cast<double>(cpress::compress(data, *codec).size());
}

// order0 must actually compress: close to the byte-histogram entropy (55%
// of the repetitive sample) plus under 3% for adapting. Random data grows by
// about 1.2%.
void test_order0_compresses(const std::vector<Sample>& inputs) {
    const cpress::Bytes& text = sample_named(inputs, "repetitive text").data;
    const double text_archive = archive_size("order0", text);
    CHECK(text_archive < 0.6 * static_cast<double>(text.size()));
    CHECK(text_archive < (1.05 * order0_entropy_bytes(text)) + 24);

    const cpress::Bytes& random = sample_named(inputs, "random 1 MiB").data;
    const double random_archive = archive_size("order0", random);
    CHECK(random_archive > static_cast<double>(random.size()));
    CHECK(random_archive < 1.015 * static_cast<double>(random.size()));
}

// mix6 must compress far better: its long contexts see the repetition.
// Random data grows by about 0.3%, as six models that know nothing agree
// on one half.
void test_mix6_compresses(const std::vector<Sample>& inputs) {
    const cpress::Bytes& text = sample_named(inputs, "repetitive text").data;
    CHECK(archive_size("mix6", text) < 0.005 * static_cast<double>(text.size()));

    const cpress::Bytes& random = sample_named(inputs, "random 1 MiB").data;
    const double random_archive = archive_size("mix6", random);
    CHECK(random_archive > static_cast<double>(random.size()));
    CHECK(random_archive < 1.005 * static_cast<double>(random.size()));
}

// mix9 must do at least as well: 116 bytes against mix6's 121 on the
// repetitive text, so 0.2% leaves a margin. On random data the APMs pull
// the mix back to one half, so the bound is half of mix6's.
void test_mix9_compresses(const std::vector<Sample>& inputs) {
    const cpress::Bytes& text = sample_named(inputs, "repetitive text").data;
    CHECK(archive_size("mix9", text) < 0.002 * static_cast<double>(text.size()));

    const cpress::Bytes& random = sample_named(inputs, "random 1 MiB").data;
    const double random_archive = archive_size("mix9", random);
    CHECK(random_archive > static_cast<double>(random.size()));
    CHECK(random_archive < 1.0025 * static_cast<double>(random.size()));
}

// itch must compress market data far better than the text model: 46% of
// mix9's archive on generated messages (harder than a real day), bound 55%.
// Non-messages go through the escape; random data grows by 0.11%.
void test_itch_compresses(const std::vector<Sample>& inputs) {
    const cpress::Bytes& messages = sample_named(inputs, "itch messages").data;
    CHECK(archive_size("itch", messages) < 0.55 * archive_size("mix9", messages));

    const cpress::Bytes& text = sample_named(inputs, "repetitive text").data;
    CHECK(archive_size("itch", text) < 0.005 * static_cast<double>(text.size()));

    const cpress::Bytes& random = sample_named(inputs, "random 1 MiB").data;
    const double random_archive = archive_size("itch", random);
    CHECK(random_archive > static_cast<double>(random.size()));
    CHECK(random_archive < 1.0025 * static_cast<double>(random.size()));
}

}  // namespace

void run_roundtrip_tests(std::span<const char* const> files) {
    const std::vector<Sample> inputs = samples();
    test_crc32();
    test_codec_registry();
    test_round_trips(inputs);
    test_corruption();
    test_decode_bitwise_limits();
    test_decode_messages_limits();
    test_expansion_ceiling();
    test_level_byte<model::frozen::Mix6>("mix6", &bitwise_payload_at<model::frozen::Mix6>);
    test_level_byte<model::frozen::Mix9Model>("mix9",
                                              &bitwise_payload_at<model::frozen::Mix9Model>);
    test_level_byte<itch::MessageModel>("itch", &message_payload_at);
    test_level_byte<model::frozen::WordsModel>("words",
                                               &words_payload_at<model::frozen::WordsModel>);
    test_level_byte<model::frozen::Words2Model>("words2",
                                                &words_payload_at<model::frozen::Words2Model>);
    test_level_byte<model::frozen::Words3Model>("words3",
                                                &words_payload_at<model::frozen::Words3Model>);
    test_level_byte<model::frozen::Words4Model>("words4",
                                                &words_payload_at<model::frozen::Words4Model>);
    test_level_byte<model::Words5Model>("words5", &words_payload_at<model::Words5Model>);
    test_level_byte<model::Words6Model>("words6", &segments_payload_at);
    test_decodes_any_level<model::frozen::Mix6>("mix6", &bitwise_payload_at<model::frozen::Mix6>);
    test_decodes_any_level<model::frozen::Mix9Model>("mix9",
                                                     &bitwise_payload_at<model::frozen::Mix9Model>);
    test_decodes_any_level<itch::MessageModel>("itch", &message_payload_at);
    test_dictionary_is_held_to_the_original_size<model::frozen::WordsModel>("words");
    test_dictionary_is_held_to_the_original_size<model::frozen::Words2Model>("words2");
    test_dictionary_is_held_to_the_original_size<model::frozen::Words3Model>("words3");
    test_dictionary_is_held_to_the_original_size<model::frozen::Words4Model>("words4");
    test_dictionary_is_held_to_the_original_size<model::Words5Model>("words5");
    test_itch_mixed_input();
    test_mutations();
    test_determinism(inputs);
    test_order0_compresses(inputs);
    test_mix6_compresses(inputs);
    test_mix9_compresses(inputs);
    test_itch_compresses(inputs);

    try {
        std::vector<Sample> loaded;
        for (const char* path : files) {
            loaded.push_back({path, cpress::read_file(path)});
        }
        test_round_trips(loaded);
    } catch (const std::exception& e) {
        ++g_failures;
        std::cerr << "file round trip failed: " << e.what() << "\n";
    }
}

}  // namespace cpress::test
