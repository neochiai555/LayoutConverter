// Layout-driven generator of valid files and corruptor with predictable diagnostics.
#pragma once
#include <string>

#include "layout/compiled.hpp"
#include "util/io.hpp"

namespace cnab {

struct GenOptions {
    uint64_t seed = 1;
    uint32_t outer = 3;            // iterations of the first top-level repetition (e.g. batches)
    uint32_t inner_min = 1;        // other repetitions: random count in [inner_min, inner_max]
    uint32_t inner_max = 5;
    uint64_t target_bytes = 0;     // if > 0, repeat the outer repetition until this size is reached
    std::string eol = "default";   // "default" (layout), "crlf", "lf", "none"
    bool omit_final_eol = false;   // last record without line ending
    std::string tail;              // bytes appended after the last record (e.g. "\x1A")
    double mixed_eol_rate = 0;     // probability that a record uses the other line ending
};

struct GenStats {
    uint64_t records = 0;
    uint64_t bytes = 0;
};

GenStats generate(const CompiledLayout& L, OutStream& out, const GenOptions& opt, Diagnostics& diags);

struct Corruption {
    std::string kind;
    std::string code;   // expected diagnostic code ("" = any error)
    uint64_t line = 0;  // expected line (0 = any)
    uint64_t col = 0;   // expected column (0 = any)
    std::string description;
};

// Kinds: length, truncate, digit, record-type, total, count, check-digit, delete, swap.
const std::vector<std::string>& corruption_kinds();
Corruption corrupt(const CompiledLayout& L, const std::string& in_path, const std::string& out_path, const std::string& kind, uint64_t seed,
                   Diagnostics& diags);

}  // namespace cnab
