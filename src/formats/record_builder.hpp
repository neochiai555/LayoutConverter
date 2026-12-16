// Builds a record image from per-field values (text formats, SQLite), reporting
// value errors, missing fields and type mismatches with positions in the source document.
#pragma once
#include "model/codec.hpp"
#include "model/record.hpp"

namespace cnab {

class RecordBuilder {
public:
    RecordBuilder(const CompiledLayout& L, Diagnostics& d, std::string source) : L_(L), d_(d), source_(std::move(source)) {}

    void begin(Record& r, uint32_t type, uint64_t line, uint64_t col, const std::string& default_eol, bool fixed_columns);
    // Field by name; reports E_UNKNOWN_FIELD / E_DUPLICATE_FIELD.
    const CompiledField* field(const std::string& name, uint64_t line, uint64_t col);
    // Canonical (or lenient) latin1 value.
    void set_value(const CompiledField& f, std::string_view latin1, uint64_t line, uint64_t col);
    // Exact bytes (must be f.len long).
    void set_raw(const CompiledField& f, std::string_view bytes, uint64_t line, uint64_t col);
    void fail() { ok_ = false; }
    // Fills fillers, reports missing fields, checks the image identifies as the declared type.
    bool finish();

private:
    const CompiledLayout& L_;
    Diagnostics& d_;
    std::string source_;
    Record* r_ = nullptr;
    const CompiledRecord* rec_ = nullptr;
    std::vector<char> seen_;
    bool ok_ = true;
    std::string err_;
};

}  // namespace cnab
