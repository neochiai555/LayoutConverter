#include "util/text.hpp"

namespace cnab {

void append_utf8_from_latin1(std::string& out, std::string_view s) {
    for (unsigned char c : s) {
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
}

bool utf8_to_latin1(std::string_view s, std::string& out, size_t& bad) {
    out.clear();
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            out += static_cast<char>(c);
            ++i;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size() &&
                   (static_cast<unsigned char>(s[i + 1]) & 0xC0) == 0x80) {
            unsigned cp = ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
            if (cp < 0x80 || cp > 0xFF) {
                bad = i;
                return false;
            }
            out += static_cast<char>(cp);
            i += 2;
        } else {
            bad = i;
            return false;
        }
    }
    return true;
}

std::string int128_to_string(Int128 v) {
    if (v == 0) return "0";
    bool neg = v < 0;
    unsigned __int128 u = neg ? static_cast<unsigned __int128>(-(v + 1)) + 1 : static_cast<unsigned __int128>(v);
    char buf[64];
    int n = 0;
    while (u) {
        buf[n++] = static_cast<char>('0' + static_cast<int>(u % 10));
        u /= 10;
    }
    std::string s;
    if (neg) s += '-';
    while (n) s += buf[--n];
    return s;
}

static const Int128 kMax128 = static_cast<Int128>(~static_cast<unsigned __int128>(0) >> 1);

bool parse_int128(std::string_view s, Int128& out) {
    size_t i = 0;
    bool neg = false;
    if (i < s.size() && (s[i] == '-' || s[i] == '+')) neg = s[i++] == '-';
    if (i == s.size()) return false;
    Int128 v = 0;
    for (; i < s.size(); ++i) {
        if (!is_digit(s[i])) return false;
        if (v > (kMax128 - 9) / 10) return false;
        v = v * 10 + (s[i] - '0');
    }
    out = neg ? -v : v;
    return true;
}

bool parse_decimal(std::string_view s, Int128& unscaled, int& scale) {
    size_t dot = s.find('.');
    if (dot == std::string_view::npos) {
        scale = 0;
        return parse_int128(s, unscaled);
    }
    std::string digits(s.substr(0, dot));
    std::string_view frac = s.substr(dot + 1);
    if (frac.empty() || frac.size() > 30) return false;
    for (char c : frac)
        if (!is_digit(c)) return false;
    if (digits.empty() || digits == "-" || digits == "+") digits += '0';
    digits += frac;
    scale = static_cast<int>(frac.size());
    return parse_int128(digits, unscaled);
}

std::string format_decimal(Int128 v, int scale) {
    if (scale <= 0) return int128_to_string(v);
    bool neg = v < 0;
    std::string d = int128_to_string(neg ? -v : v);
    if (d.size() <= static_cast<size_t>(scale)) d.insert(0, static_cast<size_t>(scale) - d.size() + 1, '0');
    d.insert(d.size() - static_cast<size_t>(scale), 1, '.');
    return neg ? "-" + d : d;
}

Int128 pow10_i128(int n) {
    Int128 r = 1;
    while (n-- > 0) r *= 10;
    return r;
}

std::string to_hex(std::string_view b) {
    static const char* h = "0123456789ABCDEF";
    std::string o;
    o.reserve(b.size() * 2);
    for (unsigned char c : b) {
        o += h[c >> 4];
        o += h[c & 15];
    }
    return o;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool from_hex(std::string_view hex, std::string& out) {
    out.clear();
    if (hex.size() % 2) return false;
    for (size_t i = 0; i < hex.size(); i += 2) {
        int a = hexval(hex[i]), b = hexval(hex[i + 1]);
        if (a < 0 || b < 0) return false;
        out += static_cast<char>(a * 16 + b);
    }
    return true;
}

std::filesystem::path fs_path(const std::string& utf8) {
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

std::string path_string(const std::filesystem::path& p) {
    auto u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}

}  // namespace cnab
