#pragma once
#include <string>
#include <string_view>

namespace desktop::vnc {

// RFB's clipboard messages carry Latin-1 with LF line endings; the window's clipboard holds bytes
// that are UTF-8 by convention. A character Latin-1 lacks, and a byte that is not UTF-8, become
// '?'. CR LF becomes LF.
std::string latin1FromUtf8(std::string_view utf8);
std::string utf8FromLatin1(std::string_view latin1);

// The longest prefix of UTF-8 text no longer than `bytes` that ends on a character boundary.
std::string_view truncateUtf8(std::string_view utf8, size_t bytes);

} // namespace desktop::vnc
