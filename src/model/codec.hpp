// Field codec. Invariant (enforced by property tests):
//   decode_field(f, raw, v) == true  =>  encode_field(f, v) == raw   (byte for byte)
// Values are latin1 strings; conversion to UTF-8 happens in the text formats.
#pragma once
#include <string>
#include <string_view>

#include "layout/compiled.hpp"

namespace cnab {

// Canonical textual value of a field; false when the bytes have no canonical form
// (writers must then carry the raw bytes).
bool decode_field(const CompiledField& f, std::string_view raw, std::string& value);

// Encodes a canonical (or lenient) value into exactly f.len bytes at dst.
bool encode_field(const CompiledField& f, std::string_view value, char* dst, std::string& err);

// True if raw equals the filler's default content.
bool is_default_filler(const CompiledField& f, std::string_view raw);

struct FieldIssue {
    const char* code = "";
    uint32_t offset = 0;  // 0-based offset inside the field
    std::string message;
};
// Validates raw content against type and constraints (const, values, range).
bool validate_field(const CompiledField& f, std::string_view raw, FieldIssue& issue);

// Unscaled integer value of an all-digit num field; false if not all digits.
bool field_number(std::string_view raw, Int128& out);

bool valid_date(int d, int m, int y);

}  // namespace cnab
