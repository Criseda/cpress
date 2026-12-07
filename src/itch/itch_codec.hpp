// Codec 4: ITCH 5.0 messages, field by field against an order table
// (codec/messages.hpp, message_model.hpp). The payload is the level byte,
// then the coded messages. It streams: its benchmark is a file of 8.25 GB.
//
// Built in the full build only (CPRESS_LTCB_BUILD leaves it out).
#pragma once

#include "cpress/cpress.hpp"
#include "cpress/stream.hpp"

#include <cstdint>
#include <string_view>

namespace cpress::itch {

inline constexpr std::string_view kCodecName = "itch";

void encode_stream(ByteSource& input, std::uint64_t size, ByteSink& output);
void decode_stream(ByteSource& payload, std::uint64_t payload_size, std::uint64_t original_size,
                   ByteSink& output);

// The same two on whole buffers.
void encode(ByteView input, Bytes& output);
void decode(ByteView payload, std::uint64_t original_size, Bytes& output);

}  // namespace cpress::itch
