// Codec 10 at a level of the caller's choice, for tests and the fuzzer's
// seeds: the codec never chooses one below 17 by size, and the smallest
// model decodes much faster. The registry's codec decodes what it writes.
#pragma once

#include "codec/segments.hpp"
#include "cpress/cpress.hpp"
#include "model/words6_model.hpp"

#include <cstdint>
#include <string_view>

namespace cpress::test {

inline constexpr std::uint8_t kWords6Id = 10;
inline constexpr std::string_view kWords6Name = "words6";

template <int Level>
class Words6AtLevel : public model::Words6Model {
public:
    using Words6Model::Words6Model;
    [[nodiscard]] static constexpr int level_for_size(std::uint64_t /*size*/) noexcept {
        return Level;
    }
};

template <int Level>
[[nodiscard]] Codec words6_at_level() {
    using Model = Words6AtLevel<Level>;
    return {.id = kWords6Id,
            .name = kWords6Name,
            .summary = {},
            .encode = &codec::segments_encode<Model, kWords6Name>,
            .decode = &codec::segments_decode<Model, kWords6Name>,
            .encode_stream = &codec::segments_encode_stream<Model, kWords6Name>,
            .decode_stream = &codec::segments_decode_stream<Model, kWords6Name>};
}

}  // namespace cpress::test
