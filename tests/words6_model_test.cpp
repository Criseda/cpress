// Words6Model's tests: its sizes and level, the checks every text model is
// held to (model_checks.hpp), in text and in binary data, and that binary
// data finds its records. The codec's framing is segments_test.cpp's.
#include "check.hpp"
#include "model_checks.hpp"

#include "codec/bitwise.hpp"
#include "codec/buffer_stream.hpp"
#include "model/record_length.hpp"
#include "model/run_table.hpp"
#include "model/words6_model.hpp"

#include <cstddef>
#include <cstdint>

namespace cpress::test {
namespace {

using model::Contents;
using model::Words6Model;

// At level 22 the model allocates 1,434 MiB, so decoding enwik9 stays under
// lpaq9m's 1,542 MB.
static_assert(Words6Model::kTables == 11);
static_assert(Words6Model::kMinLevel == 10 && Words6Model::kMaxLevel == 22);
static_assert(Words6Model::memory_bytes(22) >> 20 == 1'434);
static_assert(Words6Model::memory_bytes(Words6Model::kMaxLevel) < 1'542'000'000);

// Its tables: 1,232 MiB at level 22 but orders 1 and 2's, halved per level.
static_assert(Words6Model::sized_tables_bytes(22) == std::uint64_t{1232} << 20);
static_assert(Words6Model::sized_tables_bytes(19) == std::uint64_t{154} << 20);
static_assert(Words6Model::table_bytes(1, 22) == (std::uint64_t{1} << 19) * 16);
static_assert(Words6Model::table_bytes(0, 22) == (std::uint64_t{1} << 14) * 16);
static_assert(Words6Model::table_bytes(Words6Model::kTables - 1, 10) >= model::RunTable::kMinBytes);

// Its level: eight table bytes per byte of the stream, and at least 17.
static_assert(Words6Model::level_for_size(0) == 17);
static_assert(Words6Model::level_for_size((std::uint64_t{1232} << 15) / 8) == 17);
static_assert(Words6Model::level_for_size(((std::uint64_t{1232} << 15) / 8) + 1) == 18);
static_assert(Words6Model::level_for_size(61'608'160) == 21);
static_assert(Words6Model::level_for_size(~std::uint64_t{0}) == Words6Model::kMaxLevel);

// The model as a binary segment finds it.
class BinaryWords6 : public Words6Model {
public:
    explicit BinaryWords6(int level) : Words6Model(level) {
        switch_to(Contents::Binary);
    }
};

// Records are looked for every kRecordWindowBytes, and found.
void test_binary_finds_the_record_length() {
    constexpr std::size_t kRecord = 28;
    BinaryWords6 model(Words6Model::kMinLevel);
    cpress::Bytes payload;
    codec::VectorSink sink(payload);
    codec::BitwiseSink coded(model, sink);
    const cpress::Bytes records = sample_records(model::kRecordWindowBytes, kRecord);
    coded.write(cpress::ByteView(records).first(records.size() - 1));
    coded.catch_up();
    CHECK(model.record_bytes() == 0);
    coded.write(cpress::ByteView(records).last(1));
    coded.catch_up();
    CHECK(model.record_bytes() == kRecord);
}

// Switching to what the contents already are changes nothing, and neither
// does switching away and back at once.
void test_switching_back_changes_nothing() {
    constexpr std::size_t kPiece = 100;
    const cpress::Bytes text = sample_text(40 * kPiece);
    const auto coded_with = [&](auto between_pieces) {
        cpress::Bytes payload;
        codec::VectorSink sink(payload);
        Words6Model model(Words6Model::kMinLevel);
        codec::BitwiseSink coded(model, sink);
        for (std::size_t at = 0; at < text.size(); at += kPiece) {
            coded.write(cpress::ByteView(text).subspan(at, kPiece));
            coded.catch_up();
            between_pieces(model);
        }
        coded.finish();
        return payload;
    };
    const cpress::Bytes straight = coded_with([](Words6Model& /*model*/) {});
    CHECK(coded_with([](Words6Model& model) { model.switch_to(Contents::Text); }) == straight);
    CHECK(coded_with([](Words6Model& model) {
              model.switch_to(Contents::Binary);
              model.switch_to(Contents::Text);
          }) == straight);
}

}  // namespace

void run_words6_model_tests() {
    test_prefetched_keys_are_the_keys_used<Words6Model>();
    test_prefetched_keys_are_the_keys_used<BinaryWords6>();
    test_decoded_candidates_are_the_keys_used<Words6Model>();
    test_decoded_candidates_are_the_keys_used<BinaryWords6>();
    test_flag_hints_change_no_byte<Words6Model>();
    test_flag_hints_change_no_byte<BinaryWords6>();
    test_word_length_counts_letters<Words6Model>();
    test_binary_finds_the_record_length();
    test_switching_back_changes_nothing();
}

}  // namespace cpress::test
