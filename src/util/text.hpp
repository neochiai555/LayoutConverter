// Text helpers: latin1 <-> UTF-8, 128-bit decimal integers, hex, paths.
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace cnab {

using Int128 = __int128;

// Bytes 0x00-0xFF are mapped to code points U+0000-U+00FF.
void append_utf8_from_latin1(std::string& out, std::string_view latin1);
inline std::string latin1_to_utf8(std::string_view s) {
    std::string o;
    append_utf8_from_latin1(o, s);
    return o;
}
// Returns false if the input is not valid UTF-8 or contains a code point > U+00FF;
// bad_offset receives the byte offset of the offending sequence.
bool utf8_to_latin1(std::string_view utf8, std::string& out, size_t& bad_offset);

std::string int128_to_string(Int128 v);
// Parses optional '-' then digits. Returns false on overflow or bad syntax.
bool parse_int128(std::string_view s, Int128& out);
// Parses a decimal literal like "12.50" into (unscaled, scale).
bool parse_decimal(std::string_view s, Int128& unscaled, int& scale);
// Formats unscaled/scale as "123.45".
std::string format_decimal(Int128 unscaled, int scale);
Int128 pow10_i128(int n);

std::string to_hex(std::string_view bytes);
bool from_hex(std::string_view hex, std::string& out);

inline bool is_digit(char c) { return c >= '0' && c <= '9'; }

std::filesystem::path fs_path(const std::string& utf8);
std::string path_string(const std::filesystem::path& p);

}  // namespace cnab
