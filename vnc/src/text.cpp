#include "text.h"
#include <cstdint>

namespace desktop::vnc {

std::string latin1FromUtf8(std::string_view utf8) {
  std::string out;
  out.reserve(utf8.size());
  size_t i = 0;
  while (i < utf8.size()) {
    const auto lead = static_cast<unsigned char>(utf8[i]);
    if (lead == '\r' && i + 1 < utf8.size() && utf8[i + 1] == '\n') {
      i++;
      continue;
    }
    if (lead < 0x80) {
      out += char(lead);
      i++;
      continue;
    }
    // The sequence's length from its lead byte, and the bits the lead carries.
    size_t length = 0;
    uint32_t point = 0;
    if ((lead & 0xe0) == 0xc0) {
      length = 2;
      point = lead & 0x1f;
    } else if ((lead & 0xf0) == 0xe0) {
      length = 3;
      point = lead & 0x0f;
    } else if ((lead & 0xf8) == 0xf0) {
      length = 4;
      point = lead & 0x07;
    }
    bool valid = length && i + length <= utf8.size();
    for (size_t k = 1; valid && k < length; k++) {
      const auto next = static_cast<unsigned char>(utf8[i + k]);
      valid = (next & 0xc0) == 0x80;
      point = point << 6 | (next & 0x3f);
    }
    // Overlong forms of ASCII are not characters either.
    valid = valid && point >= 0x80;
    out += valid && point <= 0xff ? char(point) : '?';
    i += valid ? length : 1;
  }
  return out;
}

std::string utf8FromLatin1(std::string_view latin1) {
  std::string out;
  out.reserve(latin1.size());
  for (const char c : latin1) {
    const auto byte = static_cast<unsigned char>(c);
    if (byte < 0x80) {
      out += c;
    } else {
      out += char(0xc0 | byte >> 6);
      out += char(0x80 | (byte & 0x3f));
    }
  }
  return out;
}

std::string_view truncateUtf8(std::string_view utf8, size_t bytes) {
  if (utf8.size() <= bytes) {
    return utf8;
  }
  // Back off continuation bytes, so the cut falls before a lead byte.
  size_t end = bytes;
  while (end > 0 && (static_cast<unsigned char>(utf8[end]) & 0xc0) == 0x80) {
    end--;
  }
  return utf8.substr(0, end);
}

} // namespace desktop::vnc
