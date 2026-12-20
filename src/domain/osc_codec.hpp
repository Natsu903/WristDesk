#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace wd::domain {

inline constexpr std::size_t kVrcChatboxMaxCodePoints = 144;
inline constexpr std::size_t kVrcChatboxMaxLines = 9;

// Counts valid Unicode scalar values in UTF-8 input (invalid bytes skipped safely).
std::size_t countUtf8CodePoints(std::string_view utf8);

// Maps a Unicode code point index to a UTF-8 byte offset without splitting multi-byte sequences.
std::size_t utf8CodePointToByteOffset(std::string_view utf8, std::size_t cpIndex);

// Strips '\0' and '\r', skips invalid UTF-8 bytes, never splits multi-byte sequences,
// and clamps to maxCodePoints scalar values and maxLines lines (at most maxLines - 1 '\n').
std::string clampVrcChatboxUtf8(
    std::string_view utf8,
    std::size_t maxCodePoints = kVrcChatboxMaxCodePoints,
    std::size_t maxLines = kVrcChatboxMaxLines);

// Encodes OSC 1.0 packet for VRChat "/chatbox/input" with signature ",sTT" / ",sTF" / ",sFT" / ",sFF".
std::vector<std::uint8_t> encodeOscChatboxInput(
    std::string_view textUtf8,
    bool sendImmediately = true,
    bool playNotificationSfx = true);

// Encodes OSC 1.0 packet for VRChat "/chatbox/typing" with signature ",T" or ",F" (always 20 bytes).
std::vector<std::uint8_t> encodeOscChatboxTyping(bool isTyping);

}  // namespace wd::domain
