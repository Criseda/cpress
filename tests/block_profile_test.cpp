// profile_of(): text, x86 code and other binary data are told apart, and
// the rules at their edges are the format's documented ones.
#include "check.hpp"

#include "codec/block_profile.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace cpress::test {
namespace {

using codec::kProfileBlockBytes;
using codec::Profile;
using codec::profile_of;

cpress::Bytes repeated(std::string_view piece, int times) {
    cpress::Bytes bytes;
    for (int i = 0; i < times; ++i) bytes.insert(bytes.end(), piece.begin(), piece.end());
    return bytes;
}

void test_kinds() {
    CHECK(profile_of(sample_text(kProfileBlockBytes)) == Profile::Text);
    CHECK(profile_of(sample_code(kProfileBlockBytes)) == Profile::X86);
    CHECK(profile_of(random_bytes(kProfileBlockBytes, 0xB10C)) == Profile::Binary);
    CHECK(profile_of(sample_records(kProfileBlockBytes, 28)) == Profile::Binary);
}

// UTF-8 is text in any script; the same bytes out of order are not. Zeros
// count neither way.
void test_text_is_utf8_and_zeros_are_ignored() {
    CHECK(profile_of(repeated("\xD0\x9F\xD1\x80\xE6\x97\xA5\xF0\x9F\x98\x80", 100)) ==
          Profile::Text);
    CHECK(profile_of(repeated("\x80\xD0\xBF\xBF", 100)) == Profile::Binary);
    CHECK(profile_of(repeated(std::string_view("a\0b\0", 4), 100)) == Profile::Text);
    CHECK(profile_of(cpress::Bytes(100, 0)) == Profile::Text);
    CHECK(profile_of(cpress::Bytes{}) == Profile::Text);
}

// Nine text bytes in ten are enough, and one fewer is not.
void test_the_text_limit() {
    cpress::Bytes block(1000, 'a');
    for (std::size_t i = 0; i < 100; ++i) block[i * 10] = 0x01;
    CHECK(profile_of(block) == Profile::Text);
    block[5] = 0x01;
    CHECK(profile_of(block) == Profile::Binary);
}

// A block that ends inside a character, or right after an opcode, is read
// no further.
void test_cut_short() {
    CHECK(profile_of(cpress::Bytes{0xE8}) == Profile::Binary);
    CHECK(profile_of(cpress::Bytes{0xF0, 0x9F, 0x98}) == Profile::Binary);
    CHECK(profile_of(cpress::Bytes{0xE8, 0x80, 0x01, 0x02}) == Profile::Binary);
    CHECK(profile_of(cpress::Bytes{0xE8, 0x80, 0x01, 0x02, 0xFF}) == Profile::X86);
}

}  // namespace

void run_block_profile_tests() {
    test_kinds();
    test_text_is_utf8_and_zeros_are_ignored();
    test_the_text_limit();
    test_cut_short();
}

}  // namespace cpress::test
