#include "domain/osc_codec.hpp"

namespace wd::domain {

namespace {

bool decodeNextUtf8Scalar(
    std::string_view utf8,
    std::size_t pos,
    std::uint32_t& outCp,
    std::size_t& outLen) {
  const auto b0 = static_cast<unsigned char>(utf8[pos]);
  std::uint32_t cp = 0;
  std::size_t len = 0;

  if ((b0 & 0x80u) == 0u) {
    outCp = b0;
    outLen = 1;
    return true;
  }
  if ((b0 & 0xE0u) == 0xC0u) {
    cp = b0 & 0x1Fu;
    len = 2;
  } else if ((b0 & 0xF0u) == 0xE0u) {
    cp = b0 & 0x0Fu;
    len = 3;
  } else if ((b0 & 0xF8u) == 0xF0u) {
    cp = b0 & 0x07u;
    len = 4;
  } else {
    outCp = 0;
    outLen = 1;
    return false;
  }

  if (pos + len > utf8.size()) {
    outCp = 0;
    outLen = 1;
    return false;
  }

  for (std::size_t k = 1; k < len; ++k) {
    const auto bk = static_cast<unsigned char>(utf8[pos + k]);
    if ((bk & 0xC0u) != 0x80u) {
      outCp = 0;
      outLen = 1;
      return false;
    }
    cp = (cp << 6) | (bk & 0x3Fu);
  }

  // Reject overlong encodings, UTF-16 surrogates, and values past Unicode max.
  if ((len == 2 && cp < 0x80u) ||
      (len == 3 && cp < 0x800u) ||
      (len == 4 && cp < 0x10000u) ||
      cp > 0x10FFFFu ||
      (cp >= 0xD800u && cp <= 0xDFFFu)) {
    outCp = 0;
    outLen = 1;
    return false;
  }

  outCp = cp;
  outLen = len;
  return true;
}

void appendOscString(std::vector<std::uint8_t>& out, std::string_view value) {
  for (char ch : value) {
    out.push_back(static_cast<std::uint8_t>(ch));
  }
  const std::size_t pad = 4u - (value.size() % 4u);
  out.insert(out.end(), pad, 0u);
}

}  // namespace

std::size_t countUtf8CodePoints(std::string_view utf8) {
  std::size_t count = 0;
  std::size_t pos = 0;
  while (pos < utf8.size()) {
    std::uint32_t cp = 0;
    std::size_t len = 1;
    if (decodeNextUtf8Scalar(utf8, pos, cp, len)) {
      ++count;
    }
    pos += len;
  }
  return count;
}

std::size_t utf8CodePointToByteOffset(std::string_view utf8, std::size_t cpIndex) {
  std::size_t count = 0;
  std::size_t pos = 0;
  while (pos < utf8.size() && count < cpIndex) {
    std::uint32_t cp = 0;
    std::size_t len = 1;
    if (decodeNextUtf8Scalar(utf8, pos, cp, len)) {
      ++count;
    }
    pos += len;
  }
  return pos;
}

std::string clampVrcChatboxUtf8(
    std::string_view utf8,
    std::size_t maxCodePoints,
    std::size_t maxLines) {
  if (maxCodePoints == 0 || maxLines == 0) {
    return {};
  }

  std::string out;
  out.reserve(utf8.size());

  std::size_t codePoints = 0;
  std::size_t newlines = 0;
  std::size_t pos = 0;
  while (pos < utf8.size()) {
    std::uint32_t cp = 0;
    std::size_t len = 1;
    if (!decodeNextUtf8Scalar(utf8, pos, cp, len)) {
      pos += len;
      continue;
    }
    if (cp == 0u || cp == static_cast<std::uint32_t>('\r')) {
      pos += len;
      continue;
    }
    if (cp == static_cast<std::uint32_t>('\n')) {
      if (newlines + 1u >= maxLines) {
        break;
      }
      if (codePoints >= maxCodePoints) {
        break;
      }
      ++newlines;
    } else if (codePoints >= maxCodePoints) {
      break;
    }

    out.append(utf8.substr(pos, len));
    ++codePoints;
    pos += len;
  }
  return out;
}

std::vector<std::uint8_t> encodeOscChatboxInput(
    std::string_view textUtf8,
    bool sendImmediately,
    bool playNotificationSfx) {
  const std::string sanitized = clampVrcChatboxUtf8(textUtf8);
  std::vector<std::uint8_t> packet;
  packet.reserve(24u + sanitized.size() + 4u);

  appendOscString(packet, "/chatbox/input");

  char typeTag[5] = {
      ',',
      's',
      sendImmediately ? 'T' : 'F',
      playNotificationSfx ? 'T' : 'F',
      '\0',
  };
  appendOscString(packet, std::string_view(typeTag, 4));
  appendOscString(packet, sanitized);
  return packet;
}

std::vector<std::uint8_t> encodeOscChatboxTyping(bool isTyping) {
  std::vector<std::uint8_t> packet;
  packet.reserve(20u);

  appendOscString(packet, "/chatbox/typing");
  appendOscString(packet, isTyping ? ",T" : ",F");
  return packet;
}

}  // namespace wd::domain
