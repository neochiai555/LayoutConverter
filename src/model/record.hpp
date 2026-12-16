// The record image: the single source of truth that every reader produces and every writer consumes.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "structure/matcher.hpp"

namespace cnab {

struct FieldPos {
    uint64_t line = 0, col = 0;  // position of the field's value in a text document (0 = n/a)
};

struct Record {
    int type = -1;
    std::string image;  // exactly record_length bytes
    std::string eol;    // "\r\n", "\n" or ""
    uint64_t seq = 0;   // 1-based ordinal in the stream (assigned by the pipeline)
    uint64_t line = 0, col = 0;  // location of the record in its source document
    bool fixed_columns = true;   // true for CNAB sources: column = byte offset in the line
    std::vector<FieldPos> field_pos;  // text sources only
    bool has_declared_path = false;   // JSON/XML: nesting given by the document
    std::vector<PathEntry> declared_path;
    // Original line number when the record was loaded from a store (SQLite `_line`).
    uint64_t orig_line = 0;
};

// File-level information needed for exact reconstruction.
struct FileMeta {
    std::string layout;
    std::string eol;   // default line ending of the file
    std::string tail;  // bytes after the last record
    std::string source_name;
    bool eol_known = false;
};

}  // namespace cnab
