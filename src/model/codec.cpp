#include "model/codec.hpp"

#include <cstring>

namespace cnab {

bool valid_date(int d, int m, int y) {
    if (y < 1 || m < 1 || m > 12 || d < 1) return false;
    static const int dim[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int max = dim[m - 1];
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) max = 29;
    return d <= max;
}

static bool all_digits(std::string_view s) {
    for (char c : s)
        if (!is_digit(c)) return false;
    return true;
}

static int num2(std::string_view s, size_t p) { return (s[p] - '0') * 10 + (s[p + 1] - '0'); }

bool field_number(std::string_view raw, Int128& out) {
    if (raw.empty() || raw.size() > 36) return false;
    Int128 v = 0;
    for (char c : raw) {
        if (!is_digit(c)) return false;
        v = v * 10 + (c - '0');
    }
    out = v;
    return true;
}

bool is_default_filler(const CompiledField& f, std::string_view raw) {
    for (char c : raw)
        if (c != f.fill) return false;
    return true;
}

bool decode_field(const CompiledField& f, std::string_view raw, std::string& value) {
    value.clear();
    switch (f.type) {
        case FieldType::Num: {
            if (!all_digits(raw)) return false;
            size_t i = 0;
            size_t int_len = raw.size() - static_cast<size_t>(f.dec);
            while (i < int_len && raw[i] == '0') ++i;
            if (i == int_len) value = "0";
            else value.assign(raw.substr(i, int_len - i));
            if (f.dec > 0) {
                value += '.';
                value.append(raw.substr(int_len));
            }
            return true;
        }
        case FieldType::Alpha: {
            size_t n = raw.size();
            while (n > 0 && raw[n - 1] == ' ') --n;
            value.assign(raw.substr(0, n));
            return true;
        }
        case FieldType::Date: {
            if (raw.size() != 8 || !all_digits(raw)) return false;
            if (raw == "00000000") return true;  // empty date
            int d = num2(raw, 0), m = num2(raw, 2), y = num2(raw, 4) * 100 + num2(raw, 6);
            if (!valid_date(d, m, y)) return false;
            value.reserve(10);
            value.append(raw.substr(4, 4));
            value += '-';
            value.append(raw.substr(2, 2));
            value += '-';
            value.append(raw.substr(0, 2));
            return true;
        }
        case FieldType::Filler:
            if (!is_default_filler(f, raw)) return false;
            return true;
    }
    return false;
}

bool encode_field(const CompiledField& f, std::string_view v, char* dst, std::string& err) {
    switch (f.type) {
        case FieldType::Num: {
            if (v.empty()) {
                err = "empty value for numeric field";
                return false;
            }
            size_t dot = v.find('.');
            std::string_view ip = dot == std::string_view::npos ? v : v.substr(0, dot);
            std::string_view fp = dot == std::string_view::npos ? std::string_view{} : v.substr(dot + 1);
            if (dot != std::string_view::npos && f.dec == 0) {
                err = "'" + std::string(v) + "' has decimals but the field is an integer";
                return false;
            }
            if (!all_digits(ip) || !all_digits(fp) || (ip.empty() && fp.empty()) ||
                (dot != std::string_view::npos && fp.empty())) {
                err = "'" + std::string(v) + "' is not an unsigned decimal number";
                return false;
            }
            if (fp.size() > static_cast<size_t>(f.dec)) {
                err = "'" + std::string(v) + "' has more than " + std::to_string(f.dec) + " decimal places";
                return false;
            }
            // Strip leading zeros of the integer part, then check width.
            size_t z = 0;
            while (z < ip.size() && ip[z] == '0') ++z;
            ip = ip.substr(z);
            size_t width = ip.size() + static_cast<size_t>(f.dec);
            if (width > f.len) {
                err = "'" + std::string(v) + "' does not fit in " + std::to_string(f.len) + " digits";
                return false;
            }
            size_t pad = f.len - width;
            std::memset(dst, '0', pad);
            std::memcpy(dst + pad, ip.data(), ip.size());
            char* p = dst + pad + ip.size();
            std::memcpy(p, fp.data(), fp.size());
            std::memset(p + fp.size(), '0', static_cast<size_t>(f.dec) - fp.size());
            return true;
        }
        case FieldType::Date: {
            if (v.empty()) {
                if (f.len != 8) {
                    err = "date field must be 8 bytes";
                    return false;
                }
                std::memset(dst, '0', 8);
                return true;
            }
            if (f.len != 8 || v.size() != 10 || v[4] != '-' || v[7] != '-' || !all_digits(v.substr(0, 4)) ||
                !all_digits(v.substr(5, 2)) || !all_digits(v.substr(8, 2))) {
                err = "'" + std::string(v) + "' is not a date in YYYY-MM-DD format";
                return false;
            }
            int y = std::stoi(std::string(v.substr(0, 4))), m = num2(v, 5), d = num2(v, 8);
            if (!valid_date(d, m, y)) {
                err = "'" + std::string(v) + "' is not a valid calendar date";
                return false;
            }
            std::memcpy(dst, v.data() + 8, 2);
            std::memcpy(dst + 2, v.data() + 5, 2);
            std::memcpy(dst + 4, v.data(), 4);
            return true;
        }
        case FieldType::Alpha:
        case FieldType::Filler: {
            if (v.size() > f.len) {
                err = "value has " + std::to_string(v.size()) + " characters, field holds " + std::to_string(f.len);
                return false;
            }
            std::memcpy(dst, v.data(), v.size());
            std::memset(dst + v.size(), f.type == FieldType::Filler ? f.fill : ' ', f.len - v.size());
            return true;
        }
    }
    return false;
}

bool validate_field(const CompiledField& f, std::string_view raw, FieldIssue& is) {
    switch (f.type) {
        case FieldType::Num:
            for (size_t i = 0; i < raw.size(); ++i) {
                if (!is_digit(raw[i])) {
                    is.code = "E_NUMERIC";
                    is.offset = static_cast<uint32_t>(i);
                    is.message = "field '" + f.name + "' must be numeric; found " +
                                 (static_cast<unsigned char>(raw[i]) < 0x20 || static_cast<unsigned char>(raw[i]) >= 0x7F
                                      ? "byte 0x" + to_hex(raw.substr(i, 1))
                                      : "'" + std::string(1, raw[i]) + "'");
                    return false;
                }
            }
            break;
        case FieldType::Date: {
            std::string v;
            if (!decode_field(f, raw, v)) {
                is.code = "E_DATE";
                is.offset = 0;
                is.message = "field '" + f.name + "' is not a valid DDMMYYYY date: '" + latin1_to_utf8(raw) + "'";
                return false;
            }
            break;
        }
        case FieldType::Filler:
            if (!is_default_filler(f, raw)) {
                is.code = "W_FILLER";
                for (size_t i = 0; i < raw.size(); ++i)
                    if (raw[i] != f.fill) {
                        is.offset = static_cast<uint32_t>(i);
                        break;
                    }
                is.message = "filler '" + f.name + "' contains data";
                return false;
            }
            return true;
        case FieldType::Alpha:
            break;
    }
    if (f.const_raw && raw != *f.const_raw) {
        is.code = "E_CONST";
        is.offset = 0;
        is.message = "field '" + f.name + "' must be '" + latin1_to_utf8(*f.const_raw) + "', found '" + latin1_to_utf8(raw) + "'";
        return false;
    }
    if (!f.values_raw.empty()) {
        bool ok = false;
        for (const auto& v : f.values_raw)
            if (raw == v) ok = true;
        if (!ok) {
            std::string list;
            for (const auto& v : f.values_raw) list += (list.empty() ? "'" : ", '") + latin1_to_utf8(v) + "'";
            is.code = "E_VALUE";
            is.offset = 0;
            is.message = "field '" + f.name + "' has '" + latin1_to_utf8(raw) + "', allowed: " + list;
            return false;
        }
    }
    if (f.has_range) {
        Int128 n;
        if (field_number(raw, n) && (n < f.range_min || n > f.range_max)) {
            is.code = "E_RANGE";
            is.offset = 0;
            is.message = "field '" + f.name + "' = " + format_decimal(n, f.dec) + " is outside [" +
                         format_decimal(f.range_min, f.dec) + ", " + format_decimal(f.range_max, f.dec) + "]";
            return false;
        }
    }
    return true;
}

}  // namespace cnab
