// Words5Model's tests: its sizes and level, and the checks every text
// model is held to (model_checks.hpp): the hints fetch the keys the model
// then uses and change no byte, and the word length counts letters. The
// codec's output is held by the golden archive and docs/checksums.md.
#include "check.hpp"
#include "model_checks.hpp"

#include "model/run_table.hpp"
#include "model/words5_model.hpp"

#include <array>
#include <cstdint>

namespace cpress::test {
namespace {

using model::Words5Model;

// At level 22 the model it allocates 1,426.0 MiB, so decoding
// enwik9 stays under lpaq9m's 1,542 MB, stage 11's target.
static_assert(Words5Model::kOrderOf == std::array{1, 2, 3, 4, 5, 6, 7});
static_assert(Words5Model::kTables == 11 && Words5Model::kInputs == 13);
static_assert(Words5Model::kMaxLevel == 22);
static_assert(Words5Model::memory_bytes(10) == 168'909'988);
static_assert(Words5Model::memory_bytes(22) == 1'495'266'212);
static_assert(Words5Model::memory_bytes(Words5Model::kMaxLevel) < 1'542'000'000);

// Its tables: 1,232 MiB at level 22 but orders 1 and 2's, halved per level;
// order 2 at 2^19 slots at most.
static_assert(Words5Model::sized_tables_bytes(22) == std::uint64_t{1232} << 20);
static_assert(Words5Model::sized_tables_bytes(19) == std::uint64_t{154} << 20);
static_assert(Words5Model::table_bytes(1, 22) == (std::uint64_t{1} << 19) * 16);
static_assert(Words5Model::table_bytes(0, 22) == (std::uint64_t{1} << 14) * 16);
static_assert(Words5Model::table_bytes(Words5Model::kTables - 1, 10) >= model::RunTable::kMinBytes);
static_assert(Words5Model::match_buffer_bits(22) == 24);

// Its level: two table bytes per byte of the word stream (e30, enwik8 and
// enwik9 get 17, 19 and 22).
static_assert(Words5Model::level_for_size(0) == Words5Model::kMinLevel);
static_assert(Words5Model::level_for_size(19'145'931) == 17);
static_assert(Words5Model::level_for_size(61'608'160) == 19);
static_assert(Words5Model::level_for_size(623'985'067) == 22);
static_assert(Words5Model::level_for_size(~std::uint64_t{0}) == Words5Model::kMaxLevel);

}  // namespace

void run_words5_model_tests() {
    test_prefetched_keys_are_the_keys_used<Words5Model>();
    test_decoded_candidates_are_the_keys_used<Words5Model>();
    test_flag_hints_change_no_byte<Words5Model>();
    test_word_length_counts_letters<Words5Model>();
}

}  // namespace cpress::test
