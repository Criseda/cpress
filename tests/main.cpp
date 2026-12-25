// cpress test runner. No framework: a failed CHECK is counted and reported,
// and the process exits non-zero if any failed.
//
// Extra arguments are treated as files to round-trip through every codec:
//   cpress-tests corpus/enwik8
#include "check.hpp"

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <span>

int main(int argc, char** argv) {
    using namespace cpress::test;

    // argc can be 0: the standard does not promise a program name.
    const std::span<const char* const> arguments(argv, static_cast<std::size_t>(argc));
    const auto files = arguments.subspan(std::min<std::size_t>(arguments.size(), 1));
    run_little_endian_tests();
    run_coder_tests();
    run_order0_tests();
    run_logistic_tests();
    run_counter_tests();
    run_context_table_tests();
    run_mixer_tests();
    run_byte_classes_tests();
    run_mix6_tests();
    run_state_table_tests();
    run_probability_map_tests();
    run_table_allocator_tests();
    run_history_table_tests();
    run_run_table_tests();
    run_match_model_tests();
    run_recovering_match_model_tests();
    run_lane_mixer_tests();
    run_followers_tests();
    run_record_length_tests();
    run_record_position_tests();
    run_apm_tests();
    run_context_mix_tests();
    run_words5_model_tests();
    run_words6_model_tests();
    run_flag_model_tests();
    run_golden_tests();
    run_itch_schema_tests();
    run_residual_tests();
    run_field_coder_tests();
    run_order_table_tests();
    run_message_model_tests();
    run_stream_tests();
    run_message_file_tests();
    run_word_counts_tests();
    run_word_transform_tests();
    run_block_profile_tests();
    run_x86_targets_tests();
    run_segments_tests();
    run_roundtrip_tests(files);

    std::cout << g_checks << " checks, " << g_failures << " failed\n";
    return g_failures == 0 ? 0 : 1;
}
